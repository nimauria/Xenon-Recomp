#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <optional>
#include <functional>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>

#include "xenon/core/session.hpp"
#include "xenon/kernel/time.hpp"
#include "xenon/logging/activity_trace.hpp"
#include "xenon/logging/logger.hpp"
#include "xenon/logging/probe_log.hpp"

namespace xenon::core {

// RuntimeServices implementation

cpu::ExecutionResult XenonSession::call(cpu::GuestAddress target,
                                       cpu::CpuState& state,
                                       cpu::MemoryPort& memory) {
  if (!code_cache_) {
    return {cpu::FlowReason::Trap, state.cia, 0};
  }

  // This is the real "recompiled PPC -> import -> ExportRegistry" boundary.
  // Native XEX function imports have two records: a type-0 address record and
  // a type-1 callable thunk. Only type-1 is a callable import. Standalone
  // type-0 records are imported variables and are bound to guest-backed
  // system variables during load_game(). A thunk is loader metadata, never
  // compiled code, so it is resolved before the code cache.
  if (const auto thunk = import_thunks_.find(target); thunk != import_thunks_.end()) {
    const auto& import = thunk->second;
    const bool handled =
        dispatch_export(import.module, import.ordinal, resolve_import(import), state, memory);
    if (handled) {
      // Fallthrough (non-terminal) matches normal call/return semantics:
      // execution continues at the instruction after the `bl`.
      return {cpu::FlowReason::Fallthrough, state.cia, 0u};
    }
    // A recognized import call site whose specific export this build does
    // not implement is still a genuine, unrecoverable call failure from
    // the guest program's point of view. Returning a non-terminal result
    // here would be silently swallowed by Op::Call/CallIndirect's
    // `if(rr.terminal()) return rr;` check, letting execution fall through
    // to the next instruction with a stale, unspecified r3 as though the
    // call had quietly succeeded - exactly the "silent ignore"/"return
    // zero and continue" pattern the completion contract forbids. Trap is
    // terminal, so it propagates all the way out to run_execution(),
    // which already turns a terminal Trap into a dispatched guest
    // exception instead of pretending nothing happened.
    if (config_.enable_export_diagnostics) {
      std::scoped_lock console_log_lock(console_log_mutex());
      std::cout << "[XenonSession] Unresolved import call: " << import.module << "!"
                << import.ordinal << " at 0x" << std::hex << target << std::dec << std::endl;
    }
    return {cpu::FlowReason::Trap, target,
            static_cast<std::uint32_t>(kernel::ExceptionCode::ProcedureNotFound)};
  }

  // Look up compiled code
  auto result = code_cache_->execute(target, state, memory, *this);
  if (result) {
    return *result;
  }

  // A thunk minted by XexGetProcedureAddress for a system export: dispatch it
  // through the ExportRegistry exactly like a XEX import thunk.
  if (module_registry_) {
    if (const auto thunk = module_registry_->thunk_target(target)) {
      const bool external_handled = external_call(thunk->library, thunk->ordinal, state, memory);
      if (external_handled) {
        return {cpu::FlowReason::Fallthrough, state.cia, 0u};
      }
      if (config_.enable_export_diagnostics) {
        std::scoped_lock console_log_lock(console_log_mutex());
        std::cout << "[XenonSession] Unresolved dynamic import call: " << thunk->library << "!"
                  << thunk->ordinal << " at 0x" << std::hex << target << std::dec << std::endl;
      }
      return {cpu::FlowReason::Trap, target,
              static_cast<std::uint32_t>(kernel::ExceptionCode::ProcedureNotFound)};
    }
  }

  // The target is neither a locally compiled function (already checked by
  // Op::Call/CallIndirect's context.lookup_compiled() before ever reaching
  // here - see backend_cpp_aot.cpp) nor a recognized XEX import call site.
  // A `bl`/`bctrl` always expects SOME code to run and produce a real
  // result, so - same reasoning as the unresolved-import case above - this
  // must be a terminal, diagnosable failure rather than a silently
  // swallowed non-terminal Branch.
  if (config_.enable_export_diagnostics) {
    std::scoped_lock console_log_lock(console_log_mutex());
    std::cout << "[XenonSession] Unresolved call target: 0x" << std::hex << target
              << " (neither compiled guest code nor a known import)" << std::dec << std::endl;
  }
  return {cpu::FlowReason::Trap, target,
          static_cast<std::uint32_t>(kernel::ExceptionCode::ProcedureNotFound)};
}

void XenonSession::index_import_thunks() {
  import_thunks_.clear();
  if (!loaded_xex_) return;
  for (const auto& import : loaded_xex_->image.imports) {
    if (!import.callable()) continue;
    // First record wins, as the linear import scan this index replaces did.
    import_thunks_.try_emplace(import.guest_thunk, import.module, import.ordinal,
                               ExportRegistry::ordinal_key(import.module, import.ordinal));
  }
}

const ExportDescriptor* XenonSession::resolve_import(const ImportThunkBinding& import) {
  // Kernel calls are constant (TLS, waits, spin locks, IRQL); resolving each
  // one took the registry's process-wide shared lock and a string-hash lookup.
  const auto generation = export_registry_.generation();
  if (import.resolved_generation.load(std::memory_order_acquire) == generation)
    return import.descriptor.load(std::memory_order_acquire);
  const auto* descriptor = export_registry_.resolve_key(import.export_key);
  import.descriptor.store(descriptor, std::memory_order_release);
  import.resolved_generation.store(generation, std::memory_order_release);
  return descriptor;
}

bool XenonSession::is_recognized_import_thunk(cpu::GuestAddress target) {
  if (import_thunks_.contains(target)) return true;
  return module_registry_ && module_registry_->is_thunk(target);
}

cpu::ExecutionResult XenonSession::syscall(std::uint32_t level,
                                          cpu::CpuState& state,
                                          cpu::MemoryPort& /*memory*/) {
  const cpu::FpHostScope fp_scope;
  // Titles reach the hypervisor only through kernel exports; a direct sc
  // from game code is unexpected, so it is reported rather than modelled.
  logging::Logger::instance().record(logging::Level::Warning, "guest", [&] {
    std::ostringstream entry;
    entry << "syscall level " << level << " at 0x" << std::hex << std::uppercase << state.cia
          << " r0=0x" << state.gpr[0];
    return entry.str();
  }());
  return {cpu::FlowReason::Syscall, state.cia + 4, level};
}

cpu::ExecutionResult XenonSession::trap(std::uint32_t trap_code,
                                       cpu::CpuState& state,
                                       cpu::MemoryPort& /*memory*/) {
  const cpu::FpHostScope fp_scope;
  // Handle traps (the dispatch loop the trap ends records it in guest.log)
  if (config_.enable_logging) {
    std::scoped_lock console_log_lock(console_log_mutex());
    std::cout << "[XenonSession] Trap: code=" << trap_code
              << " at 0x" << std::hex << state.cia << std::dec << std::endl;
  }
  return {cpu::FlowReason::Trap, state.cia, trap_code};
}

std::uint64_t XenonSession::read_spr(std::uint32_t spr,
                                    const cpu::CpuState& /*state*/) {
  // Reached only for SPRs outside mfspr/mftb's own xer/lr/ctr/vrsave/pvr/
  // time-base fast paths (dynamic_fallback.cpp) - i.e. a real, if rare, PPC
  // SPR this runtime does not model per-register semantics for. 0 is the
  // safest neutral default (matching many real-hardware unimplemented/
  // reserved SPRs' own behavior), but the access itself must not be
  // silent: counted here and surfaced in capability_report()'s "fallback"
  // section, so a title that actually depends on one shows up as a real,
  // diagnosable gap rather than a silently-wrong constant zero.
  unsupported_spr_reads_.fetch_add(1u, std::memory_order_relaxed);
  logging::Logger::instance().record(logging::Level::Warning, "cpu",
                                     "unsupported SPR read: spr=" + std::to_string(spr));
  logging::Logger::instance().log_if_enabled(
      logging::Level::Debug, "cpu", [spr] {
        return "unsupported SPR read: spr=" + std::to_string(spr);
      });
  return 0;
}

void XenonSession::write_spr(std::uint32_t spr, std::uint64_t value,
                            cpu::CpuState& /*state*/) {
  // See read_spr() above - same "not silent" reasoning. The write itself
  // still has nowhere real to go (no per-SPR storage/semantics modeled),
  // but it is now an accounted, logged gap instead of a silent no-op.
  unsupported_spr_writes_.fetch_add(1u, std::memory_order_relaxed);
  logging::Logger::instance().record(logging::Level::Warning, "cpu",
                                     "unsupported SPR write: spr=" + std::to_string(spr));
  logging::Logger::instance().log_if_enabled(
      logging::Level::Debug, "cpu", [spr, value] {
        return "unsupported SPR write: spr=" + std::to_string(spr) +
               " value=" + std::to_string(value);
      });
}

std::uint64_t XenonSession::read_time_base(const cpu::CpuState& /*state*/) {
  // The real Xbox 360 PPC time-base register runs at a fixed 50 MHz,
  // independent of CPU clock scaling - see TimeServices::
  // kGuestTimeBaseFrequencyHz's doc comment for how this was verified
  // against xenia-project/xenia rather than guessed. mftb/mftbu-reading
  // guest code (frame pacing, physics timestep, animation timing) needs
  // this to track real elapsed time at that exact rate, matching what
  // KeQueryPerformanceFrequency() (TimeServices::performance_frequency())
  // already reports - the two must stay in the same unit.
  return kernel::TimeServices::performance_counter();
}

void XenonSession::leave_guest_code_if_terminated() {
  // A kernel call that terminated its caller - ExTerminateThread, or a
  // termination that landed while the caller sat in a kernel wait - never
  // returns to the guest on hardware. Titles put nothing meaningful after
  // such a call (AC6's thread exit stub falls into an unrelated routine that
  // dereferences null), so the thread leaves compiled code here, the same way
  // it does at a loop back-edge (enter_safepoint()).
  if (!kernel_process_) return;
  const auto current = kernel_process_->thread_manager().current_thread();
  if (current && current->is_terminated()) throw cpu::GuestThreadTerminated{};
}

bool XenonSession::external_call(std::string_view module,
                                 std::uint32_t ordinal,
                                 cpu::CpuState& state,
                                 cpu::MemoryPort& memory) {
  return dispatch_export(module, ordinal, export_registry_.resolve(module, ordinal), state,
                         memory);
}

bool XenonSession::dispatch_export(std::string_view module, std::uint32_t ordinal,
                                   const ExportDescriptor* descriptor, cpu::CpuState& state,
                                   cpu::MemoryPort& memory) {
  // Every export runs host code on the guest thread: fold the guest's pending
  // FPSCR status first and discard whatever host flags the export raises
  // (state.hpp, invariant I2). Both import paths and external_call() arrive
  // here, so this is the one place the bracket lives.
  const cpu::FpHostBoundary fp_boundary(state);
  // Resolves to the real calling guest thread's id via
  // kernel::ThreadManager's thread_local current-thread slot, which every
  // guest-executing host thread registers itself into once at the start of
  // its run (run_execution() for the main thread, run_audio_callback_thread()
  // for the audio callback thread, run_created_guest_thread() for
  // ExCreateThread-spawned threads) - external_call() runs synchronously on
  // whichever host thread is currently executing the guest code that issued
  // this call, so this is always the correct thread, not an approximation.
  // Previously hardcoded to 0 regardless of caller, which made
  // ExportCallContext::thread_id meaningless in production for every export
  // that uses it (e.g. NtCreateMutant/NtWaitForSingleObjectEx's real thread
  // identity/ownership semantics) even though it worked correctly in
  // isolated tests that construct ExportCallContext directly.
  std::uint32_t calling_thread_id = 0;
  if (kernel_process_) {
    if (auto current = kernel_process_->thread_manager().current_thread()) {
      calling_thread_id = current->thread_id();
    }
  }
  if (calling_thread_id == 0u) {
    // Diagnostic: a guest-executing host thread with no registered
    // KernelThread breaks every thread_id-keyed export (mutant ownership,
    // waits). Log each such host thread's first few export calls.
    static std::mutex _anon_mutex;
    static std::map<std::thread::id, int> _anon_counts;
    int _count = 0;
    {
      std::scoped_lock _lock(_anon_mutex);
      _count = ++_anon_counts[std::this_thread::get_id()];
    }
    if (_count <= 5) {
      logging::append_probe_log("anonymous_thread_export_diag.log", "export %s ordinal=0x%X with thread_id=0: host_thread=%zu call #%d cia=0x%08X lr=0x%08X r13=0x%08X\n",
                   std::string(module).c_str(), ordinal,
                   std::hash<std::thread::id>{}(std::this_thread::get_id()), _count,
                   static_cast<unsigned>(state.cia), static_cast<unsigned>(state.lr),
                   static_cast<unsigned>(state.gpr[13]));
    }
  }

  // Try the export registry first
  ExportCallContext context{state, memory, state.cia, calling_thread_id, &stop_requested_};
  context.guest_call = &guest_call_;
  std::array<std::uint64_t, 8> arguments{};
  std::copy_n(state.gpr.begin() + 3, arguments.size(), arguments.begin());
  const auto call_address = context.call_address;
  const auto call_lr = state.lr;
  const auto call_ctr = state.ctr;
  const bool timed = export_trace_.enabled();
  const bool track_in_flight = timed && calling_thread_id != 0u;
  // One clock read at each end serves the in-flight table, the trace and
  // the slow-call log.
  const auto call_start =
      timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
  // Left when the call returns, or unwinds (a thread terminating inside it).
  std::optional<InFlightCalls::Scope> in_flight;
  if (track_in_flight) {
    in_flight.emplace(in_flight_exports_,
                      InFlightExport{calling_thread_id, ordinal, descriptor, call_lr,
                                     {arguments[0], arguments[1], arguments[2], arguments[3]},
                                     call_start});
  }
  const bool watch_active = memory_watch_.active();
  const auto watch_observer = [&](WatchPhase phase) {
    WatchObserver observer{};
    observer.phase = phase;
    observer.thread_id = calling_thread_id;
    observer.cia = static_cast<cpu::GuestAddress>(call_address);
    observer.nia = static_cast<cpu::GuestAddress>(state.nia);
    observer.lr = call_lr;
    observer.note = std::string(module) + '!' +
                    (descriptor ? descriptor->name : std::to_string(ordinal));
    observer.describe = [this, calling_thread_id] {
      return describe_recent_exports(calling_thread_id, 6u);
    };
    return observer;
  };
  if (watch_active) sample_memory_watch(watch_observer(WatchPhase::BeforeKernelCall));
  // Activity trace: every export with its first four arguments, its r3
  // result and how long it took (a wait's time is how long it waited).
  const bool trace_activity = logging::activity_trace_enabled();
  std::uint32_t activity_key = 0;
  std::uint64_t activity_start = 0;
  if (trace_activity) {
    thread_local std::unordered_map<const void*, std::uint32_t> keys;
    thread_local std::unordered_map<std::uint64_t, std::uint32_t> unnamed_keys;
    thread_local std::uint32_t labelled_thread = ~0u;
    if (labelled_thread != calling_thread_id) {
      labelled_thread = calling_thread_id;
      std::string label = "T" + std::to_string(calling_thread_id);
      if (kernel_process_)
        if (auto current = kernel_process_->thread_manager().current_thread())
          if (const auto name = current->name(); !name.empty()) label += ' ' + name;
      logging::set_activity_thread_label(std::move(label));
    }
    const auto intern = [&] {
      return logging::intern_activity(
          {std::string(module), descriptor ? std::string(descriptor->name)
                                           : "ordinal_" + std::to_string(ordinal),
           {"r3", "r4", "r5", "r6"}, true});
    };
    if (descriptor) {
      auto& key = keys[descriptor];
      if (!key) key = intern();
      activity_key = key;
    } else {
      auto& key = unnamed_keys[(std::hash<std::string_view>{}(module) << 20u) ^ ordinal];
      if (!key) key = intern();
      activity_key = key;
    }
    activity_start = logging::activity_now_ns();
  }
  ExportCallResult result{};
  if (descriptor) {
    const bool handled = descriptor->handler(context);
    result = {handled, handled, {}};
  }
  if (trace_activity)
    logging::record_activity(activity_key,
                             {arguments[0], arguments[1], arguments[2], arguments[3]},
                             state.gpr[3], activity_start,
                             logging::activity_now_ns() - activity_start);
  if (watch_active) sample_memory_watch(watch_observer(WatchPhase::AfterKernelCall));
  in_flight.reset();
  std::uint64_t start_ns = 0;
  std::uint64_t duration_ns = 0;
  if (timed) {
    const auto call_end = std::chrono::steady_clock::now();
    start_ns = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(call_start.time_since_epoch())
            .count());
    duration_ns = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(call_end - call_start).count());
    // A call over 5 ms that is not a wait (a wait's length is the title's
    // choice) held its thread up: the slow-event log names it. A contended
    // critical section counts - that is a lock wait the title did not plan.
    if (duration_ns >= 5'000'000u) {
      const std::string_view name =
          descriptor ? std::string_view(descriptor->name) : std::string_view(module);
      const bool waits = name.find("Wait") != std::string_view::npos ||
                         name.find("Delay") != std::string_view::npos ||
                         name.find("Sleep") != std::string_view::npos;
      if (!waits) {
        char detail[128];
        std::snprintf(detail, sizeof(detail), "lr=%08llX r3=%llX r4=%llX r5=%llX",
                      static_cast<unsigned long long>(call_lr),
                      static_cast<unsigned long long>(arguments[0]),
                      static_cast<unsigned long long>(arguments[1]),
                      static_cast<unsigned long long>(arguments[2]));
        note_timed_event("kernel", name, duration_ns, calling_thread_id, detail);
      }
    }
  }
  export_trace_.record(calling_thread_id, module,
                       descriptor ? std::string_view(descriptor->name) : std::string_view{},
                       ordinal, call_address, call_lr, call_ctr, arguments,
                       state.gpr[3], descriptor != nullptr, result.handled, result.success,
                       start_ns, duration_ns);

  if (logging::probe_logs_enabled()) {
    static std::mutex _seen_exports_mutex;
    static std::set<std::string> _seen_exports;
    const std::string _name = descriptor ? std::string(descriptor->name)
                                          : (std::string(module) + "!ordinal_" + std::to_string(ordinal));
    bool _is_new = false;
    {
      std::scoped_lock _lock(_seen_exports_mutex);
      _is_new = _seen_exports.insert(_name).second;
    }
    if (_is_new) {
      logging::append_probe_log("unique_exports_seen_diag.log", "%s\n", _name.c_str());
    }
  }

  if (result.handled) {
    observe_boot_checkpoint_from_export_call(module, ordinal, state);
    leave_guest_code_if_terminated();
    return true;
  }

  // Fall back to legacy registry (for backwards compatibility)
  if (legacy_call_registry_.dispatch(module, ordinal, state, memory)) {
    leave_guest_code_if_terminated();
    return true;
  }

  // Unknown export
  if (config_.enable_export_diagnostics) {
    std::scoped_lock console_log_lock(console_log_mutex());
    std::cout << "[XenonSession] Unknown export: " << module
              << " ordinal " << ordinal
              << " at 0x" << std::hex << state.cia << std::dec << std::endl;
  }

  return false;
}

}  // namespace xenon::core

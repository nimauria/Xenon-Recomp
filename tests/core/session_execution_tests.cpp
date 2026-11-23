#include <array>
#include <atomic>
#include <cassert>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

#include "xenon/core/session.hpp"
#include "xenon/cpu/aot_semantics.hpp"
#include "xenon/logging/logger.hpp"

namespace {

using xenon::cpu::CompiledLookupKind;
using xenon::cpu::ExecutionContext;
using xenon::cpu::ExecutionResult;
using xenon::cpu::FlowReason;
using xenon::cpu::GuestAddress;

}  // namespace

namespace xenon::core {

struct SessionExecutionTestAccess {
  static std::uint32_t run(XenonSession& session) {
    return session.run_execution();
  }

  static void configure(
      XenonSession& session, std::shared_ptr<xenon::memory::AddressSpace> memory,
      std::function<void(ExecutionContext&)> binder) {
    session.memory_ = std::move(memory);
    session.main_cpu_state_ = std::make_unique<xenon::cpu::CpuState>();
    session.loaded_xex_.emplace();
    session.loaded_xex_->image.entry_point = 0x1000u;
    session.compiled_registry_binder_ = std::move(binder);
  }

  // Declares a callable import thunk at `thunk` for (library, ordinal) and
  // registers `handler` for it, as load_game() and init_exports() would.
  static void add_import(XenonSession& session, std::string library, std::uint32_t ordinal,
                         GuestAddress thunk, ExportHandler handler) {
    if (!session.code_cache_) session.code_cache_ = std::make_unique<xenon::cpu::ExecutableCodeCache>();
    xenon::xbox::XexImport import{};
    import.module = library;
    import.ordinal = static_cast<std::uint16_t>(ordinal);
    import.guest_thunk = thunk;
    import.kind = xenon::xbox::XexImportKind::FunctionThunk;
    session.loaded_xex_->image.imports.push_back(import);
    session.index_import_thunks();
    ExportDescriptor descriptor{};
    descriptor.library = std::move(library);
    descriptor.ordinal = ordinal;
    descriptor.handler = std::move(handler);
    assert(session.export_registry_.register_export(std::move(descriptor)));
  }

  static void request_stop(XenonSession& session) {
    session.stop_requested_.store(true);
  }

  static xenon::cpu::CpuState& main_state(XenonSession& session) {
    return *session.main_cpu_state_;
  }

  static const std::string& last_error(const XenonSession& session) {
    return session.last_error_;
  }

  // Publishes a running thread's registers and a thread blocked in a Ke
  // wait, as dispatch_guest_thread() and the export bridge do, then logs
  // the stop report.
  static void report_stop_with(XenonSession& session, std::uint32_t running_id,
                               const xenon::cpu::CpuState& running, std::uint32_t waiting_id,
                               const ExportDescriptor& wait, std::uint32_t objects,
                               std::uint32_t count) {
    session.export_trace_.set_enabled(true);
    {
      std::scoped_lock lock(session.guest_thread_states_mutex_);
      session.guest_thread_states_[running_id] = &running;
    }
    {
      XenonSession::InFlightExport call{};
      call.thread_id = waiting_id;
      call.descriptor = &wait;
      call.arguments = {count, objects, 1u, 3u};
      call.since = std::chrono::steady_clock::now();
      const xenon::core::InFlightCalls::Scope in_flight(session.in_flight_exports_, call);
      session.report_stop_diagnostics();
    }
    std::scoped_lock lock(session.guest_thread_states_mutex_);
    session.guest_thread_states_.erase(running_id);
  }

  static xenon::memory::AddressSpace& memory(XenonSession& session) { return *session.memory_; }

  static void record_pump_activity(XenonSession& session) {
    session.gpu_interrupts_delivered_.store(37u);
    session.gpu_callback_watch_.begin(0x821E63F0u, "vsync interrupt", CallbackWatch::now_ns());
    session.audio_callback_watch_.begin(0x82450000u, "audio render", 0);
    static_cast<void>(session.audio_callback_watch_.end(1'000'000));
  }
};

}  // namespace xenon::core

namespace {

struct Registry {
  std::unordered_map<GuestAddress, xenon::cpu::NativeCompiledEntry> entries;
};

xenon::cpu::NativeCompiledEntry lookup(
    void* opaque, ExecutionContext&, GuestAddress target, CompiledLookupKind) {
  const auto& registry = *static_cast<const Registry*>(opaque);
  const auto it = registry.entries.find(target);
  return it == registry.entries.end() ? nullptr : it->second;
}

ExecutionResult branch_to_second(ExecutionContext&) {
  return {FlowReason::Branch, 0x2000u, 0u};
}

ExecutionResult halt(ExecutionContext&) {
  return {FlowReason::Halt, 0u, 0u};
}

ExecutionResult trap(ExecutionContext&) {
  return {FlowReason::Trap, 0u, 0x1234u};
}

ExecutionResult invalid_branch(ExecutionContext&) {
  return {FlowReason::Branch, 0xDEAD0000u, 0u};
}

ExecutionResult terminal_return(ExecutionContext& context) {
  context.state.lr = 0u;
  return {FlowReason::Return, 0u, 0u};
}

ExecutionResult entry_fn(ExecutionContext& context) {
  return branch_to_second(context);
}

struct SessionHarness {
  xenon::core::XenonSession session;
  Registry registry;

  SessionHarness(xenon::cpu::NativeCompiledEntry entry,
                 xenon::cpu::NativeCompiledEntry target = nullptr) {
    auto memory = std::make_shared<xenon::memory::AddressSpace>(
        xenon::memory::GuestTranslationMode::Compact);
    assert(memory->initialize());
    registry.entries.emplace(0x1000u, entry);
    if (target) registry.entries.emplace(0x2000u, target);
    xenon::core::SessionExecutionTestAccess::configure(
        session, std::move(memory), [this](ExecutionContext& context) {
      context.compiled_registry = &registry;
      context.compiled_lookup = &lookup;
    });
  }

  std::uint32_t run() { return xenon::core::SessionExecutionTestAccess::run(session); }
};

void test_branch_dispatches_to_compiled_target() {
  SessionHarness harness(&entry_fn, &halt);
  assert(harness.run() == 0u);
}

void test_trap_remains_failure() {
  SessionHarness harness(&trap);
  assert(harness.run() == 0x1234u);
}

void test_halt_is_clean_terminal() {
  SessionHarness harness(&halt);
  assert(harness.run() == 0u);
}

void test_invalid_branch_is_failure() {
  SessionHarness harness(&invalid_branch);
  assert(harness.run() != 0u);
  assert(!xenon::core::SessionExecutionTestAccess::last_error(harness.session).empty());
}

void test_return_with_zero_link_register_is_clean() {
  SessionHarness harness(&terminal_return);
  assert(harness.run() == 0u);
}

// Regression (AC6 wrote 2.7 million "Guest dispatch returned" lines in 45 s,
// each under the console lock, throttling its main thread while loading):
// per-dispatch tracing is verbose-only.
void test_dispatch_trace_is_verbose_only() {
  SessionHarness harness(&entry_fn, &halt);
  std::ostringstream captured;
  auto* const previous = std::cout.rdbuf(captured.rdbuf());
  assert(harness.run() == 0u);
  std::cout.rdbuf(previous);
  assert(captured.str().find("Guest dispatch returned") == std::string::npos);
  assert(captured.str().find("Guest entry returned") == std::string::npos);
}

void test_stop_request_is_clean() {
  SessionHarness harness(&entry_fn, &halt);
  xenon::core::SessionExecutionTestAccess::request_stop(harness.session);
  assert(harness.run() == 0u);
}

constexpr GuestAddress kImportThunk = 0x3000u;
int g_import_calls = 0;

// A title's argument-shuffling wrapper: sets the caller id, puts the return
// address (the compiled function at 0x2000) in LR, then `b thunk`.
ExecutionResult tail_branch_to_import(ExecutionContext& context) {
  context.state.lr = 0x2000u;
  context.state.gpr[3] = 1u;
  context.state.cia = 0x1010u;  // the wrapper's own `b`
  return {FlowReason::Branch, kImportThunk, 0u};
}

// Regression (AC6 NetDll_socket/NetDll_bind ran twice, the second time with
// the first call's result as its first argument): an import reached by a
// tail branch runs exactly once and continues at LR. It must also not need
// the Gen 7 fallback, which strict AOT will not have; this harness binds none.
void test_tail_branch_to_import_runs_once_and_returns_to_lr() {
  SessionHarness harness(&tail_branch_to_import, &halt);
  g_import_calls = 0;
  xenon::core::SessionExecutionTestAccess::add_import(
      harness.session, "testlib", 7u, kImportThunk, [](xenon::core::ExportCallContext& call) {
        ++g_import_calls;
        assert(call.cpu.gpr[3] == 1u && "the export must see the wrapper's arguments");
        call.cpu.gpr[3] = 0xABCDu;
        return true;
      });
  assert(harness.run() == 0u);
  assert(g_import_calls == 1 && "the export must run exactly once");
}

// ---- Runtime actions: a guest thread posts xenon.quit; the host thread drains
// it, and the stop it performs ends the guest within the grace period. The
// action must never run on the guest thread (it would stop the thread that
// has to unwind).
namespace quit_action {
xenon::core::XenonSession* g_session = nullptr;
std::atomic<bool> g_posted{false};
std::atomic<int> g_runs{0};
std::thread::id g_guest_thread{};
std::thread::id g_action_thread{};

ExecutionResult spin_and_post_quit(ExecutionContext&) {
  if (!g_posted.exchange(true)) {
    g_guest_thread = std::this_thread::get_id();
    const auto result = g_session->runtime_actions().post("xenon.quit", 1);
    assert(result == xenon::core::InvokeResult::Ok);
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
  return {FlowReason::Branch, 0x1000u, 0u};  // a loop the guest leaves only when stopped
}
}  // namespace quit_action

void test_posted_quit_stops_the_guest_from_the_host_thread() {
  using namespace quit_action;
  SessionHarness harness(&spin_and_post_quit);
  g_session = &harness.session;
  g_posted = false;
  g_runs = 0;
  const bool registered = harness.session.runtime_actions().register_action(
      {"xenon.quit", "main", "menu.quit", "Quit", xenon::core::ActionKind::Command, 1},
      [] { return xenon::core::ActionState{}; },
      [&harness](std::int64_t arg) {
        assert((arg & 1) == 1);
        g_action_thread = std::this_thread::get_id();
        ++g_runs;
        xenon::core::SessionExecutionTestAccess::request_stop(harness.session);
        return xenon::core::InvokeResult::Ok;
      });
  assert(registered);

  std::atomic<bool> finished{false};
  std::thread supervisor([&] {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!finished && std::chrono::steady_clock::now() < deadline) {
      harness.session.runtime_actions().drain();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  });
  const auto begin = std::chrono::steady_clock::now();
  const auto code = harness.run();
  finished = true;
  supervisor.join();
  assert(code == 0u);
  assert(std::chrono::steady_clock::now() - begin < std::chrono::seconds(5));
  assert(g_runs == 1);
  assert(g_action_thread != g_guest_thread && "the action must not run on the guest thread");
}

// ---- Host floating-point flags never reach the guest's FPSCR (state.hpp, I2).
namespace fpflags {
namespace fb = xenon::cpu::fpscr_bits;
constexpr GuestAddress kObserve = 0x2000u;
constexpr GuestAddress kThunk = 0x3000u;
std::uint32_t g_observed_by_guest = 0xFFFFFFFFu;

// Host float math: raises the host's overflow, divide-by-zero and inexact flags.
void host_float_math() {
  volatile double big = 1e300;
  volatile double zero = 0.0;
  volatile double r = big * big;
  r = 1.0 / zero;
  r = 1.0 / 3.0;
  static_cast<void>(r);
}

// Guest code: an inexact add (the guest's own XX), then a tail branch to the
// import with the observing function as the return address.
ExecutionResult guest_then_import(ExecutionContext& context) {
  const double r = xenon::cpu::aot::fp_add(context.state, xenon::cpu::aot::fp_operand(1.0),
                                           xenon::cpu::aot::fp_operand(0x1p-60));
  xenon::cpu::aot::update_fpscr(context.state, r);
  context.state.lr = kObserve;
  context.state.cia = 0x1010u;
  return {FlowReason::Branch, kThunk, 0u};
}

// What an mffs after the import would see.
ExecutionResult observe_fpscr(ExecutionContext& context) {
  g_observed_by_guest = context.state.observe_fpscr();
  context.state.lr = 0u;
  return {FlowReason::Return, 0u, 0u};
}

// Guest code that first reads the FPSCR (nothing the guest did raised a flag),
// then does an inexact add and leaves it unfolded.
ExecutionResult observe_then_add(ExecutionContext& context) {
  g_observed_by_guest = context.state.observe_fpscr();
  const double r = xenon::cpu::aot::fp_add(context.state, xenon::cpu::aot::fp_operand(1.0),
                                           xenon::cpu::aot::fp_operand(0x1p-60));
  xenon::cpu::aot::update_fpscr(context.state, r);
  context.state.lr = 0u;
  return {FlowReason::Return, 0u, 0u};
}

constexpr std::uint32_t kHostFlags = fb::OX | fb::ZX | fb::UX;
}  // namespace fpflags

// An export's own float math (a kernel routine computing with doubles) must not
// leak into the FPSCR the guest reads after the call, while the guest's own
// status from before the call survives it.
void test_export_float_math_does_not_reach_guest_fpscr() {
  namespace ff = fpflags;
  xenon::cpu::CpuState discard{};
  discard.fp_sync();
  SessionHarness harness(&ff::guest_then_import, &ff::observe_fpscr);
  xenon::core::SessionExecutionTestAccess::add_import(
      harness.session, "testlib", 9u, ff::kThunk, [](xenon::core::ExportCallContext& call) {
        static_cast<void>(call);
        ff::host_float_math();
        return true;
      });
  ff::g_observed_by_guest = 0xFFFFFFFFu;
  assert(harness.run() == 0u);
  assert(ff::g_observed_by_guest != 0xFFFFFFFFu && "the guest code after the import ran");
  assert((ff::g_observed_by_guest & ff::fb::XX) != 0 && "the guest's own inexact flag survives");
  assert((ff::g_observed_by_guest & ff::kHostFlags) == 0 &&
         "the export's overflow/zero-divide/underflow flags must not appear in guest FPSCR");
}

// Host code that ran on the thread before the guest starts (a pump's loop, an
// export that calls a guest routine) is not the guest's, and the guest's own
// flags are folded into its state when the dispatch ends.
void test_dispatch_brackets_host_flags_in() {
  namespace ff = fpflags;
  xenon::cpu::CpuState discard{};
  discard.fp_sync();
  SessionHarness harness(&ff::observe_then_add);
  ff::host_float_math();  // raised on this thread, which run() then uses as the guest thread
  ff::g_observed_by_guest = 0xFFFFFFFFu;
  assert(harness.run() == 0u);
  assert((ff::g_observed_by_guest & (ff::kHostFlags | ff::fb::XX)) == 0 &&
         "flags the host raised before the guest started are not the guest's");
  const auto& state = xenon::core::SessionExecutionTestAccess::main_state(harness.session);
  assert((state.fpscr & ff::fb::XX) != 0 && "the guest's flag was folded into its state at exit");
  assert((state.fpscr & ff::kHostFlags) == 0);
  assert((_mm_getcsr() & 0x3Fu) == 0 && "no flag is left on the host thread");
}

std::uint32_t g_outer_dispatches = 0;

// Each call is one outer-loop dispatch, like a return through a shared
// register-restore helper; after 1,500,000 of them the guest finishes.
ExecutionResult long_running_loop(ExecutionContext&) {
  if (++g_outer_dispatches == 1'500'000u) return {FlowReason::Halt, 0u, 0u};
  return {FlowReason::Branch, 0x2000u, 0u};
}

// Regression (AC6, about 30 s in): the outer dispatch loop had a lifetime cap
// of 1,000,000 dispatches and failed the thread when correct, still-running
// code reached it. A guest thread runs until it finishes, however long.
void test_long_running_thread_is_not_capped() {
  SessionHarness harness(&long_running_loop, &long_running_loop);
  g_outer_dispatches = 0;
  assert(harness.run() == 0u);
  assert(g_outer_dispatches == 1'500'000u);
  assert(xenon::core::SessionExecutionTestAccess::last_error(harness.session).empty());
}

// The stop report must say where a thread spinning in guest code was called
// from, and what a thread blocked in a Ke wait is waiting on. AC6's audio
// callback spun at 0x823AC8D0 for 85 s with no caller information, while
// two threads waited in KeWaitForMultipleObjects on objects not shown.
void test_stop_report_shows_spinning_callers_and_wait_objects() {
  SessionHarness harness(&halt);
  auto& memory = xenon::core::SessionExecutionTestAccess::memory(harness.session);
  xenon::memory::GuestAddress stack{};
  assert(memory.allocate(0x4000u, 0x1000u, xenon::memory::kReadWrite, false, stack));
  // Frames: inner -> middle -> outer, LR saved at -8 from each caller's r1.
  const std::uint32_t top = stack + 0x3000u, outer = top - 0x100u, inner = outer - 0x90u;
  memory.write32_be(top, 0u);
  memory.write32_be(top - 8u, 0x82000010u);
  memory.write32_be(outer, top);
  memory.write32_be(outer - 8u, 0x82000020u);
  memory.write32_be(inner, outer);
  xenon::cpu::CpuState running{};
  running.cia = 0x823AC8D0u;
  running.gpr[1] = inner;

  // Two dispatcher objects: an unsignalled event (type 1) and a signalled one.
  const std::uint32_t objects = stack + 0x100u, event_a = stack + 0x200u, event_b = stack + 0x220u;
  memory.write32_be(objects, event_a);
  memory.write32_be(objects + 4u, event_b);
  memory.write8(event_a, 1u);
  memory.write32_be(event_a + 4u, 0u);
  memory.write8(event_b, 1u);
  memory.write32_be(event_b + 4u, 1u);
  xenon::core::ExportDescriptor wait{};
  wait.library = "xboxkrnl.exe";
  wait.name = "KeWaitForMultipleObjects";

  std::ostringstream captured;
  auto* const previous = std::cout.rdbuf(captured.rdbuf());
  xenon::core::SessionExecutionTestAccess::report_stop_with(harness.session, 21u, running, 23u,
                                                            wait, objects, 2u);
  std::cout.rdbuf(previous);
  // Hex case depends on stream flags earlier output left set.
  auto log = captured.str();
  for (auto& c : log) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  assert(log.find("t21 cia=0x823ac8d0") != std::string::npos);
  assert(log.find("stack: 0x82000020 0x82000010") != std::string::npos);
  std::ostringstream expected;
  expected << "objects: 0x" << std::hex << event_a << "{type=1 signal=0x0} 0x" << event_b
           << "{type=1 signal=0x1}";
  assert(log.find(expected.str()) != std::string::npos);

  // A thread blocked entering a critical section: the report names the
  // section's counts and its owner (AC6: t22 waited 39 s on 0x829147F4).
  const std::uint32_t cs = stack + 0x300u;
  memory.write32_be(cs + 0x10u, 1u);            // held, one waiter
  memory.write32_be(cs + 0x14u, 1u);
  memory.write32_be(cs + 0x18u, 0x40001234u);   // owner KTHREAD
  xenon::core::ExportDescriptor enter{};
  enter.library = "xboxkrnl.exe";
  enter.name = "RtlEnterCriticalSection";
  std::ostringstream cs_captured;
  auto* const cs_previous = std::cout.rdbuf(cs_captured.rdbuf());
  xenon::core::SessionExecutionTestAccess::report_stop_with(harness.session, 21u, running, 22u,
                                                            enter, 0u, cs);  // r3 = cs
  std::cout.rdbuf(cs_previous);
  auto cs_log = cs_captured.str();
  for (auto& c : cs_log) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  std::ostringstream cs_expected;
  cs_expected << "critical section 0x" << std::hex << cs
              << ": lock_count=1 recursion=1 owner_kthread=0x40001234";
  assert(cs_log.find(cs_expected.str()) != std::string::npos);
}

ExecutionResult read_unmapped(ExecutionContext& context) {
  static_cast<void>(context.memory.read32_be(0x10u));
  return {FlowReason::Halt, 0u, 0u};
}

// Regression (AC6): the GPU/audio pump state was only logged by a clean
// stop, so a run that ended in a guest fault gave no evidence of whether
// vsync interrupts and audio callbacks were still being delivered.
void test_crash_reports_pump_state() {
  SessionHarness harness(&read_unmapped);
  xenon::core::SessionExecutionTestAccess::record_pump_activity(harness.session);
  std::ostringstream captured;
  auto* const previous = std::cout.rdbuf(captured.rdbuf());
  const auto exit_code = harness.run();
  std::cout.rdbuf(previous);
  const auto log = captured.str();
  assert(exit_code != 0u && "an unmapped read is a crash");
  assert(log.find("Pump state (main thread crashed)") != std::string::npos);
  assert(log.find("GPU pump: inside vsync interrupt callback 0x821E63F0") != std::string::npos);
  assert(log.find("Audio pump: idle; 1 callbacks") != std::string::npos);
  assert(log.find("GPU vsync interrupt: callback=0x0 context=0x0 delivered=37 failed=0") !=
         std::string::npos);
}

std::vector<std::string> read_lines(const std::filesystem::path& path) {
  std::ifstream in(path);
  std::vector<std::string> lines;
  for (std::string line; std::getline(in, line);) lines.push_back(line);
  return lines;
}

// A guest thread that faults, runs off the compiled code or ends on a trap
// is written to the run's guest.log; one that finishes cleanly is not.
void test_guest_failures_are_written_to_the_guest_log() {
  const auto directory = std::filesystem::temp_directory_path() / "xenon_guest_log_tests";
  std::filesystem::remove_all(directory);
  auto& logger = xenon::logging::Logger::instance();
  assert(logger.set_error_directory(directory.string()));
  {
    SessionHarness harness(&halt);
    assert(harness.run() == 0u);
  }
  assert(!std::filesystem::exists(directory / "guest.log"));
  std::ostringstream quiet;
  auto* const previous = std::cout.rdbuf(quiet.rdbuf());
  {
    SessionHarness harness(&read_unmapped);
    assert(harness.run() != 0u);
  }
  {
    SessionHarness harness(&invalid_branch);
    assert(harness.run() != 0u);
  }
  {
    SessionHarness harness(&trap);
    assert(harness.run() == 0x1234u);
  }
  std::cout.rdbuf(previous);
  const auto lines = read_lines(directory / "guest.log");
  assert(lines.size() == 3u);
  assert(lines[0].find(" error: guest thread ") != std::string::npos &&
         lines[0].find(") stopped with 0x") != std::string::npos);
  assert(lines[1].find("0xDEAD0000 is not compiled or fallback-executable") != std::string::npos);
  assert(lines[2].find(") ended on trap 0x1234") != std::string::npos);
  logger.set_error_directory("");
  std::filesystem::remove_all(directory);
}

}  // namespace

int main() {
  assert(xenon::cpu::flow_reason_name(FlowReason::Branch) == "Branch");
  test_guest_failures_are_written_to_the_guest_log();
  test_branch_dispatches_to_compiled_target();
  test_trap_remains_failure();
  test_halt_is_clean_terminal();
  test_invalid_branch_is_failure();
  test_return_with_zero_link_register_is_clean();
  test_stop_request_is_clean();
  test_posted_quit_stops_the_guest_from_the_host_thread();
  test_tail_branch_to_import_runs_once_and_returns_to_lr();
  test_export_float_math_does_not_reach_guest_fpscr();
  test_dispatch_brackets_host_flags_in();
  test_dispatch_trace_is_verbose_only();
  test_crash_reports_pump_state();
  test_long_running_thread_is_not_capped();
  test_stop_report_shows_spinning_callers_and_wait_objects();
  std::cout << "Session execution tests passed\n";
  return 0;
}

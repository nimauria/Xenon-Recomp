#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "xenon/kernel/host_thread.hpp"
#include "xenon/kernel/multi_wait_list.hpp"
#include "xenon/kernel/object.hpp"

namespace xenon::kernel {

enum class ThreadPriority : std::int32_t {
  Idle = 0,
  Lowest = 1,
  BelowNormal = 2,
  Normal = 3,
  AboveNormal = 4,
  Highest = 5,
  TimeCritical = 6,
};

enum class ThreadState : std::uint8_t {
  Initialized = 0,
  Ready,
  Running,
  Suspended,
  Terminated,
};

// Offset of X_KPCR.current_cpu: the byte holding the hardware thread (0..5)
// the guest thread is running on. Kernel and title code read it as
// r13+0x10C, for example to pick their own slot in a per-processor array.
inline constexpr std::uint32_t kGuestKpcrCurrentCpuOffset = 0x10C;

// The hardware thread a guest processor-affinity mask (bit n = hardware
// thread n, 0..5) runs a thread on: its highest requested processor, as in
// xenia-project/xenia (GetFakeCpuNumber); titles normally give exactly one
// bit. A mask naming no hardware thread is processor 0.
[[nodiscard]] constexpr std::uint8_t guest_processor_for_affinity(std::uint32_t mask) noexcept {
  for (std::uint8_t cpu = 6; cpu-- > 0;)
    if (mask & (1u << cpu)) return cpu;
  return 0;
}

// The host scheduling priority for a guest base-priority increment
// (KeSetBasePriorityThread). The increment is not an index into
// ThreadPriority: titles pass 0 for an ordinary thread, small steps around
// it, and 15-17 (0xF-0x11) for their audio threads. Increments within
// +-0x11 schedule at normal host priority; beyond that one step up or down,
// and two beyond +-0x22 - the thresholds of xenia-project/xenia's
// XThread::SetPriority. Never idle or time-critical: on a host those starve
// the other guest threads (read as an index, AC6's main thread's increment of
// 1 ran it at "lowest" behind time-critical audio threads, stalling it tens
// of milliseconds in calls that take microseconds on the console).
[[nodiscard]] constexpr ThreadPriority host_priority_for_base_priority_increment(
    std::int32_t increment) noexcept {
  if (increment > 0x22) return ThreadPriority::Highest;
  if (increment > 0x11) return ThreadPriority::AboveNormal;
  if (increment < -0x22) return ThreadPriority::Lowest;
  if (increment < -0x11) return ThreadPriority::BelowNormal;
  return ThreadPriority::Normal;
}

struct ThreadCreationParams {
  std::uint32_t stack_size{0};
  std::uint32_t creation_flags{0};
  ThreadPriority priority{ThreadPriority::Normal};
  std::uint32_t processor_affinity{0xFFFFFFFF};  // All processors by default
  std::string name{};
  // Mirrors real Xbox 360/Win32 CREATE_SUSPENDED: when true, the host thread
  // is spawned by start() but parks before ever calling entry_() until
  // resume() is called (or the thread is terminated while still parked).
  bool create_suspended{false};
};

using ThreadEntry = std::function<std::uint32_t()>;

// Ownership: a KernelThread is shared-owned (std::make_shared, as
// ThreadManager::create_thread() does). start() then gives the host thread
// its own reference, held until thread_main() has returned, so dropping every
// other reference (a closed guest handle, a reaped manager entry) never frees
// the object under the code still running on it; the last reference may then
// be released by the host thread itself, which ~KernelThread() handles by
// detaching the already-finished host thread. An object owned any other way
// (by value, in tests) is kept alive by its owner, and its destructor waits
// for the host thread.
//
// Guest-visible state and host cleanup state are separate:
//   * is_terminated(): termination was requested (terminate(),
//     ExTerminateThread) or the entry returned - the thread is terminating;
//     it takes no more kernel objects and stops at its next safepoint.
//   * has_exited(): the thread has really stopped running guest code and its
//     rundown (owned mutants abandoned) is done - the thread object is
//     signalled. The Xbox 360 kernel signals a KTHREAD only from the exiting
//     thread itself (PspExitThread -> KeTerminateThread), never from the
//     caller of NtTerminateThread.
//   * join(): the host thread has finished (host cleanup).
class KernelThread final : public KernelObject,
                           public std::enable_shared_from_this<KernelThread> {
  friend struct detail::WaitAccess;

 public:
  explicit KernelThread(ThreadEntry entry, const ThreadCreationParams& params);
  ~KernelThread() override;

  [[nodiscard]] std::uint32_t thread_id() const noexcept { return thread_id_; }
  // The KernelThread whose thread_main() is running on the calling host
  // thread, or null on any other host thread.
  [[nodiscard]] static KernelThread* current() noexcept;
  [[nodiscard]] ThreadState state() const noexcept;
  [[nodiscard]] ThreadPriority priority() const noexcept;
  [[nodiscard]] std::uint32_t exit_code() const noexcept;
  [[nodiscard]] std::uint32_t processor_affinity() const noexcept;
  // A copy: the name can change while another thread reads it (a guest
  // names its threads through RtlRaiseException).
  [[nodiscard]] std::string name() const;
  // The real Xbox 360/Win32 NtSuspendThread/NtResumeThread contract returns
  // the PREVIOUS suspend count through an out parameter, which resume()'s
  // own bool return (suspended-or-not) cannot express - exported read-only
  // for exactly that need (see xboxkrnl_sync_exports.cpp's NtResumeThread).
  [[nodiscard]] std::uint32_t suspend_count() const noexcept {
    return suspend_count_.load(std::memory_order_acquire);
  }

  void set_priority(ThreadPriority priority) noexcept;
  // The guest's base-priority increment, exactly as KeSetBasePriorityThread
  // set it and KeQueryBasePriorityThread reads it back; setting it also sets
  // the host priority it maps to (host_priority_for_base_priority_increment).
  [[nodiscard]] std::int32_t guest_base_priority() const noexcept;
  void set_guest_base_priority(std::int32_t increment) noexcept;
  void set_processor_affinity(std::uint32_t affinity) noexcept;
  void set_name(std::string name);

  [[nodiscard]] bool start();
  [[nodiscard]] bool suspend();
  [[nodiscard]] bool resume();
  [[nodiscard]] bool terminate(std::uint32_t exit_code);

  // Preemptive safepoint primitives (Phase 2 of the AC6 Runtime Readiness
  // pass). A guest dispatch loop (see XenonSession::dispatch_guest_thread())
  // calls these at every compiled-block boundary (not per-instruction - that
  // would violate the "cheap in release" constraint) so suspend()/
  // terminate() are honored within roughly one block's latency for ANY
  // running guest thread, not only one blocked in a wait/sleep of its own.

  // Blocks the calling thread if currently suspended, returning once
  // resumed or terminated; a cheap no-op (single relaxed atomic load, no
  // lock) when not suspended, so calling this on every dispatch-loop
  // iteration does not add lock contention to the common case. Also used by
  // thread_main() itself to honor CREATE_SUSPENDED at entry - both share the
  // same suspend_count_/suspend_condition_ mechanism.
  void wait_while_suspended();

  // Cheap (lock-free), for the same per-iteration safepoint use: true once
  // terminate() has been called or entry_() has returned naturally. Prefer
  // this over state() == ThreadState::Terminated on a hot path - state()
  // takes mutex_ on every call, this does not.
  [[nodiscard]] bool is_terminated() const noexcept {
    return terminated_.load(std::memory_order_acquire);
  }

  // The thread object's signal state: true once the thread has stopped
  // running guest code and finished its rundown (or was terminated before it
  // was ever started). A wait on the thread is satisfied by this, not by
  // is_terminated(): terminate() from another thread only requests the stop.
  [[nodiscard]] bool has_exited() const noexcept {
    return exited_.load(std::memory_order_seq_cst);
  }

  // True while the thread is suspended or terminated: the flag compiled
  // loops poll (cpu::ExecutionContext::safepoint_flag), so a thread spinning
  // in one compiled function still stops when asked.
  [[nodiscard]] const std::atomic<bool>* safepoint_flag() const noexcept {
    return &safepoint_requested_;
  }

  // KeSetDisableBoostThread: whether scheduler priority boosts are disabled for
  // this thread. Returns the previous value. Xenon runs guest threads as host
  // threads and applies no dynamic boost, so the flag is pure guest-visible state.
  // A user-mode APC: NormalRoutine(NormalContext, SystemArgument1,
  // SystemArgument2), run on this thread when it next makes an alertable wait
  // or delay (KeWaitFor*, NtWaitFor*Ex, KeDelayExecutionThread with
  // Alertable set), which then returns STATUS_USER_APC.
  struct UserApc {
    std::uint32_t routine{};
    std::uint32_t context{};
    std::uint32_t arg1{};
    std::uint32_t arg2{};
    // For an APC the guest built in its own memory (KeInitializeApc and
    // KeInsertQueueApc): the KAPC's guest address. Its routines, context and
    // arguments are then read from the KAPC when it is delivered.
    std::uint32_t guest_apc{};
  };
  // Queues `apc` and wakes an alertable wait this thread is in. APCs queued
  // to a thread that never waits alertably again are never run, as on
  // hardware.
  void queue_user_apc(const UserApc& apc);
  // Removes and returns the queued APCs, oldest first.
  [[nodiscard]] std::vector<UserApc> take_user_apcs();
  // Removes the queued APC for guest KAPC `guest_apc`; false if none is queued.
  bool remove_user_apc(std::uint32_t guest_apc);
  [[nodiscard]] bool user_apc_pending() const noexcept {
    return user_apc_pending_.load(std::memory_order_acquire);
  }

  // Thread alerts (KeAlertThread, KeTestAlertThread): an alert ends this
  // thread's next alertable wait or delay, which returns STATUS_ALERTED and
  // clears it. NT keeps one flag per processor mode; Xenon has no distinct
  // kernel and user mode, so there is one. alert() returns the previous
  // state and wakes an alertable wait in progress.
  bool alert();
  // Returns whether the thread is alerted and clears the alert.
  bool take_alert() noexcept { return alerted_.exchange(false, std::memory_order_acq_rel); }
  [[nodiscard]] bool alerted() const noexcept { return alerted_.load(std::memory_order_acquire); }

  bool exchange_boost_disabled(bool disabled) noexcept {
    return boost_disabled_.exchange(disabled, std::memory_order_acq_rel);
  }

  // True when called from within this KernelThread's own thread_main(). This is the
  // load-bearing safety check for ThreadManager::reap_finished_threads():
  // is_terminated() alone is NOT sufficient to prove "not currently
  // executing", because terminate() can set it from another thread while
  // this thread's own entry_() is still running (a preemptive-safepoint
  // mid-dispatch terminate) - only host-thread identity distinguishes "I am
  // the thread that just finished" from "I am still on my own stack, and
  // someone else marked me terminated out from under me". Same check
  // join() already relies on (see thread.cpp) to detect and avoid a
  // same-thread join().
  [[nodiscard]] bool is_current_host_thread() const noexcept;

  // Waits up to timeout_ms for the host thread to finish running entry_()
  // (or, for a still-parked create_suspended thread, to be terminated
  // without ever running it) - a real, honored timeout via a completion
  // future set exactly once by thread_main(). 0xFFFFFFFF waits forever,
  // matching the INFINITE convention used elsewhere (kernel::WaitResult/
  // wait.cpp). A thread can never finish while it waits for itself, so a
  // join() from the thread's own thread_main() returns false at once.
  // Host cleanup only: guest waits on a thread go through the dispatcher
  // (wait.cpp) and has_exited().
  [[nodiscard]] bool join(std::uint32_t timeout_ms = 0xFFFFFFFF);
  // Whether start() created the host thread (join() is false for one that
  // never started, which is not a thread still running).
  [[nodiscard]] bool started() const noexcept {
    return started_.load(std::memory_order_acquire);
  }

  // TLS support
  [[nodiscard]] std::optional<std::uint64_t> get_tls(std::uint32_t slot) const;
  [[nodiscard]] bool set_tls(std::uint32_t slot, std::uint64_t value);
  // Public accessor for kTlsSlotCount below - KeTlsAlloc/KeTlsFree's
  // process-wide slot-allocation bitmap (see kernel::KernelProcess) must stay
  // in sync with the actual per-thread storage capacity this class provides.
  [[nodiscard]] static constexpr std::uint32_t tls_slot_count() noexcept {
    return kTlsSlotCount;
  }

  // Thread-local kernel state
  void* kernel_data() const noexcept { return kernel_data_; }
  void set_kernel_data(void* data) noexcept { kernel_data_ = data; }

  // The guest-visible KTHREAD block XenonSession allocates for this thread
  // (see guest_thread_context.hpp's GuestKthreadLayout) - the same address
  // KPCR->prcb_data.current_thread points at for this thread's own CpuState.
  // Exists so kernel exports that hand a guest KTHREAD pointer back to guest
  // code (e.g. ObReferenceObjectByHandle on a thread handle) can return a
  // real, dereferenceable address instead of an opaque placeholder. 0 until
  // XenonSession sets it (every thread gets one, but only after its
  // GuestThreadTlsContext is allocated).
  [[nodiscard]] std::uint32_t guest_kthread_address() const noexcept {
    return guest_kthread_address_;
  }
  void set_guest_kthread_address(std::uint32_t address) noexcept {
    guest_kthread_address_ = address;
  }
  // This thread's guest KPCR (each Xenon guest thread has its own), where
  // KeSetAffinityThread records the processor it moves the thread to.
  [[nodiscard]] std::uint32_t guest_kpcr_address() const noexcept { return guest_kpcr_address_; }
  void set_guest_kpcr_address(std::uint32_t address) noexcept { guest_kpcr_address_ = address; }

 private:
  void thread_main();

  ThreadEntry entry_;
  std::string name_;
  std::uint32_t thread_id_;
  std::uint32_t stack_size_;
  std::uint32_t creation_flags_;
  void* kernel_data_{nullptr};
  std::uint32_t guest_kthread_address_{0};
  std::uint32_t guest_kpcr_address_{0};

  mutable std::mutex mutex_;
  // Guards the create_suspended entry-time park in thread_main(): resume()
  // and terminate() both notify it so a parked thread wakes up promptly
  // instead of only being observed the next time something happens to poll
  // suspend_count_.
  std::condition_variable suspend_condition_;
  // Created with at least the stack the guest requested (see host_thread.hpp).
  // Written once by start() under mutex_, before started_ is published; never
  // reset until the destructor.
  std::unique_ptr<HostThread> host_thread_;
  std::atomic<bool> started_{false};
  // Whether the host thread holds a reference to this object (start() on a
  // shared-owned object); see the class comment.
  bool host_holds_reference_{false};
  ThreadState state_{ThreadState::Initialized};
  ThreadPriority priority_{ThreadPriority::Normal};
  std::int32_t guest_base_priority_{0};
  std::uint32_t processor_affinity_{0xFFFFFFFF};
  std::uint32_t exit_code_{0};
  std::atomic<std::uint32_t> suspend_count_{0};
  // Lock-free mirror of state_ == ThreadState::Terminated, for
  // is_terminated()'s cheap hot-path safepoint check. Set under mutex_
  // alongside every state_ = ThreadState::Terminated transition (terminate()
  // and thread_main()'s natural-completion path).
  std::atomic<bool> terminated_{false};
  std::atomic<bool> safepoint_requested_{false};
  // has_exited(): set by thread_main() after the rundown, or by terminate()
  // for a thread that was never started. Waiters are notified after it is set.
  std::atomic<bool> exited_{false};
  // Multi-object waits on this thread; woken when it terminates.
  detail::MultiWaitList multi_waiters_;
  std::atomic<bool> boost_disabled_{false};
  std::mutex apc_mutex_;
  std::deque<UserApc> user_apcs_;
  std::atomic<bool> user_apc_pending_{false};
  std::atomic<bool> alerted_{false};
  const bool create_suspended_{false};
  // Set exactly once, on every thread_main() exit path (entry_() returned
  // naturally, or the thread was terminated before ever running entry_()),
  // right before thread_main() returns. join() waits on the shared_future
  // this produces instead of unconditionally blocking on host_thread_
  // itself, so a timeout is real and multiple concurrent waiters (e.g. two
  // guest threads both calling NtWaitForSingleObjectEx on the same thread
  // handle) are both well-defined or use it.
  std::promise<void> completion_promise_;
  std::shared_future<void> completion_future_;

  // TLS storage - Xbox 360 supports 64 TLS slots
  static constexpr std::uint32_t kTlsSlotCount = 64;
  std::array<std::uint64_t, kTlsSlotCount> tls_storage_{};
};

// Thread manager for the runtime
class ThreadManager {
 public:
  ThreadManager() = default;
  ~ThreadManager();

  ThreadManager(const ThreadManager&) = delete;
  ThreadManager& operator=(const ThreadManager&) = delete;

  [[nodiscard]] std::shared_ptr<KernelThread> create_thread(
      ThreadEntry entry, const ThreadCreationParams& params);
  [[nodiscard]] std::shared_ptr<KernelThread> get_thread(std::uint32_t thread_id) const;
  [[nodiscard]] std::shared_ptr<KernelThread> current_thread() const;

  // Non-owning lookup for callers running as guest code ON the thread they
  // are asking about (e.g. KeTlsAlloc/KeTlsGetValue/KeTlsSetValue resolving
  // ExportCallContext::thread_id) - verified-safe pattern from rexglue-sdk's
  // XThread::GetCurrentThread(), which returns a raw pointer for the exact
  // same reason: a thread that is currently executing is, by construction,
  // still alive for the duration of the call, so taking an owning
  // std::shared_ptr copy here is unnecessary and actively unsafe - if the
  // ThreadManager's own map entry happens to be the last *other* reference
  // (e.g. a closed guest handle), a temporary copy from get_thread() going
  // out of scope at the end of the caller's function can drop the true last
  // reference and destroy the KernelThread while it is still on its own
  // call stack (thread_main() calling back into now-freed members) -
  // undefined behavior that manifested as intermittent heap corruption/
  // stack-cookie failures. A raw pointer can never do that.
  [[nodiscard]] KernelThread* get_thread_ptr(std::uint32_t thread_id) const noexcept;

  void set_current_thread(std::shared_ptr<KernelThread> thread);
  void remove_thread(std::uint32_t thread_id);

  // Removes every tracked thread that has exited (has_exited()) AND is not
  // the calling thread itself, returning the count removed. Safe to call
  // from ANY context, including from within a still-running thread's own
  // entry_() (e.g. XenonSession::run_execution()/run_created_guest_thread()
  // right before they return) - see KernelThread::is_current_host_thread().
  // This replaces the old, hazardous pattern of a finishing thread calling
  // remove_thread() on its own id, which could destroy the KernelThread
  // object while thread_main() was still executing on top of it. Cleanup is
  // therefore lazy/opportunistic (triggered by create_thread(),
  // run_execution(), run_created_guest_thread(), and capability_report()),
  // not immediate on join().
  std::size_t reap_finished_threads();

  // Terminates every thread and joins them within one overall budget (not
  // one budget per thread: N wedged threads must not stall teardown N times).
  // Returns the ids of threads still running afterwards (stuck outside any
  // safepoint, or the calling thread itself): their code and memory must not
  // be released.
  static constexpr std::chrono::milliseconds kDefaultShutdownBudget{5000};
  std::vector<std::uint32_t> shutdown(
      std::chrono::milliseconds budget = kDefaultShutdownBudget);

  [[nodiscard]] std::vector<std::shared_ptr<KernelThread>> enumerate_threads() const;
  [[nodiscard]] std::size_t thread_count() const;

 private:
  mutable std::mutex mutex_;
  std::unordered_map<std::uint32_t, std::shared_ptr<KernelThread>> threads_;
  std::uint32_t next_thread_id_{1};

  // Thread-local storage for current thread
  static thread_local std::shared_ptr<KernelThread> current_thread_;
};

}  // namespace xenon::kernel

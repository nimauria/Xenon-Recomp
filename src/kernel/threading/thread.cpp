#include "xenon/kernel/thread.hpp"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>

#include "xenon/kernel/mutant.hpp"
#include "xenon/logging/host_sampler.hpp"
#include "xenon/logging/probe_log.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace xenon::kernel {
namespace {

std::atomic<std::uint32_t> g_next_thread_id{1};

#if defined(_WIN32)
// Real Xbox 360 hardware is 3 physical cores x 2 hardware threads = 6
// logical processors, and guest code (job-pool workers in particular - see
// e.g. Ace Combat 6's JobPoolA/JobPoolB) routinely relies on the resulting
// deterministic scheduling for correctness, not just throughput: a submitter
// that writes a job's parameters and only then publishes it to a worker is
// safe on real hardware because the fixed core assignment and guest thread
// priorities mean the two never truly race. A host that runs every guest
// thread as an ordinary, unprioritized, unpinned OS thread turns that into a
// real, host-timing-dependent race. Honoring the guest's own priority/
// affinity requests - which Xenon already tracks but previously discarded -
// restores enough of that scheduling determinism to close such races instead
// of only reproducing them.
int windows_thread_priority(ThreadPriority priority) noexcept {
  switch (priority) {
    case ThreadPriority::Idle: return THREAD_PRIORITY_IDLE;
    case ThreadPriority::Lowest: return THREAD_PRIORITY_LOWEST;
    case ThreadPriority::BelowNormal: return THREAD_PRIORITY_BELOW_NORMAL;
    case ThreadPriority::Normal: return THREAD_PRIORITY_NORMAL;
    case ThreadPriority::AboveNormal: return THREAD_PRIORITY_ABOVE_NORMAL;
    case ThreadPriority::Highest: return THREAD_PRIORITY_HIGHEST;
    case ThreadPriority::TimeCritical: return THREAD_PRIORITY_TIME_CRITICAL;
  }
  return THREAD_PRIORITY_NORMAL;
}

void apply_host_priority(HostThread& host_thread, ThreadPriority priority) noexcept {
  const auto handle = static_cast<HANDLE>(host_thread.native_handle());
  if (!handle) return;
  SetThreadPriority(handle, windows_thread_priority(priority));
}

void apply_host_affinity(HostThread& host_thread, std::uint32_t affinity) noexcept {
  // 0xFFFFFFFF is ThreadCreationParams's "no restriction requested" sentinel
  // (see thread.hpp) - leave the host's own default affinity untouched
  // rather than pinning every unrestricted thread to the low bits of
  // whatever the host happens to have.
  if (affinity == 0xFFFFFFFFu) return;
  const auto handle = static_cast<HANDLE>(host_thread.native_handle());
  if (!handle) return;
  // The hardware thread the guest asked for (guest_processor_for_affinity:
  // bit N is hardware thread N) becomes the host thread's ideal processor -
  // a placement preference, not a restriction. On the console the six
  // hardware threads are the title's own; on a host, pinning every guest
  // thread to logical processors 0-5 crowded the whole title onto three
  // cores, shared with the host's interrupts and every other process, while
  // the rest sat idle. A pinned thread could wait out a whole scheduling
  // quantum behind its neighbours: AC6's main thread stalled 40-63 ms
  // resuming its audio workers, one of which then reached a critical
  // section the main thread had not initialized yet and slept forever
  // (the game never left its loading screen). The guest still reads back
  // exactly the affinity it set (processor_affinity()); only the host
  // placement is a preference.
  PROCESSOR_NUMBER ideal{};
  ideal.Group = 0;
  ideal.Number = guest_processor_for_affinity(affinity);
  SYSTEM_INFO system_info{};
  GetSystemInfo(&system_info);
  if (ideal.Number >= system_info.dwNumberOfProcessors) return;
  SetThreadIdealProcessorEx(handle, &ideal, nullptr);
}
#endif

}  // namespace

KernelThread::KernelThread(ThreadEntry entry, const ThreadCreationParams& params)
    : KernelObject(ObjectType::Thread),
      entry_(std::move(entry)),
      name_(params.name),
      thread_id_(g_next_thread_id.fetch_add(1, std::memory_order_relaxed)),
      stack_size_(params.stack_size),
      creation_flags_(params.creation_flags),
      priority_(params.priority),
      processor_affinity_(params.processor_affinity),
      create_suspended_(params.create_suspended),
      completion_future_(completion_promise_.get_future().share()) {
  tls_storage_.fill(0);
  if (create_suspended_) {
    suspend_count_.store(1, std::memory_order_relaxed);
  }
}

KernelThread::~KernelThread() {
  if (!host_thread_ || !host_thread_->joinable()) return;
  // The last reference was released by the host thread itself, after
  // thread_main() returned (the reference start() gave it): nothing of this
  // object is touched on that thread any more, and a thread cannot join
  // itself.
  if (host_thread_->is_current()) {
    host_thread_->detach();
    return;
  }
  // From any other thread. A shared-owned object only gets here once the
  // host thread dropped its reference, i.e. thread_main() has returned, so
  // the join below waits for nothing but the thread's exit. An object owned
  // by value is kept alive by its owner, which must not free it while
  // thread_main() still runs on it: stop the thread and wait. (Detaching on a
  // timeout, as this did before, freed the object under a still-running
  // thread_main() - a use-after-free.)
  if (!host_holds_reference_) static_cast<void>(terminate(0xDEADBEEF));
  host_thread_->join();
}

ThreadState KernelThread::state() const noexcept {
  std::scoped_lock lock(mutex_);
  return state_;
}

ThreadPriority KernelThread::priority() const noexcept {
  std::scoped_lock lock(mutex_);
  return priority_;
}

std::uint32_t KernelThread::exit_code() const noexcept {
  std::scoped_lock lock(mutex_);
  return exit_code_;
}

std::int32_t KernelThread::guest_base_priority() const noexcept {
  std::scoped_lock lock(mutex_);
  return guest_base_priority_;
}

void KernelThread::set_guest_base_priority(std::int32_t increment) noexcept {
  {
    std::scoped_lock lock(mutex_);
    guest_base_priority_ = increment;
  }
  set_priority(host_priority_for_base_priority_increment(increment));
}

std::uint32_t KernelThread::processor_affinity() const noexcept {
  std::scoped_lock lock(mutex_);
  return processor_affinity_;
}

void KernelThread::set_priority(ThreadPriority priority) noexcept {
  std::scoped_lock lock(mutex_);
  priority_ = priority;
#if defined(_WIN32)
  if (host_thread_) apply_host_priority(*host_thread_, priority_);
#endif
}

void KernelThread::set_processor_affinity(std::uint32_t affinity) noexcept {
  std::scoped_lock lock(mutex_);
  processor_affinity_ = affinity;
#if defined(_WIN32)
  if (host_thread_) apply_host_affinity(*host_thread_, processor_affinity_);
#endif
}

void KernelThread::queue_user_apc(const UserApc& apc) {
  {
    std::scoped_lock lock(apc_mutex_);
    user_apcs_.push_back(apc);
    user_apc_pending_.store(true, std::memory_order_release);
  }
  // An alertable wait registers on this thread's own list; see wait.cpp.
  multi_waiters_.notify_always();
}

std::vector<KernelThread::UserApc> KernelThread::take_user_apcs() {
  std::scoped_lock lock(apc_mutex_);
  std::vector<UserApc> apcs(user_apcs_.begin(), user_apcs_.end());
  user_apcs_.clear();
  user_apc_pending_.store(false, std::memory_order_release);
  return apcs;
}

bool KernelThread::alert() {
  const bool previous = alerted_.exchange(true, std::memory_order_acq_rel);
  multi_waiters_.notify_always();
  return previous;
}

bool KernelThread::remove_user_apc(std::uint32_t guest_apc) {
  std::scoped_lock lock(apc_mutex_);
  const auto found = std::find_if(user_apcs_.begin(), user_apcs_.end(),
                                  [&](const UserApc& apc) { return apc.guest_apc == guest_apc; });
  if (found == user_apcs_.end()) return false;
  user_apcs_.erase(found);
  user_apc_pending_.store(!user_apcs_.empty(), std::memory_order_release);
  return true;
}

std::string KernelThread::name() const {
  std::scoped_lock lock(mutex_);
  return name_;
}

void KernelThread::set_name(std::string name) {
  std::scoped_lock lock(mutex_);
  name_ = std::move(name);
}

bool KernelThread::start() {
  std::scoped_lock lock(mutex_);
  if (state_ != ThreadState::Initialized) {
    return false;
  }

  try {
    // The host thread's own reference (see the class comment): the object
    // outlives thread_main() whoever else drops theirs.
    auto self = weak_from_this().lock();
    host_holds_reference_ = self != nullptr;
    // The guest's requested stack (and a floor): std::thread would take the
    // host's default, which on a small-stack libc overflows on ordinary
    // guest recursion.
    host_thread_ = std::make_unique<HostThread>(
        [this, self = std::move(self)]() mutable {
          thread_main();
          // May be the last reference: ~KernelThread() then runs here, on
          // this thread, and detaches it. Nothing below touches the object.
          self.reset();
        },
        guest_host_stack_bytes(stack_size_));
    started_.store(true, std::memory_order_release);
#if defined(_WIN32)
    apply_host_priority(*host_thread_, priority_);
    apply_host_affinity(*host_thread_, processor_affinity_);
#endif
    // create_suspended_ threads report Suspended (not Ready) as soon as the
    // host thread is spawned - matching real CREATE_SUSPENDED semantics,
    // where the thread exists and is queryable/resumable immediately, even
    // though thread_main() itself is parked and has not yet run entry_().
    state_ = create_suspended_ ? ThreadState::Suspended : ThreadState::Ready;
    return true;
  } catch (...) {
    return false;
  }
}

bool KernelThread::suspend() {
  std::scoped_lock lock(mutex_);
  if (state_ == ThreadState::Terminated) {
    return false;
  }

  const auto old_count = suspend_count_.fetch_add(1, std::memory_order_release);
  if (old_count == 0) {
    state_ = ThreadState::Suspended;
  }
  safepoint_requested_.store(true, std::memory_order_release);
  return true;
}

bool KernelThread::resume() {
  std::scoped_lock lock(mutex_);
  if (state_ == ThreadState::Terminated) {
    return false;
  }

  const auto old_count = suspend_count_.load(std::memory_order_acquire);
  {
    xenon::logging::append_probe_log("thread_resume_diag.log",
                                     "resume() called: thread_id=%u old_suspend_count=%d\n",
                                     thread_id_, (int)old_count);
  }
  if (old_count == 0) {
    return false;  // Not suspended
  }

  const auto new_count = suspend_count_.fetch_sub(1, std::memory_order_release);
  if (new_count == 1) {  // Was 1, now 0
    state_ = ThreadState::Ready;
    safepoint_requested_.store(false, std::memory_order_release);
    // Wakes a thread_main() still parked at entry (create_suspended, never
    // yet resumed) so it can proceed to Running and call entry_(). A no-op
    // wait notification for a thread that is already past that point.
    suspend_condition_.notify_all();
  }
  return true;
}

bool KernelThread::terminate(std::uint32_t exit_code) {
  {
    std::scoped_lock lock(mutex_);
    if (state_ == ThreadState::Terminated) {
      return false;
    }

    exit_code_ = exit_code;
    state_ = ThreadState::Terminated;
    terminated_.store(true, std::memory_order_release);
    safepoint_requested_.store(true, std::memory_order_release);
    // Only a stop request for a running thread: the thread object is
    // signalled by thread_main() once guest code has stopped and the rundown
    // is done. A thread that was never started has no code to stop - it has
    // exited now, and start() refuses it from here on.
    if (!host_thread_) exited_.store(true, std::memory_order_seq_cst);
    // Wakes a thread_main() parked at entry (create_suspended, never
    // resumed), or mid-execution at a dispatch_guest_thread() safepoint via
    // wait_while_suspended(), so it observes Terminated and exits instead of
    // parking forever - real CREATE_SUSPENDED threads can be terminated
    // without ever having run, and a suspended running thread can be
    // terminated without ever being resumed.
    suspend_condition_.notify_all();
  }
  // Ends a kernel wait the thread itself is blocked in (it registers on its
  // own list; wait.cpp), and wakes waiters on an unstarted thread.
  multi_waiters_.notify_always();
  return true;
}

void KernelThread::wait_while_suspended() {
  // Fast path: no lock needed when not suspended, so calling this on every
  // dispatch-loop iteration (see docs/kernel/THREADING_V2.md) does not add
  // mutex contention to the common case.
  if (suspend_count_.load(std::memory_order_acquire) == 0) {
    return;
  }
  std::unique_lock lock(mutex_);
  suspend_condition_.wait(lock, [this] {
    return suspend_count_.load(std::memory_order_acquire) == 0 ||
           state_ == ThreadState::Terminated;
  });
}

bool KernelThread::join(std::uint32_t timeout_ms) {
  if (!started()) {
    return false;
  }

  // A thread never finishes while it waits for itself. (This used to detach
  // the host thread and report success, so a thread waiting on its own
  // handle "saw" itself finished while still running.)
  if (is_current_host_thread()) {
    return false;
  }

  // completion_future_ is set exactly once by thread_main() right before it
  // returns, on every exit path (entry_() returned naturally, or the thread
  // was terminated before ever running entry_()) - so waiting on it, rather
  // than on host_thread_ directly, gives a real, honored timeout instead of
  // always blocking unconditionally.
  if (timeout_ms == 0xFFFFFFFFu) {
    completion_future_.wait();
  } else if (completion_future_.wait_for(std::chrono::milliseconds(timeout_ms)) ==
             std::future_status::timeout) {
    return false;
  }

  // The host thread has already finished running (or was terminated before
  // starting) by the time completion_future_ is ready, so this is a fast,
  // bounded cleanup join, not an unbounded wait. Guarded by mutex_ because
  // join() may legitimately be called concurrently by more than one waiter
  // (e.g. two guest threads both calling NtWaitForSingleObjectEx on the same
  // thread handle) - std::thread::join() itself is not safe to call
  // concurrently from multiple callers on the same std::thread object.
  std::scoped_lock lock(mutex_);
  if (host_thread_ && host_thread_->joinable()) {
    host_thread_->join();
  }
  return true;
}

bool KernelThread::is_current_host_thread() const noexcept {
  return current() == this;
}

std::optional<std::uint64_t> KernelThread::get_tls(std::uint32_t slot) const {
  if (slot >= kTlsSlotCount) {
    return std::nullopt;
  }
  std::scoped_lock lock(mutex_);
  return tls_storage_[slot];
}

bool KernelThread::set_tls(std::uint32_t slot, std::uint64_t value) {
  if (slot >= kTlsSlotCount) {
    return false;
  }
  std::scoped_lock lock(mutex_);
  tls_storage_[slot] = value;
  return true;
}

namespace {
thread_local KernelThread* t_current_thread = nullptr;
}  // namespace

KernelThread* KernelThread::current() noexcept { return t_current_thread; }

void KernelThread::thread_main() {
  t_current_thread = this;
  // Host tools (host_profile.log, debuggers) name the thread after its
  // kernel thread.
  {
    const auto label = name();
    logging::set_current_thread_name("Xenon " + (label.empty() ? std::string("thread") : label) +
                                     " #" + std::to_string(thread_id()));
  }
  // Honors CREATE_SUSPENDED: park here until resume() drops suspend_count_
  // to zero, or terminate() is called while still parked - either way, this
  // never runs entry_() before the thread has actually been resumed at
  // least once, matching real Xbox 360/Win32 semantics. Shares its
  // park/wake mechanism with the mid-execution safepoint
  // dispatch_guest_thread() calls via wait_while_suspended() directly.
  wait_while_suspended();

  bool should_run_entry = false;
  {
    std::scoped_lock lock(mutex_);
    if (state_ != ThreadState::Terminated) {
      state_ = ThreadState::Running;
      should_run_entry = true;
    }
  }

  {
    xenon::logging::append_probe_log(
        "thread_main_entry_diag.log",
        "thread_main: thread_id=%u should_run_entry=%d has_entry=%d\n", thread_id_,
        should_run_entry ? 1 : 0, entry_ ? 1 : 0);
  }
  std::uint32_t result = 0;
  if (should_run_entry && entry_) {
    result = entry_();
  }

  // Thread rundown: mutants this thread still owns become abandoned before
  // the thread is signalled, so their waiters do not hang on an owner that
  // no longer exists. Done here, after guest code has stopped running on
  // this host thread, and not in terminate(), which can run while guest
  // code is still inside the critical section the mutant guards.
  abandon_mutants_owned_by_this_thread();

  {
    std::scoped_lock lock(mutex_);
    // A concurrent terminate() may already have set a specific exit_code_
    // and Terminated state while entry_() was still running (or while this
    // thread was still parked above) - do not silently clobber that with
    // entry_()'s natural return value. This is the fix for the historical
    // race where a caller that believed it had authoritatively terminated
    // the thread would see its exit code overwritten the moment entry_()
    // happened to return naturally afterward.
    if (state_ != ThreadState::Terminated) {
      exit_code_ = result;
      state_ = ThreadState::Terminated;
      terminated_.store(true, std::memory_order_release);
    }
    // The thread object becomes signalled here, from the exiting thread,
    // after its guest code stopped and its rundown is done - and only here.
    exited_.store(true, std::memory_order_seq_cst);
  }
  multi_waiters_.notify_always();
  t_current_thread = nullptr;
  completion_promise_.set_value();
}

// ThreadManager implementation

thread_local std::shared_ptr<KernelThread> ThreadManager::current_thread_;

ThreadManager::~ThreadManager() {
  shutdown();
}

std::shared_ptr<KernelThread> ThreadManager::create_thread(
    ThreadEntry entry, const ThreadCreationParams& params) {
  // Opportunistic housekeeping: reap any threads that finished since the
  // last time something triggered cleanup. Must run BEFORE acquiring
  // mutex_ below - reap_finished_threads() takes it itself, and it is not
  // recursive.
  reap_finished_threads();

  std::scoped_lock lock(mutex_);

  auto thread = std::make_shared<KernelThread>(std::move(entry), params);
  threads_[thread->thread_id()] = thread;
  
  return thread;
}

std::shared_ptr<KernelThread> ThreadManager::get_thread(std::uint32_t thread_id) const {
  std::scoped_lock lock(mutex_);
  auto it = threads_.find(thread_id);
  return it != threads_.end() ? it->second : nullptr;
}

KernelThread* ThreadManager::get_thread_ptr(std::uint32_t thread_id) const noexcept {
  std::scoped_lock lock(mutex_);
  auto it = threads_.find(thread_id);
  return it != threads_.end() ? it->second.get() : nullptr;
}

std::shared_ptr<KernelThread> ThreadManager::current_thread() const {
  return current_thread_;
}

void ThreadManager::set_current_thread(std::shared_ptr<KernelThread> thread) {
  current_thread_ = std::move(thread);
}

void ThreadManager::remove_thread(std::uint32_t thread_id) {
  std::scoped_lock lock(mutex_);
  threads_.erase(thread_id);
}

std::size_t ThreadManager::reap_finished_threads() {
  std::vector<std::shared_ptr<KernelThread>> finished;
  {
    std::scoped_lock lock(mutex_);
    for (auto it = threads_.begin(); it != threads_.end();) {
      // is_current_host_thread() (not merely !is_terminated()) is what
      // makes this safe to call from within a still-running thread's own
      // entry_(): terminate() can set is_terminated() from another thread
      // while this thread is still executing (a mid-dispatch preemptive
      // terminate), so is_terminated() alone cannot tell "I just finished"
      // apart from "I am still on my own stack, marked terminated out from
      // under me". A thread can never be its own is_current_host_thread()
      // match while calling this, so it can never reap itself.
      if (it->second->has_exited() && !it->second->is_current_host_thread()) {
        finished.push_back(std::move(it->second));
        it = threads_.erase(it);
      } else {
        ++it;
      }
    }
  }
  // `finished` is destroyed here, outside mutex_. Each has exited, so if
  // this was its last reference ~KernelThread() only joins a host thread
  // that is past thread_main() (and a still-running thread cannot be freed
  // at all: its host thread holds its own reference).
  return finished.size();
}

std::vector<std::uint32_t> ThreadManager::shutdown(std::chrono::milliseconds budget) {
  std::vector<std::shared_ptr<KernelThread>> threads_copy;
  {
    std::scoped_lock lock(mutex_);
    threads_copy.reserve(threads_.size());
    for (auto& [id, thread] : threads_) {
      threads_copy.push_back(thread);
    }
    threads_.clear();
  }

  // Terminate and join all threads outside the lock, within one deadline: a
  // thread stuck running non-preemptible compiled guest code must not hang
  // teardown forever, and several of them must not stall it once each. A
  // thread still running when threads_copy is destroyed below stays alive -
  // its host thread holds its own reference - so nothing is freed under it.
  for (auto& thread : threads_copy) static_cast<void>(thread->terminate(0));
  const auto deadline = std::chrono::steady_clock::now() + budget;
  std::vector<std::uint32_t> still_running;
  for (auto& thread : threads_copy) {
    if (!thread->started()) continue;
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    const auto timeout_ms = static_cast<std::uint32_t>(
        (std::clamp)(static_cast<std::int64_t>(left.count()), std::int64_t{0},
                     std::int64_t{0xFFFFFFFE}));
    if (!thread->join(timeout_ms)) still_running.push_back(thread->thread_id());
  }
  return still_running;
}

std::vector<std::shared_ptr<KernelThread>> ThreadManager::enumerate_threads() const {
  std::scoped_lock lock(mutex_);
  std::vector<std::shared_ptr<KernelThread>> result;
  result.reserve(threads_.size());
  for (const auto& [id, thread] : threads_) {
    result.push_back(thread);
  }
  return result;
}

std::size_t ThreadManager::thread_count() const {
  std::scoped_lock lock(mutex_);
  return threads_.size();
}

}  // namespace xenon::kernel

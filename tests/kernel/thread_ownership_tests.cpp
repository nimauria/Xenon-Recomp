// KernelThread ownership, guest-visible termination and shutdown (runtime
// programme 3.3).
//
// Regressions:
//   1. Dropping the last reference to a running thread (a closed handle, a
//      reaped manager entry) ran ~KernelThread() on the dropping thread: a
//      5 s terminate+join, then detach and free while thread_main() still
//      ran on the object - a use-after-free.
//   2. A thread dropping the last reference to itself freed its own object
//      under its own thread_main().
//   3. terminate() from another thread signalled the thread object at once,
//      while the target still ran guest code and still owned its mutants. On
//      the Xbox 360 a KTHREAD is signalled by the exiting thread itself, after
//      its rundown.
//   4. A thread waiting on its own handle "found" itself finished (join()
//      detached the host thread and returned true).
//   5. A wait on a thread handle went through join(): terminating the waiter
//      did not end it, and `alertable` was ignored.
//   6. ThreadManager::shutdown() gave every thread its own 5 s, so N wedged
//      threads stalled teardown N times.
// Plus a create/terminate/close/wait stress run.

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "xenon/kernel/mutant.hpp"
#include "xenon/kernel/thread.hpp"
#include "xenon/kernel/wait.hpp"

using namespace xenon::kernel;
using namespace std::chrono_literals;

namespace {

constexpr auto kInfinite = std::chrono::milliseconds(-1);

void wait_until(const std::atomic<bool>& flag) {
  while (!flag.load()) std::this_thread::sleep_for(1ms);
}

// 1. The last outside reference dropped while the thread runs.
void test_dropping_the_last_reference_keeps_a_running_thread_alive() {
  std::atomic<bool> running{false};
  std::atomic<bool> release{false};
  std::atomic<bool> object_alive_at_exit{false};
  std::weak_ptr<KernelThread> weak;
  {
    auto thread = std::make_shared<KernelThread>(
        [&]() -> std::uint32_t {
          running = true;
          wait_until(release);
          // Touch the object the entry runs on after every outside reference
          // is gone.
          object_alive_at_exit = !weak.expired() && KernelThread::current() != nullptr &&
                                 KernelThread::current()->name() == "owned";
          return 5;
        },
        ThreadCreationParams{.name = "owned"});
    weak = thread;
    assert(thread->start());
    wait_until(running);
    const auto dropped = std::chrono::steady_clock::now();
    thread.reset();  // the only outside reference
    assert(std::chrono::steady_clock::now() - dropped < 1000ms &&
           "dropping a reference must not wait for (or terminate) the thread");
  }
  assert(!weak.expired() && "a running thread keeps its own object alive");
  release = true;
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (!weak.expired() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(1ms);
  assert(weak.expired() && "the object goes once the thread has finished");
  assert(object_alive_at_exit.load());
  std::cout << "  [PASS] dropping the last reference keeps a running thread alive\n";
}

// 2. The thread itself drops the last reference to its own object.
void test_a_thread_releasing_its_own_last_reference_keeps_running_safely() {
  std::atomic<bool> alive_after_release{false};
  std::atomic<bool> done{false};
  std::weak_ptr<KernelThread> weak;
  auto holder = std::make_shared<std::shared_ptr<KernelThread>>();
  *holder = std::make_shared<KernelThread>(
      [&, holder]() -> std::uint32_t {
        wait_until(done);  // set once the test has handed its reference over
        holder->reset();   // the last reference other than the host thread's
        alive_after_release = !weak.expired() && KernelThread::current()->thread_id() != 0u;
        return 0;
      },
      ThreadCreationParams{});
  weak = *holder;
  auto* raw = holder->get();
  assert(raw->start());
  holder.reset();  // the entry's copy of `holder` is now the only owner path
  done = true;
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (!weak.expired() && std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(1ms);
  assert(alive_after_release.load() && "the object outlived its own entry's release");
  assert(weak.expired() && "and was freed on the thread's exit, not leaked");
  std::cout << "  [PASS] a thread releasing its own last reference keeps running safely\n";
}

// 3. terminate() requests the stop; the thread object is signalled only
// once guest code has stopped and the rundown abandoned its mutants.
void test_terminate_signals_the_thread_only_after_it_has_stopped() {
  auto mutant = std::make_shared<KernelMutant>(false, 0u);
  std::atomic<bool> owns{false};
  std::atomic<bool> release{false};
  auto thread = std::make_shared<KernelThread>(
      [&]() -> std::uint32_t {
        const auto self = KernelThread::current()->thread_id();
        assert(wait_for_single_object(mutant, 0ms, self) == WaitResult::Success);
        owns = true;
        // Guest code that has not reached a safepoint yet.
        wait_until(release);
        return 1;
      },
      ThreadCreationParams{});
  assert(thread->start());
  wait_until(owns);
  assert(thread->terminate(0x77u));
  assert(thread->is_terminated() && !thread->has_exited());
  // Still running: neither a single nor a multi-object wait is satisfied.
  assert(wait_for_single_object(thread, 100ms, 1000u) == WaitResult::Timeout &&
         "a terminated thread still running guest code is not signalled");
  const std::vector<std::shared_ptr<KernelObject>> objects{thread};
  std::uint32_t index = 99;
  assert(wait_for_multiple_objects(objects, false, 50ms, &index, 1000u) == WaitResult::Timeout);
  assert(mutant->owner_thread_id() == thread->thread_id());

  std::atomic<WaitResult> result{WaitResult::Failed};
  std::atomic<bool> mutant_free_when_signalled{false};
  std::thread waiter([&] {
    result = wait_for_single_object(thread, 5000ms, 1000u);
    // Rundown precedes the signal: the mutant is abandoned by then.
    mutant_free_when_signalled = mutant->owner_thread_id() == 0u;
  });
  std::this_thread::sleep_for(30ms);
  const auto released = std::chrono::steady_clock::now();
  release = true;
  waiter.join();
  assert(result.load() == WaitResult::Success);
  assert(std::chrono::steady_clock::now() - released < 2000ms && "the exit wakes the wait");
  assert(mutant_free_when_signalled.load() && "mutants are abandoned before the signal");
  assert(thread->has_exited() && thread->exit_code() == 0x77u);
  assert(thread->join(2000));
  std::cout << "  [PASS] terminate signals the thread only after it has stopped\n";
}

// A thread that was never started has nothing to stop: terminating it
// signals it at once.
void test_terminating_an_unstarted_thread_signals_it() {
  auto thread = std::make_shared<KernelThread>([]() -> std::uint32_t { return 0; },
                                               ThreadCreationParams{});
  assert(wait_for_single_object(thread, 0ms, 1u) == WaitResult::Timeout);
  assert(thread->terminate(9u));
  assert(thread->has_exited());
  assert(wait_for_single_object(thread, 0ms, 1u) == WaitResult::Success);
  assert(!thread->start() && "a terminated thread is never started");
  std::cout << "  [PASS] terminating an unstarted thread signals it\n";
}

// 4. Waiting on one's own handle never completes.
void test_a_thread_waiting_on_itself_times_out() {
  std::atomic<WaitResult> self_wait{WaitResult::Success};
  std::atomic<bool> self_join{true};
  std::shared_ptr<KernelThread> thread;
  std::atomic<bool> ready{false};
  thread = std::make_shared<KernelThread>(
      [&]() -> std::uint32_t {
        wait_until(ready);
        self_wait = wait_for_single_object(thread, 50ms, KernelThread::current()->thread_id());
        self_join = KernelThread::current()->join(20);
        return 0;
      },
      ThreadCreationParams{});
  assert(thread->start());
  ready = true;
  assert(thread->join(5000));
  assert(self_wait.load() == WaitResult::Timeout && "a thread is not finished while it waits");
  assert(!self_join.load());
  std::cout << "  [PASS] a thread waiting on itself times out\n";
}

// 5. A wait on a thread handle is an ordinary dispatcher wait.
void test_a_wait_on_a_thread_ends_when_the_waiter_is_terminated_or_alerted() {
  std::atomic<bool> release_target{false};
  auto target = std::make_shared<KernelThread>(
      [&]() -> std::uint32_t {
        wait_until(release_target);
        return 0;
      },
      ThreadCreationParams{});
  assert(target->start());

  std::atomic<bool> waiting{false};
  std::atomic<WaitResult> terminated_result{WaitResult::Success};
  auto waiter = std::make_shared<KernelThread>(
      [&]() -> std::uint32_t {
        waiting = true;
        terminated_result = wait_for_single_object(target, kInfinite, 2u);
        return 0;
      },
      ThreadCreationParams{});
  assert(waiter->start());
  wait_until(waiting);
  std::this_thread::sleep_for(30ms);
  assert(waiter->terminate(3u));
  assert(waiter->join(2000) && "terminating the waiter ends its wait on a thread");
  assert(terminated_result.load() == WaitResult::Terminating);

  std::atomic<bool> alert_waiting{false};
  std::atomic<WaitResult> alerted_result{WaitResult::Success};
  auto alertable = std::make_shared<KernelThread>(
      [&]() -> std::uint32_t {
        alert_waiting = true;
        alerted_result = wait_for_single_object(target, kInfinite, 3u, /*alertable=*/true);
        return 0;
      },
      ThreadCreationParams{});
  assert(alertable->start());
  wait_until(alert_waiting);
  std::this_thread::sleep_for(30ms);
  static_cast<void>(alertable->alert());
  assert(alertable->join(2000));
  assert(alerted_result.load() == WaitResult::Alerted && "an alertable thread wait takes alerts");

  release_target = true;
  assert(wait_for_single_object(target, 5000ms, 4u) == WaitResult::Success);
  std::cout << "  [PASS] a wait on a thread ends when the waiter is terminated or alerted\n";
}

// 6. One shutdown budget for all threads.
void test_shutdown_bounds_all_wedged_threads_together() {
  ThreadManager manager;
  std::atomic<bool> release{false};
  constexpr int kWedged = 4;
  std::atomic<int> inside{0};
  std::vector<std::weak_ptr<KernelThread>> weak;
  for (int i = 0; i < kWedged; ++i) {
    auto thread = manager.create_thread(
        [&]() -> std::uint32_t {
          inside.fetch_add(1);
          // Ignores termination: compiled code outside any safepoint.
          wait_until(release);
          return 0;
        },
        ThreadCreationParams{});
    assert(thread->start());
    weak.push_back(thread);
  }
  // Running guest code (a thread terminated before its entry never runs it).
  while (inside.load() != kWedged) std::this_thread::sleep_for(1ms);
  const auto started = std::chrono::steady_clock::now();
  const auto still_running = manager.shutdown(300ms);
  const auto elapsed = std::chrono::steady_clock::now() - started;
  std::cout << "    shutdown: " << still_running.size() << " still running after "
            << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms\n";
  assert(still_running.size() == static_cast<std::size_t>(kWedged));
  assert(elapsed < 1000ms && "one budget for every thread, not one each");
  // The manager let go of them, yet nothing was freed under the threads.
  for (const auto& w : weak) assert(!w.expired());
  release = true;
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  for (const auto& w : weak) {
    while (!w.expired() && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(1ms);
    assert(w.expired());
  }
  std::cout << "  [PASS] shutdown bounds all wedged threads together\n";
}

// Exit vs. terminate vs. handle close vs. waiters, at random points.
void test_stress_create_terminate_close_wait() {
  ThreadManager manager;
  std::mt19937 rng(1234u);
  constexpr int kRounds = 150;
  std::vector<std::weak_ptr<KernelThread>> all;
  for (int round = 0; round < kRounds; ++round) {
    const auto work_us = static_cast<int>(rng() % 400u);
    const auto terminate_after_us = static_cast<int>(rng() % 400u);
    const bool wait_from_kernel_thread = (rng() & 1u) != 0u;
    auto thread = manager.create_thread(
        [work_us]() -> std::uint32_t {
          const auto end = std::chrono::steady_clock::now() + std::chrono::microseconds(work_us);
          while (std::chrono::steady_clock::now() < end &&
                 !KernelThread::current()->is_terminated()) {
            std::this_thread::yield();
          }
          return 1;
        },
        ThreadCreationParams{.create_suspended = (round % 7) == 0});
    all.push_back(thread);
    assert(thread->start());
    if (thread->suspend_count() != 0u) static_cast<void>(thread->resume());

    std::atomic<WaitResult> result{WaitResult::Failed};
    std::shared_ptr<KernelThread> waiter_thread;
    std::thread host_waiter;
    if (wait_from_kernel_thread) {
      waiter_thread = std::make_shared<KernelThread>(
          [&result, target = thread]() -> std::uint32_t {
            result = wait_for_single_object(target, 10000ms, 77u);
            return 0;
          },
          ThreadCreationParams{});
      assert(waiter_thread->start());
    } else {
      host_waiter = std::thread([&result, target = thread] {
        result = wait_for_single_object(target, 10000ms, 77u);
      });
    }
    std::this_thread::sleep_for(std::chrono::microseconds(terminate_after_us));
    static_cast<void>(thread->terminate(2u));
    thread.reset();  // the "handle" closes while the thread may still run
    if (round % 3 == 0) static_cast<void>(manager.reap_finished_threads());
    if (waiter_thread) {
      assert(waiter_thread->join(10000));
      waiter_thread.reset();
    } else {
      host_waiter.join();
    }
    assert(result.load() == WaitResult::Success);
  }
  assert(manager.shutdown(5000ms).empty());
  const auto deadline = std::chrono::steady_clock::now() + 10s;
  for (const auto& w : all) {
    while (!w.expired() && std::chrono::steady_clock::now() < deadline)
      std::this_thread::sleep_for(1ms);
    assert(w.expired() && "every thread object is freed once it has finished");
  }
  std::cout << "  [PASS] stress: create/terminate/close/wait (" << kRounds << " rounds)\n";
}

}  // namespace

// With an argument, runs only that case (each is its own ctest entry).
int main(int argc, char** argv) {
  std::cout << std::unitbuf;  // progress survives a failed assert
  const std::string only = argc > 1 ? argv[1] : "";
  const auto run = [&](const char* name, void (*test)()) {
    if (only.empty() || only == name) test();
  };
  std::cout << "Testing KernelThread ownership and termination...\n";
  run("drop", test_dropping_the_last_reference_keeps_a_running_thread_alive);
  run("self_release", test_a_thread_releasing_its_own_last_reference_keeps_running_safely);
  run("signal", test_terminate_signals_the_thread_only_after_it_has_stopped);
  run("unstarted", test_terminating_an_unstarted_thread_signals_it);
  run("self_wait", test_a_thread_waiting_on_itself_times_out);
  run("waiter", test_a_wait_on_a_thread_ends_when_the_waiter_is_terminated_or_alerted);
  run("shutdown", test_shutdown_bounds_all_wedged_threads_together);
  run("stress", test_stress_create_terminate_close_wait);
  std::cout << "All KernelThread ownership tests passed!\n";
  return 0;
}

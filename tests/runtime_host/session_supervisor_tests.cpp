#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "session_supervisor.hpp"

using namespace std::chrono_literals;
using xenon::runtime_host::SessionControl;
using xenon::runtime_host::SessionSupervisor;
using xenon::runtime_host::StopReason;
using xenon::runtime_host::SupervisorHooks;
using xenon::runtime_host::SupervisorOptions;

namespace {

class FakeControl final : public SessionControl {
 public:
  std::string stop() override {
    events.push_back("stop");
    ++stops;
    return "stop accepted";
  }
  void shutdown() override {
    {
      std::unique_lock lock(mutex);
      events_locked("shutdown-begin");
      if (block_shutdown) cv.wait(lock, [&] { return !block_shutdown; });
    }
    std::scoped_lock lock(mutex);
    events_locked("shutdown-end");
  }
  void release() {
    {
      std::scoped_lock lock(mutex);
      block_shutdown = false;
    }
    cv.notify_all();
  }
  void events_locked(const char* e) { events.push_back(e); }

  std::mutex mutex;
  std::condition_variable cv;
  bool block_shutdown{false};
  std::vector<std::string> events;
  int stops{};
};

struct Rig {
  FakeControl control;
  std::vector<std::string> logs;
  std::vector<std::string> phases;
  SupervisorHooks hooks() {
    SupervisorHooks h;
    h.log = [this](const std::string& s) { logs.push_back(s); };
    h.publish_phase = [this](const std::string& s) { phases.push_back(s); };
    return h;
  }
};

void test_stop_is_called_exactly_once_for_any_order() {
  const StopReason reasons[] = {StopReason::WindowClose, StopReason::RuntimeMenu,
                                StopReason::LauncherSignal, StopReason::GameRequest};
  for (const auto first : reasons) {
    Rig rig;
    SessionSupervisor supervisor(rig.control, rig.hooks());
    assert(supervisor.request_stop(first));
    for (const auto other : reasons) assert(!supervisor.request_stop(other));
    assert(rig.control.stops == 1);
    assert(supervisor.stop_calls() == 1);
    assert(supervisor.reason() == first);
    assert(rig.phases.size() == 1);  // the phase message is set once, by the winner
  }
}

void test_phase_messages_name_the_reason() {
  Rig rig;
  SessionSupervisor supervisor(rig.control, rig.hooks());
  assert(supervisor.request_stop(StopReason::RuntimeMenu));
  assert(rig.phases.front() == "Quit requested from runtime menu");
}

void test_grace_period_expires_at_five_seconds() {
  Rig rig;
  SessionSupervisor supervisor(rig.control, rig.hooks());
  const auto start = SessionSupervisor::Clock::now();
  assert(!supervisor.grace_expired(start));  // nothing requested
  assert(supervisor.request_stop(StopReason::WindowClose, start));
  assert(!supervisor.grace_expired(start + 4999ms));
  assert(supervisor.grace_expired(start + 5000ms));
  assert(supervisor.grace_seconds_left(start) == 5);
  assert(supervisor.grace_seconds_left(start + 4100ms) == 1);
  assert(supervisor.grace_seconds_left(start + 6s) == 0);
}

void test_shutdown_runs_before_presentation_destroy() {
  Rig rig;
  SessionSupervisor supervisor(rig.control, rig.hooks());
  const auto outcome = supervisor.shutdown_then([&] {
    std::scoped_lock lock(rig.control.mutex);
    rig.control.events.push_back("destroy-presentation");
  });
  assert(outcome == SessionSupervisor::ShutdownOutcome::Completed);
  const std::vector<std::string> expected{"shutdown-begin", "shutdown-end", "destroy-presentation"};
  assert(rig.control.events == expected);
}

void test_watchdog_fires_when_shutdown_blocks() {
  Rig rig;
  rig.control.block_shutdown = true;
  SupervisorOptions options;
  options.shutdown_watchdog = 150ms;  // stands in for the 10 s of production
  SessionSupervisor supervisor(rig.control, rig.hooks(), options);
  bool destroyed = false;
  const auto begin = SessionSupervisor::Clock::now();
  const auto outcome = supervisor.shutdown_then([&] { destroyed = true; });
  const auto waited = SessionSupervisor::Clock::now() - begin;
  assert(outcome == SessionSupervisor::ShutdownOutcome::WatchdogExpired);
  assert(waited >= 140ms);
  assert(!destroyed);  // never destroy the window under a live GPU pump
  rig.control.release();  // let the worker finish so the destructor can join
}

void test_default_options_match_the_design() {
  SupervisorOptions options;
  assert(options.grace_period == 5000ms);
  assert(options.shutdown_watchdog == 10000ms);
}

}  // namespace

int main() {
  test_stop_is_called_exactly_once_for_any_order();
  test_phase_messages_name_the_reason();
  test_grace_period_expires_at_five_seconds();
  test_shutdown_runs_before_presentation_destroy();
  test_watchdog_fires_when_shutdown_blocks();
  test_default_options_match_the_design();
  return 0;
}

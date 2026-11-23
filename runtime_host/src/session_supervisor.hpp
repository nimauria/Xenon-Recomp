#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace xenon::runtime_host {

// Why a stop was asked for. The first request wins; later ones are logged and
// ignored, so one session is stopped exactly once however many sources ask.
enum class StopReason { WindowClose, LauncherSignal, RuntimeMenu, GameRequest };

[[nodiscard]] const char* stop_reason_text(StopReason reason) noexcept;

// What the supervisor needs from the session. XenonSession is adapted to this
// in main.cpp; the tests use a fake.
class SessionControl {
 public:
  virtual ~SessionControl() = default;
  // Asks the guest to stop (diagnostics, terminates kernel waits); returns the
  // session's message for the log.
  virtual std::string stop() = 0;
  // Tears the session down; may block until guest threads have joined.
  virtual void shutdown() = 0;
};

struct SupervisorHooks {
  // Console log line (without the "[runtime_host] " prefix).
  std::function<void(const std::string&)> log{};
  // status.json phase message.
  std::function<void(const std::string&)> publish_phase{};
};

struct SupervisorOptions {
  std::chrono::milliseconds grace_period{5000};
  std::chrono::milliseconds shutdown_watchdog{10000};
};

// One stop path for window close, stop.signal, the runtime menu's Quit and a
// game request, plus the bounded shutdown that follows a stopped guest.
class SessionSupervisor {
 public:
  using Clock = std::chrono::steady_clock;

  SessionSupervisor(SessionControl& control, SupervisorHooks hooks, SupervisorOptions options = {});
  ~SessionSupervisor();
  SessionSupervisor(const SessionSupervisor&) = delete;
  SessionSupervisor& operator=(const SessionSupervisor&) = delete;

  // Starts the stop sequence: logs the reason, publishes the phase message,
  // calls SessionControl::stop() once and starts the grace period. Returns true
  // when this request started it, false when a stop was already under way.
  bool request_stop(StopReason reason, Clock::time_point now = Clock::now());
  [[nodiscard]] bool stop_requested() const noexcept { return requested_.load(); }
  [[nodiscard]] std::optional<StopReason> reason() const;
  // Number of stop() calls made on the session (always 0 or 1).
  [[nodiscard]] int stop_calls() const noexcept { return stop_calls_.load(); }

  // True once the grace period has run out without the guest ending.
  [[nodiscard]] bool grace_expired(Clock::time_point now = Clock::now()) const;
  // Whole seconds left of the grace period (0 when none is running).
  [[nodiscard]] int grace_seconds_left(Clock::time_point now = Clock::now()) const;

  enum class ShutdownOutcome { Completed, WatchdogExpired };
  // The guest has ended: shuts the session down under the watchdog, then (only
  // when that completed) runs `destroy_presentation`. Presentation must never
  // be destroyed while the GPU pump can still present into it.
  ShutdownOutcome shutdown_then(const std::function<void()>& destroy_presentation);

 private:
  SessionControl& control_;
  SupervisorHooks hooks_;
  SupervisorOptions options_;
  std::atomic<bool> requested_{false};
  std::atomic<int> stop_calls_{0};
  mutable std::mutex mutex_{};
  std::optional<StopReason> reason_{};
  std::optional<Clock::time_point> deadline_{};

  std::mutex shutdown_mutex_{};
  std::condition_variable shutdown_done_cv_{};
  bool shutdown_done_{false};
  std::thread shutdown_thread_{};
};

}  // namespace xenon::runtime_host

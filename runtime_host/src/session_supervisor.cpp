#include "session_supervisor.hpp"

namespace xenon::runtime_host {

const char* stop_reason_text(StopReason reason) noexcept {
  switch (reason) {
    case StopReason::WindowClose: return "Window close requested";
    case StopReason::LauncherSignal: return "Stop requested by launcher";
    case StopReason::RuntimeMenu: return "Quit requested from runtime menu";
    case StopReason::GameRequest: return "Quit requested by the game";
  }
  return "Stop requested";
}

SessionSupervisor::SessionSupervisor(SessionControl& control, SupervisorHooks hooks,
                                     SupervisorOptions options)
    : control_(control), hooks_(std::move(hooks)), options_(options) {}

SessionSupervisor::~SessionSupervisor() {
  if (shutdown_thread_.joinable()) shutdown_thread_.join();
}

bool SessionSupervisor::request_stop(StopReason reason, Clock::time_point now) {
  bool expected = false;
  if (!requested_.compare_exchange_strong(expected, true)) {
    if (hooks_.log) {
      hooks_.log(std::string(stop_reason_text(reason)) + " (ignored: a stop is already under way)");
    }
    return false;
  }
  {
    std::scoped_lock lock(mutex_);
    reason_ = reason;
    deadline_ = now + options_.grace_period;
  }
  if (hooks_.log) hooks_.log(stop_reason_text(reason));
  if (hooks_.publish_phase) hooks_.publish_phase(stop_reason_text(reason));
  const auto message = control_.stop();
  stop_calls_.fetch_add(1);
  if (hooks_.log) hooks_.log(message);
  return true;
}

std::optional<StopReason> SessionSupervisor::reason() const {
  std::scoped_lock lock(mutex_);
  return reason_;
}

bool SessionSupervisor::grace_expired(Clock::time_point now) const {
  std::scoped_lock lock(mutex_);
  return deadline_ && now >= *deadline_;
}

int SessionSupervisor::grace_seconds_left(Clock::time_point now) const {
  std::scoped_lock lock(mutex_);
  if (!deadline_ || now >= *deadline_) return 0;
  const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(*deadline_ - now);
  return static_cast<int>((left.count() + 999) / 1000);
}

SessionSupervisor::ShutdownOutcome SessionSupervisor::shutdown_then(
    const std::function<void()>& destroy_presentation) {
  {
    std::scoped_lock lock(shutdown_mutex_);
    shutdown_done_ = false;
  }
  if (shutdown_thread_.joinable()) shutdown_thread_.join();
  shutdown_thread_ = std::thread([this] {
    control_.shutdown();
    {
      std::scoped_lock lock(shutdown_mutex_);
      shutdown_done_ = true;
    }
    shutdown_done_cv_.notify_all();
  });
  std::unique_lock lock(shutdown_mutex_);
  if (!shutdown_done_cv_.wait_for(lock, options_.shutdown_watchdog,
                                  [this] { return shutdown_done_; })) {
    return ShutdownOutcome::WatchdogExpired;
  }
  lock.unlock();
  if (destroy_presentation) destroy_presentation();
  return ShutdownOutcome::Completed;
}

}  // namespace xenon::runtime_host

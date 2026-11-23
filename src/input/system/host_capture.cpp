// Host UI capture: the runtime menu takes the controllers away from the guest
// (neutral connected state), reads them itself, and on release hides every
// control that is still held so nothing leaks into the game.

#include "xenon/input/state_merge.hpp"
#include "xenon/input/system.hpp"

#include <cstdlib>
#include <utility>

namespace xenon::input {

bool InputSystem::host_capture() const noexcept {
  std::scoped_lock lock(mutex_);
  return host_capture_;
}

void InputSystem::set_guide_passthrough(bool passthrough) {
  std::scoped_lock lock(mutex_);
  guide_passthrough_ = passthrough;
}

bool InputSystem::guide_passthrough() const noexcept {
  std::scoped_lock lock(mutex_);
  return guide_passthrough_;
}

Result InputSystem::poll_host_state(std::uint32_t user_index, GamepadState& out_state) {
  out_state = {};
  if (user_index >= kMaxUsers) return Result::BadArguments;
  std::scoped_lock driver_lock(driver_mutex_);

  struct Source {
    NativeDeviceId native{};
    InputDriver* driver{};
  };
  std::vector<Source> sources;
  {
    std::scoped_lock lock(mutex_);
    if (!(focused_ || background_policy_ == BackgroundInputPolicy::Always)) {
      return Result::Success;  // Unfocused: nothing to read, neutral.
    }
    const auto append = [&](DeviceId id) {
      if (id == kInvalidDeviceId) return;
      const auto it = records_.find(id);
      if (it == records_.end() || !it->second.info.connected ||
          it->second.driver_index >= drivers_.size() || is_companion_locked(it->second)) {
        return;
      }
      sources.push_back({it->second.native_id, drivers_[it->second.driver_index].driver.get()});
    };
    append(users_[user_index]);
    for (const auto id : extra_sources_[user_index]) append(id);
  }
  if (sources.empty()) return Result::DeviceNotConnected;

  bool any_success = false;
  Result first_error = Result::DeviceNotConnected;
  for (const auto& source : sources) {
    GamepadState state{};
    const auto result = source.driver->get_state(source.native, state);
    if (result == Result::Success) {
      merge_gamepad_state(out_state, state);
      any_success = true;
    } else if (first_error == Result::DeviceNotConnected) {
      first_error = result;
    }
  }
  return any_success ? Result::Success : first_error;
}

void InputSystem::set_host_capture(bool captured) {
  {
    std::scoped_lock lock(mutex_);
    if (host_capture_ == captured) return;
  }

  if (captured) {
    bool before{};
    bool after{};
    {
      std::scoped_lock lock(mutex_);
      before = effective_active_locked();
      host_capture_ = true;
      after = effective_active_locked();
    }
    stop_vibration_for_inactive_transition(before, after);
    return;
  }

  // Leaving capture: read what is held right now (through the host path, which
  // does not depend on the capture flag) and latch it.
  std::array<GamepadState, kMaxUsers> held{};
  for (std::uint32_t user = 0; user < kMaxUsers; ++user) {
    if (poll_host_state(user, held[user]) != Result::Success) held[user] = {};
  }

  std::vector<std::pair<InputDriver*, NativeDeviceId>> resync;
  {
    std::scoped_lock driver_lock(driver_mutex_);
    std::scoped_lock lock(mutex_);
    constexpr std::uint8_t kTriggerHeld = 30;
    constexpr int kLeftDeadzone = 7849;
    constexpr int kRightDeadzone = 8689;
    for (std::uint32_t user = 0; user < kMaxUsers; ++user) {
      const auto& state = held[user];
      auto& latch = release_latch_[user];
      latch.buttons = state.buttons;
      latch.left_trigger = state.left_trigger >= kTriggerHeld;
      latch.right_trigger = state.right_trigger >= kTriggerHeld;
      latch.thumb_lx = std::abs(static_cast<int>(state.thumb_lx)) > kLeftDeadzone;
      latch.thumb_ly = std::abs(static_cast<int>(state.thumb_ly)) > kLeftDeadzone;
      latch.thumb_rx = std::abs(static_cast<int>(state.thumb_rx)) > kRightDeadzone;
      latch.thumb_ry = std::abs(static_cast<int>(state.thumb_ry)) > kRightDeadzone;
    }
    for (const auto& [id, record] : records_) {
      static_cast<void>(id);
      if (!record.info.connected || record.driver_index >= drivers_.size()) continue;
      resync.emplace_back(drivers_[record.driver_index].driver.get(), record.native_id);
    }
    host_capture_ = false;
  }
  // The driver mutex is not held across driver calls other than through the
  // same serialisation every other driver call uses.
  std::scoped_lock driver_lock(driver_mutex_);
  for (const auto& [driver, native] : resync) {
    if (driver) driver->resync_keystrokes(native);
  }
}

}  // namespace xenon::input

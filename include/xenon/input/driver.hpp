#pragma once

#include <span>
#include <string_view>
#include <vector>

#include "xenon/input/types.hpp"

namespace xenon::input {

class InputDriver {
 public:
  virtual ~InputDriver() = default;

  [[nodiscard]] virtual std::string_view name() const noexcept = 0;
  [[nodiscard]] virtual Result setup() = 0;
  virtual void shutdown() noexcept = 0;

  // Drivers enumerate only currently connected devices. The core assigns
  // cross-driver DeviceId/ordinal values and never recycles them.
  virtual void enumerate_devices(std::vector<DriverDeviceInfo>& out_devices) = 0;

  [[nodiscard]] virtual Result get_state(NativeDeviceId device,
                                         GamepadState& out_state) = 0;
  [[nodiscard]] virtual Result get_capabilities(NativeDeviceId device,
                                                Capabilities& out_caps) = 0;
  [[nodiscard]] virtual Result set_vibration(NativeDeviceId device,
                                             const Vibration& vibration) = 0;
  [[nodiscard]] virtual Result get_keystroke(NativeDeviceId device,
                                             Keystroke& out_keystroke) = 0;

  // Re-baselines any keystroke generator to the device's current state, so
  // presses and releases that happened while keystrokes were not being read
  // (host UI capture) are never reported afterwards. Drivers that generate no
  // keystrokes from tracked state have nothing to re-baseline: the empty base
  // implementation is correct for them.
  virtual void resync_keystrokes(NativeDeviceId device) { static_cast<void>(device); }

  // Optional advanced-device operations. Backends that cannot expose these
  // features report Unsupported rather than fabricating data.
  [[nodiscard]] virtual Result get_power_info(NativeDeviceId device,
                                              PowerInfo& out_power) {
    static_cast<void>(device);
    out_power = {};
    return Result::Unsupported;
  }
  [[nodiscard]] virtual Result set_player_indicator(
      NativeDeviceId device, std::uint8_t player_index) {
    static_cast<void>(device);
    static_cast<void>(player_index);
    return Result::Unsupported;
  }
  [[nodiscard]] virtual Result get_motion_state(NativeDeviceId device,
                                                 MotionState& out_motion) {
    static_cast<void>(device);
    out_motion = {};
    return Result::Unsupported;
  }
  [[nodiscard]] virtual Result get_touchpad_state(NativeDeviceId device,
                                                   TouchpadState& out_touch) {
    static_cast<void>(device);
    out_touch = {};
    return Result::Unsupported;
  }
  [[nodiscard]] virtual Result set_light_color(NativeDeviceId device,
                                                const LightColor& color) {
    static_cast<void>(device);
    static_cast<void>(color);
    return Result::Unsupported;
  }
};

}  // namespace xenon::input

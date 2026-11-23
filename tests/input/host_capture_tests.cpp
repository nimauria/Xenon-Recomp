// Host UI capture (runtime menu): invariants I1-I6 of the runtime menu design.
#include <cassert>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "xenon/input/system.hpp"

namespace input = xenon::input;

namespace {

class PadDriver final : public input::InputDriver {
 public:
  std::string_view name() const noexcept override { return "fake"; }
  input::Result setup() override { return input::Result::Success; }
  void shutdown() noexcept override {}
  void enumerate_devices(std::vector<input::DriverDeviceInfo>& out) override {
    input::DriverDeviceInfo info{};
    info.native_id = 7;
    info.persistent_key = "pad";
    info.name = "Pad";
    info.supports_vibration = true;
    info.supports_keystrokes = true;
    out = {info};
  }
  input::Result get_state(input::NativeDeviceId, input::GamepadState& out) override {
    out = state;
    return input::Result::Success;
  }
  input::Result get_capabilities(input::NativeDeviceId, input::Capabilities& out) override {
    out = {};
    return input::Result::Success;
  }
  input::Result set_vibration(input::NativeDeviceId, const input::Vibration& v) override {
    last_vibration = v;
    ++vibration_calls;
    return input::Result::Success;
  }
  input::Result get_keystroke(input::NativeDeviceId, input::Keystroke& out) override {
    // Generates a key-down for every newly pressed button relative to the
    // tracked baseline, like the SDL driver's tracker.
    const auto changed = static_cast<std::uint16_t>(state.buttons ^ baseline);
    if (changed == 0) return input::Result::Empty;
    for (std::uint16_t bit = 1; bit != 0; bit = static_cast<std::uint16_t>(bit << 1)) {
      if ((changed & bit) == 0) continue;
      baseline = static_cast<std::uint16_t>(baseline ^ bit);
      out = {};
      out.virtual_key = bit;
      out.flags = (state.buttons & bit) != 0 ? input::KeystrokeKeyDown : input::KeystrokeKeyUp;
      return input::Result::Success;
    }
    return input::Result::Empty;
  }
  void resync_keystrokes(input::NativeDeviceId) override {
    baseline = state.buttons;
    ++resyncs;
  }

  input::GamepadState state{};
  input::Vibration last_vibration{};
  int vibration_calls{};
  int resyncs{};
  std::uint16_t baseline{};
};

struct Fixture {
  input::InputSystem system;
  PadDriver* pad{};
  Fixture() {
    auto driver = std::make_unique<PadDriver>();
    pad = driver.get();
    bool added = system.add_driver(std::move(driver));
    assert(added);
    assert(system.setup() == input::Result::Success);
    static_cast<void>(added);
  }
  input::State guest() {
    input::State state{};
    assert(system.get_state(0, state) == input::Result::Success);
    return state;
  }
};

void test_capture_gives_neutral_connected_state_and_stops_rumble() {
  Fixture f;
  f.pad->state.buttons = input::A | input::DpadUp;
  f.pad->state.thumb_lx = 20000;
  assert(f.guest().gamepad.buttons == (input::A | input::DpadUp));
  const auto before = f.guest();
  const input::Vibration rumble{40000, 40000};
  assert(f.system.set_vibration(0, rumble) == input::Result::Success);
  assert(f.pad->last_vibration == rumble);

  f.system.set_host_capture(true);  // I1
  assert(f.system.host_capture());
  assert(!f.system.effective_active());
  const auto captured = f.guest();
  assert(captured.gamepad == input::GamepadState{});
  assert(captured.packet_number != before.packet_number);  // I2: the title sees a release
  assert(f.pad->last_vibration == input::Vibration{});
  assert(f.system.set_vibration(0, rumble) == input::Result::Success);
  assert(f.pad->last_vibration == input::Vibration{});
  input::Keystroke key{};
  assert(f.system.get_keystroke(0, 0, key) == input::Result::Empty);

  input::GamepadState caps{};
  input::Capabilities capabilities{};
  assert(f.system.get_capabilities(0, 0, capabilities) == input::Result::Success);
  static_cast<void>(caps);
}

void test_poll_host_state_sees_real_buttons_and_leaves_packets_alone() {
  Fixture f;
  f.system.set_host_capture(true);
  const auto packet = f.guest().packet_number;
  f.pad->state.buttons = input::A | input::Guide;
  f.pad->state.left_trigger = 200;
  input::GamepadState host{};
  assert(f.system.poll_host_state(0, host) == input::Result::Success);
  assert(host.buttons == (input::A | input::Guide));  // raw, Guide included
  assert(host.left_trigger == 200);
  f.pad->state.buttons = input::B;  // I6: polling the host path never moves packets
  assert(f.system.poll_host_state(0, host) == input::Result::Success);
  assert(f.guest().packet_number == packet);
  assert(f.system.poll_host_state(9, host) == input::Result::BadArguments);

  f.system.set_focused(false);
  assert(f.system.poll_host_state(0, host) == input::Result::Success);
  assert(host == input::GamepadState{});  // focus policy still applies
}

void test_button_held_across_release_stays_masked_until_released() {
  Fixture f;
  f.system.set_host_capture(true);
  f.pad->state.buttons = input::A | input::X;
  f.system.set_host_capture(false);  // A and X held at close
  assert(f.guest().gamepad.buttons == 0);  // I3
  f.pad->state.buttons = input::A | input::X | input::B;  // B is a new press
  assert(f.guest().gamepad.buttons == input::B);
  f.pad->state.buttons = input::B;  // A and X released: latch clears for good
  assert(f.guest().gamepad.buttons == input::B);
  f.pad->state.buttons = input::A | input::B;  // pressed again: now visible
  assert(f.guest().gamepad.buttons == (input::A | input::B));
}

void test_trigger_and_stick_latches() {
  Fixture f;
  f.system.set_host_capture(true);
  f.pad->state.left_trigger = 200;
  f.pad->state.thumb_lx = 30000;
  f.pad->state.thumb_ry = -30000;
  f.system.set_host_capture(false);
  auto state = f.guest().gamepad;
  assert(state.left_trigger == 0 && state.thumb_lx == 0 && state.thumb_ry == 0);
  f.pad->state.left_trigger = 100;  // still above 30: still hidden
  f.pad->state.thumb_lx = 9000;     // outside the 7849 deadzone: still hidden
  state = f.guest().gamepad;
  assert(state.left_trigger == 0 && state.thumb_lx == 0);
  f.pad->state.left_trigger = 20;  // below 30: released
  f.pad->state.thumb_lx = 5000;    // inside the deadzone: released
  state = f.guest().gamepad;
  assert(state.left_trigger == 20 && state.thumb_lx == 5000);
  f.pad->state.left_trigger = 250;
  f.pad->state.thumb_lx = 31000;
  state = f.guest().gamepad;
  assert(state.left_trigger == 250 && state.thumb_lx == 31000);
  assert(state.thumb_ry == 0);  // the right stick is still held from before
}

void test_keystrokes_from_presses_during_capture_never_surface() {
  Fixture f;
  f.system.set_host_capture(true);
  f.pad->state.buttons = input::A | input::DpadDown;  // pressed while the menu is open
  f.system.set_host_capture(false);
  assert(f.pad->resyncs == 1);  // I4
  input::Keystroke key{};
  assert(f.system.get_keystroke(0, 0, key) == input::Result::Empty);
  // Released after close: the latch hides the buttons and the key-ups are the
  // driver's baseline change; they do surface as releases of a seen state only
  // when the driver tracked a press, which resync made it do.
  f.pad->state.buttons = 0;
  const auto result = f.system.get_keystroke(0, 0, key);
  assert(result == input::Result::Success && (key.flags & input::KeystrokeKeyUp) != 0);
}

void test_guide_is_stripped_by_default() {
  Fixture f;
  f.pad->state.buttons = input::Guide | input::A;
  assert(!f.system.guide_passthrough());
  assert(f.guest().gamepad.buttons == input::A);  // I5
  f.system.set_guide_passthrough(true);
  assert(f.guest().gamepad.buttons == (input::Guide | input::A));
  f.system.set_guide_passthrough(false);
  assert(f.guest().gamepad.buttons == input::A);
}

void test_capture_is_idempotent() {
  Fixture f;
  f.system.set_host_capture(true);
  f.system.set_host_capture(true);
  f.system.set_host_capture(false);
  f.system.set_host_capture(false);
  assert(!f.system.host_capture());
  assert(f.pad->resyncs == 1);
  assert(f.system.effective_active());
}

}  // namespace

int main() {
  test_capture_gives_neutral_connected_state_and_stops_rumble();
  test_poll_host_state_sees_real_buttons_and_leaves_packets_alone();
  test_button_held_across_release_stays_masked_until_released();
  test_trigger_and_stick_latches();
  test_keystrokes_from_presses_during_capture_never_surface();
  test_guide_is_stripped_by_default();
  test_capture_is_idempotent();
  return 0;
}

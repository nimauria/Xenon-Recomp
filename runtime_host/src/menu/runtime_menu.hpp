#pragma once

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "menu/ui_builder.hpp"
#include "menu/ui_text.hpp"
#include "xenon/core/runtime_actions.hpp"
#include "xenon/input/types.hpp"

namespace xenon::runtime_host::menu {

using Clock = std::chrono::steady_clock;

// USB HID usages (SDL scancodes) the menu reacts to.
inline constexpr std::uint16_t kKeyEnter = 0x28;
inline constexpr std::uint16_t kKeyEscape = 0x29;
inline constexpr std::uint16_t kKeyBackspace = 0x2A;
inline constexpr std::uint16_t kKeyTab = 0x2B;
inline constexpr std::uint16_t kKeySpace = 0x2C;
inline constexpr std::uint16_t kKeyF10 = 0x43;
inline constexpr std::uint16_t kKeyRight = 0x4F;
inline constexpr std::uint16_t kKeyLeft = 0x50;
inline constexpr std::uint16_t kKeyDown = 0x51;
inline constexpr std::uint16_t kKeyUp = 0x52;
inline constexpr std::uint16_t kKeyKeypadEnter = 0x58;

struct MenuConfig {
  bool enabled{true};
  std::uint16_t hotkey{kKeyF10};  // HID usage; 0 disables the hotkey
  bool guide_button{true};
  // Buttons that must all be held for chord_hold to open the menu; 0 disables.
  std::uint16_t chord_buttons{input::Back | input::Start};
  std::chrono::milliseconds chord_hold{1500};
  bool confirm_quit{true};
};

// The effects of the menu on the rest of the host; the runtime host wires them
// to the session and the supervisor, tests fake them.
class MenuHost {
 public:
  virtual ~MenuHost() = default;
  // The menu opened / closed: capture or release input, announce system UI.
  virtual void menu_opened() = 0;
  virtual void menu_closed() = 0;
  // Starts the clean shutdown (SessionSupervisor::request_stop(RuntimeMenu)).
  virtual void begin_quit() = 0;
  // Title-created content open right now (a save in progress).
  virtual std::size_t open_title_content_count() = 0;
  // Whole seconds left of the stop grace period (0 when none runs).
  virtual int quit_seconds_left() = 0;
  [[nodiscard]] virtual std::string game_title() = 0;
};

enum class MenuState : std::uint8_t { Closed, Open, ConfirmQuit, SavingWait, Quitting };

// The runtime menu's state machine: when it opens and closes, navigation, the
// quit sequence (confirm with focus on Cancel, wait for a save, stop). No
// rendering and no SDL: input arrives as events, time as a parameter.
class RuntimeMenu {
 public:
  static constexpr std::chrono::milliseconds kDebounce{250};
  static constexpr std::chrono::milliseconds kRepeatDelay{400};
  static constexpr std::chrono::milliseconds kRepeatRate{80};
  static constexpr std::chrono::seconds kSaveWait{10};
  static constexpr std::chrono::seconds kToastTime{4};

  RuntimeMenu(MenuConfig config, core::RuntimeActions& actions, const Strings& strings,
              MenuHost& host);

  // Keyboard. True when the menu consumed the event (it must not reach the
  // guest): the hotkey itself, and every key while the menu is open.
  [[nodiscard]] bool handle_key(std::uint16_t hid, bool pressed, Clock::time_point now);
  // Raw controller state of the first player, polled every host tick.
  void handle_pad(const input::GamepadState& pad, Clock::time_point now);
  void handle_mouse_move(float x, float y);
  void handle_mouse_button(float x, float y, bool pressed);
  // Mouse wheel in notches (positive = away from the player = up). Fractions
  // from smooth-scrolling devices accumulate until a whole notch.
  void handle_mouse_wheel(float notches, Clock::time_point now);
  // Timers: chord hold, stick and arrow-key repeat, the save wait, toasts.
  void tick(Clock::time_point now);

  void open(Clock::time_point now);
  void close(Clock::time_point now);
  // Opens (if closed) on `page`: "main", "performance", "graphics" or "game".
  void open_page(std::string_view page, Clock::time_point now);
  // The `xenon.quit` action. `confirmed`: the game already asked the player.
  void request_quit(bool confirmed, Clock::time_point now);
  void post_toast(std::string text, Clock::time_point now);
  void set_hud_lines(std::vector<std::string> lines);
  void set_layout(const UiLayout& layout) { layout_ = layout; }

  [[nodiscard]] MenuState state() const noexcept { return state_; }
  [[nodiscard]] bool is_open() const noexcept { return state_ != MenuState::Closed; }
  [[nodiscard]] const std::string& page() const noexcept { return pages_.back(); }
  [[nodiscard]] std::size_t focus() const noexcept { return focus_.back(); }
  [[nodiscard]] std::size_t dialog_focus() const noexcept { return dialog_focus_; }
  // What to draw now (empty model: nothing).
  [[nodiscard]] UiModel model() const;

 private:
  enum class Nav : std::uint8_t { None, Up, Down, Left, Right, Accept, Back };
  struct Row {
    std::string id{};         // action id; empty for a page link
    std::string link_page{};  // set for a page link
    core::ActionKind kind{core::ActionKind::Command};
    core::ActionState state{};
    UiRow ui{};
    std::int32_t order{};
  };

  [[nodiscard]] std::vector<Row> rows() const;
  void navigate(Nav nav, Clock::time_point now);
  void toggle(Clock::time_point now);
  void accept_row(const Row& row);
  void adjust_row(const Row& row, int direction);
  void proceed_quit(Clock::time_point now);
  void begin_quitting();
  void cancel_dialog();
  void evaluate_chord(Clock::time_point now);
  void update_direction(int direction, Clock::time_point now);

  MenuConfig config_;
  core::RuntimeActions& actions_;
  const Strings& strings_;
  MenuHost& host_;

  MenuState state_{MenuState::Closed};
  std::vector<std::string> pages_{"main"};
  std::vector<std::size_t> focus_{0};
  std::size_t dialog_focus_{0};
  Clock::time_point last_toggle_{};
  bool toggled_once_{false};
  Clock::time_point saving_since_{};
  Clock::time_point last_now_{};

  input::GamepadState pad_{};
  input::GamepadState prev_pad_{};
  Clock::time_point chord_since_{};
  bool chord_active_{false};
  bool chord_fired_{false};
  int held_direction_{0};
  Clock::time_point next_repeat_{};
  // The arrow key held down (0: none). The host drops the OS key repeat (a
  // repeat is not a new press for the guest), so the menu repeats it itself
  // with the stick's delay and rate.
  std::uint16_t held_key_{0};
  Clock::time_point key_next_repeat_{};
  float wheel_notches_{0.0f};

  struct Toast {
    std::string text{};
    Clock::time_point expires{};
  };
  std::vector<Toast> toasts_{};
  std::vector<std::string> hud_lines_{};
  UiLayout layout_{};
};

// A compact string that changes whenever what the model draws changes, so the
// host rebuilds the overlay only then.
[[nodiscard]] std::string ui_fingerprint(const UiModel& model);

}  // namespace xenon::runtime_host::menu

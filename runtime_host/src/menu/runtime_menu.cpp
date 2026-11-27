#include "menu/runtime_menu.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace xenon::runtime_host::menu {
namespace {

constexpr int kStickThreshold = 16384;  // 0.5 of full deflection

int direction_of(const input::GamepadState& pad) {
  if (pad.buttons & input::DpadUp) return 1;
  if (pad.buttons & input::DpadDown) return 2;
  if (pad.buttons & input::DpadLeft) return 3;
  if (pad.buttons & input::DpadRight) return 4;
  if (pad.thumb_ly > kStickThreshold) return 1;
  if (pad.thumb_ly < -kStickThreshold) return 2;
  if (pad.thumb_lx < -kStickThreshold) return 3;
  if (pad.thumb_lx > kStickThreshold) return 4;
  return 0;
}

}  // namespace

RuntimeMenu::RuntimeMenu(MenuConfig config, core::RuntimeActions& actions, const Strings& strings,
                         MenuHost& host)
    : config_(config), actions_(actions), strings_(strings), host_(host) {}

void RuntimeMenu::open(Clock::time_point now) {
  last_now_ = now;
  if (state_ != MenuState::Closed) return;
  state_ = MenuState::Open;
  pages_ = {"main"};
  focus_ = {0};
  dialog_focus_ = 0;
  last_toggle_ = now;
  toggled_once_ = true;
  // A direction already held when the menu opens must be released first.
  held_direction_ = direction_of(pad_) != 0 ? -1 : 0;
  held_key_ = 0;
  wheel_notches_ = 0.0f;
  host_.menu_opened();
}

void RuntimeMenu::close(Clock::time_point now) {
  last_now_ = now;
  if (state_ == MenuState::Closed || state_ == MenuState::Quitting) return;
  state_ = MenuState::Closed;
  last_toggle_ = now;
  toggled_once_ = true;
  held_key_ = 0;
  wheel_notches_ = 0.0f;
  host_.menu_closed();
}

void RuntimeMenu::toggle(Clock::time_point now) {
  last_now_ = now;
  if (toggled_once_ && now - last_toggle_ < kDebounce) return;
  switch (state_) {
    case MenuState::Closed: open(now); break;
    case MenuState::Open: close(now); break;
    case MenuState::ConfirmQuit:
    case MenuState::SavingWait:
      cancel_dialog();
      last_toggle_ = now;
      break;
    case MenuState::Quitting: break;
  }
}

void RuntimeMenu::open_page(std::string_view page, Clock::time_point now) {
  open(now);
  if (state_ != MenuState::Open) return;
  pages_ = {"main"};
  focus_ = {0};
  if (page != "main") {
    pages_.emplace_back(page);
    focus_.push_back(0);
  }
}

void RuntimeMenu::post_toast(std::string text, Clock::time_point now) {
  last_now_ = now;
  toasts_.push_back({std::move(text), now + kToastTime});
  if (toasts_.size() > 4) toasts_.erase(toasts_.begin());
}

void RuntimeMenu::set_hud_lines(std::vector<std::string> lines) { hud_lines_ = std::move(lines); }

void RuntimeMenu::request_quit(bool confirmed, Clock::time_point now) {
  last_now_ = now;
  if (state_ == MenuState::Quitting) return;
  if (state_ == MenuState::Closed) open(now);
  if (confirmed || !config_.confirm_quit) {
    proceed_quit(now);
  } else {
    state_ = MenuState::ConfirmQuit;
    dialog_focus_ = 0;  // Cancel
  }
}

void RuntimeMenu::proceed_quit(Clock::time_point now) {
  if (host_.open_title_content_count() > 0) {
    state_ = MenuState::SavingWait;
    saving_since_ = now;
    dialog_focus_ = 0;
  } else {
    begin_quitting();
  }
}

void RuntimeMenu::begin_quitting() {
  state_ = MenuState::Quitting;
  host_.begin_quit();
}

void RuntimeMenu::cancel_dialog() {
  if (state_ == MenuState::ConfirmQuit || state_ == MenuState::SavingWait) state_ = MenuState::Open;
}

std::vector<RuntimeMenu::Row> RuntimeMenu::rows() const {
  const std::string& current = page();
  std::vector<Row> out;
  bool game_items = false;
  for (const auto& view : actions_.snapshot()) {
    if (view.state.availability == core::Availability::Hidden) continue;
    if (view.descriptor.page == "game") game_items = true;
    if (view.descriptor.page != current) continue;
    Row row{};
    row.id = view.descriptor.id;
    row.kind = view.descriptor.kind;
    row.state = view.state;
    row.order = view.descriptor.order;
    row.ui.label = strings_.get(view.descriptor.label_key, view.descriptor.fallback_label);
    row.ui.enabled = view.state.availability == core::Availability::Available;
    switch (view.descriptor.kind) {
      case core::ActionKind::Command: row.ui.kind = UiRowKind::Command; break;
      case core::ActionKind::Toggle:
        row.ui.kind = UiRowKind::Toggle;
        row.ui.value = strings_.get(view.state.enabled ? "menu.on" : "menu.off");
        break;
      case core::ActionKind::Range: {
        row.ui.kind = UiRowKind::Range;
        row.ui.value = std::to_string(view.state.value);
        const auto span = view.state.max - view.state.min;
        row.ui.fraction = span > 0 ? static_cast<float>(view.state.value - view.state.min) /
                                         static_cast<float>(span)
                                   : 0.0f;
        break;
      }
      case core::ActionKind::Choice:
        row.ui.kind = UiRowKind::Choice;
        row.ui.value = strings_.get(view.state.value_label_key, view.state.value_label_key);
        break;
    }
    if (!row.ui.enabled) row.ui.value = strings_.get("menu.not_available");
    out.push_back(std::move(row));
  }
  const auto link = [&](const char* page_id, const char* label_key, const char* fallback,
                        std::int32_t order) {
    Row row{};
    row.link_page = page_id;
    row.order = order;
    row.ui.label = strings_.get(label_key, fallback);
    row.ui.kind = UiRowKind::Command;
    row.ui.value = ">";
    out.push_back(std::move(row));
  };
  if (current == "main") {
    link("performance", "menu.performance", "Performance and diagnostics", 300);
    link("graphics", "menu.graphics", "Graphics", 400);
    if (game_items) link("game", "menu.game", "Game options", 500);
  } else {
    Row back{};
    back.link_page = "..";
    back.order = 1000000;
    back.ui.label = strings_.get("menu.back", "Back");
    out.push_back(std::move(back));
  }
  std::stable_sort(out.begin(), out.end(),
                   [](const Row& a, const Row& b) { return a.order < b.order; });
  return out;
}

void RuntimeMenu::adjust_row(const Row& row, int direction) {
  if (!row.ui.enabled || !row.link_page.empty()) return;
  if (row.kind == core::ActionKind::Range) {
    const auto span = std::max<std::int64_t>(1, row.state.max - row.state.min);
    const auto step = std::max<std::int64_t>(1, span / 20);
    const auto value =
        std::clamp(row.state.value + direction * step, row.state.min, row.state.max);
    static_cast<void>(actions_.post(row.id, value));
  } else if (row.kind == core::ActionKind::Choice) {
    const auto count = row.state.max - row.state.min + 1;
    if (count <= 0) return;
    auto next = row.state.value - row.state.min + direction;
    next = ((next % count) + count) % count;
    static_cast<void>(actions_.post(row.id, row.state.min + next));
  }
}

void RuntimeMenu::accept_row(const Row& row) {
  if (!row.link_page.empty()) {
    if (row.link_page == "..") {
      if (pages_.size() > 1) {
        pages_.pop_back();
        focus_.pop_back();
      }
    } else {
      pages_.push_back(row.link_page);
      focus_.push_back(0);
    }
    return;
  }
  if (!row.ui.enabled) return;  // focusable, never invokable
  switch (row.kind) {
    case core::ActionKind::Command: static_cast<void>(actions_.post(row.id, 0)); break;
    case core::ActionKind::Toggle:
      static_cast<void>(actions_.post(row.id, row.state.enabled ? 0 : 1));
      break;
    case core::ActionKind::Choice: adjust_row(row, 1); break;
    case core::ActionKind::Range: break;
  }
}

void RuntimeMenu::navigate(Nav nav, Clock::time_point now) {
  last_now_ = now;
  switch (state_) {
    case MenuState::Closed:
    case MenuState::Quitting: return;
    case MenuState::ConfirmQuit:
    case MenuState::SavingWait: {
      const std::size_t buttons = state_ == MenuState::ConfirmQuit ? 2u : 1u;
      if (nav == Nav::Left || nav == Nav::Up) {
        dialog_focus_ = (dialog_focus_ + buttons - 1u) % buttons;
      } else if (nav == Nav::Right || nav == Nav::Down) {
        dialog_focus_ = (dialog_focus_ + 1u) % buttons;
      } else if (nav == Nav::Back) {
        cancel_dialog();
      } else if (nav == Nav::Accept) {
        if (state_ == MenuState::ConfirmQuit) {
          if (dialog_focus_ == 0) cancel_dialog(); else proceed_quit(now);
        } else {
          begin_quitting();  // "Quit anyway"
        }
      }
      return;
    }
    case MenuState::Open: break;
  }
  const auto list = rows();
  auto& focus = focus_.back();
  if (!list.empty()) focus = std::min(focus, list.size() - 1);
  switch (nav) {
    case Nav::Up:
      if (!list.empty()) focus = (focus + list.size() - 1) % list.size();
      break;
    case Nav::Down:
      if (!list.empty()) focus = (focus + 1) % list.size();
      break;
    case Nav::Left:
      if (!list.empty()) adjust_row(list[focus], -1);
      break;
    case Nav::Right:
      if (!list.empty()) adjust_row(list[focus], 1);
      break;
    case Nav::Accept:
      if (!list.empty()) accept_row(list[focus]);
      break;
    case Nav::Back:
      if (pages_.size() > 1) {
        pages_.pop_back();
        focus_.pop_back();
      } else {
        close(now);
      }
      break;
    case Nav::None: break;
  }
}

bool RuntimeMenu::handle_key(std::uint16_t hid, bool pressed, Clock::time_point now) {
  last_now_ = now;
  if (config_.hotkey != 0 && hid == config_.hotkey) {
    if (pressed) toggle(now);
    return true;
  }
  if (!pressed && hid == held_key_) held_key_ = 0;
  if (state_ == MenuState::Closed) return false;
  if (!pressed) return true;
  const auto hold = [&](std::uint16_t key) {
    held_key_ = key;
    key_next_repeat_ = now + kRepeatDelay;
  };
  switch (hid) {
    case kKeyUp: navigate(Nav::Up, now); hold(hid); break;
    case kKeyDown: navigate(Nav::Down, now); hold(hid); break;
    case kKeyTab: navigate(Nav::Down, now); break;
    case kKeyLeft: navigate(Nav::Left, now); hold(hid); break;
    case kKeyRight: navigate(Nav::Right, now); hold(hid); break;
    case kKeyEnter:
    case kKeyKeypadEnter:
    case kKeySpace: navigate(Nav::Accept, now); break;
    case kKeyEscape:
    case kKeyBackspace: navigate(Nav::Back, now); break;
    default: break;
  }
  return true;
}

void RuntimeMenu::update_direction(int direction, Clock::time_point now) {
  if (held_direction_ == -1) {
    if (direction == 0) held_direction_ = 0;
    return;
  }
  const auto nav_for = [](int d) {
    return d == 1 ? Nav::Up : d == 2 ? Nav::Down : d == 3 ? Nav::Left : Nav::Right;
  };
  if (direction != held_direction_) {
    held_direction_ = direction;
    if (direction != 0) {
      navigate(nav_for(direction), now);
      next_repeat_ = now + kRepeatDelay;
    }
  } else if (direction != 0 && now >= next_repeat_) {
    navigate(nav_for(direction), now);
    next_repeat_ = now + kRepeatRate;
  }
}

void RuntimeMenu::evaluate_chord(Clock::time_point now) {
  if (config_.chord_buttons == 0) return;
  const bool held = (pad_.buttons & config_.chord_buttons) == config_.chord_buttons;
  if (!held) {
    chord_active_ = false;
    chord_fired_ = false;
    return;
  }
  if (!chord_active_) {
    chord_active_ = true;
    chord_since_ = now;
    chord_fired_ = state_ != MenuState::Closed;  // held while open: must be released first
    return;
  }
  if (state_ != MenuState::Closed) {
    chord_fired_ = true;
    return;
  }
  if (!chord_fired_ && now - chord_since_ >= config_.chord_hold) {
    chord_fired_ = true;
    open(now);
  }
}

void RuntimeMenu::handle_pad(const input::GamepadState& pad, Clock::time_point now) {
  last_now_ = now;
  pad_ = pad;
  const auto edges = static_cast<std::uint16_t>(pad.buttons & ~prev_pad_.buttons);
  const bool was_open = state_ != MenuState::Closed;
  if (config_.guide_button && (edges & input::Guide) != 0) toggle(now);
  evaluate_chord(now);
  if (was_open && state_ != MenuState::Closed) {
    if (edges & input::A) navigate(Nav::Accept, now);
    if (state_ != MenuState::Closed && (edges & input::B)) navigate(Nav::Back, now);
    if (state_ != MenuState::Closed) update_direction(direction_of(pad), now);
  } else if (state_ != MenuState::Closed) {
    // Just opened by this poll: what is held now is not input.
    held_direction_ = direction_of(pad) != 0 ? -1 : 0;
  }
  prev_pad_ = pad;
}

void RuntimeMenu::handle_mouse_move(float x, float y) {
  if (state_ == MenuState::Open) {
    for (std::size_t i = 0; i < layout_.rows.size(); ++i) {
      if (layout_.rows[i].box.contains(x, y)) focus_.back() = layout_.first_row + i;
    }
  } else if (state_ == MenuState::ConfirmQuit || state_ == MenuState::SavingWait) {
    for (std::size_t i = 0; i < layout_.dialog_buttons.size(); ++i) {
      if (layout_.dialog_buttons[i].contains(x, y)) dialog_focus_ = i;
    }
  }
}

void RuntimeMenu::handle_mouse_button(float x, float y, bool pressed) {
  if (!pressed || state_ == MenuState::Closed || state_ == MenuState::Quitting) return;
  const auto before_focus = focus_.back();
  const auto before_dialog = dialog_focus_;
  handle_mouse_move(x, y);
  const bool hit_row = state_ == MenuState::Open && std::any_of(
      layout_.rows.begin(), layout_.rows.end(),
      [&](const UiRowLayout& r) { return r.box.contains(x, y); });
  const bool hit_button = state_ != MenuState::Open && std::any_of(
      layout_.dialog_buttons.begin(), layout_.dialog_buttons.end(),
      [&](const UiRect& r) { return r.contains(x, y); });
  static_cast<void>(before_focus);
  static_cast<void>(before_dialog);
  if (hit_row || hit_button) navigate(Nav::Accept, last_now_);
}

void RuntimeMenu::handle_mouse_wheel(float notches, Clock::time_point now) {
  last_now_ = now;
  if (state_ != MenuState::Open || std::isnan(notches)) {  // closed or a dialog
    wheel_notches_ = 0.0f;
    return;
  }
  // Bounded: one event never steps more than a list's worth.
  wheel_notches_ = std::clamp(wheel_notches_ + notches, -32.0f, 32.0f);
  while (wheel_notches_ >= 1.0f) {
    navigate(Nav::Up, now);
    wheel_notches_ -= 1.0f;
  }
  while (wheel_notches_ <= -1.0f) {
    navigate(Nav::Down, now);
    wheel_notches_ += 1.0f;
  }
}

void RuntimeMenu::tick(Clock::time_point now) {
  last_now_ = now;
  std::erase_if(toasts_, [now](const Toast& t) { return now >= t.expires; });
  evaluate_chord(now);
  if (state_ == MenuState::SavingWait &&
      (host_.open_title_content_count() == 0 || now - saving_since_ >= kSaveWait)) {
    begin_quitting();
  }
  if (state_ == MenuState::Open || state_ == MenuState::ConfirmQuit ||
      state_ == MenuState::SavingWait) {
    update_direction(direction_of(pad_), now);
  }
  if (held_key_ != 0 && state_ != MenuState::Closed && state_ != MenuState::Quitting &&
      now >= key_next_repeat_) {
    navigate(held_key_ == kKeyUp     ? Nav::Up
             : held_key_ == kKeyDown ? Nav::Down
             : held_key_ == kKeyLeft ? Nav::Left
                                     : Nav::Right,
             now);
    key_next_repeat_ = now + kRepeatRate;
  }
}

UiModel RuntimeMenu::model() const {
  UiModel m{};
  for (const auto& toast : toasts_) {
    if (last_now_ < toast.expires) m.toasts.push_back(toast.text);
  }
  m.hud_lines = hud_lines_;
  if (state_ == MenuState::Closed) return m;

  m.panel_visible = state_ != MenuState::Quitting;
  m.title = strings_.get("menu.title", "Xenon Guide");
  m.subtitle = strings_.get("menu.page." + page(), page());
  const auto list = rows();
  for (const auto& row : list) m.rows.push_back(row.ui);
  m.focus = list.empty() ? 0 : std::min(focus_.back(), list.size() - 1);
  m.hints = {strings_.get("menu.hint.select", "Select"), strings_.get("menu.hint.back", "Back")};
  m.hint_buttons = {"A", "B"};

  if (state_ == MenuState::ConfirmQuit) {
    UiDialog d{};
    d.title = strings_.get("menu.quit.title", "Quit game");
    d.body = strings_.format("menu.quit.body", "Quit {game}? Unsaved progress will be lost.",
                             {{"game", host_.game_title()}});
    d.buttons = {{strings_.get("menu.quit.cancel", "Cancel")},
                 {strings_.get("menu.quit.confirm", "Quit")}};
    d.focused = dialog_focus_;
    m.dialog = std::move(d);
  } else if (state_ == MenuState::SavingWait) {
    UiDialog d{};
    d.title = strings_.get("menu.quit.saving", "The game is saving...");
    d.body = strings_.get("menu.quit.saving.hint");
    d.buttons = {{strings_.get("menu.quit.anyway", "Quit anyway")}};
    d.focused = 0;
    m.dialog = std::move(d);
  } else if (state_ == MenuState::Quitting) {
    UiDialog d{};
    d.title = strings_.get("menu.quit.title", "Quit game");
    d.body = strings_.format("menu.quit.closing", "Closing the game... {seconds}",
                             {{"seconds", std::to_string(host_.quit_seconds_left())}});
    m.dialog = std::move(d);
  }
  return m;
}

std::string ui_fingerprint(const UiModel& m) {
  std::string s;
  s += m.panel_visible ? "P" : "p";
  s += '|' + m.title + '|' + m.subtitle + '|' + std::to_string(m.focus) + '|';
  for (const auto& r : m.rows) {
    s += r.label + '\x1f' + r.value + '\x1f' + std::to_string(static_cast<int>(r.kind)) +
         (r.enabled ? "1" : "0") + std::to_string(static_cast<int>(r.fraction * 1000.0f)) + '\x1e';
  }
  if (m.dialog) {
    s += "D|" + m.dialog->title + '|' + m.dialog->body + '|' + std::to_string(m.dialog->focused) + '|';
    for (const auto& b : m.dialog->buttons) s += b.label + '\x1f';
  }
  s += "|T";
  for (const auto& t : m.toasts) s += t + '\x1e';
  s += "|H";
  for (const auto& l : m.hud_lines) s += l + '\x1e';
  return s;
}

}  // namespace xenon::runtime_host::menu

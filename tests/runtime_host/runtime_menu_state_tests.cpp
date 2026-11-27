#include <cassert>
#include <chrono>
#include <limits>
#include <string>
#include <vector>

#include "menu/builtin_items.hpp"
#include "menu/runtime_menu.hpp"

using namespace xenon::runtime_host::menu;
using namespace std::chrono_literals;
namespace core = xenon::core;
namespace input = xenon::input;

namespace {

struct FakeHost final : MenuHost {
  int opened = 0;
  int closed = 0;
  int quits = 0;
  std::size_t saves_open = 0;
  void menu_opened() override { ++opened; }
  void menu_closed() override { ++closed; }
  void begin_quit() override { ++quits; }
  std::size_t open_title_content_count() override { return saves_open; }
  int quit_seconds_left() override { return 5; }
  std::string game_title() override { return "Test Game"; }
};

struct Rig {
  core::RuntimeActions actions;
  Strings strings;
  FakeHost host;
  BuiltinContext context;
  std::unique_ptr<RuntimeMenu> menu;
  Clock::time_point t0 = Clock::now();
  float volume = 0.8f;
  int screenshots = 0;
  bool events = false;

  explicit Rig(MenuConfig config = {}) {
    context.close_menu = [this] { menu->close(t0 + now_offset); };
    context.quit = [this](bool confirmed) { menu->request_quit(confirmed, t0 + now_offset); };
    context.screenshot = [this] { ++screenshots; return true; };
    context.get_volume = [this] { return volume; };
    context.set_volume = [this](float v) { volume = v; };
    context.get_events = [this] { return events; };
    context.set_events = [this](bool on) { events = on; };
    assert(register_builtin_actions(actions, context));
    menu = std::make_unique<RuntimeMenu>(config, actions, strings, host);
  }
  std::chrono::milliseconds now_offset{0};
  Clock::time_point at(std::chrono::milliseconds ms) { now_offset = ms; return t0 + ms; }
  void pump() { actions.drain(); }
};

input::GamepadState pad(std::uint16_t buttons) {
  input::GamepadState state{};
  state.buttons = buttons;
  return state;
}

void test_guide_edge_opens_and_closes() {
  Rig r;
  r.menu->handle_pad(pad(0), r.at(0ms));
  r.menu->handle_pad(pad(input::Guide), r.at(100ms));
  assert(r.menu->state() == MenuState::Open && r.host.opened == 1);
  r.menu->handle_pad(pad(0), r.at(150ms));
  // Pressed again while open (after the debounce): closes.
  r.menu->handle_pad(pad(input::Guide), r.at(500ms));
  assert(r.menu->state() == MenuState::Closed && r.host.closed == 1);
}

void test_rearm_debounce_is_250ms() {
  Rig r;
  r.menu->handle_pad(pad(input::Guide), r.at(0ms));
  assert(r.menu->is_open());
  r.menu->handle_pad(pad(0), r.at(50ms));
  r.menu->handle_pad(pad(input::Guide), r.at(100ms));  // inside the debounce window
  assert(r.menu->is_open());
  r.menu->handle_pad(pad(0), r.at(150ms));
  r.menu->handle_pad(pad(input::Guide), r.at(251ms));
  assert(!r.menu->is_open());
  // And the press that closed it cannot reopen it at once.
  r.menu->handle_pad(pad(0), r.at(260ms));
  r.menu->handle_pad(pad(input::Guide), r.at(300ms));
  assert(!r.menu->is_open());
  r.menu->handle_pad(pad(0), r.at(310ms));
  r.menu->handle_pad(pad(input::Guide), r.at(600ms));
  assert(r.menu->is_open());
}

void test_chord_needs_1500ms() {
  Rig r;
  const auto chord = pad(input::Back | input::Start);
  r.menu->handle_pad(chord, r.at(0ms));
  r.menu->handle_pad(chord, r.at(1499ms));
  r.menu->tick(r.at(1499ms));
  assert(!r.menu->is_open());
  r.menu->tick(r.at(1500ms));
  assert(r.menu->is_open());

  // Released early: nothing, and the timer restarts on the next press.
  Rig early;
  early.menu->handle_pad(chord, early.at(0ms));
  early.menu->handle_pad(pad(input::Back), early.at(1000ms));
  early.menu->handle_pad(chord, early.at(1100ms));
  early.menu->tick(early.at(2200ms));
  assert(!early.menu->is_open());
  early.menu->tick(early.at(2600ms));
  assert(early.menu->is_open());

  // A chord held while the menu is open does not reopen it after closing.
  Rig held;
  held.menu->handle_pad(chord, held.at(0ms));
  held.menu->tick(held.at(1500ms));
  assert(held.menu->is_open());
  held.menu->handle_key(kKeyEscape, true, held.at(1600ms));
  assert(!held.menu->is_open());
  held.menu->tick(held.at(4000ms));
  assert(!held.menu->is_open());
}

void test_hotkey_and_disabled_hotkey() {
  Rig r;
  assert(r.menu->handle_key(kKeyF10, true, r.at(0ms)));  // consumed
  assert(r.menu->is_open());
  assert(r.menu->handle_key(kKeyF10, false, r.at(10ms)));
  assert(r.menu->handle_key(kKeyF10, true, r.at(400ms)));
  assert(!r.menu->is_open());
  // Closed menu: other keys reach the game.
  assert(!r.menu->handle_key(kKeyEnter, true, r.at(500ms)));
  assert(!r.menu->handle_key(kKeyEscape, true, r.at(500ms)));

  MenuConfig config;
  config.hotkey = 0;
  Rig none(config);
  assert(!none.menu->handle_key(kKeyF10, true, none.at(0ms)));
  assert(!none.menu->is_open());
}

void test_back_and_pages() {
  Rig r;
  r.menu->open(r.at(0ms));
  assert(r.menu->page() == "main");
  r.menu->handle_key(kKeyEscape, true, r.at(10ms));  // root: closes
  assert(!r.menu->is_open());

  r.menu->open(r.at(300ms));
  r.menu->open_page("performance", r.at(300ms));
  assert(r.menu->page() == "performance");
  r.menu->handle_key(kKeyEscape, true, r.at(350ms));  // sub-page: back, still open
  assert(r.menu->is_open() && r.menu->page() == "main");
  // B on a controller does the same.
  r.menu->open_page("graphics", r.at(400ms));
  r.menu->handle_pad(pad(0), r.at(410ms));
  r.menu->handle_pad(pad(input::B), r.at(420ms));
  assert(r.menu->is_open() && r.menu->page() == "main");
  r.menu->handle_pad(pad(0), r.at(430ms));
  r.menu->handle_pad(pad(input::B), r.at(440ms));
  assert(!r.menu->is_open());
}

void focus_row(Rig& r, const std::string& label, Clock::time_point now) {
  for (int i = 0; i < 20; ++i) {
    const auto model = r.menu->model();
    if (model.focus < model.rows.size() && model.rows[model.focus].label == label) return;
    r.menu->handle_key(kKeyDown, true, now);
  }
  assert(false && "row not found");
}

void test_quit_confirm_focus_on_cancel() {
  Rig r;
  r.menu->open(r.at(0ms));
  focus_row(r, "Quit game", r.at(10ms));
  r.menu->handle_key(kKeyEnter, true, r.at(20ms));
  r.pump();
  assert(r.menu->state() == MenuState::ConfirmQuit);
  const auto model = r.menu->model();
  assert(model.dialog && model.dialog->focused == 0 && model.dialog->buttons[0].label == "Cancel");
  assert(model.dialog->body.find("Test Game") != std::string::npos);
  assert(r.host.quits == 0);

  // Cancel returns to the menu without stopping.
  r.menu->handle_key(kKeyEnter, true, r.at(30ms));
  assert(r.menu->state() == MenuState::Open && r.host.quits == 0);

  // Confirm: move to Quit and accept.
  r.menu->handle_key(kKeyEnter, true, r.at(40ms));
  r.pump();
  r.menu->handle_key(kKeyRight, true, r.at(50ms));
  r.menu->handle_key(kKeyEnter, true, r.at(60ms));
  assert(r.menu->state() == MenuState::Quitting && r.host.quits == 1);

  // Quitting ignores all navigation and cannot be closed.
  r.menu->handle_key(kKeyEscape, true, r.at(70ms));
  r.menu->handle_key(kKeyEnter, true, r.at(80ms));
  r.menu->handle_pad(pad(input::Guide), r.at(600ms));
  r.menu->handle_pad(pad(0), r.at(610ms));
  r.menu->handle_pad(pad(input::B), r.at(620ms));
  assert(r.menu->state() == MenuState::Quitting && r.host.quits == 1);
  assert(r.host.closed == 0);
}

void test_confirmed_quit_from_the_game_skips_the_dialog() {
  Rig r;
  assert(r.actions.post("xenon.quit", 1) == core::InvokeResult::Ok);
  r.pump();
  assert(r.menu->state() == MenuState::Quitting && r.host.quits == 1);
  assert(r.host.opened == 1);  // the overlay is shown while the game closes

  Rig unconfirmed;
  assert(unconfirmed.actions.post("xenon.quit", 0) == core::InvokeResult::Ok);
  unconfirmed.pump();
  assert(unconfirmed.menu->state() == MenuState::ConfirmQuit && unconfirmed.host.quits == 0);

  MenuConfig no_confirm;
  no_confirm.confirm_quit = false;
  Rig direct(no_confirm);
  assert(direct.actions.post("xenon.quit", 0) == core::InvokeResult::Ok);
  direct.pump();
  assert(direct.menu->state() == MenuState::Quitting);
}

void test_quit_waits_for_a_save() {
  Rig r;
  r.host.saves_open = 1;
  r.menu->request_quit(true, r.at(0ms));
  assert(r.menu->state() == MenuState::SavingWait && r.host.quits == 0);
  r.menu->tick(r.at(5s));
  assert(r.menu->state() == MenuState::SavingWait);
  r.host.saves_open = 0;  // the save finished
  r.menu->tick(r.at(5100ms));
  assert(r.menu->state() == MenuState::Quitting && r.host.quits == 1);

  // The wait is bounded at 10 s.
  Rig bounded;
  bounded.host.saves_open = 2;
  bounded.menu->request_quit(true, bounded.at(0ms));
  bounded.menu->tick(bounded.at(9999ms));
  assert(bounded.menu->state() == MenuState::SavingWait);
  bounded.menu->tick(bounded.at(10s));
  assert(bounded.menu->state() == MenuState::Quitting && bounded.host.quits == 1);

  // "Quit anyway" skips the wait; Back returns to the menu.
  Rig anyway;
  anyway.host.saves_open = 1;
  anyway.menu->request_quit(true, anyway.at(0ms));
  anyway.menu->handle_key(kKeyEnter, true, anyway.at(10ms));
  assert(anyway.menu->state() == MenuState::Quitting);
  Rig back;
  back.host.saves_open = 1;
  back.menu->request_quit(true, back.at(0ms));
  back.menu->handle_key(kKeyEscape, true, back.at(10ms));
  assert(back.menu->state() == MenuState::Open && back.host.quits == 0);
}

void test_module_items_on_game_page_sorted_by_order() {
  Rig r;
  auto make = [&](const char* id, const char* label, int order, bool available) {
    core::ActionDescriptor d;
    d.id = id;
    d.label_key = "";
    d.fallback_label = label;
    d.kind = core::ActionKind::Command;
    d.order = order;
    return r.actions.register_module_action(
        d,
        [available] {
          core::ActionState s;
          s.availability = available ? core::Availability::Available : core::Availability::Unavailable;
          return s;
        },
        [this_r = &r, id](std::int64_t) { ++this_r->screenshots; static_cast<void>(id); return core::InvokeResult::Ok; });
  };
  assert(!make("mod.too.early", "x", 1, true));  // outside the attach window
  r.actions.begin_module_attach();
  assert(make("mod.second", "Second", 20, true));
  assert(make("mod.first", "First", 10, true));
  assert(make("mod.locked", "Locked", 30, false));
  r.actions.end_module_attach();

  r.menu->open(r.at(0ms));
  r.menu->open_page("game", r.at(0ms));
  auto model = r.menu->model();
  assert(model.rows.size() == 4);  // three items and Back
  assert(model.rows[0].label == "First" && model.rows[1].label == "Second" &&
         model.rows[2].label == "Locked");
  // An Unavailable item is focusable but never invoked.
  r.menu->handle_key(kKeyDown, true, r.at(10ms));
  r.menu->handle_key(kKeyDown, true, r.at(10ms));
  assert(r.menu->model().focus == 2);
  const int before = r.screenshots;
  r.menu->handle_key(kKeyEnter, true, r.at(20ms));
  r.pump();
  assert(r.screenshots == before);
  assert(!r.menu->model().rows[2].enabled);
  // The first item runs when accepted.
  r.menu->handle_key(kKeyUp, true, r.at(30ms));
  r.menu->handle_key(kKeyUp, true, r.at(30ms));
  r.menu->handle_key(kKeyEnter, true, r.at(40ms));
  r.pump();
  assert(r.screenshots == before + 1);
}

void test_builtin_items_and_not_available_entries() {
  Rig r;
  r.menu->open(r.at(0ms));
  auto model = r.menu->model();
  // Resume first, Quit last; the game page link only appears with game items.
  assert(model.rows.front().label == "Resume game" && model.rows.back().label == "Quit game");
  for (const auto& row : model.rows) assert(row.label != "Game options");

  // Volume adjusts in steps of 5%.
  focus_row(r, "Volume", r.at(5ms));
  r.menu->handle_key(kKeyLeft, true, r.at(10ms));
  r.pump();
  assert(static_cast<int>(r.volume * 100.0f + 0.5f) == 75);
  r.menu->handle_key(kKeyRight, true, r.at(20ms));
  r.pump();  // the host drains the queue every tick, so each step sees the last
  r.menu->handle_key(kKeyRight, true, r.at(30ms));
  r.pump();
  assert(static_cast<int>(r.volume * 100.0f + 0.5f) == 85);

  // Screenshot closes the menu and requests the capture.
  focus_row(r, "Take screenshot", r.at(40ms));
  r.menu->handle_key(kKeyEnter, true, r.at(50ms));
  r.pump();
  assert(r.screenshots == 1 && !r.menu->is_open());

  // Graphics: upscaler and frame generation are shown as not available.
  r.menu->open_page("graphics", r.at(400ms));
  model = r.menu->model();
  assert(model.rows[0].label == "Upscaler" && !model.rows[0].enabled &&
         model.rows[0].value == "Not available yet");
  assert(model.rows[1].label == "Frame generation" && !model.rows[1].enabled);

  // Diagnostics toggle.
  r.menu->open_page("performance", r.at(400ms));
  focus_row(r, "Diagnostic events", r.at(410ms));
  r.menu->handle_key(kKeyEnter, true, r.at(420ms));
  r.pump();
  assert(r.events);
}

void test_stick_navigation_repeats() {
  Rig r;
  r.menu->open(r.at(0ms));
  input::GamepadState down{};
  down.thumb_ly = -30000;
  r.menu->handle_pad(pad(0), r.at(10ms));
  r.menu->handle_pad(down, r.at(20ms));  // first step at once
  assert(r.menu->focus() == 1);
  r.menu->tick(r.at(300ms));
  assert(r.menu->focus() == 1);  // inside the 400 ms delay
  r.menu->tick(r.at(421ms));
  assert(r.menu->focus() == 2);
  r.menu->tick(r.at(510ms));
  assert(r.menu->focus() == 3);  // then every 80 ms
}

// The host drops the OS key repeat, so a held arrow key repeats in the menu
// with the stick's timing, stops on release, and does not survive closing.
void test_held_arrow_key_repeats() {
  Rig r;
  r.menu->open(r.at(0ms));
  assert(r.menu->handle_key(kKeyDown, true, r.at(10ms)));  // first step at once
  assert(r.menu->focus() == 1);
  r.menu->tick(r.at(300ms));
  assert(r.menu->focus() == 1);  // inside the 400 ms delay
  r.menu->tick(r.at(411ms));
  assert(r.menu->focus() == 2);
  r.menu->tick(r.at(500ms));
  assert(r.menu->focus() == 3);  // then every 80 ms
  assert(r.menu->handle_key(kKeyDown, false, r.at(520ms)));
  r.menu->tick(r.at(2000ms));
  assert(r.menu->focus() == 3);  // released: no more steps
  // Tab steps once and never repeats.
  const auto after_tab = (3u + 1u) % r.menu->model().rows.size();
  r.menu->handle_key(kKeyTab, true, r.at(2010ms));
  assert(r.menu->focus() == after_tab);
  r.menu->tick(r.at(3000ms));
  assert(r.menu->focus() == after_tab);
  // Held through a close: the release reaches a closed menu, and reopening
  // does not resume the repeat.
  r.menu->handle_key(kKeyUp, true, r.at(3010ms));
  r.menu->close(r.at(3020ms));
  assert(!r.menu->handle_key(kKeyUp, false, r.at(3030ms)));
  r.menu->open(r.at(3400ms));
  r.menu->tick(r.at(5000ms));
  assert(r.menu->focus() == 0);
}

void test_mouse_wheel_scrolls_the_list() {
  Rig r;
  r.menu->handle_mouse_wheel(-1.0f, r.at(0ms));  // closed: nothing
  r.menu->open(r.at(10ms));
  r.menu->handle_mouse_wheel(-1.0f, r.at(20ms));
  assert(r.menu->focus() == 1);
  r.menu->handle_mouse_wheel(-2.0f, r.at(30ms));
  assert(r.menu->focus() == 3);
  r.menu->handle_mouse_wheel(1.0f, r.at(40ms));
  assert(r.menu->focus() == 2);
  // Smooth scrolling: fractions add up to whole notches.
  r.menu->handle_mouse_wheel(0.4f, r.at(50ms));
  r.menu->handle_mouse_wheel(0.4f, r.at(60ms));
  assert(r.menu->focus() == 2);
  r.menu->handle_mouse_wheel(0.4f, r.at(70ms));
  assert(r.menu->focus() == 1);
  // A huge or invalid value is bounded and harmless.
  r.menu->handle_mouse_wheel(1e30f, r.at(80ms));
  r.menu->handle_mouse_wheel(std::numeric_limits<float>::quiet_NaN(), r.at(90ms));
  assert(r.menu->is_open() && r.menu->focus() < r.menu->model().rows.size());
}

void test_overlay_page_request() {
  Rig r;
  assert(r.actions.request_overlay_page("graphics") == core::InvokeResult::Ok);
  const auto page = r.actions.take_overlay_request();
  assert(page && *page == "graphics");
  r.menu->open_page(*page, r.at(0ms));
  assert(r.menu->page() == "graphics");
  assert(!r.actions.take_overlay_request());
}

void test_toasts_expire_and_hud_lines() {
  Rig r;
  r.menu->post_toast("Screenshot saved", r.at(0ms));
  assert(r.menu->model().toasts.size() == 1);
  r.menu->set_hud_lines({"FPS 60"});
  assert(r.menu->model().hud_lines.size() == 1);
  r.menu->tick(r.at(5s));
  assert(r.menu->model().toasts.empty());
  const auto lines = perf_hud_lines(2, xenon::gpu::perf::WindowSummary{}, r.strings);
  assert(lines.size() == 5 && perf_hud_lines(0, {}, r.strings).empty());
}

}  // namespace

int main() {
  test_guide_edge_opens_and_closes();
  test_rearm_debounce_is_250ms();
  test_chord_needs_1500ms();
  test_hotkey_and_disabled_hotkey();
  test_back_and_pages();
  test_quit_confirm_focus_on_cancel();
  test_confirmed_quit_from_the_game_skips_the_dialog();
  test_quit_waits_for_a_save();
  test_module_items_on_game_page_sorted_by_order();
  test_builtin_items_and_not_available_entries();
  test_stick_navigation_repeats();
  test_held_arrow_key_repeats();
  test_mouse_wheel_scrolls_the_list();
  test_overlay_page_request();
  test_toasts_expire_and_hud_lines();
  return 0;
}

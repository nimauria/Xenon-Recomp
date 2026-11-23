#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "menu/ui_builder.hpp"
#include "menu/ui_text.hpp"

using namespace xenon::runtime_host::menu;

namespace {

UiModel sample_model() {
  UiModel m;
  m.panel_visible = true;
  m.title = "Xenon Guide";
  m.subtitle = "Home";
  m.rows = {
      {"Resume game", "", UiRowKind::Command, true, 0.0f},
      {"Volume", "80", UiRowKind::Range, true, 0.8f},
      {"Take screenshot", "", UiRowKind::Command, true, 0.0f},
      {"Performance overlay with a deliberately long label that cannot fit in the box",
       "Compact", UiRowKind::Choice, true, 0.0f},
      {"Upscaler", "Not available yet", UiRowKind::Choice, false, 0.0f},
      {"Quit game", "", UiRowKind::Command, true, 0.0f},
  };
  m.focus = 3;
  m.hints = {"Select", "Back"};
  m.hint_buttons = {"A", "B"};
  m.toasts = {"Screenshot saved: C:/screens/shot.png"};
  m.hud_lines = {"FPS 59.9", "Frame ms 16.6 / 17.1"};
  return m;
}

bool same(const xenon::gpu::OverlayFrame& a, const xenon::gpu::OverlayFrame& b) {
  return a.width == b.width && a.height == b.height && a.indices == b.indices &&
         a.vertices.size() == b.vertices.size() &&
         std::memcmp(a.vertices.data(), b.vertices.data(),
                     a.vertices.size() * sizeof(xenon::gpu::OverlayVertex)) == 0;
}

void test_layout_is_deterministic() {
  const auto fonts = FontSet::create(ui_text_pixels(720));
  const auto a = build_ui(sample_model(), 1280, 720, *fonts, 1);
  const auto b = build_ui(sample_model(), 1280, 720, *fonts, 2);
  assert(same(*a.frame, *b.frame));
  assert(!a.frame->vertices.empty() && a.frame->indices.size() % 6 == 0);
  // A different size is a different layout.
  const auto fonts_4k = FontSet::create(ui_text_pixels(2160));
  const auto c = build_ui(sample_model(), 3840, 2160, *fonts_4k, 3);
  assert(!same(*a.frame, *c.frame));
  // Same font object for the same size: the atlas is built once.
  assert(FontSet::create(ui_text_pixels(720)).get() == fonts.get());
}

void check_fits(std::uint32_t width, std::uint32_t height) {
  const auto fonts = FontSet::create(ui_text_pixels(height));
  const auto model = sample_model();
  const auto build = build_ui(model, width, height, *fonts, 1);
  const auto& layout = build.layout;
  assert(layout.panel.w > 0 && layout.panel.right() <= static_cast<float>(width));
  assert(!layout.rows.empty());
  for (const auto& row : layout.rows) {
    // Text stays inside its row box, label and value never overlap.
    assert(row.box.x >= 0 && row.box.right() <= static_cast<float>(width));
    assert(row.box.bottom() <= static_cast<float>(height));
    assert(row.label_right <= row.value_left);
    assert(row.label_right <= row.box.right());
    assert(row.value_left >= row.box.x);
  }
  // Every vertex lies inside the layout extent (nothing drawn off screen).
  for (const auto& v : build.frame->vertices) {
    assert(v.x >= 0.0f && v.x <= static_cast<float>(width) + 0.5f);
    assert(v.y >= 0.0f && v.y <= static_cast<float>(height) + 0.5f);
  }
  // The atlas carries every glyph quad's texels.
  const auto& atlas = *build.frame->atlas;
  for (const auto& v : build.frame->vertices) {
    if (v.u < 0.0f) continue;
    assert(v.u <= static_cast<float>(atlas.width) && v.v <= static_cast<float>(atlas.height));
  }
}

void test_text_fits_at_720p_and_4k() {
  check_fits(1280, 720);
  check_fits(3840, 2160);
  check_fits(1920, 1080);
}

void test_scrolling_keeps_focus_visible() {
  UiModel m = sample_model();
  for (int i = 0; i < 60; ++i) m.rows.push_back({"Row " + std::to_string(i), "", UiRowKind::Command, true, 0.0f});
  m.focus = m.rows.size() - 1;
  const auto fonts = FontSet::create(ui_text_pixels(720));
  const auto build = build_ui(m, 1280, 720, *fonts, 1);
  assert(build.layout.first_row > 0);
  assert(m.focus >= build.layout.first_row &&
         m.focus < build.layout.first_row + build.layout.rows.size());
}

void test_missing_translation_falls_back_to_english() {
  Strings strings;
  assert(strings.get("menu.quit") == "Quit game");
  assert(strings.merge_json(R"({"menu.quit": "Beenden", "extra.only": "x"})"));
  assert(strings.get("menu.quit") == "Beenden");
  // A key the language does not define: English, then the caller's fallback.
  assert(strings.get("menu.resume") == "Resume game");
  assert(strings.get("no.such.key", "fallback text") == "fallback text");
  assert(!strings.has("no.such.key"));
  assert(strings.format("menu.quit.body", "", {{"game", "Ace Combat 6"}}) ==
         "Quit Ace Combat 6? Unsaved progress will be lost.");
  std::string error;
  assert(!strings.merge_json("{not json", &error) && !error.empty());
}

void test_non_latin_text_gets_glyphs() {
  Strings strings;
  // UTF-8 as byte escapes, so the source's own encoding does not matter.
  const std::string cyrillic = "\xD0\x92\xD1\x8B\xD1\x85\xD0\xBE\xD0\xB4";  // U+0412 ...
  const std::string greek = "\xCE\xA3\xCF\x85\xCE\xBD";                      // U+03A3 ...
  assert(strings.merge_json("{\"menu.quit\": \"" + cyrillic + "\", \"menu.resume\": \"" + greek + "\"}"));
  const auto fonts = FontSet::create(24, strings.all_text());
  assert(fonts->text_width(FontFace::Normal, cyrillic) > 0.0f);
  assert(fonts->glyph(FontFace::Normal, char32_t{0x412}).width > 0.0f);
  assert(fonts->glyph(FontFace::Normal, char32_t{0x3A3}).width > 0.0f);
}

void test_text_helpers() {
  const auto fonts = FontSet::create(24);
  const std::string text = "A fairly long line of menu text that needs shortening";
  const float limit = fonts->text_width(FontFace::Normal, text) * 0.4f;
  const auto fitted = fonts->fit(FontFace::Normal, text, limit);
  assert(fonts->text_width(FontFace::Normal, fitted) <= limit);
  assert(fitted.size() < text.size());
  assert(fonts->fit(FontFace::Normal, "short", 1000.0f) == "short");
  for (const auto& line : fonts->wrap(FontFace::Normal, text + " " + text, 300.0f)) {
    assert(fonts->text_width(FontFace::Normal, line) <= 300.0f);
  }
  const auto cps = decode_utf8("a\xC3\xA9\xE2\x82\xAC");  // a, e-acute, euro
  assert(cps.size() == 3 && cps[1] == 0xE9 && cps[2] == 0x20AC);
  assert(decode_utf8("\xFF")[0] == 0xFFFD);
}

void test_dialog_layout() {
  UiModel m;
  m.dialog = UiDialog{"Quit game", "Quit Ace Combat 6? Unsaved progress will be lost.",
                      {{"Cancel"}, {"Quit"}}, 0};
  for (const auto& [w, h] : {std::pair{1280u, 720u}, std::pair{3840u, 2160u}}) {
    const auto fonts = FontSet::create(ui_text_pixels(h));
    const auto build = build_ui(m, w, h, *fonts, 1);
    const auto& box = build.layout.dialog_box;
    assert(box.w > 0 && box.x >= 0 && box.right() <= static_cast<float>(w));
    assert(box.y >= 0 && box.bottom() <= static_cast<float>(h));
    assert(build.layout.dialog_buttons.size() == 2);
    for (const auto& b : build.layout.dialog_buttons) {
      assert(b.x >= box.x && b.right() <= box.right() && b.bottom() <= box.bottom());
    }
  }
}

}  // namespace

int main() {
  test_layout_is_deterministic();
  test_text_fits_at_720p_and_4k();
  test_scrolling_keeps_focus_visible();
  test_missing_translation_falls_back_to_english();
  test_non_latin_text_gets_glyphs();
  test_text_helpers();
  test_dialog_layout();
  return 0;
}

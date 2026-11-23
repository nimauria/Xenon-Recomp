#include "menu/ui_builder.hpp"

#include <algorithm>
#include <cmath>

namespace xenon::runtime_host::menu {
namespace {

struct Color {
  std::uint8_t r{}, g{}, b{}, a{255};
};

constexpr Color kDim{0, 0, 0, 140};
constexpr Color kPanel{20, 23, 20, 240};
constexpr Color kAccent{155, 240, 11, 255};     // Guide green
constexpr Color kFocus{16, 124, 16, 255};       // Xbox green
constexpr Color kText{240, 242, 240, 255};
constexpr Color kTextDim{150, 156, 150, 255};
constexpr Color kTextOff{105, 110, 105, 255};
constexpr Color kRowRule{46, 52, 46, 255};
constexpr Color kDialog{28, 31, 28, 252};
constexpr Color kButton{58, 64, 58, 255};
constexpr Color kToast{18, 20, 18, 235};
constexpr Color kTrack{70, 76, 70, 255};

std::uint32_t pack(Color c) { return gpu::overlay_premultiplied(c.r, c.g, c.b, c.a); }

float rnd(float v) { return std::floor(v + 0.5f); }

class Painter {
 public:
  Painter(gpu::OverlayFrame& frame, const FontSet& fonts) : frame_(frame), fonts_(fonts) {}

  void rect(const UiRect& r, Color c) {
    if (r.w <= 0.0f || r.h <= 0.0f || c.a == 0) return;
    quad(r.x, r.y, r.right(), r.bottom(), -1.0f, -1.0f, 0.0f, 0.0f, pack(c));
  }

  // Draws `text` with its baseline at `baseline`; returns the pen's end x.
  float text(FontFace face, float x, float baseline, std::string_view text, Color c) {
    const auto color = pack(c);
    float pen = x;
    for (const auto cp : decode_utf8(text)) {
      const auto& g = fonts_.glyph(face, cp);
      if (g.width > 0.0f && g.height > 0.0f) {
        const float x0 = rnd(pen + g.xoff);
        const float y0 = rnd(baseline + g.yoff);
        quad(x0, y0, x0 + g.width, y0 + g.height, g.u, g.v, g.u + g.width, g.v + g.height, color);
      }
      pen += g.advance;
    }
    return pen;
  }

 private:
  void quad(float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1,
            std::uint32_t color) {
    const auto base = static_cast<std::uint32_t>(frame_.vertices.size());
    frame_.vertices.push_back({x0, y0, u0, v0, color});
    frame_.vertices.push_back({x1, y0, u1, v0, color});
    frame_.vertices.push_back({x1, y1, u1, v1, color});
    frame_.vertices.push_back({x0, y1, u0, v1, color});
    for (const auto i : {0u, 1u, 2u, 0u, 2u, 3u}) frame_.indices.push_back(base + i);
  }

  gpu::OverlayFrame& frame_;
  const FontSet& fonts_;
};

Color button_color(const std::string& letter) {
  if (letter == "A") return {16, 168, 16, 255};
  if (letter == "B") return {200, 36, 36, 255};
  if (letter == "X") return {40, 100, 200, 255};
  if (letter == "Y") return {214, 170, 20, 255};
  return {90, 96, 90, 255};
}

}  // namespace

int ui_text_pixels(std::uint32_t height) noexcept {
  return std::clamp(static_cast<int>(std::lround(static_cast<double>(height) / 36.0)), 16, 64);
}

UiBuild build_ui(const UiModel& model, std::uint32_t width, std::uint32_t height,
                 const FontSet& fonts, std::uint64_t revision) {
  UiBuild build{};
  build.frame = std::make_shared<gpu::OverlayFrame>();
  auto& frame = *build.frame;
  frame.width = width;
  frame.height = height;
  frame.revision = revision;
  frame.atlas = fonts.atlas();
  Painter paint(frame, fonts);

  const float W = static_cast<float>(width);
  const float H = static_cast<float>(height);
  const float px = static_cast<float>(ui_text_pixels(height));
  const float pad = rnd(px);

  if (model.panel_visible || model.dialog) paint.rect({0, 0, W, H}, kDim);

  if (model.panel_visible) {
    const float panel_w = rnd(std::clamp(W * 0.34f, px * 20.0f, W));
    UiRect panel{0, 0, panel_w, H};
    build.layout.panel = panel;
    paint.rect(panel, kPanel);
    const float accent_h = std::max(3.0f, rnd(px * 0.2f));
    paint.rect({0, 0, panel_w, accent_h}, kAccent);

    const float text_x = pad * 1.5f;
    float y = accent_h + pad;
    const float title_base = y + fonts.ascent(FontFace::Large);
    paint.text(FontFace::Large, text_x, title_base,
               fonts.fit(FontFace::Large, model.title, panel_w - text_x * 2.0f), kText);
    y += fonts.line_height(FontFace::Large);
    if (!model.subtitle.empty()) {
      paint.text(FontFace::Small, text_x, y + fonts.ascent(FontFace::Small),
                 fonts.fit(FontFace::Small, model.subtitle, panel_w - text_x * 2.0f), kAccent);
      y += fonts.line_height(FontFace::Small);
    }
    y = rnd(y + pad);
    paint.rect({text_x, y - rnd(pad * 0.5f), panel_w - text_x * 2.0f, 1.0f}, kRowRule);

    const float footer_h = rnd(px * 2.6f);
    const float row_h = rnd(px * 2.1f);
    const float rows_top = y;
    const auto visible = static_cast<std::size_t>(
        std::max(1.0f, std::floor((H - footer_h - rows_top) / row_h)));
    std::size_t first = 0;
    if (model.focus >= visible) first = model.focus - visible + 1;
    first = std::min(first, model.rows.empty() ? 0u : model.rows.size() - 1);
    build.layout.first_row = first;

    for (std::size_t i = first; i < model.rows.size() && i - first < visible; ++i) {
      const auto& row = model.rows[i];
      const float row_y = rows_top + static_cast<float>(i - first) * row_h;
      const bool focused = i == model.focus;
      UiRowLayout layout{};
      layout.box = {0, row_y, panel_w, row_h};
      if (focused) {
        paint.rect(layout.box, kFocus);
        paint.rect({0, row_y, std::max(3.0f, rnd(px * 0.25f)), row_h}, kAccent);
      }
      const Color label_color = !row.enabled ? kTextOff : kText;
      const float baseline = row_y + rnd((row_h - fonts.line_height(FontFace::Normal)) * 0.5f) +
                             fonts.ascent(FontFace::Normal);
      const float right_edge = panel_w - text_x;
      float value_left = right_edge;
      if (!row.value.empty()) {
        const auto value = fonts.fit(FontFace::Normal, row.value, (panel_w - text_x * 2.0f) * 0.42f);
        const float value_w = fonts.text_width(FontFace::Normal, value);
        value_left = right_edge - value_w;
        paint.text(FontFace::Normal, value_left, baseline, value,
                   !row.enabled ? kTextOff : (focused ? kText : kTextDim));
      }
      float label_limit = value_left - px * 0.6f;
      if (row.kind == UiRowKind::Range) {
        const float bar_w = rnd(px * 5.0f);
        const float bar_h = std::max(4.0f, rnd(px * 0.3f));
        const float bar_x = value_left - px * 0.6f - bar_w;
        const float bar_y = row_y + rnd((row_h - bar_h) * 0.5f);
        paint.rect({bar_x, bar_y, bar_w, bar_h}, kTrack);
        paint.rect({bar_x, bar_y, rnd(bar_w * std::clamp(row.fraction, 0.0f, 1.0f)), bar_h},
                   focused ? kText : kAccent);
        label_limit = bar_x - px * 0.6f;
      }
      const auto label = fonts.fit(FontFace::Normal, row.label, label_limit - text_x);
      paint.text(FontFace::Normal, text_x, baseline, label, label_color);
      layout.label_right = text_x + fonts.text_width(FontFace::Normal, label);
      layout.value_left = value_left;
      build.layout.rows.push_back(layout);
    }

    // Footer: the button hints.
    const float footer_y = H - footer_h;
    paint.rect({text_x, footer_y, panel_w - text_x * 2.0f, 1.0f}, kRowRule);
    float hx = text_x;
    const float glyph = rnd(px * 1.3f);
    for (std::size_t i = 0; i < model.hints.size(); ++i) {
      const std::string letter = i < model.hint_buttons.size() ? model.hint_buttons[i] : "";
      const float gy = footer_y + rnd((footer_h - glyph) * 0.5f);
      paint.rect({hx, gy, glyph, glyph}, button_color(letter));
      const float lw = fonts.text_width(FontFace::Small, letter);
      paint.text(FontFace::Small, hx + rnd((glyph - lw) * 0.5f),
                 gy + rnd((glyph - fonts.line_height(FontFace::Small)) * 0.5f) +
                     fonts.ascent(FontFace::Small),
                 letter, kText);
      hx += glyph + px * 0.4f;
      const auto hint = fonts.fit(FontFace::Small, model.hints[i], panel_w - hx - text_x);
      const float end = paint.text(FontFace::Small,
                                   hx, gy + rnd((glyph - fonts.line_height(FontFace::Small)) * 0.5f) +
                                           fonts.ascent(FontFace::Small),
                                   hint, kTextDim);
      hx = end + px * 1.2f;
    }
  }

  if (model.dialog) {
    const auto& d = *model.dialog;
    const float dw = rnd(std::clamp(W * 0.5f, px * 26.0f, std::max(px * 12.0f, W - pad * 2.0f)));
    const float inner = dw - pad * 2.0f;
    const auto lines = fonts.wrap(FontFace::Normal, d.body, inner);
    const float button_h = rnd(px * 2.2f);
    const float accent_h = std::max(3.0f, rnd(px * 0.2f));
    const float dh = accent_h + pad + fonts.line_height(FontFace::Large) + pad * 0.5f +
                     fonts.line_height(FontFace::Normal) * static_cast<float>(lines.size()) +
                     pad + button_h + pad;
    UiRect box{rnd((W - dw) * 0.5f), rnd((H - dh) * 0.5f), dw, rnd(dh)};
    build.layout.dialog_box = box;
    paint.rect(box, kDialog);
    paint.rect({box.x, box.y, box.w, accent_h}, kAccent);
    float y = box.y + accent_h + pad;
    paint.text(FontFace::Large, box.x + pad, y + fonts.ascent(FontFace::Large),
               fonts.fit(FontFace::Large, d.title, inner), kText);
    y += fonts.line_height(FontFace::Large) + pad * 0.5f;
    for (const auto& line : lines) {
      paint.text(FontFace::Normal, box.x + pad, y + fonts.ascent(FontFace::Normal), line, kTextDim);
      y += fonts.line_height(FontFace::Normal);
    }
    y = rnd(y + pad);
    if (!d.buttons.empty()) {
      const float gap = rnd(px * 0.6f);
      const float count = static_cast<float>(d.buttons.size());
      const float bw = rnd((inner - gap * (count - 1.0f)) / count);
      for (std::size_t i = 0; i < d.buttons.size(); ++i) {
        UiRect b{box.x + pad + static_cast<float>(i) * (bw + gap), y, bw, button_h};
        build.layout.dialog_buttons.push_back(b);
        const bool focused = i == d.focused;
        paint.rect(b, focused ? kFocus : kButton);
        if (focused) paint.rect({b.x, b.bottom() - std::max(3.0f, rnd(px * 0.15f)), b.w,
                                 std::max(3.0f, rnd(px * 0.15f))}, kAccent);
        const auto label = fonts.fit(FontFace::Normal, d.buttons[i].label, bw - px);
        const float lw = fonts.text_width(FontFace::Normal, label);
        paint.text(FontFace::Normal, b.x + rnd((bw - lw) * 0.5f),
                   b.y + rnd((button_h - fonts.line_height(FontFace::Normal)) * 0.5f) +
                       fonts.ascent(FontFace::Normal),
                   label, kText);
      }
    }
  }

  if (!model.hud_lines.empty()) {
    const float line = fonts.line_height(FontFace::Small);
    float widest = 0.0f;
    std::vector<std::string> fitted;
    for (const auto& l : model.hud_lines) {
      fitted.push_back(fonts.fit(FontFace::Small, l, W * 0.4f));
      widest = std::max(widest, fonts.text_width(FontFace::Small, fitted.back()));
    }
    const float bw = widest + pad;
    const float bh = line * static_cast<float>(fitted.size()) + pad * 0.6f;
    UiRect box{W - bw - pad * 0.5f, pad * 0.5f, bw, bh};
    paint.rect(box, kToast);
    float y = box.y + pad * 0.3f;
    for (const auto& l : fitted) {
      paint.text(FontFace::Small, box.x + pad * 0.5f, y + fonts.ascent(FontFace::Small), l, kText);
      y += line;
    }
  }

  float toast_bottom = H - pad;
  for (auto it = model.toasts.rbegin(); it != model.toasts.rend(); ++it) {
    const auto text = fonts.fit(FontFace::Normal, *it, W * 0.6f);
    const float tw = fonts.text_width(FontFace::Normal, text);
    const float bh = rnd(fonts.line_height(FontFace::Normal) + pad * 0.8f);
    UiRect box{W - tw - pad * 2.0f - pad, toast_bottom - bh, tw + pad * 2.0f, bh};
    paint.rect(box, kToast);
    paint.rect({box.x, box.y, std::max(3.0f, rnd(px * 0.2f)), box.h}, kAccent);
    paint.text(FontFace::Normal, box.x + pad, box.y + rnd(pad * 0.4f) + fonts.ascent(FontFace::Normal),
               text, kText);
    toast_bottom = box.y - rnd(pad * 0.4f);
  }
  return build;
}

}  // namespace xenon::runtime_host::menu

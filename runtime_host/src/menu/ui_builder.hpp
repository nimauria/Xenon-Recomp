#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "menu/ui_text.hpp"
#include "xenon/gpu/overlay.hpp"

namespace xenon::runtime_host::menu {

struct UiRect {
  float x{};
  float y{};
  float w{};
  float h{};
  [[nodiscard]] float right() const noexcept { return x + w; }
  [[nodiscard]] float bottom() const noexcept { return y + h; }
  [[nodiscard]] bool contains(float px, float py) const noexcept {
    return px >= x && px < right() && py >= y && py < bottom();
  }
};

enum class UiRowKind : std::uint8_t { Command, Toggle, Range, Choice, Info };

struct UiRow {
  std::string label{};
  std::string value{};     // right-aligned value text (toggle state, choice, number)
  UiRowKind kind{UiRowKind::Command};
  bool enabled{true};      // false: shown dimmed, focusable but not invokable
  float fraction{};        // Range: 0..1
};

struct UiButton {
  std::string label{};
};

struct UiDialog {
  std::string title{};
  std::string body{};
  std::vector<UiButton> buttons{};
  std::size_t focused{};
};

// Everything the overlay shows, as plain data; the builder turns it into
// geometry. No state of its own, so the same model and size give the same
// vertices.
struct UiModel {
  bool panel_visible{};            // the blade and the dim behind it
  std::string title{};
  std::string subtitle{};          // page name
  std::vector<UiRow> rows{};
  std::size_t focus{};             // focused row
  std::vector<std::string> hints{};  // "Select", "Back": drawn with their button glyphs
  std::vector<std::string> hint_buttons{};  // "A", "B": parallel to hints
  std::optional<UiDialog> dialog{};
  std::vector<std::string> toasts{};
  std::vector<std::string> hud_lines{};  // performance overlay, top right
};

struct UiRowLayout {
  UiRect box{};
  float label_right{};  // right edge of the drawn label text
  float value_left{};   // left edge of the drawn value text (== box right when none)
};

struct UiLayout {
  UiRect panel{};
  std::vector<UiRowLayout> rows{};  // visible rows only
  std::size_t first_row{};          // model row index of rows[0]
  UiRect dialog_box{};
  std::vector<UiRect> dialog_buttons{};
};

struct UiBuild {
  std::shared_ptr<gpu::OverlayFrame> frame{};
  UiLayout layout{};
};

// Pure function of (model, size, fonts, revision).
[[nodiscard]] UiBuild build_ui(const UiModel& model, std::uint32_t width, std::uint32_t height,
                               const FontSet& fonts, std::uint64_t revision);
// The body text size for an output height (so layout and font agree).
[[nodiscard]] int ui_text_pixels(std::uint32_t height) noexcept;

}  // namespace xenon::runtime_host::menu

#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "xenon/gpu/overlay.hpp"

namespace xenon::runtime_host::menu {

// Decodes UTF-8; malformed bytes become U+FFFD.
[[nodiscard]] std::vector<char32_t> decode_utf8(std::string_view text);

// One rasterised glyph in the atlas. Offsets are in output pixels from the pen
// position on the baseline; (u, v) is the bitmap's top-left texel.
struct GlyphInfo {
  float xoff{};
  float yoff{};  // from the baseline to the bitmap's top (negative: above)
  float width{};
  float height{};
  float u{};
  float v{};
  float advance{};
};

enum class FontFace : std::uint8_t { Small, Normal, Large };

// The built-in font (Roboto Medium, Apache-2.0, embedded) rasterised once at
// three sizes into one coverage atlas with stb_truetype. The glyph set is a
// fixed Latin/Greek/Cyrillic core plus every code point of the extra text a
// caller supplies (translated strings), so a language never shows blanks.
class FontSet {
 public:
  // `normal_px` is the body text height in pixels; small and large derive
  // from it. Cached per (size, extra glyph set): same arguments, same object.
  [[nodiscard]] static std::shared_ptr<const FontSet> create(int normal_px,
                                                             std::string_view extra_text = {});

  [[nodiscard]] int pixel_height(FontFace face) const noexcept;
  [[nodiscard]] float line_height(FontFace face) const noexcept;
  [[nodiscard]] float ascent(FontFace face) const noexcept;
  [[nodiscard]] const GlyphInfo& glyph(FontFace face, char32_t code_point) const;
  [[nodiscard]] float text_width(FontFace face, std::string_view utf8) const;
  // `text` shortened with an ellipsis until it is at most `max_width` wide.
  [[nodiscard]] std::string fit(FontFace face, std::string_view utf8, float max_width) const;
  // Lines of `text` wrapped at `max_width` (words never split unless one alone
  // is wider).
  [[nodiscard]] std::vector<std::string> wrap(FontFace face, std::string_view utf8,
                                              float max_width) const;
  [[nodiscard]] std::shared_ptr<const gpu::OverlayAtlas> atlas() const { return atlas_; }

 private:
  struct Face {
    int pixels{};
    float ascent{};
    float line{};
    std::unordered_map<char32_t, GlyphInfo> glyphs{};
  };
  [[nodiscard]] const Face& face(FontFace which) const noexcept {
    return faces_[static_cast<std::size_t>(which)];
  }
  Face faces_[3]{};
  std::shared_ptr<const gpu::OverlayAtlas> atlas_{};
  friend struct FontSetBuilder;
};

// Translatable strings: a key to UTF-8 text, English built in, other
// languages merged over it from JSON ({"key": "text"}). A missing key falls
// back to English, then to the caller's fallback.
class Strings {
 public:
  Strings();  // English, built in
  // Merges a language file over the current set. False (with `error`) for
  // malformed JSON.
  [[nodiscard]] bool merge_json(std::string_view json, std::string* error = nullptr);
  [[nodiscard]] bool has(std::string_view key) const;
  [[nodiscard]] std::string get(std::string_view key, std::string_view fallback = {}) const;
  // get() with "{name}" placeholders replaced.
  [[nodiscard]] std::string format(
      std::string_view key, std::string_view fallback,
      std::initializer_list<std::pair<std::string_view, std::string>> values) const;
  // Every distinct character of every string, for FontSet::create().
  [[nodiscard]] std::string all_text() const;

 private:
  std::map<std::string, std::string, std::less<>> english_{};
  std::map<std::string, std::string, std::less<>> current_{};
};

}  // namespace xenon::runtime_host::menu

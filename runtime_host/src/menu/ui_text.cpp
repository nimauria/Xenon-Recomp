#include "menu/ui_text.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <set>

#include "xenon/core/json.hpp"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wcast-qual"
#endif
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

// Generated at build time from third_party/fonts/roboto and
// runtime_host/data/strings/en.json (see runtime_host/CMakeLists.txt).
extern const unsigned char kXenonMenuFontData[];
extern const std::size_t kXenonMenuFontSize;
extern const char* const kXenonMenuEnglishJson;

namespace xenon::runtime_host::menu {

std::vector<char32_t> decode_utf8(std::string_view text) {
  std::vector<char32_t> out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size();) {
    const auto b = static_cast<unsigned char>(text[i]);
    char32_t cp = 0xFFFD;
    std::size_t len = 1;
    if (b < 0x80) {
      cp = b;
    } else if ((b & 0xE0) == 0xC0 && i + 1 < text.size()) {
      const auto c1 = static_cast<unsigned char>(text[i + 1]);
      if ((c1 & 0xC0) == 0x80) {
        cp = ((b & 0x1Fu) << 6) | (c1 & 0x3Fu);
        len = 2;
        if (cp < 0x80) cp = 0xFFFD;
      }
    } else if ((b & 0xF0) == 0xE0 && i + 2 < text.size()) {
      const auto c1 = static_cast<unsigned char>(text[i + 1]);
      const auto c2 = static_cast<unsigned char>(text[i + 2]);
      if ((c1 & 0xC0) == 0x80 && (c2 & 0xC0) == 0x80) {
        cp = ((b & 0x0Fu) << 12) | ((c1 & 0x3Fu) << 6) | (c2 & 0x3Fu);
        len = 3;
        if (cp < 0x800) cp = 0xFFFD;
      }
    } else if ((b & 0xF8) == 0xF0 && i + 3 < text.size()) {
      const auto c1 = static_cast<unsigned char>(text[i + 1]);
      const auto c2 = static_cast<unsigned char>(text[i + 2]);
      const auto c3 = static_cast<unsigned char>(text[i + 3]);
      if ((c1 & 0xC0) == 0x80 && (c2 & 0xC0) == 0x80 && (c3 & 0xC0) == 0x80) {
        cp = ((b & 0x07u) << 18) | ((c1 & 0x3Fu) << 12) | ((c2 & 0x3Fu) << 6) | (c3 & 0x3Fu);
        len = 4;
        if (cp < 0x10000 || cp > 0x10FFFF) cp = 0xFFFD;
      }
    }
    out.push_back(cp);
    i += len;
  }
  return out;
}

namespace {

void append_utf8(std::string& out, char32_t cp) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

// The glyphs every build carries: ASCII, Latin-1, Latin Extended-A, Greek and
// Cyrillic basics, general punctuation the strings use.
std::set<char32_t> core_code_points() {
  std::set<char32_t> cps;
  const std::pair<char32_t, char32_t> ranges[] = {
      {0x20, 0x7E},   {0xA0, 0xFF},   {0x100, 0x17F}, {0x391, 0x3C9},
      {0x401, 0x401}, {0x410, 0x44F}, {0x451, 0x451}, {0x2013, 0x2014},
      {0x2018, 0x201D}, {0x2022, 0x2022}, {0x2026, 0x2026}, {0xFFFD, 0xFFFD}};
  for (const auto& [lo, hi] : ranges)
    for (auto c = lo; c <= hi; ++c) cps.insert(c);
  return cps;
}

std::mutex g_cache_mutex;
std::map<std::pair<int, std::string>, std::weak_ptr<const FontSet>> g_cache;
std::atomic<std::uint64_t> g_atlas_revision{1};

}  // namespace

struct FontSetBuilder {
  static std::shared_ptr<FontSet> build(int normal_px, const std::set<char32_t>& cps) {
    auto set = std::make_shared<FontSet>();
    stbtt_fontinfo info{};
    if (!stbtt_InitFont(&info, kXenonMenuFontData, stbtt_GetFontOffsetForIndex(kXenonMenuFontData, 0))) {
      return set;  // unreachable for the embedded font; glyph() then returns empty glyphs
    }
    const int sizes[3] = {std::max(10, static_cast<int>(std::lround(normal_px * 0.78))), normal_px,
                          std::max(normal_px + 2, static_cast<int>(std::lround(normal_px * 1.4)))};
    struct Bitmap {
      int face{};
      char32_t cp{};
      std::vector<std::uint8_t> pixels{};
      int w{};
      int h{};
      int x{};
      int y{};
    };
    std::vector<Bitmap> bitmaps;
    for (int f = 0; f < 3; ++f) {
      auto& face = set->faces_[f];
      face.pixels = sizes[f];
      const float scale = stbtt_ScaleForPixelHeight(&info, static_cast<float>(sizes[f]));
      int ascent = 0, descent = 0, gap = 0;
      stbtt_GetFontVMetrics(&info, &ascent, &descent, &gap);
      face.ascent = static_cast<float>(ascent) * scale;
      face.line = static_cast<float>(ascent - descent + gap) * scale;
      for (const auto cp : cps) {
        const int glyph_index = stbtt_FindGlyphIndex(&info, static_cast<int>(cp));
        if (glyph_index == 0 && cp != 0x20) continue;
        int advance = 0, lsb = 0;
        stbtt_GetGlyphHMetrics(&info, glyph_index, &advance, &lsb);
        GlyphInfo g{};
        g.advance = static_cast<float>(advance) * scale;
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        stbtt_GetGlyphBitmapBox(&info, glyph_index, scale, scale, &x0, &y0, &x1, &y1);
        const int w = x1 - x0;
        const int h = y1 - y0;
        if (w > 0 && h > 0) {
          Bitmap bitmap{};
          bitmap.face = f;
          bitmap.cp = cp;
          bitmap.w = w;
          bitmap.h = h;
          bitmap.pixels.assign(static_cast<std::size_t>(w) * h, 0);
          stbtt_MakeGlyphBitmap(&info, bitmap.pixels.data(), w, h, w, scale, scale, glyph_index);
          g.xoff = static_cast<float>(x0);
          g.yoff = static_cast<float>(y0);
          g.width = static_cast<float>(w);
          g.height = static_cast<float>(h);
          bitmaps.push_back(std::move(bitmap));
        }
        face.glyphs.emplace(cp, g);
      }
    }
    // Shelf packing, tallest first; 1 texel of padding keeps bilinear taps
    // from reaching a neighbour.
    std::stable_sort(bitmaps.begin(), bitmaps.end(),
                     [](const Bitmap& a, const Bitmap& b) { return a.h > b.h; });
    constexpr int kWidth = 1024;
    int x = 1, y = 1, shelf = 0;
    for (auto& b : bitmaps) {
      if (x + b.w + 1 > kWidth) {
        x = 1;
        y += shelf + 1;
        shelf = 0;
      }
      b.x = x;
      b.y = y;
      x += b.w + 1;
      shelf = std::max(shelf, b.h);
    }
    const int height = (y + shelf + 1 + 3) & ~3;
    auto atlas = std::make_shared<gpu::OverlayAtlas>();
    atlas->width = kWidth;
    atlas->height = static_cast<std::uint32_t>(std::max(height, 4));
    atlas->alpha.assign(static_cast<std::size_t>(atlas->width) * atlas->height, 0);
    for (const auto& b : bitmaps) {
      for (int row = 0; row < b.h; ++row) {
        std::memcpy(atlas->alpha.data() + static_cast<std::size_t>(b.y + row) * kWidth + b.x,
                    b.pixels.data() + static_cast<std::size_t>(row) * b.w,
                    static_cast<std::size_t>(b.w));
      }
      auto& g = set->faces_[b.face].glyphs[b.cp];
      g.u = static_cast<float>(b.x);
      g.v = static_cast<float>(b.y);
    }
    atlas->revision = g_atlas_revision.fetch_add(1);
    set->atlas_ = std::move(atlas);
    return set;
  }
};

std::shared_ptr<const FontSet> FontSet::create(int normal_px, std::string_view extra_text) {
  normal_px = std::clamp(normal_px, 12, 96);
  auto cps = core_code_points();
  std::string key;
  for (const auto cp : decode_utf8(extra_text)) {
    if (cp >= 0x20 && cps.insert(cp).second) append_utf8(key, cp);
  }
  // Order-independent key: the extra code points sorted.
  {
    auto sorted = decode_utf8(key);
    std::sort(sorted.begin(), sorted.end());
    key.clear();
    for (const auto cp : sorted) append_utf8(key, cp);
  }
  std::scoped_lock lock(g_cache_mutex);
  auto& slot = g_cache[{normal_px, key}];
  if (auto existing = slot.lock()) return existing;
  auto built = FontSetBuilder::build(normal_px, cps);
  slot = built;
  return built;
}

int FontSet::pixel_height(FontFace f) const noexcept { return face(f).pixels; }
float FontSet::line_height(FontFace f) const noexcept { return face(f).line; }
float FontSet::ascent(FontFace f) const noexcept { return face(f).ascent; }

const GlyphInfo& FontSet::glyph(FontFace f, char32_t cp) const {
  static const GlyphInfo kEmpty{};
  const auto& glyphs = face(f).glyphs;
  auto it = glyphs.find(cp);
  if (it == glyphs.end()) it = glyphs.find(U'?');
  return it == glyphs.end() ? kEmpty : it->second;
}

float FontSet::text_width(FontFace f, std::string_view utf8) const {
  float width = 0.0f;
  for (const auto cp : decode_utf8(utf8)) width += glyph(f, cp).advance;
  return width;
}

std::string FontSet::fit(FontFace f, std::string_view utf8, float max_width) const {
  if (text_width(f, utf8) <= max_width) return std::string(utf8);
  const auto cps = decode_utf8(utf8);
  const float ellipsis = glyph(f, 0x2026).advance;
  float width = ellipsis;
  std::string out;
  for (const auto cp : cps) {
    const float next = width + glyph(f, cp).advance;
    if (next > max_width) break;
    width = next;
    append_utf8(out, cp);
  }
  if (width > max_width) return {};  // not even the ellipsis fits
  append_utf8(out, 0x2026);
  return out;
}

std::vector<std::string> FontSet::wrap(FontFace f, std::string_view utf8, float max_width) const {
  std::vector<std::string> lines;
  std::string line;
  std::string word;
  const auto flush_word = [&] {
    if (word.empty()) return;
    const std::string candidate = line.empty() ? word : line + " " + word;
    if (line.empty() || text_width(f, candidate) <= max_width) {
      line = candidate;
    } else {
      lines.push_back(line);
      line = word;
    }
    // A single word wider than the line is cut to fit.
    while (text_width(f, line) > max_width && line.size() > 1) {
      const auto cut = fit(f, line, max_width);
      if (cut.empty()) break;
      lines.push_back(cut);
      line.clear();
      break;
    }
    word.clear();
  };
  for (const char c : utf8) {
    if (c == ' ') {
      flush_word();
    } else if (c == '\n') {
      flush_word();
      lines.push_back(line);
      line.clear();
    } else {
      word.push_back(c);
    }
  }
  flush_word();
  if (!line.empty() || lines.empty()) lines.push_back(line);
  return lines;
}

Strings::Strings() {
  core::JsonValue root;
  std::string error;
  if (core::JsonValue::parse(kXenonMenuEnglishJson, root, &error)) {
    if (const auto* object = root.as_object()) {
      for (const auto& [key, value] : *object) english_[key] = value.as_string();
    }
  }
  current_ = english_;
}

bool Strings::merge_json(std::string_view json, std::string* error) {
  core::JsonValue root;
  std::string parse_error;
  if (!core::JsonValue::parse(json, root, &parse_error) || !root.is_object()) {
    if (error) *error = parse_error.empty() ? "strings file is not a JSON object" : parse_error;
    return false;
  }
  for (const auto& [key, value] : *root.as_object()) {
    if (value.is_string()) current_[key] = value.as_string();
  }
  return true;
}

bool Strings::has(std::string_view key) const {
  return current_.find(key) != current_.end() || english_.find(key) != english_.end();
}

std::string Strings::get(std::string_view key, std::string_view fallback) const {
  if (const auto it = current_.find(key); it != current_.end()) return it->second;
  if (const auto it = english_.find(key); it != english_.end()) return it->second;
  return std::string(fallback);
}

std::string Strings::format(
    std::string_view key, std::string_view fallback,
    std::initializer_list<std::pair<std::string_view, std::string>> values) const {
  std::string text = get(key, fallback);
  for (const auto& [name, value] : values) {
    const std::string token = "{" + std::string(name) + "}";
    for (std::size_t at = text.find(token); at != std::string::npos; at = text.find(token, at + value.size())) {
      text.replace(at, token.size(), value);
    }
  }
  return text;
}

std::string Strings::all_text() const {
  std::string all;
  for (const auto& [key, value] : current_) all += value;
  return all;
}

}  // namespace xenon::runtime_host::menu

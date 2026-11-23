#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace xenon::gpu {

// A host overlay (the runtime menu, the performance HUD, toasts): 2D geometry
// in output pixels drawn as the last pass after scan-out. It never touches
// EDRAM, render-target ownership, resolves or guest memory, and it is drawn at
// the output resolution, so it is crisp at any window size.
//
// A vertex is a position in layout pixels, an atlas coordinate and a
// premultiplied sRGB RGBA8 colour (0xAABBGGRR in memory order r, g, b, a:
// `rgba` holds r in the low byte). u < 0 selects the solid colour; otherwise
// the colour is scaled by the atlas coverage at (u, v) in atlas texels.
struct OverlayVertex {
  float x{};
  float y{};
  float u{-1.0f};
  float v{-1.0f};
  std::uint32_t rgba{};
};
static_assert(sizeof(OverlayVertex) == 20);

// Single-channel glyph coverage. `revision` changes whenever the bytes do, so
// a backend uploads the atlas only when it changes.
struct OverlayAtlas {
  std::uint32_t width{};
  std::uint32_t height{};
  std::vector<std::uint8_t> alpha{};
  std::uint64_t revision{};
};

struct OverlayFrame {
  // The extent the vertex positions are laid out in; mapped onto the target.
  std::uint32_t width{};
  std::uint32_t height{};
  std::vector<OverlayVertex> vertices{};
  // Triangle list into `vertices`.
  std::vector<std::uint32_t> indices{};
  std::shared_ptr<const OverlayAtlas> atlas{};
  // Identifies this frame's content; 0 means "no overlay".
  std::uint64_t revision{};
};

// Packs a colour as OverlayVertex::rgba expects: premultiplied by `alpha`.
[[nodiscard]] constexpr std::uint32_t overlay_premultiplied(std::uint8_t r, std::uint8_t g,
                                                            std::uint8_t b, std::uint8_t a) noexcept {
  const auto scale = [a](std::uint8_t channel) {
    return static_cast<std::uint32_t>((static_cast<std::uint32_t>(channel) * a + 127u) / 255u);
  };
  return scale(r) | (scale(g) << 8u) | (scale(b) << 16u) | (static_cast<std::uint32_t>(a) << 24u);
}

}  // namespace xenon::gpu

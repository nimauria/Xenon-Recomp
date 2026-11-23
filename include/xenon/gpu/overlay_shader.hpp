#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "xenon/gpu/overlay.hpp"
#include "xenon/gpu/shader_translation.hpp"

namespace xenon::gpu {

// Root/push constants of the overlay shaders. Layout is shared with the HLSL
// in make_overlay_*_shader(); keep both in step.
struct OverlayConstants {
  std::uint32_t layout_width{};
  std::uint32_t layout_height{};
  std::uint32_t target_width{};
  std::uint32_t target_height{};
  std::uint32_t flags{};          // bit 0: the target is sRGB (re-encodes its output)
  std::uint32_t vertex_offset{};  // bytes into the packed data
  std::uint32_t atlas_offset{};
  std::uint32_t atlas_width{};
  std::uint32_t atlas_height{};
  std::uint32_t index_count{};
  std::uint32_t reserved0{};
  std::uint32_t reserved1{};
};
static_assert(sizeof(OverlayConstants) == 48);

inline constexpr std::uint32_t kOverlaySrgbTarget = 1u << 0u;

// One raw buffer the shaders read: the indices, then the vertices, then the
// atlas coverage bytes (padded so a four-byte load of the last texel is in
// range). Vertex pulling and a byte-addressed atlas keep the pass to a single
// binding on both backends.
struct OverlayPackedData {
  std::vector<std::byte> bytes{};
  OverlayConstants constants{};  // everything except the target size and flags
  [[nodiscard]] bool empty() const noexcept { return constants.index_count == 0; }
};

// Packs `frame` for upload; empty when it draws nothing (no triangles).
[[nodiscard]] OverlayPackedData pack_overlay(const OverlayFrame& frame);

// The overlay vertex and pixel shaders: a triangle list pulled from the packed
// data (t0), premultiplied alpha, colours re-linearised for an sRGB target.
[[nodiscard]] LoweredShader make_overlay_vertex_shader();
[[nodiscard]] LoweredShader make_overlay_pixel_shader();

}  // namespace xenon::gpu

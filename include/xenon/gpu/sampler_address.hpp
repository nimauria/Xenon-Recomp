#pragma once

// Xenos texture-fetch addressing in host terms, shared by the D3D12 and
// Vulkan backends and the shader translator.

#include <array>
#include <cstdint>

namespace xenon::gpu {

// The host address modes Xenos clamp modes are sampled with.
enum class SamplerAddress : std::uint8_t {
  Wrap,
  Mirror,
  ClampToEdge,
  ClampToBorder,
};

// What the translated shader does to a normalized coordinate before the
// host samples it, for the clamp modes neither D3D12 nor Vulkan has (2 bits
// per axis in the fetch constant's packed scalars, see
// xenos_coordinate_transforms()).
enum class SamplerCoordinateTransform : std::uint8_t {
  None = 0,
  Clamp = 1,        // saturate(c)
  MirrorClamp = 2,  // min(abs(c), 1)
  Mirror = 3,       // abs(c)
};

struct XenosAxisAddressing {
  SamplerAddress host{SamplerAddress::Wrap};
  SamplerCoordinateTransform transform{SamplerCoordinateTransform::None};
};

// The fetch constant's 3-bit clamp field (SQ_TEX_CLAMP; the R5xx TX_CLAMP
// encoding, which Mesa's r300 driver maps to the OpenGL wrap modes named
// below, and xenia names the same way):
//   0 wrap, 1 mirrored repeat, 2 clamp to last texel - host native.
//   3 mirror once to last texel (GL_MIRROR_CLAMP_TO_EDGE): abs(c) sampled
//     clamped to the edge. Texel -1-i mirrors to texel i exactly as the
//     host's MIRROR_ONCE does, so this is exact and needs no Vulkan
//     samplerMirrorClampToEdge feature.
//   4 clamp halfway (GL_CLAMP: the coordinate clamped to [0, 1], texels
//     outside the image read the border colour, so at the edge a linear
//     filter is half edge texel, half border): saturate(c) sampled with
//     the border.
//   5 mirror once halfway (GL_MIRROR_CLAMP_EXT): min(abs(c), 1) with the
//     border.
//   6 clamp to border - host native.
//   7 mirror once to border (GL_MIRROR_CLAMP_TO_BORDER_EXT): abs(c) with
//     the border.
// Every mode is exact; none falls to a nearest host mode any more.
[[nodiscard]] constexpr XenosAxisAddressing xenos_axis_addressing(std::uint8_t clamp) noexcept {
  switch (clamp & 7u) {
    case 0: return {SamplerAddress::Wrap, SamplerCoordinateTransform::None};
    case 1: return {SamplerAddress::Mirror, SamplerCoordinateTransform::None};
    case 2: return {SamplerAddress::ClampToEdge, SamplerCoordinateTransform::None};
    case 3: return {SamplerAddress::ClampToEdge, SamplerCoordinateTransform::Mirror};
    case 4: return {SamplerAddress::ClampToBorder, SamplerCoordinateTransform::Clamp};
    case 5: return {SamplerAddress::ClampToBorder, SamplerCoordinateTransform::MirrorClamp};
    case 6: return {SamplerAddress::ClampToBorder, SamplerCoordinateTransform::None};
    default: return {SamplerAddress::ClampToBorder, SamplerCoordinateTransform::Mirror};
  }
}

// The three axes' transforms, 2 bits each (X in bits 0-1), as the
// translated shader reads them (xenon_texture_coordinate_transforms()).
[[nodiscard]] constexpr std::uint32_t xenos_coordinate_transforms(
    const std::array<std::uint8_t, 3>& clamps) noexcept {
  std::uint32_t packed = 0;
  for (std::uint32_t axis = 0; axis < 3; ++axis)
    packed |= static_cast<std::uint32_t>(xenos_axis_addressing(clamps[axis]).transform)
              << (axis * 2u);
  return packed;
}

[[nodiscard]] constexpr bool xenos_samples_border(
    const std::array<std::uint8_t, 3>& clamps) noexcept {
  for (const auto clamp : clamps)
    if (xenos_axis_addressing(clamp).host == SamplerAddress::ClampToBorder) return true;
  return false;
}

// The fetch constant's border colour: 0 ABGR black, 1 ABGR white, 2 and 3
// black in the two YCbCr channel orders. 0 is transparent black and 1
// opaque white; the hardware values of 2 and 3 are not established (xenia
// guesses (0.5, 0, 0.5, 0) and (0, 0.5, 0.5, 0)), so Xenon samples them as
// transparent black and reports every such use (sampler_limitations()).
[[nodiscard]] constexpr bool xenos_border_is_white(std::uint8_t border_color) noexcept {
  return border_color == 1u;
}
[[nodiscard]] constexpr bool xenos_border_is_ycbcr(std::uint8_t border_color) noexcept {
  return border_color == 2u || border_color == 3u;
}

// The mip levels a fetch samples and how it blends between them. The mip
// filter is point (0), linear (1) or base map (2): a base-map fetch samples
// only its base level, the fetch constant's minimum mip (xenia: the maximum
// LOD clamped to the minimum). Shared so both backends agree (XEN-004).
struct SamplerLodRange {
  float min_lod{};
  float max_lod{};
  bool linear_mips{};
};
[[nodiscard]] constexpr SamplerLodRange xenos_sampler_lod_range(std::uint8_t mip_filter,
                                                               std::uint8_t mip_min_level,
                                                               std::uint8_t mip_max_level) noexcept {
  const bool base_map = mip_filter == 2u;
  return {static_cast<float>(mip_min_level),
          static_cast<float>(base_map ? mip_min_level : mip_max_level), mip_filter == 1u};
}

// Anisotropy from the fetch constant's 3-bit field: 1..5 are 1:1 to 16:1.
[[nodiscard]] constexpr std::uint32_t xenos_max_anisotropy(std::uint8_t filter) noexcept {
  if (!filter) return 1u;
  const std::uint32_t shift = filter - 1u < 4u ? filter - 1u : 4u;
  return 1u << shift;
}

}  // namespace xenon::gpu

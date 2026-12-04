#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

#include "xenon/gpu/resource_ir.hpp"

namespace xenon::gpu {

// The blend constant a host whose colour blend has only a "blend factor"
// constant (D3D12's BLEND_FACTOR / INV_BLEND_FACTOR, which read the constant's
// RGB) must set so it reproduces the guest's constant factors.
//
// Xenos has separate CONSTANT_COLOR (the constant's RGB) and CONSTANT_ALPHA
// (its A, on every channel) factors. Mapping both to BLEND_FACTOR and passing
// the guest constant through made a colour slot asking for CONSTANT_ALPHA
// blend by the constant's red, green and blue instead - wrong opacity for any
// draw that fades with the blend constant's alpha.
//
// The alpha equation needs nothing: BLEND_FACTOR's alpha is the constant's
// alpha for both guest factors. A draw whose colour slots use CONSTANT_ALPHA
// and no CONSTANT_COLOR gets (a, a, a, a). One using both cannot be expressed
// with a single constant; `exact` is false for it and the constant is passed
// through unchanged (the caller counts it as unsupported).
struct HostBlendConstant {
  std::array<float, 4> value{};
  bool exact{true};
};

[[nodiscard]] constexpr bool is_constant_color_factor(BlendFactor factor) noexcept {
  return factor == BlendFactor::ConstantColor || factor == BlendFactor::InvConstantColor;
}

[[nodiscard]] constexpr bool is_constant_alpha_factor(BlendFactor factor) noexcept {
  return factor == BlendFactor::ConstantAlpha || factor == BlendFactor::InvConstantAlpha;
}

[[nodiscard]] constexpr HostBlendConstant shared_blend_factor_constant(
    std::span<const BlendState> blends, const std::array<float, 4>& constant) noexcept {
  bool colour_reads_alpha = false;
  bool colour_reads_colour = false;
  for (const auto& blend : blends) {
    if (!blend.enabled) continue;
    for (const auto factor : {blend.color_source, blend.color_destination}) {
      colour_reads_alpha = colour_reads_alpha || is_constant_alpha_factor(factor);
      colour_reads_colour = colour_reads_colour || is_constant_color_factor(factor);
    }
  }
  if (!colour_reads_alpha) return {constant, true};
  if (colour_reads_colour) return {constant, false};
  return {{constant[3], constant[3], constant[3], constant[3]}, true};
}

// A draw's blend states packed for GpuUnsupportedCensus: 32 bits per render
// target (enabled, colour/alpha factors and operations), targets 0-1 in the
// first word and 2-3 in the second.
[[nodiscard]] constexpr std::array<std::uint64_t, 2> blend_census_key(
    std::span<const BlendState> blends) noexcept {
  std::array<std::uint64_t, 2> key{};
  for (std::size_t i = 0; i < blends.size() && i < 4u; ++i) {
    const auto& blend = blends[i];
    const std::uint64_t packed =
        std::uint64_t(blend.enabled ? 1u : 0u) |
        (std::uint64_t(static_cast<std::uint8_t>(blend.color_source) & 31u) << 1u) |
        (std::uint64_t(static_cast<std::uint8_t>(blend.color_destination) & 31u) << 6u) |
        (std::uint64_t(static_cast<std::uint8_t>(blend.color_operation) & 7u) << 11u) |
        (std::uint64_t(static_cast<std::uint8_t>(blend.alpha_source) & 31u) << 14u) |
        (std::uint64_t(static_cast<std::uint8_t>(blend.alpha_destination) & 31u) << 19u) |
        (std::uint64_t(static_cast<std::uint8_t>(blend.alpha_operation) & 7u) << 24u);
    key[i / 2u] |= packed << ((i % 2u) * 32u);
  }
  return key;
}

// What a census entry says about an inexact blend.
[[nodiscard]] inline std::string describe_inexact_blend(std::span<const BlendState> blends) {
  std::string text =
      "colour blend uses CONSTANT_COLOR and CONSTANT_ALPHA together on a host whose only "
      "constant colour factor reads the constant's RGB (no D3D12 ALPHA_FACTOR)";
  for (std::size_t i = 0; i < blends.size(); ++i) {
    const auto& blend = blends[i];
    if (!blend.enabled) continue;
    text += "; rt" + std::to_string(i) + " colour " +
            std::to_string(unsigned(static_cast<std::uint8_t>(blend.color_source))) + "/" +
            std::to_string(unsigned(static_cast<std::uint8_t>(blend.color_destination))) +
            " op " + std::to_string(unsigned(static_cast<std::uint8_t>(blend.color_operation))) +
            " alpha " + std::to_string(unsigned(static_cast<std::uint8_t>(blend.alpha_source))) +
            "/" +
            std::to_string(unsigned(static_cast<std::uint8_t>(blend.alpha_destination))) +
            " op " + std::to_string(unsigned(static_cast<std::uint8_t>(blend.alpha_operation)));
  }
  return text;
}

// Separate front and back stencil state a host must express: Xenos applies
// the back-face reference and masks only with RB_DEPTHCONTROL
// BACKFACE_ENABLE; without it both faces use the front's. Bits of what
// differs between the faces, when the host cannot set them per face.
enum StencilFaceConflict : std::uint64_t {
  kStencilReferencesDiffer = 1u << 0,
  kStencilReadMasksDiffer = 1u << 1,
  kStencilWriteMasksDiffer = 1u << 2,
};
[[nodiscard]] constexpr std::uint64_t stencil_face_conflict(
    const DepthTargetDescriptor& depth, bool independent_faces) noexcept {
  if (independent_faces || !depth.stencil_enabled || !depth.backface_stencil_enabled) return 0u;
  std::uint64_t conflict = 0;
  if (depth.stencil_reference != depth.stencil_back_reference) conflict |= kStencilReferencesDiffer;
  if (depth.stencil_read_mask != depth.stencil_back_read_mask) conflict |= kStencilReadMasksDiffer;
  if (depth.stencil_write_mask != depth.stencil_back_write_mask)
    conflict |= kStencilWriteMasksDiffer;
  return conflict;
}
[[nodiscard]] inline std::string describe_stencil_face_conflict(const DepthTargetDescriptor& depth,
                                                                std::uint64_t conflict) {
  std::string text = "separate front/back stencil";
  if (conflict & kStencilReferencesDiffer)
    text += " references (" + std::to_string(depth.stencil_reference) + "/" +
            std::to_string(depth.stencil_back_reference) + ")";
  if (conflict & kStencilReadMasksDiffer)
    text += " read masks (" + std::to_string(depth.stencil_read_mask) + "/" +
            std::to_string(depth.stencil_back_read_mask) + ")";
  if (conflict & kStencilWriteMasksDiffer)
    text += " write masks (" + std::to_string(depth.stencil_write_mask) + "/" +
            std::to_string(depth.stencil_back_write_mask) + ")";
  text += " on a host without independent front/back stencil (D3D12 OPTIONS14): ";
  text += conflict & (kStencilReadMasksDiffer | kStencilWriteMasksDiffer)
              ? "no pipeline can hold the masks, so the draw fails"
              : "back faces use the front's reference";
  return text;
}

}  // namespace xenon::gpu

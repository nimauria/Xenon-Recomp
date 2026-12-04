#pragma once

// Host sampler state for Xenos texture fetches, shared by the D3D12 and
// Vulkan backends: which fetches share a host sampler, and what of a
// sampling state a host cannot reproduce.

#include <array>
#include <cstdint>
#include <span>
#include <string>

#include "xenon/gpu/resource_ir.hpp"
#include "xenon/gpu/sampler_address.hpp"

namespace xenon::gpu {

// Everything a host sampler is made from (filters, anisotropy, clamp modes,
// border colour, mip range), packed: two states with the same key sample
// identically. The fetch constant's LOD bias is not part of it: the
// translated shader applies that bias, and host samplers carry none.
[[nodiscard]] constexpr std::uint64_t sampler_state_key(const TextureDescriptor& state) noexcept {
  return std::uint64_t(state.mag_filter & 3u) | (std::uint64_t(state.min_filter & 3u) << 2u) |
         (std::uint64_t(state.mip_filter & 3u) << 4u) |
         (std::uint64_t(state.aniso_filter & 7u) << 6u) |
         (std::uint64_t(state.clamps[0] & 7u) << 9u) |
         (std::uint64_t(state.clamps[1] & 7u) << 12u) |
         (std::uint64_t(state.clamps[2] & 7u) << 15u) |
         (std::uint64_t(state.border_color & 3u) << 18u) |
         (std::uint64_t(state.mip_min_level & 15u) << 20u) |
         (std::uint64_t(state.mip_max_level & 15u) << 24u);
}

// The optional host features an exact sampler depends on.
struct HostSamplerFeatures {
  bool anisotropy{true};
  bool anisotropy_with_point_mip{true};
};

// What of a sampling state the host cannot reproduce, as bits.
enum SamplerLimitation : std::uint32_t {
  // Border colour 2 or 3 (YCbCr black) on an axis that reads the border:
  // the hardware value is not established, so it is sampled as transparent
  // black (xenos_border_is_ycbcr()).
  kSamplerYcbcrBorderColour = 1u << 0,
  // Anisotropic filtering requested on a device without sampler anisotropy.
  kSamplerAnisotropyUnavailable = 1u << 1,
  // Anisotropic filtering with point mip selection on a device whose only
  // anisotropic filter blends mips linearly.
  kSamplerAnisotropyPointMipUnavailable = 1u << 2,
  // More distinct sampler states in one draw than host sampler slots: the
  // fetch is sampled with its fetch constant's home slot instead.
  kSamplerSlotsExhausted = 1u << 3,
  // A stacked texture of more than one layer: its image has array views, but
  // the translated shader declares plain 2D textures and selects no layer
  // (the Xenos layer selection and filtering are not implemented).
  kSamplerStackedLayerUnavailable = 1u << 4,
};

[[nodiscard]] constexpr std::uint32_t sampler_limitations(const TextureDescriptor& state,
                                                          HostSamplerFeatures features) noexcept {
  std::uint32_t limitations = 0;
  if (xenos_border_is_ycbcr(state.border_color) && xenos_samples_border(state.clamps))
    limitations |= kSamplerYcbcrBorderColour;
  if (state.aniso_filter != 0u) {
    if (!features.anisotropy)
      limitations |= kSamplerAnisotropyUnavailable;
    else if (state.mip_filter == 0u && !features.anisotropy_with_point_mip)
      limitations |= kSamplerAnisotropyPointMipUnavailable;
  }
  if (state.dimension == TextureDimension::TwoDOrStacked && state.stacked && state.depth > 1u)
    limitations |= kSamplerStackedLayerUnavailable;
  return limitations;
}

[[nodiscard]] std::string describe_sampler_limitations(const TextureDescriptor& state,
                                                       std::uint32_t limitations);

// One texture fetch's sampler as a draw binds it: the fetch constant it
// samples and the sampling state (sampler_state_key()) its filters give it.
// `valid` is false when the fetch constant holds no texture.
struct SamplerBindingRequest {
  std::uint8_t fetch_constant{};
  std::uint64_t key{};
  bool valid{};
};

inline constexpr std::uint32_t kHostSamplerSlots = 32;
inline constexpr std::uint32_t kMaxShaderSamplerBindings =
    static_cast<std::uint32_t>(kMaxSamplerBindings);

// Which host sampler slot each of a draw's sampler bindings uses. A shader
// numbers its distinct (fetch constant, filters) pairs as bindings
// (ShaderReflection::sampler_bindings); the translated shader samples
// binding b of fetch constant f through host slot
// f ^ XenonDrawState sampler byte b (xenon_sampler_slot()), so a draw whose
// bindings all use their fetch constant's own slot writes zeros.
struct SamplerBindingPlan {
  std::array<std::uint8_t, kMaxShaderSamplerBindings> vertex_slots{};
  std::array<std::uint8_t, kMaxShaderSamplerBindings> pixel_slots{};
  // Per host slot: the request that supplies its state (pixel requests
  // first, then vertex), or -1 when the draw puts no sampler there.
  std::array<std::int16_t, kHostSamplerSlots> source{};
  // Requests that needed a slot of their own and found none.
  std::uint32_t exhausted{};
  // Requests given a slot other than their fetch constant's.
  std::uint32_t relocated{};
};

// Every binding gets its fetch constant's slot when that slot is free or
// already holds the same state; fetches of one constant with different
// filters (in one shader or across the vertex and pixel shaders) get free
// slots of their own, so each samples with its own filters.
[[nodiscard]] SamplerBindingPlan plan_sampler_bindings(
    std::span<const SamplerBindingRequest> vertex,
    std::span<const SamplerBindingRequest> pixel) noexcept;

// The bytes the plan puts in XenonDrawState words 48-55 (vertex) and 56-63
// (pixel): binding b's byte is its host slot XOR its fetch constant.
void pack_sampler_binding_plan(const SamplerBindingPlan& plan,
                               std::span<const SamplerBindingRequest> vertex,
                               std::span<const SamplerBindingRequest> pixel,
                               std::array<std::uint32_t, 16>& words) noexcept;

}  // namespace xenon::gpu

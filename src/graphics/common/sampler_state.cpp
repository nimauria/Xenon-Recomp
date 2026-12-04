#include "xenon/gpu/sampler_state.hpp"

#include <algorithm>
#include <cstdio>

namespace xenon::gpu {

std::string describe_sampler_limitations(const TextureDescriptor& state,
                                         std::uint32_t limitations) {
  std::string text;
  const auto add = [&](const char* reason) {
    if (!text.empty()) text += "; ";
    text += reason;
  };
  if (limitations & kSamplerYcbcrBorderColour)
    add("YCbCr border colour with border addressing (hardware value not established; "
        "sampled as transparent black)");
  if (limitations & kSamplerAnisotropyUnavailable)
    add("anisotropic filtering on a device without sampler anisotropy");
  if (limitations & kSamplerAnisotropyPointMipUnavailable)
    add("anisotropic filtering with point mips on a device whose anisotropic filter "
        "blends mips linearly");
  if (limitations & kSamplerSlotsExhausted)
    add("more distinct sampler states in one draw than host sampler slots");
  if (limitations & kSamplerStackedLayerUnavailable)
    add("stacked texture of more than one layer: the translated shader selects no layer");
  char detail[160];
  std::snprintf(detail, sizeof(detail),
                ": mag %u min %u mip %u aniso %u clamp %u/%u/%u border %u mips %u-%u",
                unsigned(state.mag_filter), unsigned(state.min_filter),
                unsigned(state.mip_filter), unsigned(state.aniso_filter),
                unsigned(state.clamps[0]), unsigned(state.clamps[1]), unsigned(state.clamps[2]),
                unsigned(state.border_color), unsigned(state.mip_min_level),
                unsigned(state.mip_max_level));
  return text + detail;
}

SamplerBindingPlan plan_sampler_bindings(std::span<const SamplerBindingRequest> vertex,
                                         std::span<const SamplerBindingRequest> pixel) noexcept {
  SamplerBindingPlan plan{};
  plan.source.fill(-1);
  std::array<std::uint64_t, kHostSamplerSlots> slot_key{};
  // Requests in order: pixel first, then vertex; index = position in it.
  const auto request_at = [&](std::size_t index) -> const SamplerBindingRequest& {
    return index < pixel.size() ? pixel[index] : vertex[index - pixel.size()];
  };
  const auto slot_of = [&](std::size_t index) -> std::uint8_t& {
    return index < pixel.size() ? plan.pixel_slots[index]
                                : plan.vertex_slots[index - pixel.size()];
  };
  const std::size_t total = (std::min)(pixel.size(), std::size_t(kMaxShaderSamplerBindings)) +
                            (std::min)(vertex.size(), std::size_t(kMaxShaderSamplerBindings));
  const std::size_t pixel_count = (std::min)(pixel.size(), std::size_t(kMaxShaderSamplerBindings));
  const auto index_of = [&](std::size_t n) {
    return n < pixel_count ? n : pixel.size() + (n - pixel_count);
  };
  std::array<bool, 2 * kMaxShaderSamplerBindings> deferred{};
  // Home slots first, so a relocated request never takes a slot a later
  // request needs for its own fetch constant.
  for (std::size_t n = 0; n < total; ++n) {
    const auto index = index_of(n);
    const auto& request = request_at(index);
    const auto home = static_cast<std::uint8_t>(request.fetch_constant & (kHostSamplerSlots - 1u));
    slot_of(index) = home;
    if (!request.valid) continue;
    if (plan.source[home] < 0) {
      plan.source[home] = static_cast<std::int16_t>(index);
      slot_key[home] = request.key;
    } else if (slot_key[home] != request.key) {
      deferred[n] = true;
    }
  }
  for (std::size_t n = 0; n < total; ++n) {
    if (!deferred[n]) continue;
    const auto index = index_of(n);
    const auto& request = request_at(index);
    std::int32_t chosen = -1;
    for (std::uint32_t slot = 0; slot < kHostSamplerSlots && chosen < 0; ++slot)
      if (plan.source[slot] >= 0 && slot_key[slot] == request.key) chosen = std::int32_t(slot);
    for (std::uint32_t slot = 0; slot < kHostSamplerSlots && chosen < 0; ++slot)
      if (plan.source[slot] < 0) {
        chosen = std::int32_t(slot);
        plan.source[slot] = static_cast<std::int16_t>(index);
        slot_key[slot] = request.key;
      }
    if (chosen < 0) {
      ++plan.exhausted;  // keeps its home slot, sampled with that state
      continue;
    }
    slot_of(index) = static_cast<std::uint8_t>(chosen);
    ++plan.relocated;
  }
  return plan;
}

void pack_sampler_binding_plan(const SamplerBindingPlan& plan,
                               std::span<const SamplerBindingRequest> vertex,
                               std::span<const SamplerBindingRequest> pixel,
                               std::array<std::uint32_t, 16>& words) noexcept {
  words.fill(0u);
  const auto pack = [&](std::span<const SamplerBindingRequest> requests,
                        const std::array<std::uint8_t, kMaxShaderSamplerBindings>& slots,
                        std::size_t first_word) {
    for (std::size_t b = 0; b < requests.size() && b < kMaxShaderSamplerBindings; ++b) {
      const auto byte = static_cast<std::uint32_t>(
          (slots[b] ^ requests[b].fetch_constant) & (kHostSamplerSlots - 1u));
      words[first_word + b / 4u] |= byte << ((b % 4u) * 8u);
    }
  };
  pack(vertex, plan.vertex_slots, 0u);
  pack(pixel, plan.pixel_slots, 8u);
}

}  // namespace xenon::gpu

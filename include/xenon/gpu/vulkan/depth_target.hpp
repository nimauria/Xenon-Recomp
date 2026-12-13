#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

#include "xenon/gpu/depth_format.hpp"
#include "xenon/gpu/edram_surface.hpp"
#include "xenon/gpu/vulkan/command_queue.hpp"

namespace xenon::gpu::vulkan {

[[nodiscard]] VkFormat depth_render_target_format(
    DepthRenderTargetFormat format) noexcept;

class DepthTargetImage {
 public:
  DepthTargetImage() = default;
  ~DepthTargetImage();
  DepthTargetImage(const DepthTargetImage&) = delete;
  DepthTargetImage& operator=(const DepthTargetImage&) = delete;

  [[nodiscard]] bool initialize(VkPhysicalDevice physical_device,
                                VkDevice device,
                                const EdramSurfaceLayout& layout,
                                DepthRenderTargetFormat format,
                                bool native_2x_supported = true);
  [[nodiscard]] bool clear(CommandQueue& queue, float depth,
                           std::uint8_t stencil);
  [[nodiscard]] bool readback_sample(
      CommandQueue& queue, std::uint32_t guest_sample, std::uint32_t left,
      std::uint32_t top, std::uint32_t right, std::uint32_t bottom,
      std::vector<std::uint32_t>& destination,
      std::uint32_t& row_pitch);
  // Host-sample readback is intended for backend validation and diagnostics.
  // Guest-visible ownership and resolve code must use readback_sample so the
  // Xenos-to-host sample mapping remains centralized.
  [[nodiscard]] bool readback_native_sample(
      CommandQueue& queue, std::uint32_t host_sample, std::uint32_t left,
      std::uint32_t top, std::uint32_t right, std::uint32_t bottom,
      std::vector<std::uint32_t>& destination,
      std::uint32_t& row_pitch);
  // The depth the device samples for the first sample of a region, as floats,
  // whatever the format: what calibrate_unorm24_depth_read compares with the
  // codes written.
  [[nodiscard]] bool readback_sampled_depth(
      CommandQueue& queue, std::uint32_t left, std::uint32_t top, std::uint32_t right,
      std::uint32_t bottom, std::vector<float>& depth);
  [[nodiscard]] bool upload_sample(
      CommandQueue& queue, std::uint32_t guest_sample, std::uint32_t left,
      std::uint32_t top, std::uint32_t right, std::uint32_t bottom,
      std::span<const std::uint32_t> source, std::uint32_t row_pitch);
  void transition_to_depth_attachment(VkCommandBuffer command) noexcept;
  [[nodiscard]] VkImageLayout layout() const noexcept { return layout_; }
  // Makes the image readable by fragment shaders as a direct EDRAM transfer
  // source (DEPTH_STENCIL_READ_ONLY_OPTIMAL); transition_to_depth_attachment
  // returns it.
  void transition_to_sampled(VkCommandBuffer command) noexcept;
  // A descriptor set of `set_layout` (bindings 16 and 17 sampled images)
  // holding this image's depth and stencil aspects for that layout, created
  // on first use. Null on failure (error()). EDRAM transfers and GPU depth
  // resolves both read the image through it, so every caller's layout must
  // give both bindings exactly kSampledSourceStages.
  static constexpr VkShaderStageFlags kSampledSourceStages =
      VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
  [[nodiscard]] VkDescriptorSet sampled_descriptor_set(VkDescriptorSetLayout set_layout);
  void reset() noexcept;
  [[nodiscard]] VkImage image() const noexcept { return image_; }
  [[nodiscard]] VkImageView view() const noexcept { return view_; }
  [[nodiscard]] VkFormat format() const noexcept { return format_; }
  [[nodiscard]] std::uint32_t width() const noexcept { return width_; }
  [[nodiscard]] std::uint32_t height() const noexcept { return height_; }
  [[nodiscard]] const EdramSurfaceLayout& surface() const noexcept {
    return surface_;
  }
  [[nodiscard]] DepthRenderTargetFormat guest_format() const noexcept {
    return guest_format_;
  }
  [[nodiscard]] MsaaSamples host_msaa() const noexcept { return host_msaa_; }
  [[nodiscard]] bool requires_float24_conversion() const noexcept {
    return float24_;
  }
  // How depth written into this image (uploads, transfers, GPU clears) encodes
  // a D24 code: the device's calibrated encoding (calibrate_unorm24_depth_write).
  [[nodiscard]] Unorm24DepthWrite unorm24_depth_write() const noexcept { return unorm24_write_; }
  void set_unorm24_depth_write(Unorm24DepthWrite write) noexcept { unorm24_write_ = write; }
  [[nodiscard]] const std::string& error() const noexcept { return error_; }

 private:
  // Copies a single-sample D24S8 region out as canonical 24_8 words: the
  // depth aspect's raw 24-bit codes (X8_D24 buffer layout) and the stencil.
  [[nodiscard]] bool readback_sampled(
      CommandQueue& queue, std::uint32_t host_sample, std::uint32_t left, std::uint32_t top,
      std::uint32_t right, std::uint32_t bottom, std::vector<float>& depth,
      std::vector<std::uint8_t>& stencil, std::uint32_t& row_pitch);
  [[nodiscard]] bool readback_d24_codes(
      CommandQueue& queue, std::uint32_t left, std::uint32_t top, std::uint32_t right,
      std::uint32_t bottom, std::vector<std::uint32_t>& destination,
      std::uint32_t& row_pitch);

  VkDevice device_{VK_NULL_HANDLE};
  VkPhysicalDevice physical_device_{VK_NULL_HANDLE};
  VkImage image_{VK_NULL_HANDLE};
  VkDeviceMemory memory_{VK_NULL_HANDLE};
  VkImageView view_{VK_NULL_HANDLE};
  VkImageView depth_view_{VK_NULL_HANDLE};
  VkImageView stencil_view_{VK_NULL_HANDLE};
  VkDescriptorPool sampled_pool_{VK_NULL_HANDLE};
  VkDescriptorSet sampled_set_{VK_NULL_HANDLE};
  VkFormat format_{VK_FORMAT_UNDEFINED};
  DepthRenderTargetFormat guest_format_{DepthRenderTargetFormat::D24S8};
  MsaaSamples host_msaa_{MsaaSamples::X1};
  VkImageLayout layout_{VK_IMAGE_LAYOUT_UNDEFINED};
  std::uint32_t width_{};
  std::uint32_t height_{};
  EdramSurfaceLayout surface_{};
  bool float24_{};
  Unorm24DepthWrite unorm24_write_{Unorm24DepthWrite::Midpoint};
  std::string error_{};
};

}  // namespace xenon::gpu::vulkan

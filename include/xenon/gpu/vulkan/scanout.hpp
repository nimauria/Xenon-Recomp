#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

#include <vulkan/vulkan.h>

#include "xenon/gpu/backend.hpp"
#include "xenon/gpu/presentation.hpp"
#include "xenon/gpu/scanout.hpp"
#include "xenon/gpu/vulkan/command_queue.hpp"
#include "xenon/gpu/vulkan/guest_memory_mirror.hpp"
#include "xenon/gpu/vulkan/memory.hpp"

namespace xenon::gpu::vulkan {

// Draws a front buffer into a host color attachment on the GPU: one
// fullscreen pass whose fragment shader (make_scanout_shader) reads the front
// buffer from the guest-memory mirror, untiles, converts and filters it. No
// CPU readback, decode or scaling is involved. Pipelines are built once per
// attachment format.
class ScanoutRenderer {
 public:
  ScanoutRenderer() = default;
  ~ScanoutRenderer();
  ScanoutRenderer(const ScanoutRenderer&) = delete;
  ScanoutRenderer& operator=(const ScanoutRenderer&) = delete;

  // Builds the pipeline for `format` and the mirror's descriptor set if
  // needed; call before record().
  [[nodiscard]] bool prepare(VkDevice device, VkFormat format, GuestMemoryMirror& mirror);
  // Records the pass into `target`, which must be in COLOR_ATTACHMENT_OPTIMAL
  // layout and of a format passed to prepare().
  void record(VkCommandBuffer command, GuestMemoryMirror& mirror, VkImageView target,
              VkFormat format, const ScanoutConstants& constants);
  // Draws into an offscreen RGBA8 image and reads it back: a screenshot of
  // scan-out at the constants' target size.
  // `after_scanout` (when set) records more passes into the image after
  // scan-out (in COLOR_ATTACHMENT_OPTIMAL); `srgb_target` makes the image an
  // sRGB attachment and returns its stored bytes.
  using AfterScanout = std::function<void(VkCommandBuffer, VkImageView, VkFormat)>;
  [[nodiscard]] bool capture(VkPhysicalDevice physical_device, VkDevice device,
                             CommandQueue& queue, GuestMemoryMirror& mirror,
                             const ScanoutConstants& constants,
                             PreparedPresentationFrame& output,
                             const AfterScanout& after_scanout = {}, bool srgb_target = false);
  // Backend::request_scanout_sample() / take_scanout_sample(): capture()
  // without the wait, into persistent staging slots. The queue must be idle
  // when the renderer is reset or destroyed.
  [[nodiscard]] bool request_sample(VkPhysicalDevice physical_device, VkDevice device,
                                    CommandQueue& queue, GuestMemoryMirror& mirror,
                                    const ScanoutConstants& constants, std::uint64_t tag);
  [[nodiscard]] std::optional<ScanoutSample> take_sample(CommandQueue& queue);
  static constexpr std::size_t kSampleSlots = 4;
  void reset() noexcept;
  [[nodiscard]] const std::string& error() const noexcept { return error_; }

 private:
  [[nodiscard]] bool create_layouts(VkDevice device);
  // An offscreen RGBA8 image with the buffer its pixels are read back from.
  struct CaptureTarget {
    VkImage image{VK_NULL_HANDLE};
    VkDeviceMemory memory{VK_NULL_HANDLE};
    VkImageView view{VK_NULL_HANDLE};
    std::unique_ptr<Buffer> readback{};
    std::uint32_t width{};
    std::uint32_t height{};
    bool srgb{};
  };
  [[nodiscard]] bool create_target(VkPhysicalDevice physical_device, VkDevice device,
                                   std::uint32_t width, std::uint32_t height, bool srgb_target,
                                   CaptureTarget& target);
  void destroy_target(VkDevice device, CaptureTarget& target) noexcept;
  // Scan-out into the target's image and its copy to the readback buffer.
  void record_capture(VkCommandBuffer command, GuestMemoryMirror& mirror,
                      const CaptureTarget& target, const ScanoutConstants& constants,
                      const AfterScanout& after_scanout);
  [[nodiscard]] bool read_target(CaptureTarget& target, PreparedPresentationFrame& output);
  struct SampleSlot {
    CaptureTarget target{};
    std::uint64_t value{};
    std::uint64_t tag{};
    std::uint64_t order{};  // 0: free
  };
  std::array<SampleSlot, kSampleSlots> samples_{};
  std::uint64_t sample_order_{};

  VkDevice device_{VK_NULL_HANDLE};
  VkDescriptorSetLayout set_layout_{VK_NULL_HANDLE};
  VkPipelineLayout pipeline_layout_{VK_NULL_HANDLE};
  VkDescriptorPool pool_{VK_NULL_HANDLE};
  VkDescriptorSet set_{VK_NULL_HANDLE};
  VkBuffer set_buffer_{VK_NULL_HANDLE};
  std::unordered_map<std::uint32_t, VkPipeline> pipelines_{};
  std::string error_{};
};

}  // namespace xenon::gpu::vulkan

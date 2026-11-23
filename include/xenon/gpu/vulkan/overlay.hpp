#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include <vulkan/vulkan.h>

#include "xenon/gpu/overlay.hpp"
#include "xenon/gpu/overlay_shader.hpp"
#include "xenon/gpu/vulkan/command_queue.hpp"
#include "xenon/gpu/vulkan/memory.hpp"

namespace xenon::gpu::vulkan {

// Draws a host overlay (gpu/overlay.hpp) into the colour attachment after
// scan-out: one pipeline per attachment format, one storage buffer holding the
// packed indices, vertices and glyph atlas. The buffer is rebuilt only when
// the overlay revision changes, so presenting an unchanged overlay records one
// draw and uploads nothing.
class OverlayRenderer {
 public:
  OverlayRenderer() = default;
  ~OverlayRenderer();
  OverlayRenderer(const OverlayRenderer&) = delete;
  OverlayRenderer& operator=(const OverlayRenderer&) = delete;

  // Builds the layouts and the pipeline for `format` if needed.
  [[nodiscard]] bool prepare(VkDevice device, VkFormat format);
  // Makes the GPU data current for `overlay` (null: none), retiring the old
  // data once the GPU has finished with it. False on failure (error()).
  [[nodiscard]] bool update(VkPhysicalDevice physical_device, VkDevice device, CommandQueue& queue,
                            const OverlayFrame* overlay);
  [[nodiscard]] bool has_content() const noexcept { return current_.valid; }
  // Records the pass into `target` (COLOR_ATTACHMENT_OPTIMAL, of `format`, a
  // width x height image) after scan-out wrote it: loads and blends over it.
  void record(VkCommandBuffer command, VkImageView target, VkFormat format, std::uint32_t width,
              std::uint32_t height, bool srgb);
  // The data used so far needs `fence_value` to complete before it is released.
  void note_submitted(std::uint64_t fence_value) noexcept { current_.last_use = fence_value; }
  void reset() noexcept;
  [[nodiscard]] const std::string& error() const noexcept { return error_; }

 private:
  struct Data {
    Buffer buffer{};
    VkDescriptorPool pool{VK_NULL_HANDLE};
    VkDescriptorSet set{VK_NULL_HANDLE};
    OverlayConstants constants{};
    std::uint64_t revision{};
    std::uint64_t last_use{};
    bool valid{};
  };

  [[nodiscard]] bool create_layouts(VkDevice device);
  void release(Data& data) noexcept;

  VkDevice device_{VK_NULL_HANDLE};
  VkDescriptorSetLayout set_layout_{VK_NULL_HANDLE};
  VkPipelineLayout pipeline_layout_{VK_NULL_HANDLE};
  std::unordered_map<std::uint32_t, VkPipeline> pipelines_{};
  Data current_{};
  std::vector<Data> retired_{};
  std::string error_{};
};

}  // namespace xenon::gpu::vulkan

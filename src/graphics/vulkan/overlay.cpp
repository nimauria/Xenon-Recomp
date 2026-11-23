#include "xenon/gpu/vulkan/overlay.hpp"

#include <algorithm>
#include <array>
#include <cstring>

#ifdef XENON_HAS_DXC
#include "xenon/gpu/dxc_shader_compiler.hpp"
#endif

namespace xenon::gpu::vulkan {
namespace {

// t0 with DXC's SPIR-V register shift for shader resources.
constexpr std::uint32_t kDataBinding = 16u;

}  // namespace

OverlayRenderer::~OverlayRenderer() { reset(); }

void OverlayRenderer::release(Data& data) noexcept {
  if (device_ && data.pool) vkDestroyDescriptorPool(device_, data.pool, nullptr);
  data.pool = VK_NULL_HANDLE;
  data.set = VK_NULL_HANDLE;
  data.buffer.reset();
  data.valid = false;
}

void OverlayRenderer::reset() noexcept {
  release(current_);
  for (auto& data : retired_) release(data);
  retired_.clear();
  current_ = {};
  if (device_) {
    for (const auto& [format, pipeline] : pipelines_) vkDestroyPipeline(device_, pipeline, nullptr);
    if (pipeline_layout_) vkDestroyPipelineLayout(device_, pipeline_layout_, nullptr);
    if (set_layout_) vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr);
  }
  pipelines_.clear();
  pipeline_layout_ = VK_NULL_HANDLE;
  set_layout_ = VK_NULL_HANDLE;
  device_ = VK_NULL_HANDLE;
}

bool OverlayRenderer::create_layouts(VkDevice device) {
  if (pipeline_layout_) return true;
  device_ = device;
  const VkDescriptorSetLayoutBinding binding{
      kDataBinding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
      VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
  VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  set_info.bindingCount = 1;
  set_info.pBindings = &binding;
  if (vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout_) != VK_SUCCESS) {
    error_ = "Vulkan overlay descriptor layout creation failed";
    return false;
  }
  const VkPushConstantRange constants{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                                      0, sizeof(OverlayConstants)};
  VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  layout_info.setLayoutCount = 1;
  layout_info.pSetLayouts = &set_layout_;
  layout_info.pushConstantRangeCount = 1;
  layout_info.pPushConstantRanges = &constants;
  if (vkCreatePipelineLayout(device, &layout_info, nullptr, &pipeline_layout_) != VK_SUCCESS) {
    error_ = "Vulkan overlay pipeline layout creation failed";
    return false;
  }
  return true;
}

bool OverlayRenderer::prepare(VkDevice device, VkFormat format) {
#ifndef XENON_HAS_DXC
  (void)device;
  (void)format;
  error_ = "Vulkan overlay requires DXC";
  return false;
#else
  if (!create_layouts(device)) return false;
  if (pipelines_.contains(static_cast<std::uint32_t>(format))) return true;
  UtilityShaderCompiler compiler;
  ShaderCompileOptions options{};
  options.format = ShaderBinaryFormat::Spirv;
  const auto vs = compiler.compile(make_overlay_vertex_shader(), options);
  const auto ps = compiler.compile(make_overlay_pixel_shader(), options);
  if (!vs.succeeded || !ps.succeeded) {
    error_ = !vs.succeeded && !vs.diagnostics.empty() ? vs.diagnostics.front()
             : !ps.diagnostics.empty()               ? ps.diagnostics.front()
                                                     : "Vulkan overlay shader compilation failed";
    return false;
  }
  VkShaderModule vs_module = VK_NULL_HANDLE;
  VkShaderModule ps_module = VK_NULL_HANDLE;
  const auto create_module = [&](const CompiledShader& shader, VkShaderModule& module) {
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = shader.binary.size();
    info.pCode = reinterpret_cast<const std::uint32_t*>(shader.binary.data());
    return vkCreateShaderModule(device, &info, nullptr, &module) == VK_SUCCESS;
  };
  VkPipeline pipeline = VK_NULL_HANDLE;
  if (create_module(vs, vs_module) && create_module(ps, ps_module)) {
    const std::array stages{
        VkPipelineShaderStageCreateInfo{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                        nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs_module,
                                        "main", nullptr},
        VkPipelineShaderStageCreateInfo{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                        nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, ps_module,
                                        "main", nullptr}};
    VkPipelineVertexInputStateCreateInfo vertex{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport_state{
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport_state.viewportCount = 1;
    viewport_state.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    // Premultiplied alpha.
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.blendEnable = VK_TRUE;
    attachment.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    attachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    attachment.colorBlendOp = VK_BLEND_OP_ADD;
    attachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    attachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    attachment.alphaBlendOp = VK_BLEND_OP_ADD;
    attachment.colorWriteMask = 0xFu;
    VkPipelineColorBlendStateCreateInfo blend{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;
    const std::array dynamic_states{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = static_cast<std::uint32_t>(dynamic_states.size());
    dynamic.pDynamicStates = dynamic_states.data();
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachmentFormats = &format;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &rendering;
    info.stageCount = static_cast<std::uint32_t>(stages.size());
    info.pStages = stages.data();
    info.pVertexInputState = &vertex;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport_state;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = pipeline_layout_;
    if (vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline) !=
        VK_SUCCESS)
      pipeline = VK_NULL_HANDLE;
  }
  if (ps_module) vkDestroyShaderModule(device, ps_module, nullptr);
  if (vs_module) vkDestroyShaderModule(device, vs_module, nullptr);
  if (!pipeline) {
    error_ = "Vulkan overlay pipeline creation failed";
    return false;
  }
  pipelines_.emplace(static_cast<std::uint32_t>(format), pipeline);
  return true;
#endif
}

bool OverlayRenderer::update(VkPhysicalDevice physical_device, VkDevice device,
                             CommandQueue& queue, const OverlayFrame* overlay) {
  if (!create_layouts(device)) return false;
  // Data the GPU has finished with is released.
  const auto completed = queue.completed_value();
  for (auto it = retired_.begin(); it != retired_.end();) {
    if (it->last_use <= completed) {
      release(*it);
      it = retired_.erase(it);
    } else {
      ++it;
    }
  }

  const std::uint64_t revision = overlay ? overlay->revision : 0u;
  if (!overlay || revision == 0u) {
    if (current_.valid) {
      retired_.push_back(std::move(current_));
      current_ = {};
    }
    return true;
  }
  if (current_.valid && current_.revision == revision) return true;

  const auto packed = pack_overlay(*overlay);
  if (current_.valid) {
    retired_.push_back(std::move(current_));
    current_ = {};
  }
  if (packed.empty()) return true;
  Data data{};
  if (!data.buffer.initialize(physical_device, device, packed.bytes.size(),
                              VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                  VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
    error_ = data.buffer.error();
    return false;
  }
  std::span<std::byte> mapped;
  if (!data.buffer.map(mapped)) {
    error_ = data.buffer.error();
    return false;
  }
  std::memcpy(mapped.data(), packed.bytes.data(), packed.bytes.size());
  data.buffer.unmap();

  const VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
  VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pool_info.maxSets = 1;
  pool_info.poolSizeCount = 1;
  pool_info.pPoolSizes = &pool_size;
  VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  allocate.descriptorSetCount = 1;
  allocate.pSetLayouts = &set_layout_;
  if (vkCreateDescriptorPool(device, &pool_info, nullptr, &data.pool) != VK_SUCCESS ||
      (allocate.descriptorPool = data.pool,
       vkAllocateDescriptorSets(device, &allocate, &data.set) != VK_SUCCESS)) {
    error_ = "Vulkan overlay descriptor set allocation failed";
    release(data);
    return false;
  }
  const VkDescriptorBufferInfo buffer{data.buffer.buffer(), 0, VK_WHOLE_SIZE};
  VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  write.dstSet = data.set;
  write.dstBinding = kDataBinding;
  write.descriptorCount = 1;
  write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
  write.pBufferInfo = &buffer;
  vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
  data.constants = packed.constants;
  data.revision = revision;
  data.valid = true;
  current_ = std::move(data);
  return true;
}

void OverlayRenderer::record(VkCommandBuffer command, VkImageView target, VkFormat format,
                             std::uint32_t width, std::uint32_t height, bool srgb) {
  if (!current_.valid || width == 0u || height == 0u) return;
  const auto found = pipelines_.find(static_cast<std::uint32_t>(format));
  if (found == pipelines_.end()) return;
  auto constants = current_.constants;
  constants.target_width = width;
  constants.target_height = height;
  constants.flags = srgb ? kOverlaySrgbTarget : 0u;

  // The scan-out pass wrote the attachment; this pass blends over it.
  VkMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
  barrier.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
  barrier.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
  barrier.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
  barrier.dstAccessMask =
      VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
  VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
  dependency.memoryBarrierCount = 1;
  dependency.pMemoryBarriers = &barrier;
  vkCmdPipelineBarrier2(command, &dependency);

  VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
  color.imageView = target;
  color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
  color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
  rendering.renderArea.extent = {width, height};
  rendering.layerCount = 1;
  rendering.colorAttachmentCount = 1;
  rendering.pColorAttachments = &color;
  vkCmdBeginRendering(command, &rendering);
  vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, found->second);
  vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_layout_, 0, 1,
                          &current_.set, 0, nullptr);
  vkCmdPushConstants(command, pipeline_layout_,
                     VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                     sizeof(constants), &constants);
  const VkViewport viewport{0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f};
  const VkRect2D scissor{{0, 0}, {width, height}};
  vkCmdSetViewport(command, 0, 1, &viewport);
  vkCmdSetScissor(command, 0, 1, &scissor);
  vkCmdDraw(command, constants.index_count, 1, 0, 0);
  vkCmdEndRendering(command);
}

}  // namespace xenon::gpu::vulkan

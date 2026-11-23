#include "xenon/gpu/d3d12/overlay.hpp"

#include <algorithm>
#include <array>
#include <cstring>

#ifdef XENON_HAS_DXC
#include "xenon/gpu/dxc_shader_compiler.hpp"
#endif

namespace xenon::gpu::d3d12 {

void OverlayRenderer::reset() noexcept {
  pipelines_.clear();
  root_signature_.Reset();
  current_ = {};
  retired_.clear();
}

bool OverlayRenderer::prepare(ID3D12Device* device, DXGI_FORMAT format) {
#ifndef XENON_HAS_DXC
  (void)device;
  (void)format;
  error_ = "D3D12 overlay requires DXC";
  return false;
#else
  if (pipelines_.contains(format)) return true;
  if (!root_signature_) {
    std::array<D3D12_ROOT_PARAMETER, 2> parameters{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[0].Constants.ShaderRegister = 0;
    parameters[0].Constants.Num32BitValues = sizeof(OverlayConstants) / 4u;
    parameters[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    // The packed indices, vertices and atlas: one raw buffer bound by address.
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[1].Descriptor.ShaderRegister = 0;
    parameters[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = static_cast<UINT>(parameters.size());
    desc.pParameters = parameters.data();
    Microsoft::WRL::ComPtr<ID3DBlob> serialized;
    Microsoft::WRL::ComPtr<ID3DBlob> diagnostics;
    if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized,
                                           &diagnostics)) ||
        FAILED(device->CreateRootSignature(0, serialized->GetBufferPointer(),
                                           serialized->GetBufferSize(),
                                           IID_PPV_ARGS(&root_signature_)))) {
      error_ = "D3D12 overlay root signature creation failed";
      return false;
    }
  }
  UtilityShaderCompiler compiler;
  const auto vs = compiler.compile(make_overlay_vertex_shader());
  const auto ps = compiler.compile(make_overlay_pixel_shader());
  if (!vs.succeeded || !ps.succeeded) {
    error_ = !vs.succeeded && !vs.diagnostics.empty() ? vs.diagnostics.front()
             : !ps.diagnostics.empty()               ? ps.diagnostics.front()
                                                     : "D3D12 overlay shader compilation failed";
    return false;
  }
  D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
  desc.pRootSignature = root_signature_.Get();
  desc.VS = {vs.binary.data(), vs.binary.size()};
  desc.PS = {ps.binary.data(), ps.binary.size()};
  auto& blend = desc.BlendState.RenderTarget[0];
  // Premultiplied alpha.
  blend.BlendEnable = TRUE;
  blend.SrcBlend = D3D12_BLEND_ONE;
  blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
  blend.BlendOp = D3D12_BLEND_OP_ADD;
  blend.SrcBlendAlpha = D3D12_BLEND_ONE;
  blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
  blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
  blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
  desc.SampleMask = UINT_MAX;
  desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
  desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
  desc.RasterizerState.DepthClipEnable = TRUE;
  desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
  desc.NumRenderTargets = 1;
  desc.RTVFormats[0] = format;
  desc.SampleDesc.Count = 1;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> state;
  if (FAILED(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&state)))) {
    error_ = "D3D12 overlay pipeline creation failed";
    return false;
  }
  pipelines_.emplace(format, std::move(state));
  return true;
#endif
}

bool OverlayRenderer::update(ID3D12Device* device, CommandQueue& queue,
                             const OverlayFrame* overlay) {
  // Data the GPU has finished with is released.
  const auto completed = queue.completed_value();
  std::erase_if(retired_, [completed](const Data& data) { return data.last_use <= completed; });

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
  if (packed.empty()) return true;  // nothing to draw (an empty frame)
  Data data{};
  if (!data.buffer.initialize(device, packed.bytes.size(), D3D12_HEAP_TYPE_UPLOAD,
                              D3D12_RESOURCE_STATE_GENERIC_READ)) {
    error_ = data.buffer.error();
    return false;
  }
  std::span<std::byte> mapped;
  if (!data.buffer.map(mapped)) {
    error_ = data.buffer.error();
    return false;
  }
  std::memcpy(mapped.data(), packed.bytes.data(), packed.bytes.size());
  data.constants = packed.constants;
  data.revision = revision;
  data.atlas_revision = overlay->atlas ? overlay->atlas->revision : 0u;
  data.valid = true;
  current_ = std::move(data);
  return true;
}

void OverlayRenderer::record(ID3D12GraphicsCommandList* list, D3D12_CPU_DESCRIPTOR_HANDLE target,
                             DXGI_FORMAT format, std::uint32_t width, std::uint32_t height,
                             bool srgb) {
  if (!current_.valid || width == 0u || height == 0u) return;
  const auto found = pipelines_.find(format);
  if (found == pipelines_.end()) return;
  auto constants = current_.constants;
  constants.target_width = width;
  constants.target_height = height;
  constants.flags = srgb ? kOverlaySrgbTarget : 0u;
  list->SetPipelineState(found->second.Get());
  list->SetGraphicsRootSignature(root_signature_.Get());
  list->SetGraphicsRoot32BitConstants(0, sizeof(constants) / 4u, &constants, 0);
  list->SetGraphicsRootShaderResourceView(1, current_.buffer.resource()->GetGPUVirtualAddress());
  list->OMSetRenderTargets(1, &target, FALSE, nullptr);
  const D3D12_VIEWPORT viewport{0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f};
  const D3D12_RECT scissor{0, 0, LONG(width), LONG(height)};
  list->RSSetViewports(1, &viewport);
  list->RSSetScissorRects(1, &scissor);
  list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
  list->DrawInstanced(constants.index_count, 1, 0, 0);
}

}  // namespace xenon::gpu::d3d12

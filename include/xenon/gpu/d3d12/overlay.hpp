#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include <d3d12.h>
#include <wrl/client.h>

#include "xenon/gpu/d3d12/command_queue.hpp"
#include "xenon/gpu/d3d12/memory.hpp"
#include "xenon/gpu/overlay.hpp"
#include "xenon/gpu/overlay_shader.hpp"

namespace xenon::gpu::d3d12 {

// Draws a host overlay (gpu/overlay.hpp) into the target after scan-out: one
// pipeline per target format, one raw buffer holding the packed indices,
// vertices and glyph atlas (read by the shaders through a root SRV). The
// buffer is rebuilt only when the overlay's revision changes, so presenting an
// unchanged overlay records one draw and uploads nothing.
class OverlayRenderer {
 public:
  // Builds the pipeline for `format` if needed.
  [[nodiscard]] bool prepare(ID3D12Device* device, DXGI_FORMAT format);
  // Makes the GPU data current for `overlay` (null: none), retiring the old
  // data once the GPU has finished with it. False on failure (error()).
  [[nodiscard]] bool update(ID3D12Device* device, CommandQueue& queue, const OverlayFrame* overlay);
  // True when update() left something to draw.
  [[nodiscard]] bool has_content() const noexcept { return current_.valid; }
  // Records the pass into `target` (RENDER_TARGET state, of `format`, a
  // width x height image). `srgb`: the target re-encodes its output.
  void record(ID3D12GraphicsCommandList* list, D3D12_CPU_DESCRIPTOR_HANDLE target,
              DXGI_FORMAT format, std::uint32_t width, std::uint32_t height, bool srgb);
  // Marks the data used so far as needing `fence_value` to complete before
  // it may be released (called after the present that recorded it).
  void note_submitted(std::uint64_t fence_value) noexcept { current_.last_use = fence_value; }
  void reset() noexcept;
  [[nodiscard]] const std::string& error() const noexcept { return error_; }

 private:
  struct Data {
    Buffer buffer{};
    OverlayConstants constants{};
    std::uint64_t revision{};
    std::uint64_t atlas_revision{};
    std::uint64_t last_use{};
    bool valid{};
  };

  Microsoft::WRL::ComPtr<ID3D12RootSignature> root_signature_{};
  std::unordered_map<std::uint32_t, Microsoft::WRL::ComPtr<ID3D12PipelineState>> pipelines_{};
  Data current_{};
  std::vector<Data> retired_{};
  std::string error_{};
};

}  // namespace xenon::gpu::d3d12

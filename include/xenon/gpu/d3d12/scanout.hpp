#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

#include <d3d12.h>
#include <wrl/client.h>

#include "xenon/gpu/backend.hpp"
#include "xenon/gpu/d3d12/command_queue.hpp"
#include "xenon/gpu/d3d12/guest_memory_mirror.hpp"
#include "xenon/gpu/d3d12/memory.hpp"
#include "xenon/gpu/presentation.hpp"
#include "xenon/gpu/scanout.hpp"

namespace xenon::gpu::d3d12 {

// Draws a front buffer into a host render target on the GPU: one fullscreen
// pass whose pixel shader (make_scanout_shader) reads the front buffer from
// the guest-memory mirror, untiles, converts and filters it. No CPU readback,
// decode or scaling is involved. Pipelines are built once per target format.
class ScanoutRenderer {
 public:
  // Builds the pipeline for `format` if needed; call before record().
  [[nodiscard]] bool prepare(ID3D12Device* device, DXGI_FORMAT format);
  // Records the pass into `target`, which must be in RENDER_TARGET state and
  // of the format last passed to prepare().
  void record(ID3D12GraphicsCommandList* list, GuestMemoryMirror& mirror,
              D3D12_CPU_DESCRIPTOR_HANDLE target, DXGI_FORMAT format,
              const ScanoutConstants& constants);
  // Draws into an offscreen RGBA8 image and reads it back: a screenshot of
  // scan-out at the constants' target size.
  // `after_scanout` (when set) records more passes into the image after
  // scan-out, with the target and format to draw to; `srgb_target` makes the
  // image an sRGB render target (the stored bytes are what is returned).
  using AfterScanout = std::function<void(ID3D12GraphicsCommandList*,
                                          D3D12_CPU_DESCRIPTOR_HANDLE, DXGI_FORMAT)>;
  [[nodiscard]] bool capture(ID3D12Device* device, CommandQueue& queue,
                             GuestMemoryMirror& mirror, const ScanoutConstants& constants,
                             PreparedPresentationFrame& output,
                             const AfterScanout& after_scanout = {}, bool srgb_target = false);
  // Backend::request_scanout_sample() / take_scanout_sample(): capture()
  // without the wait, into persistent staging slots. The queue must be idle
  // when the renderer is destroyed.
  [[nodiscard]] bool request_sample(ID3D12Device* device, CommandQueue& queue,
                                    GuestMemoryMirror& mirror,
                                    const ScanoutConstants& constants, std::uint64_t tag);
  [[nodiscard]] std::optional<ScanoutSample> take_sample(CommandQueue& queue);
  static constexpr std::size_t kSampleSlots = 4;
  [[nodiscard]] const std::string& error() const noexcept { return error_; }

 private:
  // An offscreen RGBA8 image with the buffer its pixels are read back from.
  struct CaptureTarget {
    Microsoft::WRL::ComPtr<ID3D12Resource> image{};
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtv_heap{};
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    std::unique_ptr<Buffer> readback{};
    std::uint32_t width{};
    std::uint32_t height{};
    bool srgb{};
  };
  [[nodiscard]] bool create_target(ID3D12Device* device, std::uint32_t width,
                                   std::uint32_t height, bool srgb_target, CaptureTarget& target);
  // Scan-out into the target's image (in RENDER_TARGET state, left in it) and
  // its copy to the readback buffer.
  void record_capture(ID3D12GraphicsCommandList* list, GuestMemoryMirror& mirror,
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

  Microsoft::WRL::ComPtr<ID3D12RootSignature> root_signature_{};
  std::unordered_map<std::uint32_t, Microsoft::WRL::ComPtr<ID3D12PipelineState>> pipelines_{};
  std::string error_{};
};

}  // namespace xenon::gpu::d3d12

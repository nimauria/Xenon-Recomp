#pragma once

#include <cstddef>
#include <memory>
#include <optional>
#include <string>

#include "xenon/gpu/backend.hpp"
#include "xenon/gpu/depth_format.hpp"
#include "xenon/gpu/d3d12/context.hpp"

namespace xenon::gpu::d3d12 {

class Backend final : public xenon::gpu::Backend {
 public:
  Backend();
  ~Backend() override;
  Backend(const Backend&) = delete;
  Backend& operator=(const Backend&) = delete;

  [[nodiscard]] bool initialize(const ContextConfig& config = {});
  [[nodiscard]] bool configure_presentation(
      void* native_window, const PresentationConfig& config = {});
  void begin_submission(memory::AddressSpace& memory, Edram& edram) override;
  void consume(const ir::Command& command) override;
  void end_submission() override;
  void end_submission_deferred() override;
  [[nodiscard]] bool make_guest_memory_cpu_visible(
      std::uint32_t physical_address, std::uint32_t size) override;
  [[nodiscard]] bool make_edram_canonical() override;
  [[nodiscard]] bool invalidate_edram_native_state() override;
  [[nodiscard]] PresentStatus present(const PresentationFrame& frame) override;
  // Draws scan-out of `frame` on the GPU into an offscreen width x height
  // RGBA8 image and reads it back, as presentation would show it.
  [[nodiscard]] bool capture_scanout(const PresentationFrame& frame, std::uint32_t width,
                                     std::uint32_t height, PreparedPresentationFrame& output) override;
  [[nodiscard]] bool request_scanout_sample(const PresentationFrame& frame, std::uint32_t width,
                                            std::uint32_t height, std::uint64_t tag) override;
  [[nodiscard]] std::optional<ScanoutSample> take_scanout_sample() override;
  [[nodiscard]] bool capture_scanout_overlay(const PresentationFrame& frame, std::uint32_t width,
                                             std::uint32_t height, const OverlayFrame* overlay,
                                             bool srgb_target,
                                             PreparedPresentationFrame& output) override;
  [[nodiscard]] bool resize_presentation(std::uint32_t width,
                                         std::uint32_t height) override;
  [[nodiscard]] bool presentation_ready() const noexcept override;
  [[nodiscard]] GpuPerformanceCounters performance_counters() const noexcept override;
  [[nodiscard]] std::vector<GpuFailureReason> failure_reasons() const override;
  [[nodiscard]] std::vector<GpuResolveKind> resolve_census() const override;
  [[nodiscard]] std::vector<GpuUnsupportedConfiguration> unsupported_configurations()
      const override;
  [[nodiscard]] std::uint64_t unlisted_unsupported_configurations(
      GpuUnsupportedKind kind) const override;
  [[nodiscard]] GpuHostFeatures host_features() const noexcept override;
  [[nodiscard]] GpuUnsupportedCounters unsupported_counters() const noexcept override;
  [[nodiscard]] GpuShaderCoverage shader_coverage() const noexcept override;
  void sync_guest_reads() override;
  void prefetch_shaders(std::span<const ir::Command> commands) override;
  void end_guest_read_sync() override;
  [[nodiscard]] bool publish_gpu_writes(bool wait) override;
  void set_resolve_readback(ResolveReadback policy) override;
  void set_shader_cache_directory(const std::string& directory) override;
  // GPU V3 parallel recording: `threads` recording workers (0 records every
  // draw run on the backend thread) and the shortest run handed to one.
  // Submits pending work first. Defaults: RecordingWorkers::
  // default_thread_count() and 8 draws.
  [[nodiscard]] bool set_parallel_recording(unsigned threads, std::uint32_t min_run_draws);
  // Whether ownership flushes to canonical EDRAM run on the GPU (a compute
  // pack and one tile readback; the default) or read back and convert each
  // sample on the CPU. For A/B comparison; both write the same bytes.
  void set_gpu_canonical_edram_flushes(bool enabled) noexcept;
  // Draw runs recorded on workers so far.
  [[nodiscard]] std::uint64_t parallel_runs_recorded() const noexcept;
  // GPU timestamps (perf_frame.log "gpu"): waits for the GPU, reads every
  // batch's timestamps, and returns the batches timed and their GPU time.
  struct GpuTiming {
    std::uint64_t batches{};
    std::uint64_t gpu_ns{};
  };
  [[nodiscard]] GpuTiming gpu_timing();
  // GPU V3 shader-variant prefetch: variants the frontend predicted from the
  // IR it handed over, draws that found theirs prefetched, and draws that
  // lowered and compiled theirs themselves.
  struct ShaderPrefetchStatistics {
    std::uint64_t variants_predicted{};
    std::uint64_t variants_prefetched_at_draw{};
    std::uint64_t variants_compiled_at_draw{};
  };
  [[nodiscard]] ShaderPrefetchStatistics shader_prefetch_statistics() const noexcept;
  // GPU V3 persistent pipeline library (beside the shader cache): whether
  // one is open, and the pipelines loaded from it / stored into it so far.
  struct PipelineLibraryStatistics {
    bool open{};
    std::uint64_t loaded{};
    std::uint64_t stored{};
  };
  [[nodiscard]] PipelineLibraryStatistics pipeline_library_statistics() const noexcept;

  [[nodiscard]] bool ready() const noexcept;
  // How this device's D24 depth writes were measured to encode a code at
  // initialize(); empty before it, or in a build without shader writes.
  [[nodiscard]] std::optional<Unorm24DepthCalibration> unorm24_depth_calibration() const;
  [[nodiscard]] std::size_t command_count() const noexcept;
  [[nodiscard]] std::size_t draw_count() const noexcept;
  [[nodiscard]] std::size_t compiled_shader_count() const noexcept;
  [[nodiscard]] std::size_t pipeline_state_count() const noexcept;
  [[nodiscard]] bool resource_layout_ready() const noexcept;
  [[nodiscard]] std::size_t realized_texture_count() const noexcept;
  [[nodiscard]] std::size_t realized_render_target_count() const noexcept;
  // Native depth/stencil images alive (draws that bound a depth target).
  [[nodiscard]] std::size_t realized_depth_target_count() const noexcept;
  // The rows of the tallest colour render target alive: how much EDRAM
  // the draws so far had to cover (a regression check for draws sized to
  // an open scissor).
  [[nodiscard]] std::uint32_t tallest_render_target_rows() const noexcept;
  [[nodiscard]] const DeviceProperties& device_properties() const noexcept;
  // The backend's device (diagnostics and device-loss tests); null before
  // initialize().
  [[nodiscard]] ID3D12Device* native_device() const noexcept;
  [[nodiscard]] const std::string& error() const noexcept;
  [[nodiscard]] std::string last_error() const override { return error(); }

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace xenon::gpu::d3d12

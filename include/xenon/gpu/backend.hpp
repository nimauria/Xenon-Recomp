#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "xenon/gpu/edram.hpp"
#include "xenon/gpu/failure_log.hpp"
#include "xenon/gpu/ir.hpp"
#include "xenon/gpu/overlay.hpp"
#include "xenon/gpu/presentation.hpp"
#include "xenon/gpu/register_file.hpp"
#include "xenon/gpu/resolve_readback.hpp"
#include "xenon/memory/address_space.hpp"

namespace xenon::gpu {

struct GpuPerformanceCounters {
  std::uint64_t submissions{};
  std::uint64_t commands{};
  std::uint64_t draws{};
  std::uint64_t shader_cache_misses{};
  std::uint64_t pipeline_cache_misses{};
  // Of the pipelines created, those the persistent cache supplied instead of
  // a compile: D3D12 pipeline-library loads, Vulkan pipeline-cache hits as
  // the driver reports them (pipeline creation feedback). Same meaning on
  // both backends (XEN-004).
  std::uint64_t pipeline_cache_hits{};
  std::uint64_t resolve_operations{};
  std::uint64_t edram_transfers{};
  std::uint64_t staging_transfers{};
  std::uint64_t queue_submissions{};
  std::uint64_t submission_time_ns{};
  // Part 10 of the AC6 Runtime Readiness pass ("Memory / GPU coherency
  // assertions"): a previously-cached guest texture was found dirty (a CPU
  // write landed in its guest memory range since it was last uploaded, per
  // memory::GuestMemoryCoherency's epoch) and was re-decoded/re-uploaded
  // before this draw sampled it - the real CPU-write -> GPU-sample coherency
  // path, not a first-time texture creation (which is not a re-validation
  // and is not counted here).
  std::uint64_t texture_cache_invalidations{};
  // Texture refreshes decoded from the copy taken at a GPU/CPU sync point
  // (Backend::sync_guest_reads()) because the CPU rewrote the texture after it.
  std::uint64_t texture_sync_captures{};
  // Draws and resolves the backend could not carry out (each sets the
  // backend's last_error()); a resolve that fails leaves its destination,
  // possibly the front buffer, unwritten.
  std::uint64_t failed_draws{};
  std::uint64_t failed_resolves{};
  // Draws that reached the backend with no vertex or no pixel shader loaded,
  // so nothing was drawn. A title loads both before it draws: anything but
  // zero means Xenon lost a shader load.
  std::uint64_t draws_without_shader{};
  // Tile sets handed from one native image to another on the GPU, without
  // a round trip through canonical EDRAM.
  std::uint64_t direct_edram_transfers{};
  // Canonical EDRAM loaded into a native image on the GPU (tiles copied as
  // they are, unpacked in a shader) instead of converted sample by sample on
  // the CPU and uploaded.
  std::uint64_t gpu_canonical_edram_loads{};
  // Native images flushed to canonical EDRAM on the GPU (packed in a compute
  // shader, the tiles read back once) instead of read back sample by sample
  // and converted on the CPU.
  std::uint64_t gpu_canonical_edram_stores{};
  // Color resolves done on the GPU out of the image owning their tiles,
  // without flushing it to canonical EDRAM.
  std::uint64_t gpu_resolves{};
  // Depth resolves done the same way, and resolve depth clears drawn into the
  // owning depth image instead of canonical EDRAM.
  std::uint64_t gpu_depth_resolves{};
  std::uint64_t gpu_depth_clears{};
  // Times the command processor waited for queued resolve readbacks before
  // an effect the guest can observe (Backend::publish_gpu_writes()).
  std::uint64_t published_gpu_write_waits{};
  // Textures untiled and converted on the GPU straight from the guest-memory
  // mirror (or from a sync-point copy), not decoded on the CPU.
  std::uint64_t gpu_texture_loads{};
  // Command batches submitted early because their transient index arena
  // could not take the next draw's indices.
  std::uint64_t transient_upload_flushes{};
  // Draws of Xenos rectangle lists, whose fourth corner the host makes in the
  // rectangle-list geometry shader (fixed-function Xenos behaviour the host
  // lacks; the title's own vertex and pixel shaders still run).
  std::uint64_t rectangle_list_expansions{};
  // Fetches of one fetch constant with different filters in one draw, each
  // given its own host sampler (plan_sampler_bindings()).
  std::uint64_t extra_sampler_bindings{};
};

// Optional host features the backend found, each of which an exact Xenos
// mapping depends on. Reported so a capability report states what the host
// actually implements rather than what the backend could do on another
// device.
struct GpuHostFeatures {
  bool known{};  // False for a backend that reports none (NullBackend).
  // Separate front and back stencil references and masks (D3D12 OPTIONS14;
  // core in Vulkan).
  bool independent_front_back_stencil{};
  // A colour blend factor reading the blend constant's alpha (D3D12
  // OPTIONS13 ALPHA_FACTOR; core in Vulkan).
  bool constant_alpha_blend_factor{};
  bool sampler_anisotropy{};
  // Anisotropic minification with point mip selection (D3D12 OPTIONS19;
  // core in Vulkan).
  bool anisotropy_with_point_mip{};
};

// Part 7 of the AC6 Runtime Readiness pass ("GPU capability / silent
// fallback audit"): every unsupported GPU operation must be observable, not
// silently approximated. Each field here corresponds to one category from
// that audit. These counters must reflect reality - never suppressed,
// reclassified, or downgraded just to make a report read as "0" (see the
// reviewer's explicit warning on this point). A correct, fully-supported run
// against a title Xenon genuinely handles end to end should read all zeros;
// any nonzero value is real, actionable evidence of a gap, not noise to be
// hidden.
struct GpuUnsupportedCounters {
  std::uint64_t unknown_packets{};                 // PM4 type-3 packet the command processor did not execute.
  std::uint64_t unknown_registers{};                // Xenos register index outside the known register file.
  std::uint64_t unsupported_fetch_formats{};        // Vertex/texture fetch format the shader lowerer rejects.
  std::uint64_t unsupported_texture_formats{};      // Guest texture format with no host equivalent.
  // The four below are occurrence counts (per draw); Backend::
  // unsupported_configurations() lists each distinct configuration behind
  // them with its own count.
  std::uint64_t unsupported_sampler_behaviors{};    // Bound sampler state with no exact host mapping (see sampler_limitations()).
  std::uint64_t unsupported_shader_instructions{};  // Xenos ALU/CF opcode the translator does not lower.
  std::uint64_t unsupported_shader_features{};      // A recognized-but-unimplemented shader capability.
  std::uint64_t unhandled_resolve_modes{};          // EDRAM->texture resolve configuration with no host path.
  std::uint64_t unhandled_depth_stencil_paths{};    // Depth/stencil format or transfer with no host path.
  std::uint64_t unexpected_ownership_transitions{}; // EDRAM/render-target ownership handoff the planner rejected.
  std::uint64_t failed_resource_barriers{};         // A requested resource barrier/transition that could not be satisfied.
  std::uint64_t fallback_shader_uses{};             // Draws that ran a host substitute instead of the title's own vertex or pixel shader. No production path substitutes one today (failures fail the draw).
  std::uint64_t unsupported_blend_states{};         // Draws whose blend the host cannot express exactly (constant colour and alpha together without an alpha blend factor).

  [[nodiscard]] std::uint64_t total() const noexcept {
    return unknown_packets + unknown_registers + unsupported_fetch_formats +
           unsupported_texture_formats + unsupported_sampler_behaviors +
           unsupported_shader_instructions + unsupported_shader_features +
           unhandled_resolve_modes + unhandled_depth_stencil_paths +
           unexpected_ownership_transitions + failed_resource_barriers +
           fallback_shader_uses + unsupported_blend_states;
  }
};

// Part 9 of the AC6 Runtime Readiness pass ("shader coverage report").
// Shaders are discovered dynamically as a title streams ir::ShaderLoad
// commands - this is a live, cumulative report queryable at any point, not
// a static "every shader known before boot" requirement. The target for a
// fully-supported title is translationFailures == 0 and
// unsupportedShaderInstructions/unsupportedFetchFormats (GpuUnsupportedCounters)
// == 0; like those counters, these must reflect reality, never be tuned to
// read as clean.
struct GpuShaderCoverage {
  std::uint64_t shaders_discovered{};    // Distinct ir::ShaderLoad programs seen.
  std::uint64_t shaders_translated{};    // Successfully lowered to HLSL (may still fail to compile).
  std::uint64_t translation_failures{};  // HlslShaderLowerer::lower() returned incomplete.
  std::uint64_t cache_hits{};            // ShaderCache::get_or_compile() reused a prior compile.
  std::uint64_t cache_misses{};          // ShaderCache::get_or_compile() actually invoked the compiler.
  std::uint64_t cache_disk_hits{};       // Loaded from the persistent shader cache instead.
  std::uint64_t cache_disk_writes{};     // Compiles stored there for later sessions.
};

// Host graphics backends consume Xenon graphics IR, never PM4 directly. Vulkan
// and D3D12 implementations therefore remain replaceable without changing the
// Xenos frontend or Project Gracemeria.
// A finished scan-out sample (Backend::take_scanout_sample()).
struct ScanoutSample {
  std::uint64_t tag{};
  PreparedPresentationFrame image{};
};

class Backend {
 public:
  virtual ~Backend() = default;
  virtual void begin_submission(memory::AddressSpace& memory,
                                Edram& edram) = 0;
  virtual void consume(const ir::Command& command) = 0;
  virtual void end_submission() = 0;
  // Ends a submission whose recorded work need not reach the GPU yet: a
  // barrier inside a ring drain only needs the work before it recorded in
  // order. The next end_submission(), or anything that waits for GPU
  // results, submits it. Backends that cannot defer submit here.
  virtual void end_submission_deferred() { end_submission(); }
  // Makes GPU-authored guest physical memory visible to the CPU on demand.
  // Normal rendering and memexport remain GPU-resident until a CPU consumer
  // explicitly requests the range.
  [[nodiscard]] virtual bool make_guest_memory_cpu_visible(
      std::uint32_t physical_address, std::uint32_t size) = 0;
  // Makes the canonical 10 MiB Xenos EDRAM byte store authoritative by
  // synchronously flushing every native color/depth owner that still contains
  // newer bits. Used for backend migration, captures and save-state/debug
  // checkpoints; normal rendering should keep EDRAM native/GPU-resident.
  [[nodiscard]] virtual bool make_edram_canonical() = 0;
  // Called after a portable capture restores the canonical EDRAM byte store.
  // Native render-target/depth ownership must be discarded so the next use is
  // rehydrated from the restored canonical bytes rather than stale host images.
  [[nodiscard]] virtual bool invalidate_edram_native_state() = 0;
  // Presents an explicit runtime-provided scanout resource. Native window /
  // surface attachment is backend-specific, while frame semantics stay common.
  [[nodiscard]] virtual PresentStatus present(const PresentationFrame& frame) = 0;
  // Draws scan-out of `frame` into an offscreen width x height RGBA8 image and
  // reads it back, as presentation would show it. False where the backend
  // cannot capture.
  [[nodiscard]] virtual bool capture_scanout(const PresentationFrame& frame, std::uint32_t width,
                                             std::uint32_t height,
                                             PreparedPresentationFrame& output) {
    static_cast<void>(frame);
    static_cast<void>(width);
    static_cast<void>(height);
    output.error = "this backend cannot capture scan-out";
    return false;
  }
  // A small scan-out readback that does not wait for the GPU (per-frame
  // diagnostics). Records the scan-out of `frame` as it is now, in order with
  // the work recorded so far, into one of a few persistent staging slots and
  // returns; `tag` comes back with the pixels. False when no sample was taken:
  // every slot is still waiting to be taken, recording failed (last_error()),
  // or the backend cannot sample.
  [[nodiscard]] virtual bool request_scanout_sample(const PresentationFrame& frame,
                                                    std::uint32_t width, std::uint32_t height,
                                                    std::uint64_t tag) {
    static_cast<void>(frame);
    static_cast<void>(width);
    static_cast<void>(height);
    static_cast<void>(tag);
    return false;
  }
  // The oldest requested sample the GPU has finished, if any. Never waits. A
  // sample whose GPU work failed comes back with image.valid false.
  [[nodiscard]] virtual std::optional<ScanoutSample> take_scanout_sample() {
    return std::nullopt;
  }
  // Scan-out followed by `overlay` (null: none), as presentation draws them,
  // into an offscreen RGBA8 image. With `srgb_target` the image is an sRGB
  // render target, as an sRGB swapchain is, and the stored bytes are returned.
  // False where the backend cannot capture.
  [[nodiscard]] virtual bool capture_scanout_overlay(const PresentationFrame& frame,
                                                     std::uint32_t width, std::uint32_t height,
                                                     const OverlayFrame* overlay, bool srgb_target,
                                                     PreparedPresentationFrame& output) {
    if (overlay == nullptr && !srgb_target) return capture_scanout(frame, width, height, output);
    output = {};
    output.error = "this backend cannot capture scan-out with an overlay";
    return false;
  }
  // The host overlay drawn as the last pass of every present (never touching
  // EDRAM or guest memory). Any thread. A null frame draws nothing at no cost.
  // A backend with no presentation keeps the frame and never reports it
  // presented: there is no screen for it to reach.
  virtual void set_overlay(std::shared_ptr<const OverlayFrame> frame) {
    const std::scoped_lock lock(overlay_mutex_);
    overlay_ = std::move(frame);
    overlay_revision_.store(overlay_ ? overlay_->revision : 0u, std::memory_order_release);
  }
  [[nodiscard]] std::shared_ptr<const OverlayFrame> overlay() const {
    const std::scoped_lock lock(overlay_mutex_);
    return overlay_;
  }
  // Revision of the overlay last set (0: none).
  [[nodiscard]] virtual std::uint64_t overlay_revision() const noexcept {
    return overlay_revision_.load(std::memory_order_acquire);
  }
  // Revision of the overlay the last successful present drew (0: it drew none).
  [[nodiscard]] virtual std::uint64_t overlay_revision_presented() const noexcept {
    return overlay_revision_presented_.load(std::memory_order_acquire);
  }
  [[nodiscard]] virtual bool resize_presentation(std::uint32_t width,
                                                 std::uint32_t height) = 0;
  [[nodiscard]] virtual bool presentation_ready() const noexcept = 0;
  // What the most recent failure was (a present that returned Error, a
  // draw that could not be recorded), for diagnostics; empty if none.
  [[nodiscard]] virtual std::string last_error() const { return {}; }
  // Every distinct reason a draw or resolve failed this run, with counts (see
  // GpuFailureLog); last_error() alone keeps only the newest.
  [[nodiscard]] virtual std::vector<GpuFailureReason> failure_reasons() const { return {}; }
  // Every kind of resolve this run and how many wrote only zeros (see
  // GpuResolveCensus).
  [[nodiscard]] virtual std::vector<GpuResolveKind> resolve_census() const { return {}; }
  [[nodiscard]] virtual GpuPerformanceCounters performance_counters() const noexcept {
    return {};
  }
  // See GpuUnsupportedCounters's doc comment. Queryable at any point during
  // or after a run (not just at backend construction, unlike error()), so a
  // capability report can include a live, honest "GPU unsupported
  // operations: N" figure.
  [[nodiscard]] virtual GpuUnsupportedCounters unsupported_counters() const noexcept {
    return {};
  }
  // Each distinct configuration behind the occurrence counters above (see
  // GpuUnsupportedCensus), with its count.
  [[nodiscard]] virtual std::vector<GpuUnsupportedConfiguration> unsupported_configurations()
      const {
    return {};
  }
  [[nodiscard]] virtual std::uint64_t unlisted_unsupported_configurations(
      GpuUnsupportedKind kind) const {
    static_cast<void>(kind);
    return 0u;
  }
  [[nodiscard]] virtual GpuHostFeatures host_features() const noexcept { return {}; }
  // See GpuShaderCoverage's doc comment.
  [[nodiscard]] virtual GpuShaderCoverage shader_coverage() const noexcept {
    return {};
  }

  // GPU/CPU synchronisation points of a ring drain (GraphicsSystem::
  // submit_ring): the command processor began work the guest published, or
  // passed a wait, or raised an interrupt. Hardware reads the guest memory the
  // following commands sample within microseconds of such a point, before
  // CPU code it released can write there; titles rely on it (AC6's movie
  // decoder refills the planes the next draw samples as soon as the interrupt
  // before that draw wakes it). Until end_guest_read_sync(), a backend reads
  // guest memory for the commands it consumes as it stood at the latest
  // sync_guest_reads(). A backend that keeps no copies of guest memory reads
  // it nowhere else, so has nothing to capture.
  virtual void sync_guest_reads() {}
  // GPU V3 shader prefetch: graphics IR the frontend is about to hand over.
  // A backend may start lowering and compiling the shaders it loads, on
  // worker threads, before it consumes them. Called on the frontend thread,
  // concurrently with consumption: an implementation touches only
  // thread-safe state.
  virtual void prefetch_shaders(std::span<const ir::Command> commands) {
    static_cast<void>(commands);
  }
  virtual void end_guest_read_sync() {}

  // GPU writes to guest memory (resolves) reach guest memory without the
  // command processor waiting for each: their readbacks are queued with the
  // work and land as the GPU finishes them. Without `wait` this writes out
  // the ones already finished; with it, it first waits for every one still
  // queued - called before the command processor does anything the guest
  // can observe (a fence write, an interrupt, a memory poll), so the guest
  // never learns the GPU passed a resolve before its bytes are in memory.
  // False on failure (last_error()).
  // Where compiled shaders persist between sessions ("Persistent" shader
  // cache mode); empty keeps them for this session only. A backend that
  // compiles no shaders has nothing to keep.
  virtual void set_shader_cache_directory(const std::string& directory) {
    static_cast<void>(directory);
  }

  [[nodiscard]] virtual bool publish_gpu_writes(bool wait) {
    static_cast<void>(wait);
    return true;
  }

  // When resolves reach guest memory (gpu::ResolveReadback). A backend that
  // keeps no device-side copy of guest memory writes resolves straight into
  // it, so has no readback to schedule.
  virtual void set_resolve_readback(ResolveReadback policy) { static_cast<void>(policy); }

 protected:
  // Presenting backends call this after a successful present with the
  // overlay they drew (null: none).
  void note_overlay_presented(const OverlayFrame* drawn) noexcept {
    overlay_revision_presented_.store(drawn ? drawn->revision : 0u, std::memory_order_release);
  }

 private:
  mutable std::mutex overlay_mutex_{};
  std::shared_ptr<const OverlayFrame> overlay_{};
  std::atomic<std::uint64_t> overlay_revision_{0};
  std::atomic<std::uint64_t> overlay_revision_presented_{0};
};

class NullBackend final : public Backend {
 public:
  void begin_submission(memory::AddressSpace&, Edram&) override {
    command_count_ = 0;
    ++counters_.submissions;
  }
  void consume(const ir::Command& command) override {
    ++command_count_;
    ++counters_.commands;
    if (std::holds_alternative<ir::DrawPacket>(command)) ++counters_.draws;
  }
  void end_submission() override {}
  [[nodiscard]] bool make_guest_memory_cpu_visible(
      std::uint32_t, std::uint32_t) override {
    return true;
  }
  [[nodiscard]] bool make_edram_canonical() override { return true; }
  [[nodiscard]] bool invalidate_edram_native_state() override { return true; }
  [[nodiscard]] PresentStatus present(const PresentationFrame&) override {
    return PresentStatus::NotConfigured;
  }
  [[nodiscard]] bool resize_presentation(std::uint32_t, std::uint32_t) override {
    return false;
  }
  [[nodiscard]] bool presentation_ready() const noexcept override { return false; }
  [[nodiscard]] GpuPerformanceCounters performance_counters() const noexcept override {
    return counters_;
  }
  [[nodiscard]] std::size_t command_count() const noexcept { return command_count_; }

 private:
  std::size_t command_count_{};
  GpuPerformanceCounters counters_{};
};

}  // namespace xenon::gpu

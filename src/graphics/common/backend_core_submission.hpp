#pragma once

// Submission bracketing, guest-memory visibility, presentation and counters
// for BackendCore. Included by backend_core.hpp; see that header for the
// backend hooks.

#include "graphics/common/backend_core.hpp"

namespace xenon::gpu::detail {

template <typename Derived, typename Api>
void BackendCore<Derived, Api>::begin_submission(
    memory::AddressSpace& new_memory, Edram& new_edram) {
  submission_started = std::chrono::steady_clock::now();
  ++performance.submissions;
  command_count = 0;
  draw_count = 0;
  compiled_shader_count = 0;
  if (!ready) return;
  if ((edram && edram != &new_edram) ||
      (memory && memory != &new_memory)) {
    if (!queue.wait_idle()) {
      error = queue.error();
      ready = false;
      return;
    }
  }
  if (edram != &new_edram) {
    render_targets.clear();
    self().forget_backend_render_targets();
    depth_targets.clear();
    render_target_owners.clear();
    depth_target_owners.clear();
    owner_render_targets.clear();
    owner_depth_targets.clear();
    edram_ownership.reset();
    next_edram_owner = 1;
    edram = &new_edram;
  }
  if (memory != &new_memory) {
    textures.clear();
    replaced_texture_keys.clear();
    texture_dirty.clear();
    guest_reads.clear();
    if (!self().initialize_mirror(new_memory)) {
      error = mirror.error();
      ready = false;
      return;
    }
    memory = &new_memory;
    if (!self().bind_guest_memory()) {
      error = resources.error();
      ready = false;
      return;
    }
  }
}

template <typename Derived, typename Api>
void BackendCore<Derived, Api>::end_submission(bool submit) {
  performance.submission_time_ns += static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now() - submission_started).count());
  write_requested_resolve_snapshots();
  if (!ready || !submit) return;
  if (!queue.flush()) {
    error = queue.error();
    ready = false;
  }
}

template <typename Derived, typename Api>
void BackendCore<Derived, Api>::sync_guest_reads() {
  if (!ready || !memory) return;
  guest_reads.gpu_published(mirror.take_published_writes());
  guest_reads.sync(*memory, [this](std::uint64_t key, std::uint32_t base, std::uint32_t size) {
    if (!textures.contains(key)) return GuestReadSync::Tracking::Forget;
    // GPU-authored bytes are current in the mirror, not in guest memory; the
    // draw makes them visible and reads them itself.
    return mirror.has_gpu_dirty(base, size) ? GuestReadSync::Tracking::GpuAuthored
                                            : GuestReadSync::Tracking::Track;
  });
}

template <typename Derived, typename Api>
bool BackendCore<Derived, Api>::make_guest_memory_cpu_visible(
    std::uint32_t physical_address, std::uint32_t size) {
  if (!ready || !memory) return false;
  if (!mirror.make_cpu_visible(physical_address, size)) {
    error = mirror.error();
    return false;
  }
  return true;
}

template <typename Derived, typename Api>
bool BackendCore<Derived, Api>::publish_gpu_writes(bool wait) {
  // No guest memory bound: no resolve can have been queued (valid no-op).
  if (!memory) return true;
  // A lost device runs nothing more. Reporting its writes as published would
  // let the fence behind them claim work the GPU never executed, with or
  // without a readback queued.
  static_cast<void>(queue.completed_value());  // observes a removed device
  if (queue.lost()) {
    error = named("the host GPU device was lost; guest-visible GPU progress cannot be reported");
    ready = false;
    return false;
  }
  if (!mirror.cpu_visibility_pending()) return true;
  if (!ready) {
    // The backend failed (a queue submission or device loss) with resolve
    // readbacks still queued. Their GPU values will never arrive: report
    // failure rather than "published", and do not wait for a fence that may
    // never signal.
    const auto cause = error.empty() ? std::string("backend is no longer ready") : error;
    error = named("GPU writes queued for guest memory cannot be published: " + cause);
    return false;
  }
  if (!mirror.complete_cpu_visibility(wait)) {
    error = named(mirror.error());
    return false;
  }
  if (wait) ++performance.published_gpu_write_waits;
  return true;
}

template <typename Derived, typename Api>
bool BackendCore<Derived, Api>::invalidate_edram_native_state() {
  if (!ready || !edram) return false;
  if (!queue.wait_idle()) {
    error = queue.error();
    ready = false;
    return false;
  }
  // A portable capture has replaced the canonical byte store externally.
  // Forget only ownership: cached native images may be retained, but no tile
  // may remain authoritative until it is explicitly reacquired from canonical
  // EDRAM on the next draw/resolve.
  edram_ownership.reset();
  return true;
}

template <typename Derived, typename Api>
bool BackendCore<Derived, Api>::prepare_scanout(const PresentationFrame& frame,
                                                std::uint32_t width,
                                                std::uint32_t height,
                                                bool srgb_target,
                                                ScanoutPlan& plan) {
  plan = plan_scanout(frame, width, height,
                      presentation.config().preserve_aspect_ratio, srgb_target);
  if (!plan.valid) {
    error = plan.error;
    return false;
  }
  // The scan-out shader reads the mirror by physical address with no bounds
  // check of its own.
  if (std::uint64_t{plan.guest_address} + plan.guest_size >
      memory::kPhysicalMemorySize) {
    error = named("scanout source range is outside physical memory");
    return false;
  }
  // Bytes the CPU wrote since the GPU last saw them are uploaded; bytes the
  // GPU wrote are already current in the mirror. Nothing is read back.
  if (!mirror.synchronize_range(plan.guest_address, plan.guest_size,
                                memory::GpuRangeUsage::Texture)) {
    error = mirror.error().empty() ? named("scanout source upload failed")
                                   : mirror.error();
    return false;
  }
  return true;
}

template <typename Derived, typename Api>
PresentStatus BackendCore<Derived, Api>::present(
    const PresentationFrame& frame, const OverlayFrame* overlay) {
  if (!presentation.ready()) return PresentStatus::NotConfigured;
  if (!ready || !memory) return PresentStatus::Error;
  if (!apply_pending_resize()) return PresentStatus::Error;
  if (!presentation.width() || !presentation.height())
    return PresentStatus::Minimized;
  ScanoutPlan plan{};
  if (!prepare_scanout(frame, presentation.width(), presentation.height(),
                       self().presentation_srgb_target(), plan)) {
    return plan.valid ? PresentStatus::Error : PresentStatus::Unsupported;
  }
  const auto status = self().present_scanout(plan.constants, overlay);
  if ((status == PresentStatus::Error || status == PresentStatus::SurfaceLost) &&
      error.empty())
    error = presentation.error();
  return status;
}

template <typename Derived, typename Api>
bool BackendCore<Derived, Api>::capture_scanout(const PresentationFrame& frame,
                                                std::uint32_t width,
                                                std::uint32_t height,
                                                PreparedPresentationFrame& output,
                                                const OverlayFrame* overlay,
                                                bool srgb_target) {
  output = {};
  if (!ready || !memory) {
    error = named("backend is not ready");
    return false;
  }
  ScanoutPlan plan{};
  if (!prepare_scanout(frame, width, height, srgb_target, plan)) return false;
  return self().capture_scanout_image(plan.constants, output, overlay, srgb_target);
}

template <typename Derived, typename Api>
bool BackendCore<Derived, Api>::request_scanout_sample(const PresentationFrame& frame,
                                                       std::uint32_t width, std::uint32_t height,
                                                       std::uint64_t tag) {
  if (!ready || !memory) {
    error = named("backend is not ready");
    return false;
  }
  ScanoutPlan plan{};
  if (!prepare_scanout(frame, width, height, /*srgb_target=*/false, plan)) return false;
  return self().request_scanout_sample_image(plan.constants, tag);
}

template <typename Derived, typename Api>
std::optional<ScanoutSample> BackendCore<Derived, Api>::take_scanout_sample() {
  return self().take_scanout_sample_image();
}

template <typename Derived, typename Api>
bool BackendCore<Derived, Api>::resize_presentation(std::uint32_t width,
                                                     std::uint32_t height) {
  // Regression (AC6 crashed in the driver on going fullscreen): the window's
  // event thread resized the swapchain - waiting the queue idle, releasing
  // and recreating its back buffers - while the GPU thread was recording and
  // presenting into them. The new size is only recorded here and applied by
  // present(), on the thread that owns the swapchain; a failure to resize is
  // reported by that present.
  std::scoped_lock lock(pending_resize_mutex);
  pending_resize = {width, height};
  return true;
}

template <typename Derived, typename Api>
bool BackendCore<Derived, Api>::apply_pending_resize() {
  std::optional<std::pair<std::uint32_t, std::uint32_t>> size;
  {
    std::scoped_lock lock(pending_resize_mutex);
    size.swap(pending_resize);
  }
  if (!size) return true;
  if (!presentation.resize(size->first, size->second)) {
    error = presentation.error();
    return false;
  }
  return true;
}

template <typename Derived, typename Api>
GpuPerformanceCounters BackendCore<Derived, Api>::performance_counters()
    const noexcept {
  auto result = performance;
  result.shader_cache_misses = compiled_shader_count;
  result.pipeline_cache_misses = self().pipeline_cache_misses();
  result.pipeline_cache_hits = pipeline_cache_hits.load(std::memory_order_relaxed);
  return result;
}

template <typename Derived, typename Api>
GpuUnsupportedCounters BackendCore<Derived, Api>::unsupported_counters()
    const noexcept {
  auto result = unsupported;
  self().add_backend_unsupported_counters(result);
  return result;
}

template <typename Derived, typename Api>
GpuShaderCoverage BackendCore<Derived, Api>::shader_coverage()
    const noexcept {
  GpuShaderCoverage coverage{};
  coverage.shaders_discovered = decoded_shaders.size();
  coverage.translation_failures = shader_translation_failures;
  coverage.shaders_translated =
      coverage.shaders_discovered >= coverage.translation_failures
          ? coverage.shaders_discovered - coverage.translation_failures
          : 0u;
  coverage.cache_hits = shader_cache.hits();
  coverage.cache_disk_hits = shader_cache.disk_hits();
  coverage.cache_disk_writes = shader_cache.disk_writes();
  coverage.cache_misses = shader_cache.misses();
  return coverage;
}

}  // namespace xenon::gpu::detail

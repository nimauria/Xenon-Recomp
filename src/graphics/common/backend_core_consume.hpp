#pragma once

// Command dispatch, Xenos resolves and shader loads for BackendCore. Included
// by backend_core.hpp; see that header for the backend hooks.

#include "graphics/common/backend_core.hpp"
#include "xenon/logging/probe_log.hpp"

namespace xenon::gpu::detail {

// Why a resolve took the CPU path (a readback, a CPU pack and a store each):
// each kind's first occurrence, then a running count of every kind once in
// 512 CPU resolves, on the probe logs' clock. The GPU path is the normal one,
// so these name exactly what still holds a scene's resolves on the CPU.
inline void note_cpu_resolve(std::string_view reason, bool depth, unsigned source_format,
                             unsigned destination_format, std::uint32_t width,
                             std::uint32_t height, std::uint32_t destination) {
  struct Kind {
    std::string reason;
    std::uint64_t count{};
  };
  static std::mutex mutex;
  static std::map<std::uint64_t, Kind> kinds;
  static std::uint64_t total{};
  const std::lock_guard lock(mutex);
  const auto key = (std::uint64_t{std::hash<std::string_view>{}(reason)} << 1u) ^
                   (std::uint64_t{depth} << 63u) ^ (std::uint64_t{source_format} << 56u) ^
                   (std::uint64_t{destination_format} << 48u) ^
                   (std::uint64_t{width} << 24u) ^ height;
  auto [kind, inserted] = kinds.try_emplace(key);
  ++kind->second.count;
  ++total;
  const auto now = static_cast<long long>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count());
  if (inserted) {
    kind->second.reason = std::string(depth ? "depth" : "color") + " fmt " +
                          std::to_string(source_format) + " -> " +
                          std::to_string(destination_format) + " " + std::to_string(width) +
                          "x" + std::to_string(height) + ": " + std::string(reason);
    xenon::logging::append_probe_log("resolve_cpu_path_diag.log",
                                     "%lld first %s (dest=0x%08X)\n", now,
                                     kind->second.reason.c_str(), destination);
  }
  if (total % 512u == 0u) {
    for (const auto& [_, entry] : kinds)
      xenon::logging::append_probe_log("resolve_cpu_path_diag.log", "%lld count %llu %s\n", now,
                                       static_cast<unsigned long long>(entry.count),
                                       entry.reason.c_str());
  }
}

template <typename Derived, typename Api>
void BackendCore<Derived, Api>::consume(const ir::Command& command) {
  // Register writes - most of the stream - neither create nor retire native
  // resources; the rest collect what the GPU has finished with. Collecting at
  // every command queried the GPU fence ~3000 times a frame (a quarter of
  // the backend's consume time replaying AC6's title screen).
  const bool register_state = std::holds_alternative<ir::RegisterWrite>(command) ||
                              std::holds_alternative<ir::RegisterWriteRun>(command);
  if (!register_state) collect_retired_resources();
  ++command_count;
  ++performance.commands;
  // RegisterWrite/DrawPacket/ShaderLoad carry state the host renderer needs.
  // PhysicalMemoryWrite/IndirectBuffer/ShaderPacket/SynchronizationPacket/
  // EventPacket/StatePacket record work the command processor has already
  // executed: memory writes reach guest memory (and its GPU coherency
  // tracking) through AddressSpace, fences and interrupts are delivered, and
  // constant/state packets are re-emitted as RegisterWrites. The renderer has
  // nothing left to do for them. A Type3Packet other than NOP is a packet
  // the command processor did not execute, which is a real gap.
  if (const auto* packet = std::get_if<ir::Type3Packet>(&command)) {
    if (packet->opcode == Type3Opcode::Nop) return;
    ++unsupported.unknown_packets;
    xenon::logging::Logger::instance().log_if_enabled(
        xenon::logging::Level::Warning, "gpu", [&] {
          return "unexecuted PM4 type-3 packet (opcode=0x" +
                 [](std::uint32_t value) {
                   char text[8];
                   std::snprintf(text, sizeof(text), "%02X", value);
                   return std::string(text);
                 }(static_cast<std::uint32_t>(packet->opcode)) +
                 ", " + std::to_string(packet->payload.size()) + " dwords)";
        });
    return;
  }
  if (!register_state && !std::holds_alternative<ir::DrawPacket>(command) &&
      !std::holds_alternative<ir::ShaderLoad>(command)) {
    return;
  }
  if (const auto* write = std::get_if<ir::RegisterWrite>(&command)) {
    resource_state.apply(*write);
  } else if (const auto* run = std::get_if<ir::RegisterWriteRun>(&command)) {
    resource_state.apply(*run);
  }
  if (const auto* draw = std::get_if<ir::DrawPacket>(&command)) {
    ++draw_count;
    ++performance.draws;
    {
      static std::atomic<int> _draw_diag_count{0};
      const int _n = _draw_diag_count.fetch_add(1) + 1;
      // First 10 in full, then a running total every 1000 draws.
      if (_n <= 10 || _n % 1000 == 0) {
        xenon::logging::append_probe_log(
            "draw_calls_diag.log",
            "%.*s draw #%d: index_count=%u primitive=%d source=%d vs_valid=%d ps_valid=%d\n",
            static_cast<int>(Api::kName.size()), Api::kName.data(), _n, draw->index_count,
            static_cast<int>(draw->primitive_type), static_cast<int>(draw->source),
            draw->vertex_shader.valid, draw->pixel_shader.valid);
      }
    }
    const auto state = resource_state.snapshot();
    // The slow-draw report goes to a probe log; without probe logs no clock
    // is read per draw.
    const bool timed = xenon::logging::probe_logs_enabled();
    const auto draw_start =
        timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const auto report_slow = [&](const char* kind) {
      if (!timed) return;
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - draw_start)
                          .count();
      if (ms >= 50)
        xenon::logging::append_probe_log(
            "ir_timing_diag.log",
            "%s %lld ms: primitive=%d source=%d index_count=%u vs=%016llX ps=%016llX "
            "scissor=(%d,%d)-(%d,%d) viewport scale=(%g,%g) offset=(%g,%g) pitch=%u "
            "msaa=%u color0 base=%u format=%u (enabled %d mask=0x%X blend=%d) "
            "depth base=%u (test %d write %d) cull=(%d,%d) alpha=(%d,%d) "
            "window offset=(%d,%d) drawable_bottom=%d\n",
            kind, static_cast<long long>(ms), static_cast<int>(draw->primitive_type),
            static_cast<int>(draw->source), draw->index_count,
            static_cast<unsigned long long>(draw->vertex_shader.hash),
            static_cast<unsigned long long>(draw->pixel_shader.hash), state.raster.scissor_left,
            state.raster.scissor_top, state.raster.scissor_right, state.raster.scissor_bottom,
            state.raster.viewport.x_scale, state.raster.viewport.y_scale,
            state.raster.viewport.x_offset, state.raster.viewport.y_offset,
            unsigned(state.raster.surface_pitch), unsigned(state.raster.msaa_samples_log2),
            unsigned(state.color_targets[0].base_tile), unsigned(state.color_targets[0].format),
            int(state.color_targets[0].enabled),
            unsigned(state.color_targets[0].write_mask), int(state.color_targets[0].blend.enabled),
            unsigned(state.depth_target.base_tile), int(state.depth_target.test_enabled),
            int(state.depth_target.write_enabled), int(state.raster.cull_front),
            int(state.raster.cull_back), int(state.pixel_control.alpha_test_enabled),
            int(state.pixel_control.alpha_to_mask_enabled), state.raster.window_offset_x,
            state.raster.window_offset_y, state.raster.drawable_bottom);
    };
    // A failure sets `error`; count it, and keep an earlier error when
    // this command succeeded.
    auto previous_error = std::move(error);
    error.clear();
    draw_skip_reason = nullptr;
    const bool resolve = state.edram_mode == EdramMode::Copy;
    if (resolve) {
      if (tracing()) {
        const auto& copy = state.copy;
        const auto source = copy.copies_depth() ? state.depth_target.base_tile
                                                : state.color_targets[copy.source_select & 3u].base_tile;
        const auto source_format = copy.copies_depth()
                                       ? state.depth_target.format
                                       : state.color_targets[copy.source_select & 3u].format;
        char line[320];
        std::snprintf(line, sizeof(line),
                      "#%llu resolve source=%u base=%u fmt=%u pitch=%u msaa=%u samples=%u "
                      "scissor=(%d,%d)-(%d,%d) window_offset=(%d,%d) to 0x%08X pitch=%u height=%u "
                      "fmt=%u command=%u clear color=%d(0x%08X) depth=%d(0x%08X)",
                      static_cast<unsigned long long>(trace_index), unsigned(copy.source_select),
                      unsigned(source), unsigned(source_format),
                      unsigned(state.raster.surface_pitch),
                      unsigned(state.raster.msaa_samples_log2), unsigned(copy.sample_select),
                      state.raster.scissor_left, state.raster.scissor_top,
                      state.raster.scissor_right, state.raster.scissor_bottom,
                      state.raster.window_offset_x, state.raster.window_offset_y,
                      unsigned(copy.destination_base), unsigned(copy.destination_pitch),
                      unsigned(copy.destination_height), unsigned(copy.destination_format),
                      unsigned(copy.command), int(copy.color_clear_enabled),
                      unsigned(copy.color_clear[0]), int(copy.depth_clear_enabled),
                      unsigned(copy.depth_clear));
        trace(line);
      }
      perf::add(perf::Counter::Resolves, 1u);
      if (post_pass_history_enabled()) post_pass_history().add(describe_post_resolve(state));
      consume_resolve(state);
      if (tracing() && !error.empty()) trace("  resolve failed: " + error);
      report_slow("resolve");
      // The next resolve's trail starts here.
      perf::note_draw_run(draw_trail_count);
      draw_trail_count = 0;
    } else {
      note_draw(*draw, state);
      if (post_pass_history_enabled()) record_post_pass(*draw, state);
      perf::add(perf::Counter::Draws, 1u);
      consume_draw(draw, state);
      if (tracing() && !error.empty()) trace("  draw failed: " + error);
      report_slow("draw");
    }
    if (post_pass_history_enabled()) {
      post_pass_history().finished_draw(
          draw->register_generation,
          !error.empty() ? std::string_view(error)
                         : std::string_view(draw_skip_reason ? draw_skip_reason : ""));
    }
    if (error.empty()) {
      if (resolve) ++performance.resolve_operations;
      error = std::move(previous_error);
    } else {
      ++(resolve ? performance.failed_resolves : performance.failed_draws);
      // The first 64 of each reason, then every 1000th: a draw that fails
      // every frame stays readable in the log; the stop report has totals.
      const auto occurrence = failure_log.record(error, resolve);
      if (occurrence != 0u && (occurrence <= 64u || occurrence % 1000u == 0u)) {
        xenon::logging::Logger::instance().log(
            xenon::logging::Level::Error, "gpu",
            std::string(resolve ? "resolve" : "draw") + " failed (#" +
                std::to_string(occurrence) + " of this reason): " + error);
      }
    }
    if (resolve) return;
  }
  if (const auto* load = std::get_if<ir::ShaderLoad>(&command)) {
    consume_shader_load(load);
  }
}

template <typename Derived, typename Api>
void BackendCore<Derived, Api>::consume_resolve(
    const DrawResourceState& state) {
  if (!memory) {
    error = named("Xenos resolve has no bound guest memory");
    return;
  }
  const auto& resolve_vertices = state.vertex_buffers[0][0];
  if (!resolve_vertices || !resolve_vertices->valid ||
      resolve_vertices->size_dwords != 6u) {
    error = named("Xenos resolve has no valid rectangle vertices");
    return;
  }
  // Resolve rectangles are read by the CPU-side common planner from the
  // conventional six-dword vertex stream. If that stream was produced by
  // an earlier memexport, download only those bytes before decoding it.
  if (!mirror.make_cpu_visible(
          resolve_vertices->physical_address, 6u * sizeof(std::uint32_t),
          memory::GpuRangeUsage::CommandData)) {
    error = mirror.error();
    return;
  }
  std::array<std::byte, 6u * sizeof(std::uint32_t)>
      resolve_vertex_snapshot{};
  const auto resolve_vertex_base =
      state.vertex_buffers[0][0]->physical_address;
  if (!memory->copy_physical_range(resolve_vertex_base,
                                   resolve_vertex_snapshot)) {
    error = named("resolve vertex snapshot is outside physical memory");
    return;
  }
  const auto resolve_plan =
      plan_resolve(state, resolve_vertex_snapshot, resolve_vertex_base);
  if (!resolve_plan.valid) {
    error = named(resolve_plan.error);
    return;
  }
  const auto& rectangle = resolve_plan.rectangle;
  static const auto activity_key = xenon::logging::intern_activity(
      {"gpu", "resolve", {"dest", "rect_wh", "fmt_depth_samples", "clear"}, false});
  xenon::logging::ActivityScope activity(
      activity_key,
      {resolve_plan.copy.destination_base,
       std::uint64_t(std::uint32_t(rectangle.right - rectangle.left)) |
           (std::uint64_t(std::uint32_t(rectangle.bottom - rectangle.top)) << 16u),
       std::uint64_t(resolve_plan.copy.destination_format) |
           (std::uint64_t(resolve_plan.depth ? 1u : 0u) << 8u) |
           (std::uint64_t(resolve_plan.samples) << 16u),
       std::uint64_t(resolve_plan.copy.color_clear_enabled ? 1u : 0u) |
           (std::uint64_t(state.copy.depth_clear_enabled ? 2u : 0u))});
  // Every resolve: where the guest asked EDRAM to be copied, on the probe
  // logs' clock, so a screen that samples a stale copy can be traced back.
  xenon::logging::append_probe_log(
      "resolve_diag.log",
      "%lld resolve dest=0x%08X pitch=%u height=%u fmt=%u cmd=%u depth=%u samples=%u "
      "rect=(%d,%d)-(%d,%d) surface_pitch=%u color_tile=%u clear=%u\n",
      static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now().time_since_epoch())
                                 .count()),
      resolve_plan.copy.destination_base, unsigned(resolve_plan.copy.destination_pitch),
      unsigned(resolve_plan.copy.destination_height),
      unsigned(resolve_plan.copy.destination_format), unsigned(resolve_plan.copy.command),
      resolve_plan.depth ? 1u : 0u, unsigned(resolve_plan.samples), rectangle.left,
      rectangle.top, rectangle.right, rectangle.bottom, unsigned(state.raster.surface_pitch),
      unsigned(state.color_targets[resolve_plan.source_color_slot].base_tile),
      resolve_plan.copy.color_clear_enabled ? 1u : 0u);
  if (rectangle.empty()) return;
  if (state.copy.command != CopyCommand::Raw &&
      state.copy.command != CopyCommand::Convert) {
    error = named("Xenos resolve command is unsupported");
    ++unsupported.unhandled_resolve_modes;
    return;
  }
  const auto samples = resolve_plan.samples;
  if (resolve_plan.depth) {
    const auto format = static_cast<DepthRenderTargetFormat>(
        state.depth_target.format);
    DepthTargetImage* source = nullptr;
    std::uint64_t source_key{};
    for (auto& [key, candidate] : depth_targets) {
      const auto& surface = candidate->surface();
      if (surface.base_tile != state.depth_target.base_tile ||
          surface.pitch_pixels != state.raster.surface_pitch ||
          surface.msaa != samples || !surface.depth ||
          candidate->guest_format() != format ||
          candidate->height() <
              static_cast<std::uint32_t>(rectangle.bottom)) {
        continue;
      }
      if (!source || candidate->height() < source->height()) {
        source = candidate.get();
        source_key = key;
      }
    }
    // As for color: with no native image of this surface, the resolve
    // reads canonical EDRAM once the owners of its tiles have returned them.
    const EdramSurfaceLayout canonical_surface{
        state.depth_target.base_tile, state.raster.surface_pitch,
        static_cast<std::uint32_t>(rectangle.bottom), samples, false, true};
    const EdramSurfaceRegion depth_region{rectangle.left, rectangle.top, rectangle.right,
                                          rectangle.bottom};
    if (source && !acquire_depth_ownership(source_key, *source, source->surface())) return;
    // When one native depth image owns every tile, the resolve runs on the GPU
    // out of it, as a color resolve does: shadow maps and AC6's depth copies
    // for depth of field took a readback, a CPU pack and a store each.
    std::string cpu_reason = "no native depth image owns every tile";
    if (auto* owner = source ? source : single_depth_owner(canonical_surface, depth_region)) {
      const auto gpu = plan_gpu_depth_resolve(resolve_plan, format, canonical_surface,
                                              owner->surface(), owner->host_msaa(),
                                              owner->guest_format());
      cpu_reason = gpu.error;
      if (gpu.valid) {
        // Bytes of the touched pages outside the rectangle keep their CPU
        // values; the pass writes the rectangle's words over them.
        if (!mirror.synchronize_range(gpu.range_address, gpu.range_size,
                                      memory::GpuRangeUsage::RenderReadback)) {
          error = mirror.error();
          return;
        }
        if (!self().gpu_depth_resolve(*owner, gpu)) return;
        mirror.mark_gpu_write(gpu.range_address, gpu.range_size);
        note_gpu_guest_write(gpu.range_address, gpu.range_size);
        note_backend_write(texture_dirty, guest_reads, gpu.range_address, gpu.range_size);
        snapshot_resolve(resolve_plan.copy, rectangle, gpu.range_address, gpu.range_size, true,
                         false);
        // Guest code may read what it resolved; the copy lands with the work
        // (unless the title's module says its CPU never does).
        if (resolve_readback == ResolveReadback::Always &&
            !mirror.queue_cpu_visibility(gpu.range_address, gpu.range_size,
                                         memory::GpuRangeUsage::RenderReadback)) {
          error = mirror.error();
          return;
        }
        ++performance.gpu_depth_resolves;
        note_resolve(true, static_cast<std::uint8_t>(format), resolve_plan.copy.destination_format,
                     rectangle, false,
                     std::string("GPU path, ") + (source ? "native depth target" : "single owner") +
                         ", RB_DEPTH_CLEAR 0x" + hex_word(state.copy.depth_clear) +
                         (state.copy.depth_clear_enabled ? " (clears after)" : ""),
                     resolve_plan.copy.destination_base);
        (void)clear_depth_resolve_region(state, rectangle, samples);
        return;
      }
    }
    note_cpu_resolve(cpu_reason, true, static_cast<unsigned>(format),
                     resolve_plan.copy.destination_format,
                     static_cast<std::uint32_t>(rectangle.right - rectangle.left),
                     static_cast<std::uint32_t>(rectangle.bottom - rectangle.top),
                     resolve_plan.copy.destination_base);
    if (!source && !make_region_canonical(canonical_surface, depth_region)) return;
    if (resolve_plan.selected_sample_count != 1) {
      error = named("Xenos depth resolve selected multiple samples");
      return;
    }
    std::uint32_t guest_sample{};
    while (guest_sample < 4 &&
           !(resolve_plan.guest_sample_mask & (1u << guest_sample))) {
      ++guest_sample;
    }
    if (guest_sample >= 4) {
      error = named("Xenos depth resolve selected no sample");
      return;
    }
    std::vector<std::uint32_t> readback;
    std::uint32_t row_pitch{};
    if (source) {
      if (!source->readback_sample(
              queue, guest_sample, rectangle.left, rectangle.top,
              rectangle.right, rectangle.bottom, readback, row_pitch)) {
        error = source->error();
        return;
      }
    } else {
      const auto region_width = static_cast<std::uint32_t>(rectangle.right - rectangle.left);
      const auto region_height = static_cast<std::uint32_t>(rectangle.bottom - rectangle.top);
      readback.assign(std::size_t(region_width) * region_height, 0u);
      row_pitch = region_width * 4u;
      if (!resolve_edram_raw(*edram, canonical_surface,
                             static_cast<std::uint32_t>(rectangle.left),
                             static_cast<std::uint32_t>(rectangle.top), region_width,
                             region_height, guest_sample,
                             std::as_writable_bytes(std::span(readback)), row_pitch)) {
        error = named("Xenos depth resolve could not read canonical EDRAM");
        return;
      }
    }
    const auto written = write_depth_resolve(
        resolve_plan.copy, format, rectangle, readback, row_pitch,
        *memory);
    if (!written.valid) {
      error = written.error;
      return;
    }
    note_resolve(true, static_cast<std::uint8_t>(format), resolve_plan.copy.destination_format,
                 rectangle,
                 std::all_of(readback.begin(), readback.end(),
                             [](std::uint32_t word) { return word == 0u; }),
                 std::string(source ? "native depth target" : "canonical EDRAM") +
                     ", RB_DEPTH_CLEAR 0x" + hex_word(state.copy.depth_clear) +
                     (state.copy.depth_clear_enabled ? " (clears after)" : ""),
                 resolve_plan.copy.destination_base);
    note_backend_write(texture_dirty, guest_reads, written.modified_address,
                       written.modified_size);
    snapshot_resolve(resolve_plan.copy, rectangle, written.modified_address,
                     written.modified_size, true, true);
    if (!clear_depth_resolve_region(state, rectangle, samples))
      return;
    return;
  }
  const auto source_slot =
      static_cast<std::size_t>(resolve_plan.source_color_slot);
  const auto& target = state.color_targets[source_slot];
  const auto format = static_cast<ColorRenderTargetFormat>(target.format);
  const auto raw_format = raw_resolve_texture_format(format);
  if (state.copy.command == CopyCommand::Raw &&
      (!raw_format || *raw_format != state.copy.destination_format)) {
    error = named("Xenos raw resolve source and destination formats differ");
    return;
  }
  RenderTargetImage* source = nullptr;
  std::uint64_t source_key{};
  for (auto& [key, candidate] : render_targets) {
    const auto& surface = candidate->surface();
    if (surface.base_tile != target.base_tile ||
        surface.pitch_pixels != state.raster.surface_pitch ||
        surface.msaa != samples || surface.depth ||
        surface.is_64bpp != color_render_target_is_64bpp(format) ||
        candidate->format() != Api::native_color_format(format) ||
        candidate->height() < static_cast<std::uint32_t>(rectangle.bottom)) {
      continue;
    }
    if (!source || candidate->height() < source->height()) {
      source = candidate.get();
      source_key = key;
    }
  }
  // On Xenos a resolve reads EDRAM itself, whatever last wrote it: a draw
  // through another view of the same tiles, a clear, or nothing at all.
  const EdramSurfaceLayout canonical_surface{
      target.base_tile, state.raster.surface_pitch,
      static_cast<std::uint32_t>(rectangle.bottom), samples,
      color_render_target_is_64bpp(format), false};
  const EdramSurfaceRegion resolve_region{rectangle.left, rectangle.top,
                                          rectangle.right, rectangle.bottom};
  if (source && !acquire_color_ownership(source_key, *source, source->surface())) return;
  // When one native image owns every tile, the resolve runs on the GPU out of
  // that image, through the EDRAM mapping when it is another view of the
  // tiles (AC6 resolves its 640x360 4x MSAA scene as a 1280x720 surface).
  // Nothing is flushed to canonical EDRAM or read back to convert.
  std::string cpu_reason;
  auto* owner = source ? source : single_color_owner(canonical_surface, resolve_region);
  if (!owner) cpu_reason = describe_missing_color_owner(canonical_surface, resolve_region);
  if (owner) {
    const auto gpu = plan_gpu_color_resolve(resolve_plan, format, canonical_surface,
                                            owner->surface(), owner->host_msaa(),
                                            owner->guest_format());
    cpu_reason = gpu.valid ? "the clear after it has no GPU form" : gpu.error;
    GpuClearConstants clear{};
    if (gpu.valid && (!state.copy.color_clear_enabled ||
                      plan_gpu_color_clear(resolve_plan, format, canonical_surface,
                                           owner->surface(), owner->host_msaa(), clear))) {
      // Bytes of the touched pages outside the rectangle keep their CPU
      // values; the pass writes the rectangle's pixels over them.
      if (!mirror.synchronize_range(gpu.range_address, gpu.range_size,
                                    memory::GpuRangeUsage::RenderReadback)) {
        error = mirror.error();
        return;
      }
      if (!self().gpu_color_resolve(*owner, gpu)) return;
      mirror.mark_gpu_write(gpu.range_address, gpu.range_size);
      note_gpu_guest_write(gpu.range_address, gpu.range_size);
      note_backend_write(texture_dirty, guest_reads, gpu.range_address, gpu.range_size);
      snapshot_resolve(state.copy, rectangle, gpu.range_address, gpu.range_size, false, false);
      if (state.copy.color_clear_enabled && !self().gpu_color_clear(*owner, clear)) return;
      // Guest code may read what it resolved, and it reads CPU memory. The
      // copy is queued with the work and lands as the GPU finishes it; the
      // command processor waits for it only before the guest can observe
      // the GPU having passed this point (Backend::publish_gpu_writes()).
      // Waiting here instead cost a GPU round trip per resolve, dozens a frame.
      // With ResolveReadback::OnRequest the bytes stay GPU-owned until Xenon
      // itself reads them (make_guest_memory_cpu_visible()).
      if (resolve_readback == ResolveReadback::Always &&
          !mirror.queue_cpu_visibility(gpu.range_address, gpu.range_size,
                                       memory::GpuRangeUsage::RenderReadback)) {
        error = mirror.error();
        return;
      }
      ++performance.gpu_resolves;
      // Its bytes are not in guest memory yet, so the census counts it
      // without a content scan.
      note_resolve(false, static_cast<std::uint8_t>(format), state.copy.destination_format,
                   rectangle, false, source ? "GPU path" : "GPU path, single owner",
                   state.copy.destination_base);
      trace_resolve_image(state.copy, rectangle);
      probe_full_frame_resolve(source ? "gpu" : "gpu-single-owner", state.copy.destination_base,
                               rectangle, source ? source_key : 0u,
                               owner->height());
      // A depth clear sets its error itself; the color resolve is done.
      (void)clear_depth_resolve_region(state, rectangle, samples);
      return;
    }
  }
  note_cpu_resolve(cpu_reason, false, static_cast<unsigned>(format),
                   state.copy.destination_format,
                   static_cast<std::uint32_t>(rectangle.right - rectangle.left),
                   static_cast<std::uint32_t>(rectangle.bottom - rectangle.top),
                   state.copy.destination_base);
  // Otherwise whichever images own the rectangle's tiles return them to
  // canonical EDRAM and the resolve reads them there. Failing the resolve
  // instead left AC6's front buffer unwritten, and the screen black.
  if (!source && !make_region_canonical(canonical_surface, resolve_region)) return;
  // One guest sample of the rectangle, in the native host color layout a
  // render target readback has.
  const auto read_sample = [&](std::uint32_t sample, std::vector<std::byte>& pixels,
                               std::uint32_t& pitch) {
    if (source) {
      if (source->readback_sample(queue, sample, rectangle.left, rectangle.top,
                                  rectangle.right, rectangle.bottom, pixels, pitch))
        return true;
      error = source->error();
      return false;
    }
    const auto region_width = static_cast<std::uint32_t>(rectangle.right - rectangle.left);
    const auto region_height = static_cast<std::uint32_t>(rectangle.bottom - rectangle.top);
    const auto canonical_pitch = region_width * (canonical_surface.is_64bpp ? 8u : 4u);
    std::vector<std::byte> canonical(std::size_t(canonical_pitch) * region_height);
    pitch = region_width * color_host_bytes_per_pixel(format);
    pixels.assign(std::size_t(pitch) * region_height, std::byte{});
    if (resolve_edram_raw(*edram, canonical_surface, static_cast<std::uint32_t>(rectangle.left),
                          static_cast<std::uint32_t>(rectangle.top), region_width,
                          region_height, sample, canonical, canonical_pitch) &&
        edram_color_to_host(format, region_width, region_height, canonical, canonical_pitch,
                            pixels, pitch))
      return true;
    error = named("Xenos resolve could not read canonical EDRAM");
    return false;
  };
  // A native average needs a native image; from canonical EDRAM every
  // sample is read and averaged explicitly.
  auto guest_sample_mask = resolve_plan.guest_sample_mask;
  if (resolve_plan.native_color_average && !source)
    guest_sample_mask = (1u << (1u << static_cast<unsigned>(samples))) - 1u;
  std::vector<std::byte> readback;
  std::uint32_t row_pitch{};
  if (resolve_plan.native_color_average && source) {
    if (!source->readback(queue, rectangle.left, rectangle.top,
                          rectangle.right, rectangle.bottom, readback,
                          row_pitch)) {
      error = source->error();
      return;
    }
  } else {
    std::array<std::uint32_t, 4> selected_samples{};
    std::uint32_t selected_count{};
    for (std::uint32_t guest_sample = 0; guest_sample < 4; ++guest_sample) {
      if (guest_sample_mask & (1u << guest_sample)) {
        selected_samples[selected_count] = guest_sample;
        ++selected_count;
      }
    }
    if (selected_count == 1) {
      if (!read_sample(selected_samples[0], readback, row_pitch)) return;
    } else if (selected_count == 2 || selected_count == 4) {
      std::vector<std::byte> first;
      std::vector<std::byte> second;
      std::uint32_t first_pitch{};
      std::uint32_t second_pitch{};
      if (!read_sample(selected_samples[0], first, first_pitch) ||
          !read_sample(selected_samples[1], second, second_pitch)) return;
      const auto width = static_cast<std::uint32_t>(rectangle.right -
                                                    rectangle.left);
      const auto height = static_cast<std::uint32_t>(rectangle.bottom -
                                                     rectangle.top);
      if (!average_host_color_samples(format, width, height, first,
                                      first_pitch, second, second_pitch,
                                      readback, row_pitch)) {
        error = named("Xenos selected-sample resolve averaging failed");
        return;
      }
      if (selected_count == 4) {
        std::vector<std::byte> third;
        std::vector<std::byte> fourth;
        std::vector<std::byte> second_average;
        std::vector<std::byte> all_average;
        std::uint32_t third_pitch{};
        std::uint32_t fourth_pitch{};
        std::uint32_t second_average_pitch{};
        std::uint32_t all_average_pitch{};
        if (!read_sample(selected_samples[2], third, third_pitch) ||
            !read_sample(selected_samples[3], fourth, fourth_pitch) ||
            !average_host_color_samples(
                format, width, height, third, third_pitch, fourth,
                fourth_pitch, second_average, second_average_pitch) ||
            !average_host_color_samples(
                format, width, height, readback, row_pitch,
                second_average, second_average_pitch, all_average,
                all_average_pitch)) {
          error =
              named("Xenos four-sample resolve averaging failed");
          return;
        }
        readback = std::move(all_average);
        row_pitch = all_average_pitch;
      }
    } else {
      error = named("Xenos resolve selected an unsupported sample set");
      ++unsupported.unhandled_resolve_modes;
      return;
    }
  }
  const auto written = state.copy.command == CopyCommand::Convert ||
                               color_host_requires_conversion(format)
      ? write_converted_resolve(state.copy, format, rectangle, readback,
                                row_pitch, *memory)
      : write_raw_resolve(state.copy, rectangle, readback, row_pitch,
                          *memory);
  if (!written.valid) {
    error = written.error;
    return;
  }
  note_backend_write(texture_dirty, guest_reads, written.modified_address, written.modified_size);
  snapshot_resolve(state.copy, rectangle, written.modified_address, written.modified_size, false,
                   true);
  // Keep resolve correctness failures separate from presentation failures.
  note_resolve(false, static_cast<std::uint8_t>(format), state.copy.destination_format,
               rectangle,
               std::all_of(readback.begin(), readback.end(),
                           [](std::byte byte) { return byte == std::byte{}; }),
               source ? "readback of native target" : "canonical EDRAM",
               state.copy.destination_base, readback);
  trace_resolve_image(state.copy, rectangle);
  probe_full_frame_resolve(source ? "native-readback" : "canonical", state.copy.destination_base,
                           rectangle, source ? source_key : 0u, source ? source->height() : 0u);
  // When probe logging is explicitly enabled, sample the first few resolves
  // on both sides of the native-readback -> guest-memory boundary. This is
  // intentionally bounded: AC6 resolves every frame, and an unbounded byte
  // audit would distort the performance issue it is meant to diagnose.
  static std::atomic_uint32_t resolve_content_probe_count{};
  const auto resolve_content_probe =
      resolve_content_probe_count.fetch_add(1u, std::memory_order_relaxed);
  if (resolve_content_probe < 64u) {
    std::size_t source_nonzero{};
    for (const auto byte : readback) {
      if (byte != std::byte{}) ++source_nonzero;
    }
    std::vector<std::byte> destination_snapshot(written.modified_size);
    const auto destination_read =
        written.modified_size == 0u ||
        memory->copy_physical_range(written.modified_address,
                                    destination_snapshot);
    std::size_t destination_nonzero{};
    if (destination_read) {
      for (const auto byte : destination_snapshot) {
        if (byte != std::byte{}) ++destination_nonzero;
      }
    }
    xenon::logging::append_probe_log(
        "resolve_content_diag.log",
        "resolve #%u source_nonzero=%zu/%zu destination=0x%08X+0x%X "
        "destination_read=%u destination_nonzero=%zu/%zu format=%u "
        "copy_command=%u samples=%u rectangle=(%d,%d)-(%d,%d)\n",
        resolve_content_probe + 1u, source_nonzero, readback.size(),
        written.modified_address, written.modified_size,
        destination_read ? 1u : 0u, destination_nonzero,
        destination_snapshot.size(), static_cast<unsigned>(format),
        static_cast<unsigned>(state.copy.command),
        static_cast<unsigned>(samples), rectangle.left, rectangle.top,
        rectangle.right, rectangle.bottom);
  }
  if (state.copy.color_clear_enabled && !source) {
    // The rectangle is already canonical: clear it there.
    if (!clear_edram_surface_region(*edram, canonical_surface, rectangle.left, rectangle.top,
                                    rectangle.right, rectangle.bottom,
                                    state.copy.color_clear)) {
      error = named("regional color resolve clear failed");
      return;
    }
    edram_ownership.make_canonical_region(canonical_surface, resolve_region);
  } else if (state.copy.color_clear_enabled) {
    const auto owner = render_target_owners.find(source_key);
    // Only the source's tiles under the cleared rectangle go back to
    // canonical storage to be cleared; the source keeps the rest.
    std::vector<std::uint16_t> cleared_tiles;
    if (owner != render_target_owners.end()) {
      for (const auto tile : covered_edram_tiles(
               source->surface(),
               {rectangle.left, rectangle.top, rectangle.right, rectangle.bottom}))
        if (edram_ownership.owner(tile) == owner->second) cleared_tiles.push_back(tile);
    }
    if (owner == render_target_owners.end() ||
        !flush_owner_tiles(owner->second, cleared_tiles) ||
        !clear_edram_surface_region(
            *edram, source->surface(), rectangle.left,
            rectangle.top, rectangle.right, rectangle.bottom,
            state.copy.color_clear)) {
      if (error.empty())
        error = named("regional color resolve clear failed");
      return;
    }
    edram_ownership.make_canonical_region(
        source->surface(), {rectangle.left, rectangle.top,
                            rectangle.right, rectangle.bottom});
  }
  if (!clear_depth_resolve_region(state, rectangle, samples)) return;
  return;
}

template <typename Derived, typename Api>
void BackendCore<Derived, Api>::consume_shader_load(
    const ir::ShaderLoad* load) {
  // Titles reload the same microcode many times a frame (AC6: every draw
  // batch). Everything below depends only on the program - its decode, the
  // lowering, the compile and its outcome - so a program is handled once,
  // and a repeat load only makes it current again, which the frontend
  // already tracks through ShaderReference.
  if (!load->decoded || !handled_shader_loads.insert(load->program.hash()).second) return;
  const DecodedShader& decoded = *load->decoded;
  shader_textures[load->program.hash()] = decoded.reflection.texture_fetch_constants;
  shader_sampler_bindings[load->program.hash()] = decoded.reflection.sampler_bindings;
#ifdef XENON_HAS_DXC
  decoded_shaders[load->program.hash()] = decoded;
  ShaderCompileOptions options{};
  options = guest_shader_options();
  // Usually lowered and compiled already, on a worker, since the frontend
  // decoded the load (prefetch_shaders()); otherwise this waits for it -
  // a draw never goes ahead without its shader.
  std::shared_ptr<const LoweredShader> lowered_shader;
  std::shared_ptr<const CompiledShader> prefetched;
  if (shader_prefetch) {
    shader_prefetch->prefetch(
        load->program.hash(),
        [decoded = load->decoded, lowering = with_guest_segments({})] {
          return HlslShaderLowerer::lower(*decoded, lowering);
        },
        options);
    const auto wait_start = std::chrono::steady_clock::now();
    auto prepared = shader_prefetch->prepared(load->program.hash());
    perf::add(perf::Counter::ShaderWaitNs,
              static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::chrono::steady_clock::now() - wait_start)
                                             .count()));
    perf::add(perf::Counter::ShaderWaits, 1u);
    if (!prepared || !prepared->lowered) {
      ++shader_translation_failures;
      error = prepared && !prepared->error.empty()
                  ? named("shader lowering failed: " + prepared->error)
                  : named("shader prefetch ended before the shader was prepared");
      return;
    }
    lowered_shader = prepared->lowered;
    prefetched = prepared->compiled;
  } else {
    lowered_shader = std::make_shared<const LoweredShader>(
        HlslShaderLowerer::lower(decoded, with_guest_segments({})));
  }
  const auto& lowered = *lowered_shader;
  dump_shader(load->program, lowered.hlsl);
  unsupported.unsupported_shader_instructions += lowered.unsupported_instructions;
  unsupported.unsupported_shader_features += lowered.unsupported_features;
  unsupported.unsupported_fetch_formats += lowered.unsupported_fetch_formats;
  if (!lowered.complete) {
    // Do not even attempt to compile an incomplete lowering - it would
    // only fail again with a generic "compilation failed" that discards
    // the specific, already-known reason lower() recorded.
    ++shader_translation_failures;
    error = lowered.diagnostics.empty() ? std::string(Api::kShaderBinaryName) + " shader lowering failed"
                                               : lowered.diagnostics.front();
    xenon::logging::Logger::instance().log_if_enabled(
        xenon::logging::Level::Warning, "gpu", [&] {
          return "shader lowering failed (hash=" + std::to_string(load->program.hash()) +
                 "): " + error;
        });
  } else {
    const auto compiled = prefetched ? prefetched : shader_cache.get_or_compile(lowered, options);
    if (compiled->succeeded) {
      ++compiled_shader_count;
      shaders[load->program.hash()] = compiled;
    } else {
      error = compiled->diagnostics.empty() ? std::string(Api::kShaderBinaryName) + " shader compilation failed"
                                                   : compiled->diagnostics.front();
    }
  }
#endif
}

}  // namespace xenon::gpu::detail

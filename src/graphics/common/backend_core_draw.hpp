#pragma once

// Draw consumption for BackendCore: EDRAM render targets, textures, shader
// variants and pipelines, then the backend's record_draw() hook. Included by
// backend_core.hpp.

#include "graphics/common/backend_core.hpp"

namespace xenon::gpu::detail {

template <typename Derived, typename Api>
void BackendCore<Derived, Api>::consume_draw(const ir::DrawPacket* draw,
                                             const DrawResourceState& state) {
  // Diagnostic: per-phase time of a draw slower than 50 ms (the GPU pump
  // thread runs draws between ring drains and vsync interrupts), and, in
  // probe logs, every phase's running total over all draws every 4096 draws
  // (draw_phase_totals_diag.log) - where an ordinary draw's time goes.
  struct DrawPhases {
    struct Totals {
      std::array<const char*, 8> names{};
      std::array<std::uint64_t, 8> ns{};
      std::uint64_t draws{};
    };
    static Totals& totals() {
      static Totals value;
      return value;
    }
    // Both reports go to probe logs; without them the draw reads no clock
    // (nine reads a draw were 8% of the GPU thread in AC6 cutscenes).
    const bool timed = xenon::logging::probe_logs_enabled();
    std::chrono::steady_clock::time_point start =
        timed ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    std::chrono::steady_clock::time_point mark = start;
    std::array<std::pair<const char*, long long>, 8> phases{};
    std::size_t count = 0;
    void at(const char* name) {
      if (!timed) return;
      const auto now = std::chrono::steady_clock::now();
      const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now - mark).count();
      // Each phase name (a literal) owns one totals slot, whichever phase a
      // draw that returns early ends on.
      auto& sums = totals();
      for (std::size_t slot = 0; slot < sums.names.size(); ++slot) {
        if (sums.names[slot] && std::string_view(sums.names[slot]) != name) continue;
        sums.names[slot] = name;
        sums.ns[slot] += static_cast<std::uint64_t>(ns);
        break;
      }
      if (count < phases.size()) phases[count++] = {name, ns / 1000000};
      mark = now;
    }
    ~DrawPhases() {
      if (!timed) return;
      at("record and finish");
      auto& sums = totals();
      if (xenon::logging::probe_logs_enabled() && (++sums.draws & 4095u) == 0u) {
        std::string text;
        for (std::size_t i = 0; i < sums.names.size() && sums.names[i]; ++i)
          text += std::string(sums.names[i]) + " " + std::to_string(sums.ns[i] / 1000000u) +
                  " ms; ";
        xenon::logging::append_probe_log("draw_phase_totals_diag.log", "%llu draws: %s\n",
                                         static_cast<unsigned long long>(sums.draws),
                                         text.c_str());
      }
      const auto total = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - start).count();
      if (total < 50) return;
      std::string text;
      for (std::size_t i = 0; i < count; ++i)
        text += std::string(phases[i].first) + " " + std::to_string(phases[i].second) + " ms; ";
      xenon::logging::append_probe_log("ir_timing_diag.log", "draw phases (%lld ms): %s\n",
                                       static_cast<long long>(total), text.c_str());
    }
  } phases;
  // This draw's primitives are prepared once, on first use (draw_primitives).
  draw_batch_ready = false;
  draw_batch.reset();
  static const auto activity_key = xenon::logging::intern_activity(
      {"gpu", "draw", {"prim", "indices", "vs", "ps"}, false});
  xenon::logging::ActivityScope activity(
      activity_key, {static_cast<std::uint64_t>(draw->primitive_type), draw->index_count,
                     draw->vertex_shader.hash, draw->pixel_shader.hash});
  // Hashed once: the statistics set here and the pipeline key below.
  const auto state_pipeline_hash = state.pipeline_hash(*draw);
  pipeline_states.insert(state_pipeline_hash);
  std::array<RenderTargetImage*, 4> active_targets{};
  std::array<std::uint8_t, 4> active_write_masks{};
  std::array<BlendState, 4> active_blends{};
  // Only the colors the pixel shader exports are bound. A shader that is not
  // decoded yet keeps every slot and fails on its missing reflection below.
  const auto decoded_pixel_shader = draw->pixel_shader.valid
                                        ? decoded_shaders.find(draw->pixel_shader.hash)
                                        : decoded_shaders.end();
  // A multipass vertex shader (SQ_PROGRAM_CNTL.VS_EXPORT_MODE) only exports
  // to memory: nothing is rasterized, so no render target is bound.
  const bool rasterizes = !state.program.multipass();
  const auto color_plan =
      rasterizes ? plan_color_targets(
                       state, decoded_pixel_shader != decoded_shaders.end()
                                  ? shader_color_output_mask(decoded_pixel_shader->second.reflection)
                                  : std::uint8_t{0xF})
                 : ColorTargetPlan{};
  const auto color_count =
      static_cast<std::size_t>(color_plan.attachment_count);
  DepthTargetImage* active_depth = nullptr;
  // Only a rasterizing draw binds depth, and a depth target on the EDRAM base
  // of a color target the draw writes is not bound: one set of tiles cannot
  // be held by a color and a depth image at once, and depth is the one
  // dropped, as Xenia does (depth_target_bound). Binding both handed the
  // color tiles to the depth image, and the next color use took them back
  // with depth bits in place of what the draw wrote (AC6's clears put color
  // and D24S8 depth both at tile 0).
  const bool depth_bound = depth_target_bound(state, color_plan);
  // How far down the draw reaches, which sizes its render targets
  // (drawable_bottom_for: unclipped draws are bounded by their vertices).
  const auto drawable_bottom = rasterizes ? drawable_bottom_for(*draw, state)
                                          : state.raster.drawable_bottom;
  // The surfaces bound to this draw never share EDRAM, so each one ends where
  // the next bound surface begins (AC6's 640x360 4x MSAA color target at tile
  // 0 is followed by its depth at tile 720).
  // At most four colors and a depth: no allocation per draw.
  std::array<std::uint32_t, 5> bound_base_storage{};
  std::size_t bound_base_count = 0;
  for (std::size_t slot = 0; slot < color_count; ++slot)
    if (color_plan.enabled[slot])
      bound_base_storage[bound_base_count++] = state.color_targets[slot].base_tile;
  if (depth_bound) bound_base_storage[bound_base_count++] = state.depth_target.base_tile;
  const std::span<const std::uint32_t> bound_bases(bound_base_storage.data(), bound_base_count);
  if (color_count && (!state.raster.surface_pitch ||
                      state.raster.scissor_bottom <= 0)) {
    error = named("Xenos MRT draw has an invalid EDRAM surface extent");
    return;
  }
  if (color_count && state.raster.surface_pitch &&
      state.raster.scissor_bottom > 0) {
    // Sized to the rows the draw can reach, not the (often open) scissor,
    // and never taller than EDRAM can hold at this pitch.
    const auto height = (std::min)(
        std::uint32_t((std::max)(1, drawable_bottom)),
        EdramSurfaceLayout{0u, state.raster.surface_pitch, 1u,
                           static_cast<MsaaSamples>(state.raster.msaa_samples_log2), false,
                           false}
            .max_resident_height_pixels());
    for (std::size_t slot = 0; slot < color_count; ++slot) {
      if (!color_plan.enabled[slot]) continue;
      const auto& target = state.color_targets[slot];
      const auto format = static_cast<ColorRenderTargetFormat>(target.format);
      EdramSurfaceLayout surface{target.base_tile, state.raster.surface_pitch,
          height, static_cast<MsaaSamples>(state.raster.msaa_samples_log2),
          color_render_target_is_64bpp(format), false};
      surface.height_pixels = (std::min)(whole_tile_height_pixels(surface),
                                         rows_before_next_surface(surface, bound_bases));
      const auto key = surface.identity_hash() ^
                       (std::uint64_t(target.format) << 56u);
      auto existing = render_targets.find(key);
      if (existing != render_targets.end() &&
          existing->second->height() < surface.height_pixels) {
        const auto owner = render_target_owners.at(key);
        if (edram_ownership.owned_tile_count(owner) &&
            !flush_color_owner(owner)) return;
        auto retired = std::move(existing->second);
        owner_render_targets.erase(owner);
        render_target_owners.erase(key);
        render_targets.erase(existing);
        retire_resource(std::move(retired));
      }
      if (!render_targets.contains(key)) {
        auto image = std::make_unique<RenderTargetImage>();
        if (!self().create_render_target(*image, surface, format)) {
          error = image->error();
          return;
        }
        auto* image_pointer = image.get();
        render_targets.emplace(key, std::move(image));
        const auto owner = next_edram_owner++;
        render_target_owners.emplace(key, owner);
        owner_render_targets.emplace(owner, image_pointer);
      }
      active_targets[slot] = render_targets.at(key).get();
      if (!acquire_color_ownership(key, *active_targets[slot],
                                   surface)) return;
      active_write_masks[slot] = target.write_mask;
      active_blends[slot] = target.blend;
    }
    if (!self().fill_unbound_color_slots(state, height, color_count,
                                         active_targets, active_write_masks,
                                         active_blends)) return;
  }
  if (depth_bound) {
    EdramSurfaceLayout surface{
        state.depth_target.base_tile, state.raster.surface_pitch,
        std::uint32_t((std::max)(1, drawable_bottom)),
        static_cast<MsaaSamples>(state.raster.msaa_samples_log2), false, true};
    surface.height_pixels = (std::min)(whole_tile_height_pixels(surface),
                                       rows_before_next_surface(surface, bound_bases));
    const auto key = surface.identity_hash() ^
                     (std::uint64_t(state.depth_target.format) << 60u);
    if (const auto existing = depth_targets.find(key);
        existing != depth_targets.end() &&
        existing->second->height() < surface.height_pixels) {
      const auto owner = depth_target_owners.at(key);
      if (edram_ownership.owned_tile_count(owner) &&
          !flush_depth_owner(owner)) return;
      auto retired = std::move(existing->second);
      owner_depth_targets.erase(owner);
      depth_target_owners.erase(key);
      depth_targets.erase(existing);
      retire_resource(std::move(retired));
    }
    if (!depth_targets.contains(key)) {
      auto image = std::make_unique<DepthTargetImage>();
      if (!self().create_depth_target(
              *image, surface,
              static_cast<DepthRenderTargetFormat>(state.depth_target.format))) {
        error = image->error();
        return;
      } else {
        image->set_unorm24_depth_write(unorm24_depth_write);
        auto* image_pointer = image.get();
        depth_targets.emplace(key, std::move(image));
        const auto owner = next_edram_owner++;
        depth_target_owners.emplace(key, owner);
        owner_depth_targets.emplace(owner, image_pointer);
      }
    }
    if (const auto found = depth_targets.find(key);
        found != depth_targets.end())
      active_depth = found->second.get();
    if (active_depth &&
        !acquire_depth_ownership(key, *active_depth, surface)) return;
  }
  phases.at("render targets");
#ifdef XENON_HAS_DXC
  // With no bound render target and no memory export a draw changes nothing
  // the guest can observe, so it needs no vertex or texture uploads (AC6's
  // single-point draws spent 50-225 ms each syncing vertex buffers and then
  // returned). A shader whose reflection is missing still reaches the error
  // below rather than being skipped here.
  if (!color_count && !active_depth) {
    const auto may_export = [&](const ir::ShaderReference& shader) {
      if (!shader.valid) return false;
      const auto decoded = decoded_shaders.find(shader.hash);
      return decoded == decoded_shaders.end() || decoded->second.reflection.memory_exports != 0;
    };
    if (!may_export(draw->vertex_shader) &&
        !(pixel_shader_runs(state) && may_export(draw->pixel_shader))) {
      draw_skip_reason = "no color or depth target bound";
      return;
    }
  }
#endif
  // Phase 15: the guest-memory mirror is populated lazily. Vertex fetches
  // request only the physical ranges of the fetch constants the draw's shaders
  // read: the register file keeps stale constants for buffers no shader
  // fetches, and syncing those too cost AC6 up to 100 ms per draw. A shader
  // with no reflection syncs every valid constant.
  if (memory) {
    // Vertex data is read as guest memory stood at the latest sync point, as
    // textures are: the CPU writes since then are folded in once, at the next
    // one, not once for every buffer of every draw.
    // XENON_VERTEX_READ_NOW=1 (development A/B only): vertex data is read as
    // guest memory stands at the draw, every CPU write folded in, to tell a
    // sync-point fold-in that missed vertices apart from other vertex faults.
    static const bool vertex_read_now = [] {
      const char* value = std::getenv("XENON_VERTEX_READ_NOW");
      return value && *value == '1';
    }();
    const auto vertex_read_epoch = vertex_read_now ? 0u : guest_reads.read_epoch(*memory);
    std::array<bool, 96> fetched{};
#ifdef XENON_HAS_DXC
    bool all_fetched = false;
    for (const auto* shader : {&draw->vertex_shader, &draw->pixel_shader}) {
      if (!shader->valid) continue;
      const auto decoded = decoded_shaders.find(shader->hash);
      if (decoded == decoded_shaders.end()) {
        all_fetched = true;
        continue;
      }
      for (const auto index : decoded->second.reflection.vertex_fetches)
        if (index < fetched.size()) fetched[index] = true;
    }
#else
    const bool all_fetched = true;
#endif
    for (std::uint32_t slot = 0; slot < state.vertex_buffers.size(); ++slot) {
      for (std::uint32_t select = 0; select < 3; ++select) {
        const auto& fetch = state.vertex_buffers[slot][select];
        if (!all_fetched && !fetched[slot * 3u + select]) continue;
        if (!fetch || !fetch->valid || !fetch->size_dwords) continue;
        const auto bytes64 = std::uint64_t{fetch->size_dwords} * 4u;
        const bool probe_sync = xenon::logging::probe_logs_enabled();
        const auto sync_start =
            probe_sync ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
        if (bytes64 > UINT32_MAX ||
            !mirror.synchronize_range(
                fetch->physical_address, static_cast<std::uint32_t>(bytes64),
                memory::GpuRangeUsage::VertexBuffer, vertex_read_epoch)) {
          error = mirror.error().empty()
                             ? named("vertex fetch range is invalid")
                             : mirror.error();
          return;
        }
        static std::atomic_uint32_t vertex_sync_probe_count{};
        if (probe_sync &&
            vertex_sync_probe_count.fetch_add(1u, std::memory_order_relaxed) < 200u) {
          xenon::logging::append_probe_log(
              "vertex_sync_diag.log", "fetch %u.%u address=0x%08X bytes=%llu took %lld ms\n",
              slot, select, fetch->physical_address,
              static_cast<unsigned long long>(bytes64),
              static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                         std::chrono::steady_clock::now() - sync_start)
                                         .count()));
        }
      }
    }
  }
  phases.at("vertex buffers");
  // Only the constant blocks whose registers changed since the previous draw
  // are rewritten, and compared against the slot cache.
  auto constants = resources.stage_constants(resource_state);
  if (constants.empty()) {
    error = named("shader constant upload failed");
    ready = false;
    return;
  }
  probe_skinning_constants(draw->vertex_shader, constants, state.vertex_buffers);
  std::array<bool, 32> used{};
  const auto mark_used = [&](const ir::ShaderReference& shader) {
    const auto found = shader_textures.find(shader.hash);
    if (shader.valid && found != shader_textures.end())
      for (const auto slot : found->second) if (slot < used.size()) used[slot] = true;
  };
  mark_used(draw->vertex_shader);
  // A DepthOnly draw's pixel shader does not run: its textures are not read.
  if (pixel_shader_runs(state)) mark_used(draw->pixel_shader);
  // The sampling state each fetch constant's texture is bound with (before
  // per-fetch filter overrides), for the sampler bindings below.
  std::array<std::optional<TextureDescriptor>, 32> bound_slot_states{};
  if (memory) {
    // Textures are read as guest memory stood at the latest GPU/CPU sync point
    // (sync_guest_reads()): the hardware samples them microseconds after it,
    // while this draw may run milliseconds later. AC6's movie decoder refills
    // the planes this draw samples as soon as the interrupt before it wakes
    // the decoder; reading them when the draw ran showed the top of the
    // picture a frame ahead, in the wrong colours. Changes after the sync
    // point are not visible yet and are picked up by a later draw.
    const auto dirty_epoch = guest_reads.read_epoch(*memory);
    // Textures this draw has already loaded: another slot sampling the same
    // one binds that image.
    std::array<std::uint64_t, 32> loaded_key_storage{};
    std::size_t loaded_key_count = 0;
    for (std::uint32_t slot = 0; slot < used.size(); ++slot) {
      if (!used[slot] || !state.textures[slot]) continue;
      const auto& descriptor = *state.textures[slot];
      const auto key = descriptor.hash();
      // Each distinct shader/texture pairing once, when it first appears.
      static std::mutex texture_probe_mutex;
      static std::unordered_set<std::uint64_t> texture_probe_seen;
      bool first_use = false;
      if (xenon::logging::probe_logs_enabled()) {
        std::scoped_lock probe_lock(texture_probe_mutex);
        first_use = texture_probe_seen.insert(key * 31u ^ draw->pixel_shader.hash).second;
      }
      if (first_use) {
        xenon::logging::append_probe_log(
            "texture_fetch_diag.log",
            "%lld ps=%016llX slot %u: format=%u endian=%u swizzle=0x%03X signs=%u%u%u%u "
            "%ux%u pitch=%u tiled=%d base=0x%08X exp_adjust=%d\n",
            static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now().time_since_epoch())
                                       .count()),
            static_cast<unsigned long long>(draw->pixel_shader.hash), slot,
            unsigned(descriptor.format), unsigned(descriptor.endian),
            unsigned(descriptor.swizzle), unsigned(descriptor.signs[0]),
            unsigned(descriptor.signs[1]), unsigned(descriptor.signs[2]),
            unsigned(descriptor.signs[3]), descriptor.width, descriptor.height,
            descriptor.pitch, int(descriptor.tiled), descriptor.base_address,
            int(descriptor.exp_adjust));
      }
      auto existing = textures.find(key);
      const bool already_cached = existing != textures.end();
      const bool loaded_here =
          std::find(loaded_key_storage.begin(), loaded_key_storage.begin() + loaded_key_count,
                    key) != loaded_key_storage.begin() + loaded_key_count;
      const bool dirty = already_cached && !loaded_here &&
                         cached_texture_stale(texture_dirty, guest_reads, key,
                                              memory->coherency(), dirty_epoch);
      if (!already_cached || dirty) {
        if (dirty) ++performance.texture_cache_invalidations;
        const auto layout = build_texture_layout(descriptor);
        if (!layout.valid) {
          error = layout.error;
          return;
        }
        if (!layout.format.host_supported()) {
          error = named("Xenos texture format " + std::to_string(descriptor.format) + " (" +
                        std::string(layout.format.name) + ") has no lossless native mapping");
          ++unsupported.unsupported_texture_formats;
          return;
        }
        std::uint32_t texture_base = memory::kPhysicalMemorySize;
        std::uint64_t texture_end = 0u;
        for (const auto& subresource : layout.subresources) {
          texture_base = (std::min)(texture_base, subresource.guest_address);
          texture_end = (std::max)(
              texture_end, std::uint64_t{subresource.guest_address} + subresource.guest_size_bytes);
        }
        if (texture_base >= memory::kPhysicalMemorySize ||
            texture_end > memory::kPhysicalMemorySize || texture_end <= texture_base) {
          error = named("texture guest range is invalid");
          return;
        }
        const auto texture_size = static_cast<std::uint32_t>(texture_end - texture_base);
        // The copy the latest sync point holds, whatever the CPU wrote since.
        // (Page epochs cannot say whether a write came before or after it: a
        // page records only its newest write.) Otherwise the texture is read
        // where it lies: the mirror takes the bytes the CPU changed, and bytes
        // a resolve or memory export wrote are already there - the texture
        // never comes back to the CPU.
        auto capture = guest_reads.take_capture(key, texture_base, texture_size);
        if (capture) {
          ++performance.texture_sync_captures;
        } else {
          for (const auto& subresource : layout.subresources) {
            if (subresource.guest_size_bytes > UINT32_MAX ||
                !mirror.synchronize_range(subresource.guest_address,
                                          static_cast<std::uint32_t>(subresource.guest_size_bytes),
                                          memory::GpuRangeUsage::Texture, dirty_epoch)) {
              error = mirror.error().empty() ? named("texture guest range is invalid")
                                             : mirror.error();
              return;
            }
          }
        }
        guest_reads.refreshed(key, texture_base, texture_size, dirty_epoch);
        static const auto load_key = xenon::logging::intern_activity(
            {"gpu", "texture load", {"format", "width", "height", "address"}, false});
        xenon::logging::ActivityScope load_activity(
            load_key, {static_cast<std::uint64_t>(descriptor.format), descriptor.width,
                       descriptor.height, texture_base});
        // A cached texture of the same key is reloaded in place: the work is
        // queued after the draws that sampled it, so they read the old texels.
        std::unique_ptr<TextureImage> created;
        TextureImage* image = already_cached ? existing->second.get() : nullptr;
        if (image && !image->matches(layout)) image = nullptr;
        if (!image) {
          created = std::make_unique<TextureImage>();
          image = created.get();
        }
        const std::span<const std::byte> capture_bytes =
            capture ? std::span<const std::byte>(*capture) : std::span<const std::byte>{};
        if (!self().load_texture(*image, layout, capture_bytes, texture_base)) {
          if (image->unsupported_format()) ++unsupported.unsupported_texture_formats;
          if (!created && already_cached) {
            // The image may be half written: decode it afresh next time.
            retire_resource(std::move(existing->second));
            textures.erase(existing);
            texture_dirty.erase(key);
          }
          return;
        }
        ++performance.gpu_texture_loads;
        texture_dirty.track_clean(key, layout, dirty_epoch);
        if (texture_mods.active())
          note_texture_contents(key, layout, capture_bytes, texture_base, texture_size);
        if (created) {
          if (already_cached) {
            auto retired = std::move(existing->second);
            existing->second = std::move(created);
            retire_resource(std::move(retired));
          } else {
            textures.emplace(key, std::move(created));
          }
        }
        if (loaded_key_count < loaded_key_storage.size())
          loaded_key_storage[loaded_key_count++] = key;
      } else {
        guest_reads.reused(key);
      }
      TextureImage* bound = textures.at(key).get();
      auto bound_state = descriptor;
      if (!replaced_texture_keys.empty()) {
        if (const auto replaced = replaced_texture_keys.find(key);
            replaced != replaced_texture_keys.end()) {
          // A texture mod: the replacement's own extent and mip chain, the
          // guest fetch's sampling state otherwise.
          bound = replaced->second->image.get();
          bound_state.width = replaced->second->descriptor.width;
          bound_state.height = replaced->second->descriptor.height;
          bound_state.mip_min_level = 0u;
          bound_state.mip_max_level = replaced->second->descriptor.mip_max_level;
        }
      }
      if (!self().bind_texture(slot, bound_state, *bound)) {
        if (!resources.error().empty()) error = resources.error();
        return;
      }
      bound_slot_states[slot] = bound_state;
    }
    if (!bind_draw_samplers(*draw, state, bound_slot_states, constants)) return;
  }
  phases.at("textures");
  if (!draw->vertex_shader.valid || !draw->pixel_shader.valid) {
    note_draw_without_shader(*draw);
    return;
  }
#ifndef XENON_HAS_DXC
  draw_skip_reason = "this build has no shader compiler";
#else
  if (!memory) {
    draw_skip_reason = "no guest memory (outside a submission)";
  } else {
    const auto vertex = shaders.find(draw->vertex_shader.hash);
    const auto pixel = shaders.find(draw->pixel_shader.hash);
    if (vertex == shaders.end() || pixel == shaders.end()) {
      error = named("draw references a shader that has not been compiled");
      return;
    }
    const auto decoded_vertex =
        decoded_shaders.find(draw->vertex_shader.hash);
    const auto decoded_pixel =
        decoded_shaders.find(draw->pixel_shader.hash);
    if (decoded_vertex == decoded_shaders.end() ||
        decoded_pixel == decoded_shaders.end()) {
      error = named("draw lacks decoded shader reflection");
      return;
    }
    // Outside ColorDepth the pixel shader does not run (pixel_shader_runs):
    // the depth-only pass replaces it, and it exports nothing to memory.
    const bool pixel_runs = pixel_shader_runs(state);
    const bool vertex_memexport =
        decoded_vertex->second.reflection.memory_exports != 0;
    const bool pixel_memexport =
        pixel_runs && decoded_pixel->second.reflection.memory_exports != 0;
    const bool memexport_writable = vertex_memexport || pixel_memexport;
    std::vector<MemExportRange> memexport_ranges;
    bool dynamic_memexport_range = false;
    auto gather_memexport_ranges = [&](const DecodedShader& decoded) {
      if (!decoded.reflection.memory_exports) return;
      const auto plan = resource_state.plan_memexport(decoded);
      dynamic_memexport_range |= plan.requires_dynamic_address_analysis;
      memexport_ranges.insert(memexport_ranges.end(), plan.ranges.begin(),
                              plan.ranges.end());
    };
    gather_memexport_ranges(decoded_vertex->second);
    if (pixel_runs) gather_memexport_ranges(decoded_pixel->second);
    if (!color_count && !active_depth && !memexport_writable) {
      draw_skip_reason = "no color or depth target bound";
      return;
    }

    phases.at("shader lookup");
    // Known memexport targets stay range-driven. Only shaders whose export
    // address cannot be resolved statically request the deliberate full-range
    // fallback required for genuinely unrestricted guest-memory access.
    if (memexport_writable) {
      if (dynamic_memexport_range) {
        const auto sync_start = std::chrono::steady_clock::now();
        if (!mirror.synchronize()) {
          error = mirror.error();
          return;
        }
        // Diagnostic: the whole-aperture fallback is the most expensive thing
        // a draw can do; say when it runs and for which shaders.
        const auto sync_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - sync_start)
                                 .count();
        xenon::logging::append_probe_log(
            "ir_timing_diag.log",
            "dynamic memexport full mirror sync %lld ms (vs %016llX memexport=%d, ps %016llX memexport=%d)\n",
            static_cast<long long>(sync_ms),
            static_cast<unsigned long long>(draw->vertex_shader.hash), int(vertex_memexport),
            static_cast<unsigned long long>(draw->pixel_shader.hash), int(pixel_memexport));
      } else {
        for (const auto& range : memexport_ranges) {
          const auto address = range.base_address_dwords << 2u;
          if (range.size_bytes &&
              !mirror.synchronize_range(
                  address, range.size_bytes,
                  memory::GpuRangeUsage::MemoryExport)) {
            error = mirror.error().empty()
                               ? named("memexport range is invalid")
                               : mirror.error();
            return;
          }
        }
      }
    }

    phases.at("memexport ranges");
    auto vertex_shader = vertex->second;
    auto pixel_shader = pixel->second;
    auto writable_variant = [&](std::uint64_t shader_hash,
                                const DecodedShader& decoded,
                                std::shared_ptr<const CompiledShader> base) {
      if (!memexport_writable || decoded.reflection.memory_exports != 0)
        return base;
      const std::uint64_t variant_key = writable_variant_key(shader_hash);
      auto found = writable_guest_memory_shaders.find(variant_key);
      if (found != writable_guest_memory_shaders.end())
        return found->second;
      // Usually lowered and compiled already, on a worker
      // (prefetch_variants()).
      const auto prepared =
          prepare_variant(variant_key, decoded, writable_variant_options());
      if (!prepared.lowered) {
        error = named("writable guest-memory shader lowering failed: " + prepared.error);
        return std::shared_ptr<const CompiledShader>{};
      }
      const auto& lowered = *prepared.lowered;
      unsupported.unsupported_shader_instructions += lowered.unsupported_instructions;
      unsupported.unsupported_shader_features += lowered.unsupported_features;
      unsupported.unsupported_fetch_formats += lowered.unsupported_fetch_formats;
      if (!lowered.complete) {
        error = lowered.diagnostics.empty()
                           ? named("writable guest-memory shader lowering failed")
                           : lowered.diagnostics.front();
        return std::shared_ptr<const CompiledShader>{};
      }
      const auto compiled = prepared.compiled;
      if (!compiled->succeeded) {
        error = compiled->diagnostics.empty()
                           ? named("writable guest-memory shader compilation failed")
                           : compiled->diagnostics.front();
        return std::shared_ptr<const CompiledShader>{};
      }
      ++compiled_shader_count;
      writable_guest_memory_shaders.emplace(variant_key, compiled);
      return compiled;
    };
    vertex_shader = writable_variant(draw->vertex_shader.hash,
                                     decoded_vertex->second, vertex_shader);
    if (pixel_runs)
      pixel_shader = writable_variant(draw->pixel_shader.hash,
                                      decoded_pixel->second, pixel_shader);
    if (!vertex_shader || !pixel_shader) return;
    // The pixel shader variant the draw runs, by key; part of the pipeline key.
    std::optional<std::uint64_t> pixel_variant_key;
    const auto samples = static_cast<MsaaSamples>(state.raster.msaa_samples_log2);
    // Pixel shader variants: D24FS8 depth output (float20e4 rounding, per
    // sample under MSAA) and PsParamGen (SQ_PROGRAM_CNTL.PARAM_GEN).
    const bool float20_depth =
        active_depth && active_depth->requires_float24_conversion() &&
        (state.depth_target.test_enabled || state.depth_target.write_enabled);
    const auto param_gen = state.program.param_gen_interpolator();
    const bool point_primitive = draw->primitive_type == PrimitiveType::PointList;
    if (const auto request = pixel_variant(draw->pixel_shader.hash, float20_depth, samples,
                                           memexport_writable, param_gen, point_primitive,
                                           !pixel_runs)) {
      const std::uint64_t variant_key = request->key;
      auto variant = float20_depth_shaders.find(variant_key);
      if (variant == float20_depth_shaders.end()) {
        // Usually lowered and compiled already, on a worker
        // (prefetch_variants()).
        const auto prepared =
            prepare_variant(variant_key, decoded_pixel->second, request->options);
        if (!prepared.lowered) {
          error = "pixel shader variant lowering failed: " + prepared.error;
          return;
        }
        const auto& lowered = *prepared.lowered;
        unsupported.unsupported_shader_instructions += lowered.unsupported_instructions;
        unsupported.unsupported_shader_features += lowered.unsupported_features;
        unsupported.unsupported_fetch_formats += lowered.unsupported_fetch_formats;
        if (!lowered.complete) {
          error = lowered.diagnostics.empty()
                             ? "pixel shader variant lowering failed"
                             : lowered.diagnostics.front();
          return;
        }
        const auto compiled = prepared.compiled;
        if (!compiled->succeeded) {
          error = compiled->diagnostics.empty()
                             ? "pixel shader variant compilation failed"
                             : compiled->diagnostics.front();
          return;
        }
        ++compiled_shader_count;
        variant = float20_depth_shaders
                      .emplace(variant_key, compiled)
                      .first;
      }
      pixel_shader = variant->second;
      pixel_variant_key = variant_key;
    }

    // Shared with drawable_bottom_for(); cached while the guest index buffer
    // is unchanged (draw_primitives).
    const auto* batch_pointer = draw_primitives(*draw, state);
    if (!batch_pointer) {
      error = draw_batch_error.empty() ? named("draw primitives could not be prepared")
                                       : draw_batch_error;
      return;
    }
    const auto& batch = *batch_pointer;
    // Xenos draws points as sprites (PA_SU_POINT_SIZE, or the size the
    // vertex shader exports), expanded by a geometry shader.
    const bool point_sprites = batch.topology == HostPrimitiveTopology::PointList;
    if (point_sprites && !point_sprite_shader) {
      ShaderCompileOptions options{};
      options = guest_shader_options();
      point_sprite_shader =
          shader_cache.get_or_compile(make_point_sprite_geometry_shader(), options);
      if (!point_sprite_shader->succeeded) {
        error = point_sprite_shader->diagnostics.empty()
                    ? named("point sprite shader compilation failed")
                    : point_sprite_shader->diagnostics.front();
        return;
      }
      ++compiled_shader_count;
    }
    if (batch.requires_rectangle_expansion) {
      // Xenos draws rectangle lists in fixed function; the host makes the
      // fourth corner in a geometry shader between the title's own vertex
      // and pixel shaders, which both still run. That is the hardware
      // behaviour, not a substitute for the title's shaders (so not a
      // fallback_shader_uses), but every such draw is counted.
      ++performance.rectangle_list_expansions;
      if (!rectangle_list_shader) {
        ShaderCompileOptions options{};
        options = guest_shader_options();
        rectangle_list_shader = shader_cache.get_or_compile(
            make_rectangle_list_geometry_shader(), options);
        if (!rectangle_list_shader->succeeded) {
          error = rectangle_list_shader->diagnostics.empty()
                             ? named("RectangleList shader compilation failed")
                             : rectangle_list_shader->diagnostics.front();
          return;
        }
        ++compiled_shader_count;
      }
    }
    // Face culling applies only to polygonal primitive types: a rectangle
    // list (a full-screen pass, typically) is drawn whatever the cull mode the
    // scene left set. D3D12 has no FRONT_AND_BACK cull mode and Vulkan does,
    // but the common result is simpler: once Xenos has requested both faces
    // culled, no polygon can reach rasterization.
    const auto raster = host_raster_state(state.raster, draw->primitive_type);
    if (batch.topology == HostPrimitiveTopology::TriangleList &&
        raster.cull_front && raster.cull_back &&
        !vertex_memexport) {
      draw_skip_reason = "both faces culled";
      return;
    }
    // Everything the pipeline is built from below: the register state, then
    // what only the draw knows (host topology, bound targets and their native
    // formats, whether a depth target is bound, the pixel shader variant).
    HostPipelineInputs pipeline_inputs{};
    pipeline_inputs.topology = static_cast<std::uint8_t>(batch.topology);
    pipeline_inputs.rectangle_expansion = batch.requires_rectangle_expansion;
    pipeline_inputs.point_sprites = point_sprites;
    pipeline_inputs.color_count = static_cast<std::uint8_t>(color_count);
    for (std::size_t i = 0; i < color_count; ++i)
      pipeline_inputs.color_formats[i] =
          static_cast<std::uint64_t>(Api::color_format(active_targets[i]));
    pipeline_inputs.depth_bound = active_depth != nullptr;
    if (active_depth)
      pipeline_inputs.depth_format = static_cast<std::uint64_t>(active_depth->format());
    pipeline_inputs.pixel_variant = pixel_variant_key.has_value();
    pipeline_inputs.pixel_variant_key = pixel_variant_key.value_or(0u);
    pipeline_inputs.memexport_writable = memexport_writable;
    const auto pipeline_key = host_pipeline_key(state_pipeline_hash, pipeline_inputs);
    if (!pipeline_executor_bound) {
      pipelines.set_executor(async_pipelines_enabled() ? shader_prefetch.get() : nullptr);
      pipeline_executor_bound = true;
    }
    if (pipelines.needs_build(pipeline_key)) {
      // The build's inputs, copied: it runs on a worker while this thread goes
      // on (shaders are shared, immutable; the rest are values).
      // Named out here: GCC rejects self() inside a local class.
      using PipelineRoot = decltype(self().pipeline_root());
      using NativeCache = decltype(self().native_pipeline_cache());
      struct Recipe {
        std::shared_ptr<const CompiledShader> vertex, pixel, geometry;
        std::array<typename Api::Format, 4> formats{};
        std::array<std::uint8_t, 4> write_masks{};
        std::array<BlendState, 4> blend_states{};
        std::size_t color_count{};
        MsaaSamples samples{};
        HostPrimitiveTopology topology{};
        RasterState raster{};
        typename Api::Format depth_format{};
        std::optional<DepthTargetDescriptor> depth_state{};
        PipelineRoot root{};
        decltype(context.device()) device{};
        NativeCache cache{};
      };
      auto recipe = std::make_shared<Recipe>();
      recipe->vertex = vertex_shader;
      recipe->pixel = pixel_shader;
      recipe->geometry = batch.requires_rectangle_expansion ? rectangle_list_shader
                         : point_sprites                    ? point_sprite_shader
                                                            : nullptr;
      recipe->color_count = color_count;
      for (std::size_t i = 0; i < color_count; ++i) {
        recipe->formats[i] = Api::color_format(active_targets[i]);
        if (active_targets[i]) {
          recipe->write_masks[i] = active_write_masks[i];
          recipe->blend_states[i] = active_blends[i];
        }
      }
      recipe->samples = samples;
      recipe->topology = batch.topology;
      recipe->raster = raster;
      recipe->depth_format = active_depth ? active_depth->format() : Api::kUndefinedFormat;
      if (active_depth) recipe->depth_state = state.depth_target;
      recipe->root = self().pipeline_root();
      recipe->device = context.device();
      recipe->cache = self().native_pipeline_cache();
      pipelines.request(
          pipeline_key,
          [this, recipe](GraphicsPipeline& pipeline, std::string& failure) {
            // A backend with a persistent pipeline cache creates through it.
            pipeline.set_pipeline_cache(recipe->cache);
            if (!pipeline.initialize(
                    recipe->device, recipe->root, *recipe->vertex, *recipe->pixel,
                    recipe->geometry.get(),
                    std::span<const typename Api::Format>(recipe->formats.data(),
                                                          recipe->color_count),
                    recipe->samples, recipe->topology, recipe->raster,
                    std::span<const std::uint8_t>(recipe->write_masks.data(),
                                                  recipe->color_count),
                    std::span<const BlendState>(recipe->blend_states.data(),
                                                recipe->color_count),
                    recipe->depth_format,
                    recipe->depth_state ? &*recipe->depth_state : nullptr)) {
              failure = pipeline.error();
              return false;
            }
            if (pipeline.loaded_from_library())
              pipeline_cache_hits.fetch_add(1u, std::memory_order_relaxed);
            return true;
          },
          /*urgent=*/true);
    }
    const auto index_byte_size =
        batch.indexed ? batch.indices.size() * sizeof(std::uint32_t) : 0u;
    if (index_byte_size > kTransientUploadBytes) {
      error = named("transient upload arena exhausted by one submission");
      return;
    }
    const auto& pipeline_slot = *pipelines.find(pipeline_key);
    const auto render_width = color_count
                                  ? self().color_render_width(state, active_targets[0])
                                  : active_depth
                                        ? active_depth->width()
                                        : (std::max)(1u, std::uint32_t(
                                                             state.raster.surface_pitch));
    const auto render_height = color_count
                                   ? self().color_render_height(state, active_targets[0])
                                   : active_depth
                                         ? active_depth->height()
                                         : (std::max)(1u, std::uint32_t(
                                                              (std::max)(1, state.raster.scissor_bottom)));
    const auto scissor_left = (std::max)(0, state.raster.scissor_left);
    const auto scissor_top = (std::max)(0, state.raster.scissor_top);
    // A backend without a FRONT_AND_BACK cull mode still has to run the vertex
    // shader of a fully culled memexport draw; an empty scissor keeps any
    // triangle from reaching the render targets.
    const bool suppress_rasterization =
        !rasterizes ||
        (Api::kEmulatesFrontAndBackCull &&
         batch.topology == HostPrimitiveTopology::TriangleList &&
         raster.cull_front && raster.cull_back && vertex_memexport);
    const auto scissor_right = suppress_rasterization
                                   ? scissor_left
                                   : (std::clamp)(
                                         state.raster.scissor_right, scissor_left,
                                         static_cast<std::int32_t>(render_width));
    const auto scissor_bottom = suppress_rasterization
                                    ? scissor_top
                                    : (std::clamp)(
                                          state.raster.scissor_bottom, scissor_top,
                                          static_cast<std::int32_t>(render_height));
    // Still recorded (a memory export runs), but it covers no pixel.
    if (!memexport_writable && (scissor_right <= scissor_left || scissor_bottom <= scissor_top))
      draw_skip_reason = "empty scissor";
    // The vertex shader maps render-target pixels to host NDC over the whole
    // render target, which is the host viewport (XenonDrawState[3].yz).
    const std::array<float, 2> pixels_to_ndc{2.0f / float(render_width),
                                             2.0f / float(render_height)};
    std::memcpy(constants.data() + kDrawStateOffset + 13 * 4, pixels_to_ndc.data(),
                sizeof(pixels_to_ndc));
    // Words 16 and 17 (XenonDrawState[4].xy): the Z part of the host depth
    // transform, whose depth range the backend gives its viewport.
    const auto depth_transform =
        host_depth_transform(state.raster,
                             pixel_runs && decoded_pixel->second.reflection.writes_depth);
    const std::array<float, 2> z_transform{depth_transform.ndc_scale, depth_transform.ndc_offset};
    std::memcpy(constants.data() + kDrawStateOffset + 16 * 4, z_transform.data(),
                sizeof(z_transform));
    // Word 18 (XenonDrawState[4].z): the primitive class PsParamGen reports
    // (1 polygonal, 2 line, 4 point) and 8 when a point's size comes from
    // its vertex shader.
    const auto type = draw->primitive_type;
    const bool line_primitive = type == PrimitiveType::LineList || type == PrimitiveType::LineStrip ||
                                type == PrimitiveType::LineLoop ||
                                type == PrimitiveType::TwoDLineStrip;
    const std::uint32_t primitive_flags =
        (primitive_is_polygonal(type) ? 1u : 0u) | (line_primitive ? 2u : 0u) |
        (point_primitive ? 4u : 0u) | (state.program.vertex_point_size() ? 8u : 0u);
    std::memcpy(constants.data() + kDrawStateOffset + 18 * 4, &primitive_flags,
                sizeof(primitive_flags));
    bool draw_record_failed = false;
    phases.at("constants, pipeline and uploads");
    if constexpr (requires { self().request_draw_statistics(); }) {
      if (tracing() && state.raster.msaa_samples_log2 != 0 && trace_probes_left != 0)
        self().request_draw_statistics();
    }
    auto blend_constant = state.blend_constant;
    // A host with a colour blend factor for the constant's alpha (Vulkan;
    // D3D12 with ALPHA_FACTOR) takes the guest constant as it is.
    if (!self().host_features().constant_alpha_blend_factor) {
      std::array<BlendState, 4> draw_blends{};
      for (std::size_t i = 0; i < color_count; ++i)
        if (active_targets[i]) draw_blends[i] = active_blends[i];
      const std::span<const BlendState> blends(draw_blends.data(), color_count);
      const auto host = shared_blend_factor_constant(blends, state.blend_constant);
      blend_constant = host.value;
      if (!host.exact) {
        ++unsupported.unsupported_blend_states;
        unsupported_census.record(GpuUnsupportedKind::BlendState, blend_census_key(blends),
                                  [&] { return describe_inexact_blend(blends); });
      }
    }
    if (active_depth) {
      const auto conflict = stencil_face_conflict(state.depth_target,
                                                  self().host_features().independent_front_back_stencil);
      if (conflict) {
        ++unsupported.unhandled_depth_stencil_paths;
        const auto& depth = state.depth_target;
        unsupported_census.record(
            GpuUnsupportedKind::DepthStencilPath,
            {conflict, std::uint64_t(depth.stencil_reference) |
                           (std::uint64_t(depth.stencil_back_reference) << 8u) |
                           (std::uint64_t(depth.stencil_read_mask) << 16u) |
                           (std::uint64_t(depth.stencil_back_read_mask) << 24u) |
                           (std::uint64_t(depth.stencil_write_mask) << 32u) |
                           (std::uint64_t(depth.stencil_back_write_mask) << 40u)},
            [&] { return describe_stencil_face_conflict(depth, conflict); });
      }
    }
    if (!make_transient_upload_room(index_byte_size)) return;
    if (!self().record_draw(
            DrawRecording{state, batch, pipeline_slot, active_targets, color_count,
                          active_depth, index_byte_size, memexport_writable,
                          render_width, render_height, scissor_left,
                          scissor_top, scissor_right, scissor_bottom,
                          depth_transform.z_min, depth_transform.z_max, blend_constant},
            draw_record_failed)) {
      error = queue.error();
      return;
    } else if (draw_record_failed) {
      draw_skip_reason = "its indices could not be uploaded";
      return;
    }
    probe_draw_output(*draw, state.color_targets[0].format, color_count, active_targets,
                      active_depth, state.raster.msaa_samples_log2);
    trace_vertex_inputs(*draw, state);
    if (memexport_writable) {
      if (dynamic_memexport_range) {
        // Unusual shaders may synthesize eA dynamically. Until runtime
        // address analysis is available, preserve correctness by treating
        // the complete physical aperture as GPU-owned rather than risking a
        // stale CPU upload over an unknown export.
        mirror.mark_gpu_write(0, memory::kPhysicalMemorySize);
        note_gpu_guest_write(0, memory::kPhysicalMemorySize);
        note_backend_write(texture_dirty, guest_reads, 0, memory::kPhysicalMemorySize);
      } else {
        for (const auto& range : memexport_ranges) {
          const auto address = range.base_address_dwords << 2u;
          mirror.mark_gpu_write(address, range.size_bytes);
          note_gpu_guest_write(address, range.size_bytes);
          note_backend_write(texture_dirty, guest_reads, address, range.size_bytes);
        }
      }
    }
  }
#endif
}

template <typename Derived, typename Api>
bool BackendCore<Derived, Api>::bind_draw_samplers(
    const ir::DrawPacket& draw, const DrawResourceState& state,
    const std::array<std::optional<TextureDescriptor>, 32>& slot_states,
    std::span<std::byte> constants) {
  // Each shader's sampler bindings: its distinct fetch constants and
  // filters. A DepthOnly draw's pixel shader does not run.
  const auto bindings_of = [&](const ir::ShaderReference& shader)
      -> const std::vector<TextureFilterOverride>* {
    if (!shader.valid) return nullptr;
    const auto found = shader_sampler_bindings.find(shader.hash);
    return found == shader_sampler_bindings.end() ? nullptr : &found->second;
  };
  const auto* vertex_bindings = bindings_of(draw.vertex_shader);
  const auto* pixel_bindings = pixel_shader_runs(state) ? bindings_of(draw.pixel_shader) : nullptr;
  std::array<SamplerBindingRequest, kMaxShaderSamplerBindings> vertex_requests{};
  std::array<SamplerBindingRequest, kMaxShaderSamplerBindings> pixel_requests{};
  std::array<TextureDescriptor, kMaxShaderSamplerBindings> vertex_states{};
  std::array<TextureDescriptor, kMaxShaderSamplerBindings> pixel_states{};
  const auto build = [&](const std::vector<TextureFilterOverride>* bindings,
                         std::array<SamplerBindingRequest, kMaxShaderSamplerBindings>& requests,
                         std::array<TextureDescriptor, kMaxShaderSamplerBindings>& states) {
    std::size_t count = 0;
    if (!bindings) return count;
    for (const auto& binding : *bindings) {
      if (count == requests.size()) break;
      auto& request = requests[count];
      request.fetch_constant = binding.fetch_constant;
      const auto& slot_state = slot_states[binding.fetch_constant & 31u];
      if (slot_state) {
        states[count] = with_filter_override(*slot_state, binding);
        request.key = sampler_state_key(states[count]);
        request.valid = true;
      }
      ++count;
    }
    return count;
  };
  const auto vertex_count = build(vertex_bindings, vertex_requests, vertex_states);
  const auto pixel_count = build(pixel_bindings, pixel_requests, pixel_states);
  const std::span<const SamplerBindingRequest> vertex(vertex_requests.data(), vertex_count);
  const std::span<const SamplerBindingRequest> pixel(pixel_requests.data(), pixel_count);
  const auto plan = plan_sampler_bindings(vertex, pixel);
  performance.extra_sampler_bindings += plan.relocated;
  const auto features = self().host_sampler_features();
  const auto note_limitations = [&](const TextureDescriptor& sampler_state,
                                    std::uint32_t limitations) {
    if (!limitations) return;
    ++unsupported.unsupported_sampler_behaviors;
    unsupported_census.record(GpuUnsupportedKind::SamplerBehavior,
                              {sampler_state_key(sampler_state), limitations}, [&] {
                                return describe_sampler_limitations(sampler_state, limitations);
                              });
  };
  for (std::uint32_t slot = 0; slot < kHostSamplerSlots; ++slot) {
    const auto source = plan.source[slot];
    if (source < 0) continue;
    const auto index = static_cast<std::size_t>(source);
    const auto& sampler_state =
        index < pixel_count ? pixel_states[index] : vertex_states[index - pixel.size()];
    note_limitations(sampler_state, sampler_limitations(sampler_state, features));
    if (!self().bind_sampler(slot, sampler_state)) {
      if (error.empty()) error = named("sampler binding failed");
      return false;
    }
  }
  if (plan.exhausted) {
    // Every distinct state already holds a slot: the fetches left over sample
    // with their fetch constant's slot. Counted per fetch.
    for (std::size_t i = 0; i < pixel_count + vertex_count; ++i) {
      const bool is_pixel = i < pixel_count;
      const auto& request = is_pixel ? pixel_requests[i] : vertex_requests[i - pixel_count];
      if (!request.valid) continue;
      const auto slot = is_pixel ? plan.pixel_slots[i] : plan.vertex_slots[i - pixel_count];
      const auto owner = plan.source[slot];
      if (owner < 0) continue;
      const auto owner_index = static_cast<std::size_t>(owner);
      const auto& owner_request = owner_index < pixel_count
                                      ? pixel_requests[owner_index]
                                      : vertex_requests[owner_index - pixel_count];
      if (owner_request.key == request.key) continue;
      note_limitations(is_pixel ? pixel_states[i] : vertex_states[i - pixel_count],
                       kSamplerSlotsExhausted);
    }
  }
  std::array<std::uint32_t, 16> words{};
  pack_sampler_binding_plan(plan, vertex, pixel, words);
  if (constants.size() < kDrawStateOffset + 64u * 4u) {
    error = named("shader constants have no room for the sampler binding table");
    return false;
  }
  std::memcpy(constants.data() + kDrawStateOffset + 48u * 4u, words.data(), sizeof(words));
  return true;
}

template <typename Derived, typename Api>
void BackendCore<Derived, Api>::note_texture_contents(std::uint64_t key,
                                                      const TextureLayout& layout,
                                                      std::span<const std::byte> capture,
                                                      std::uint32_t base, std::uint32_t size) {
  replaced_texture_keys.erase(key);
  // A render target the GPU wrote is not an asset; its bytes in guest memory
  // may not even be current.
  if (!memory || mirror.has_gpu_dirty(base, size)) return;
  std::vector<std::byte> copy;
  std::span<const std::byte> bytes = capture;
  if (bytes.size() < size) {
    copy.resize(size);
    if (!memory->copy_physical_range(base, copy)) return;
    bytes = copy;
  }
  const auto hash = texture_content_hash(layout, bytes, base);
  if (!hash) return;
  if (texture_mods.dumping()) {
    const auto decoded = decode_texture(layout.descriptor, bytes, base);
    std::string failure;
    if (decoded.valid && !texture_mods.dump(*hash, decoded, &failure) && !failure.empty())
      logging::Logger::instance().log(logging::Level::Warning, "gpu", failure);
  }
  if (!texture_mods.replacing() || !texture_mods.find(*hash)) return;
  auto found = replacement_textures.find(*hash);
  if (found == replacement_textures.end()) {
    ReplacementTexture entry{};
    std::string failure;
    if (auto decoded = texture_mods.load(*hash, layout, &failure)) {
      auto image = std::make_unique<TextureImage>();
      if (self().create_replacement_texture(*image, *decoded)) {
        entry.image = std::move(image);
        entry.descriptor = decoded->layout.descriptor;
        logging::Logger::instance().log(
            logging::Level::Info, "gpu",
            "texture mod " + TextureReplacements::file_stem(*hash) + " loaded (" +
                std::to_string(entry.descriptor.width) + "x" +
                std::to_string(entry.descriptor.height) + ", " +
                std::to_string(entry.descriptor.mip_max_level + 1u) + " mips)");
      } else {
        failure = "texture mod " + TextureReplacements::file_stem(*hash) +
                  " could not be created: " + image->error();
      }
    }
    if (!failure.empty()) logging::Logger::instance().log(logging::Level::Warning, "gpu", failure);
    found = replacement_textures.emplace(*hash, std::move(entry)).first;
  }
  if (found->second.image) replaced_texture_keys[key] = &found->second;
}

}  // namespace xenon::gpu::detail

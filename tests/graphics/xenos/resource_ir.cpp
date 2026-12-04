#include "xenon/gpu/sampler_state.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <bit>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <vector>

#include "xenon/memory/gpu_coherency.hpp"
#include "xenon/gpu/resource_ir.hpp"

namespace {

void write_fetch(xenon::gpu::ResourceStateTracker& tracker, unsigned slot,
                 unsigned dword, std::uint32_t value) {
  tracker.apply({xenon::gpu::ResourceStateTracker::kFetchConstantBase +
                     slot * 6u + dword,
                 value});
}

// The window scissor Direct3D leaves open when only the screen scissor is
// under test: 0,0-8192,8192 with the window offset disabled.
void apply_unbounded_window_scissor(xenon::gpu::ResourceStateTracker& tracker) {
  tracker.apply({0x2081, 1u << 31});
  tracker.apply({0x2082, 8192u | (8192u << 16)});
}


void write_memexport_stream(xenon::gpu::ResourceStateTracker& tracker,
                            xenon::gpu::ShaderStage stage,
                            std::uint16_t constant_index,
                            std::uint32_t base_address_dwords,
                            std::uint8_t format,
                            std::uint32_t index_count,
                            xenon::gpu::Endian128 endian =
                                xenon::gpu::Endian128::None,
                            std::uint8_t number_format = 0,
                            bool red_blue_swap = false) {
  const std::uint32_t bank =
      stage == xenon::gpu::ShaderStage::Pixel ? 0x4400u : 0x4000u;
  const auto reg = bank + std::uint32_t(constant_index) * 4u;
  tracker.apply({reg + 0u, (base_address_dwords & 0x3FFFFFFFu) | (1u << 30u)});
  tracker.apply({reg + 1u, 0x4B000000u});
  tracker.apply({reg + 2u,
                 std::uint32_t(endian) | (std::uint32_t(format) << 8u) |
                     (std::uint32_t(number_format) << 16u) |
                     (std::uint32_t(red_blue_swap) << 19u) |
                     (0x4B0u << 20u)});
  tracker.apply({reg + 3u,
                 (index_count & 0x7FFFFFu) | (0x96u << 23u)});
}


void test_guest_memory_coherency_ranges() {
  using xenon::memory::GuestMemoryGpuCoherency;

  GuestMemoryGpuCoherency tracker;
  tracker.reset(0x10000u);
  auto cpu = tracker.cpu_dirty_ranges();
  assert(cpu.size() == 1 && cpu[0].address == 0 &&
         cpu[0].size == 0x10000u);
  tracker.mark_cpu_uploaded(0, 0x10000u);
  assert(tracker.cpu_dirty_ranges().empty());

  // A shader owns this byte range after memexport.
  tracker.mark_gpu_write(0x2000u, 0x1000u);
  assert(tracker.has_gpu_dirty(0x2400u, 4));

  // A four-byte CPU write in the middle wins only for those bytes. The rest of
  // the GPU-authored range must stay GPU-owned so a later CPU upload cannot
  // clobber unrelated memexport data on the same page.
  tracker.mark_cpu_write(0x2400u, 4u);
  const auto gpu = tracker.gpu_dirty_ranges();
  assert(gpu.size() == 2);
  assert(gpu[0].address == 0x2000u && gpu[0].size == 0x400u);
  assert(gpu[1].address == 0x2404u && gpu[1].size == 0xBFCu);
  cpu = tracker.cpu_dirty_ranges();
  assert(cpu.size() == 1 && cpu[0].address == 0x2400u && cpu[0].size == 4u);

  // CPU visibility is demand-driven and may cover only a subrange.
  tracker.mark_gpu_downloaded(0x2800u, 0x100u);
  assert(!tracker.has_gpu_dirty(0x2800u, 0x100u));
  assert(tracker.has_gpu_dirty(0x2700u, 0x100u));
  assert(tracker.has_gpu_dirty(0x2900u, 0x100u));

  // A later GPU export supersedes pending CPU ownership for exactly the bytes
  // it writes. Adjacent CPU dirt remains uploadable.
  tracker.mark_cpu_write(0x4000u, 0x100u);
  tracker.mark_gpu_write(0x4040u, 0x20u);
  cpu = tracker.cpu_dirty_ranges(0x4000u, 0x100u);
  assert(cpu.size() == 2);
  assert(cpu[0].address == 0x4000u && cpu[0].size == 0x40u);
  assert(cpu[1].address == 0x4060u && cpu[1].size == 0xA0u);

  // Xenon Memory, rather than either native API, builds requested-range upload
  // plans and tracks which bytes are valid in the device mirror.
  xenon::memory::GuestMemoryCoherency memory_writes;
  GuestMemoryGpuCoherency planned;
  planned.reset(0x10000u, false);
  memory_writes.mark_write(0x100u, 4u);
  memory_writes.mark_write(0x300u, 8u);
  auto plan = planned.plan_upload(memory_writes, 0x300u, 4u, 2u);
  assert(plan.exact_history);
  assert(plan.ranges.size() == 2u);
  assert(plan.ranges[0].address == 0x300u && plan.ranges[0].size == 2u);
  assert(plan.ranges[1].address == 0x302u && plan.ranges[1].size == 2u);
  assert(!planned.device_range_valid(0x300u, 4u));
  for (const auto& range : plan.ranges)
    planned.commit_cpu_upload(range.address, range.size);
  assert(planned.device_range_valid(0x300u, 4u));
  assert(!planned.device_range_valid(0x100u, 4u));

  // Dirt outside the first request remains pending even though the journal
  // epoch has advanced, and a later exact CPU write invalidates only its byte.
  plan = planned.plan_upload(memory_writes, 0x100u, 4u);
  assert(plan.ranges.size() == 1u && plan.ranges[0].address == 0x100u &&
         plan.ranges[0].size == 4u);
  memory_writes.mark_write(0x301u, 1u);
  plan = planned.plan_upload(memory_writes, 0x301u, 1u);
  assert(plan.ranges.size() == 1u && plan.ranges[0].address == 0x301u &&
         plan.ranges[0].size == 1u);
  assert(!planned.device_range_valid(0x300u, 4u));

  // CPU ownership is reconciled before a readback plan is emitted. A CPU write
  // that is newer than the GPU ownership removes only the overlapping bytes
  // from the requested GPU range instead of allowing stale device data to win.
  GuestMemoryGpuCoherency preplan_tracker;
  preplan_tracker.reset(0x10000u, false);
  preplan_tracker.mark_gpu_write(0x480u, 8u);
  memory_writes.mark_write(0x482u, 2u);
  const auto preplan = preplan_tracker.plan_readback(
      memory_writes, 0x480u, 8u);
  assert(preplan.ranges.size() == 2u);
  assert(preplan.ranges[0].address == 0x480u && preplan.ranges[0].size == 2u);
  assert(preplan.ranges[1].address == 0x484u && preplan.ranges[1].size == 4u);

  // GPU->CPU readback publication is source-aware. The mirror's own physical
  // write must not immediately appear as CPU dirt that needs uploading back to
  // the same device mirror.
  GuestMemoryGpuCoherency readback_tracker;
  readback_tracker.reset(0x10000u, false);
  readback_tracker.mark_gpu_write(0x500u, 8u);
  const auto readback_plan = readback_tracker.plan_readback(
      memory_writes, 0x500u, 8u);
  assert(readback_plan.action ==
         xenon::memory::GpuSynchronizationAction::Copy);
  assert(readback_plan.ranges.size() == 1u);
  const auto self_epoch = memory_writes.mark_write(0x500u, 8u);
  assert(readback_tracker.commit_gpu_download(
      memory_writes, readback_plan.ranges[0], 0x500u, 8u, self_epoch));
  assert(!readback_tracker.has_gpu_dirty(0x500u, 8u));
  assert(readback_tracker.cpu_dirty_ranges(0x500u, 8u).empty());
  assert(readback_tracker.device_range_valid(0x500u, 8u));
  auto echo_plan = readback_tracker.plan_upload(memory_writes, 0x500u, 8u);
  assert(echo_plan.ranges.empty());

  // An unrelated CPU publication before the mirror's own readback epoch must
  // survive acknowledgement and remain uploadable byte-precisely.
  readback_tracker.mark_gpu_write(0x600u, 8u);
  const auto conflict_plan = readback_tracker.plan_readback(
      memory_writes, 0x600u, 8u);
  memory_writes.mark_write(0x603u, 1u);
  const auto conflict_safe = readback_tracker.prepare_gpu_download(
      memory_writes, conflict_plan.ranges[0]);
  assert(conflict_safe.size() == 2u);
  assert(conflict_safe[0].address == 0x600u && conflict_safe[0].size == 3u);
  assert(conflict_safe[1].address == 0x604u && conflict_safe[1].size == 4u);
  for (const auto& safe : conflict_safe) {
    const auto conflict_self_epoch =
        memory_writes.mark_write(safe.address, safe.size);
    assert(readback_tracker.commit_gpu_download(
        memory_writes, safe, safe.address, safe.size, conflict_self_epoch));
  }
  const auto conflict_cpu = readback_tracker.cpu_dirty_ranges(0x600u, 8u);
  assert(conflict_cpu.size() == 1u);
  assert(conflict_cpu[0].address == 0x603u && conflict_cpu[0].size == 1u);
  assert(!readback_tracker.device_range_valid(0x603u, 1u));

  // GPU generations are range-local. An unrelated later GPU write must not
  // invalidate the planned ownership of 0x700, while a newer overlapping write
  // must survive the older readback commit.
  readback_tracker.mark_gpu_write(0x700u, 4u);
  const auto independent_plan = readback_tracker.plan_readback(
      memory_writes, 0x700u, 4u);
  readback_tracker.mark_gpu_write(0x800u, 4u);
  const auto independent_self_epoch = memory_writes.mark_write(0x700u, 4u);
  assert(readback_tracker.commit_gpu_download(
      memory_writes, independent_plan.ranges[0], 0x700u, 4u,
      independent_self_epoch));
  assert(!readback_tracker.has_gpu_dirty(0x700u, 4u));
  assert(readback_tracker.has_gpu_dirty(0x800u, 4u));

  readback_tracker.mark_gpu_write(0x900u, 8u);
  const auto stale_plan = readback_tracker.plan_readback(
      memory_writes, 0x900u, 8u);
  readback_tracker.mark_gpu_write(0x902u, 2u);
  const auto stale_safe = readback_tracker.prepare_gpu_download(
      memory_writes, stale_plan.ranges[0]);
  assert(stale_safe.size() == 2u);
  assert(stale_safe[0].address == 0x900u && stale_safe[0].size == 2u);
  assert(stale_safe[1].address == 0x904u && stale_safe[1].size == 4u);
  for (const auto& safe : stale_safe) {
    const auto epoch = memory_writes.mark_write(safe.address, safe.size);
    assert(readback_tracker.commit_gpu_download(
        memory_writes, safe, safe.address, safe.size, epoch));
  }
  assert(!readback_tracker.has_gpu_dirty(0x900u, 2u));
  assert(readback_tracker.has_gpu_dirty(0x902u, 2u));
  assert(!readback_tracker.has_gpu_dirty(0x904u, 4u));

  // UMA/mobile-capable policy is represented without changing Xbox semantics.
  // A shared-host-visible implementation receives the same requested ranges,
  // but executes cache/visibility work instead of redundant memory copies.
  GuestMemoryGpuCoherency uma_tracker;
  uma_tracker.reset(0x10000u, false,
                    xenon::memory::GpuMemoryTopology::SharedHostVisible);
  memory_writes.mark_write(0xA00u, 4u);
  const auto uma_upload = uma_tracker.plan_upload(memory_writes, 0xA00u, 4u);
  assert(uma_upload.action ==
         xenon::memory::GpuSynchronizationAction::VisibilityOnly);
  assert(uma_upload.ranges.size() == 1u);
  uma_tracker.mark_gpu_write(0xB00u, 4u);
  const auto uma_readback = uma_tracker.plan_readback(
      memory_writes, 0xB00u, 4u);
  assert(uma_readback.action ==
         xenon::memory::GpuSynchronizationAction::VisibilityOnly);
  assert(uma_readback.ranges.size() == 1u);
}

void test_memexport_stream_planning() {
  using namespace xenon::gpu;
  ResourceStateTracker tracker;
  write_memexport_stream(tracker, ShaderStage::Vertex, 7, 0x1000u, 37, 12,
                         Endian128::Swap8In32, 2, true);
  // Same base with a larger stream must merge to one maximum-sized range.
  write_memexport_stream(tracker, ShaderStage::Vertex, 9, 0x1000u, 37, 20);

  DecodedShader shader{};
  shader.stage = ShaderStage::Vertex;
  shader.reflection.writes_export_address = true;
  shader.reflection.memory_export_mask = 0b00101;
  shader.reflection.memory_exports = 2;
  shader.reflection.memexport_stream_constants = {7, 9};
  const auto plan = tracker.plan_memexport(shader);
  assert(plan.valid && plan.has_writes());
  assert(!plan.requires_dynamic_address_analysis);
  assert(plan.export_mask == 0b00101);
  assert(plan.streams.size() == 2);
  assert(plan.streams[0].valid && plan.streams[1].valid);
  assert(plan.streams[0].base_address_dwords == 0x1000u);
  assert(plan.streams[0].base_address_bytes == 0x4000u);
  assert(plan.streams[0].format == 37);
  assert(plan.streams[0].element_size_bytes == 8);
  assert(plan.streams[0].index_count == 12);
  assert(plan.streams[0].size_bytes() == 96);
  assert(plan.streams[0].endian == Endian128::Swap8In32);
  assert(plan.streams[0].number_format == 2);
  assert(plan.streams[0].red_blue_swap);
  assert(plan.ranges.size() == 1);
  assert(plan.ranges[0].base_address_dwords == 0x1000u);
  assert(plan.ranges[0].size_bytes == 160);

  // A shader with both a recoverable stream and another noncanonical eA path
  // may use the static range, but must still advertise dynamic analysis.
  shader.reflection.requires_dynamic_memexport_address = true;
  const auto mixed_plan = tracker.plan_memexport(shader);
  assert(mixed_plan.ranges.size() == 1);
  assert(mixed_plan.requires_dynamic_address_analysis);
  shader.reflection.requires_dynamic_memexport_address = false;

  // Pixel shaders use the second architectural float-constant bank.
  ResourceStateTracker pixel_tracker;
  write_memexport_stream(pixel_tracker, ShaderStage::Pixel, 4, 0x2000u, 6, 32);
  DecodedShader pixel{};
  pixel.stage = ShaderStage::Pixel;
  pixel.reflection.writes_export_address = true;
  pixel.reflection.memory_export_mask = 1;
  pixel.reflection.memory_exports = 1;
  pixel.reflection.memexport_stream_constants = {4};
  const auto pixel_plan = pixel_tracker.plan_memexport(pixel);
  assert(pixel_plan.ranges.size() == 1);
  assert(pixel_plan.streams[0].valid);
  assert(pixel_plan.streams[0].base_address_bytes == 0x8000u);
  assert(pixel_plan.streams[0].element_size_bytes == 4);
  assert(pixel_plan.ranges[0].size_bytes == 128);
}

void test_memexport_dynamic_and_invalid_streams_stay_explicit() {
  using namespace xenon::gpu;
  ResourceStateTracker tracker;
  DecodedShader dynamic{};
  dynamic.stage = ShaderStage::Vertex;
  dynamic.reflection.writes_export_address = true;
  dynamic.reflection.memory_export_mask = 1;
  dynamic.reflection.memory_exports = 1;
  auto plan = tracker.plan_memexport(dynamic);
  assert(plan.valid && plan.has_writes());
  assert(plan.requires_dynamic_address_analysis);
  assert(plan.streams.empty() && plan.ranges.empty());

  write_memexport_stream(tracker, ShaderStage::Vertex, 3, 0x1000u, 6, 8);
  // Break the required normalized-float guard word. This can legitimately be
  // encountered when a conditional export path isn't taken, so it is skipped
  // rather than being turned into a guessed memory range.
  tracker.apply({0x4000u + 3u * 4u + 1u, 0u});
  dynamic.reflection.memexport_stream_constants = {3};
  plan = tracker.plan_memexport(dynamic);
  assert(plan.streams.size() == 1 && !plan.streams[0].valid);
  assert(!plan.streams[0].error.empty());
  assert(plan.ranges.empty());
  assert(plan.requires_dynamic_address_analysis);

  // Byte-addressability alone must not make an arbitrary texture format a
  // legal memexport format. Format 33 is outside the Xenos color-export set.
  ResourceStateTracker invalid_format_tracker;
  write_memexport_stream(invalid_format_tracker, ShaderStage::Vertex, 3,
                         0x1000u, 33, 8);
  plan = invalid_format_tracker.plan_memexport(dynamic);
  assert(plan.streams.size() == 1 && !plan.streams[0].valid);
  assert(plan.streams[0].error.find("non-exportable") != std::string::npos);
  assert(plan.ranges.empty() && plan.requires_dynamic_address_analysis);

  // Reserved endian and number-format encodings also remain explicit.
  ResourceStateTracker invalid_encoding_tracker;
  write_memexport_stream(invalid_encoding_tracker, ShaderStage::Vertex, 3,
                         0x1000u, 6, 8, static_cast<Endian128>(6), 4);
  plan = invalid_encoding_tracker.plan_memexport(dynamic);
  assert(plan.streams.size() == 1 && !plan.streams[0].valid);
  assert(plan.streams[0].error.find("endian") != std::string::npos);

  ResourceStateTracker invalid_number_tracker;
  write_memexport_stream(invalid_number_tracker, ShaderStage::Vertex, 3,
                         0x1000u, 6, 8, Endian128::None, 4);
  plan = invalid_number_tracker.plan_memexport(dynamic);
  assert(plan.streams.size() == 1 && !plan.streams[0].valid);
  assert(plan.streams[0].error.find("number format") != std::string::npos);
}

void test_texture_descriptor() {
  using namespace xenon::gpu;
  ResourceStateTracker tracker;
  constexpr unsigned slot = 5;
  const std::uint32_t w0 = 2u | (1u << 2) | (2u << 4) | (3u << 6) |
                           (1u << 10) | (2u << 13) | (3u << 16) |
                           (20u << 22) | (1u << 31);
  const std::uint32_t w1 = 38u | (std::uint32_t(Endian::Swap8In32) << 6) |
                           (1u << 10) | (0x12345u << 12);
  const std::uint32_t w2 = 127u | (63u << 13) | (7u << 26);
  const std::uint32_t w3 = (0x688u << 1) | (0x3Du << 13) | (1u << 19) | (2u << 21) |
                           (3u << 23) | (4u << 25);
  const std::uint32_t w4 = (2u << 2) | (6u << 6) | (0x3F0u << 12);
  const std::uint32_t w5 = 2u | (std::uint32_t(TextureDimension::TwoDOrStacked) << 9) |
                           (1u << 11) | (0x34567u << 12);
  write_fetch(tracker, slot, 0, w0);
  write_fetch(tracker, slot, 1, w1);
  write_fetch(tracker, slot, 2, w2);
  write_fetch(tracker, slot, 3, w3);
  write_fetch(tracker, slot, 4, w4);
  write_fetch(tracker, slot, 5, w5);
  const auto texture = tracker.texture(slot);
  assert(texture && texture->valid);
  assert(texture->base_address == 0x12345000u);
  assert(texture->mip_address == 0x34567000u);
  assert(texture->width == 128 && texture->height == 64 && texture->depth == 8);
  assert(texture->pitch == 640 && texture->tiled && texture->stacked);
  assert(texture->format == 38 && texture->mip_min_level == 2 &&
         texture->mip_max_level == 6 && texture->lod_bias == -16 &&
         texture->exp_adjust == -3);
  assert(texture->hash() == tracker.texture(slot)->hash());
}

// A draw samples a fetch constant's texture with the filters its shaders'
// fetches override (each field "use the fetch constant's" keeps the
// constant's); fetches of one constant with different filters, in one shader
// or across the vertex and pixel shaders, each sample with their own.
void test_texture_filter_overrides_apply_to_the_sampler() {
  using namespace xenon::gpu;
  TextureDescriptor constant{};
  constant.mag_filter = 0;   // point
  constant.min_filter = 0;
  constant.mip_filter = 1;   // linear
  constant.aniso_filter = 3;
  constant.format = 6;
  constant.width = 640;
  TextureFilterOverride linear{2, 1, 1, kTextureFilterUseFetchConstant,
                               kAnisoFilterUseFetchConstant};
  auto sampled = with_filter_override(constant, linear);
  assert(sampled.mag_filter == 1 && sampled.min_filter == 1);
  assert(sampled.mip_filter == 1 && sampled.aniso_filter == 3);  // the constant's
  assert(sampled.format == 6 && sampled.width == 640);
  TextureFilterOverride all{2, 0, 0, 0, 0};
  sampled = with_filter_override(constant, all);
  assert(sampled.mip_filter == 0 && sampled.aniso_filter == 0);
  const TextureFilterOverride keep{2};
  assert(!keep.overrides());
  sampled = with_filter_override(constant, keep);
  assert(sampled.mag_filter == 0 && sampled.mip_filter == 1 && sampled.aniso_filter == 3);

  // The Xenos invariant: every fetch samples with its own filters. A host
  // has one sampler per slot, so differing fetches of one constant get slots
  // of their own (they used to share the pixel shader's sampler).
  const auto request = [&](std::uint8_t constant_slot, const TextureFilterOverride& filters) {
    return SamplerBindingRequest{constant_slot,
                                 sampler_state_key(with_filter_override(constant, filters)), true};
  };
  const std::array<SamplerBindingRequest, 3> pixel{request(2, linear), request(2, all),
                                                   request(2, linear)};
  const std::array<SamplerBindingRequest, 2> vertex{request(2, keep), request(0, keep)};
  const auto plan = plan_sampler_bindings(vertex, pixel);
  assert(plan.exhausted == 0);
  const auto state_of = [&](std::uint8_t host_slot) {
    const auto source = plan.source[host_slot];
    assert(source >= 0);
    const auto index = static_cast<std::size_t>(source);
    return index < pixel.size() ? pixel[index].key : vertex[index - pixel.size()].key;
  };
  for (std::size_t i = 0; i < pixel.size(); ++i)
    assert(state_of(plan.pixel_slots[i]) == pixel[i].key);
  for (std::size_t i = 0; i < vertex.size(); ++i)
    assert(state_of(plan.vertex_slots[i]) == vertex[i].key);
  // The first user of a constant keeps its own slot; equal states share one.
  assert(plan.pixel_slots[0] == 2 && plan.pixel_slots[2] == 2 && plan.vertex_slots[1] == 0);
  assert(plan.pixel_slots[1] != 2 && plan.vertex_slots[0] != 2 &&
         plan.pixel_slots[1] != plan.vertex_slots[0]);
  assert(plan.relocated == 2);
  // The shader reads slot ^ fetch constant, one byte per binding: zero for a
  // binding in its constant's own slot.
  std::array<std::uint32_t, 16> words{};
  pack_sampler_binding_plan(plan, vertex, pixel, words);
  for (std::size_t i = 0; i < pixel.size(); ++i)
    assert((((words[8 + i / 4] >> ((i % 4) * 8)) ^ pixel[i].fetch_constant) & 31u) ==
           plan.pixel_slots[i]);
  assert((words[0] & 0xFFu) == static_cast<std::uint32_t>(plan.vertex_slots[0] ^ 2u));
  assert(((words[0] >> 8) & 0xFFu) == 0u);
  // More distinct states than host slots are reported, never silently merged.
  std::array<SamplerBindingRequest, 32> many{};
  std::array<SamplerBindingRequest, 2> more{};
  for (std::size_t i = 0; i < many.size(); ++i) many[i] = {1, 100 + i, true};
  more = {SamplerBindingRequest{1, 500, true}, SamplerBindingRequest{1, 501, true}};
  assert(plan_sampler_bindings(more, many).exhausted == 2);
  // The fetch constant's LOD bias is applied in the shader alone, so states
  // differing only in it share a host sampler.
  auto biased = constant;
  biased.lod_bias = 16;
  assert(sampler_state_key(biased) == sampler_state_key(constant));
  std::cout << "  [PASS] texture fetch filter overrides reach the sampler" << std::endl;
}

void test_vertex_and_render_state() {
  using namespace xenon::gpu;
  ResourceStateTracker tracker;
  constexpr unsigned slot = 3;
  constexpr unsigned select = 2;
  const auto offset = ResourceStateTracker::kFetchConstantBase + slot * 6u + select * 2u;
  tracker.apply({offset, 3u | ((0x2000u >> 2) << 2)});
  tracker.apply({offset + 1, std::uint32_t(Endian::Swap16In32) | (64u << 2)});
  const auto vertex = tracker.vertex_buffer(slot, select);
  assert(vertex && vertex->physical_address == 0x2000 &&
         vertex->size_dwords == 64 && vertex->endian == Endian::Swap16In32);

  tracker.apply({0x2000, 1280u | (2u << 16)});
  tracker.apply({0x2001, 12u | (6u << 16) | (0x3Eu << 20)});
  tracker.apply({0x2104, 0x000Fu});
  tracker.apply({0x200E, 10u | (20u << 16)});
  tracker.apply({0x200F, 1010u | (620u << 16)});
  apply_unbounded_window_scissor(tracker);
  tracker.apply({0x2200, (1u << 1) | (1u << 2)});
  tracker.apply({0x2201, 6u | (1u << 5) | (7u << 8) |
                              (1u << 16) | (4u << 21) | (10u << 24)});
  tracker.apply({0x2105, std::bit_cast<std::uint32_t>(0.25f)});
  tracker.apply({0x2106, std::bit_cast<std::uint32_t>(0.5f)});
  tracker.apply({0x2206, 0x43Fu});  // Direct3D: every scale/offset, W0 not 1/W0
  tracker.apply({0x210F, std::bit_cast<std::uint32_t>(640.0f)});
  tracker.apply({0x2110, std::bit_cast<std::uint32_t>(640.0f)});
  tracker.apply({0x2111, std::bit_cast<std::uint32_t>(-360.0f)});
  tracker.apply({0x2112, std::bit_cast<std::uint32_t>(360.0f)});
  tracker.apply({0x2103, 0x00ABCDEFu});
  tracker.apply({0x210E, std::bit_cast<std::uint32_t>(0.375f)});
  tracker.apply({0x2202, 4u | (1u << 3) | (1u << 4) |
                             (3u << 24) | (1u << 26) | (2u << 30)});
  tracker.apply({0x2380, std::bit_cast<std::uint32_t>(16.0f)});
  tracker.apply({0x2381, std::bit_cast<std::uint32_t>(2.0f)});
  tracker.apply({0x2382, std::bit_cast<std::uint32_t>(32.0f)});
  tracker.apply({0x2383, std::bit_cast<std::uint32_t>(4.0f)});
  tracker.apply({0x2205, 3u | (1u << 2) | (1u << 11) | (1u << 12) |
                             (1u << 13) | (1u << 15) | (1u << 21)});
  tracker.apply({0x2208, static_cast<std::uint32_t>(EdramMode::ColorDepth)});
  const auto state = tracker.snapshot();
  assert(state.raster.surface_pitch == 1280 && state.raster.msaa_samples_log2 == 2);
  assert(state.raster.scissor_left == 10 && state.raster.scissor_bottom == 620);
  assert(state.color_targets[0].enabled && state.color_targets[0].base_tile == 12);
  assert(state.color_targets[0].format == 6 && state.color_targets[0].exponent_bias == -2);
  assert(state.color_targets[0].blend.enabled);
  assert(state.color_targets[0].blend.color_source == BlendFactor::SrcAlpha);
  assert(state.color_targets[0].blend.color_operation == BlendOperation::Subtract);
  assert(state.color_targets[0].blend.color_destination == BlendFactor::InvSrcAlpha);
  assert(state.color_targets[0].blend.alpha_operation ==
         BlendOperation::ReverseSubtract);
  assert(state.blend_constant[0] == 0.25f && state.blend_constant[1] == 0.5f);
  assert(state.depth_target.test_enabled && state.depth_target.write_enabled);
  assert(state.raster.cull_front && state.raster.cull_back &&
         state.raster.front_face_clockwise && state.raster.multisample_enabled);
  assert(state.primitive_assembly.reset_enabled &&
         state.primitive_assembly.reset_index == 0x00ABCDEFu);
  assert(state.raster.viewport.x_scale == 640.0f &&
         state.raster.viewport.y_scale == -360.0f);
  assert(state.pixel_control.alpha_test_enabled &&
         state.pixel_control.alpha_to_mask_enabled);
  assert(state.pixel_control.alpha_function == CompareFunction::Greater);
  assert(state.pixel_control.alpha_reference == 0.375f);
  assert((state.pixel_control.alpha_to_mask_offsets ==
          std::array<std::uint8_t, 4>{3, 1, 0, 2}));
  assert(state.raster.polygon_offset_front_enabled &&
         state.raster.polygon_offset_back_enabled &&
         state.raster.polygon_offset_parallel_enabled);
  assert(state.edram_mode == EdramMode::ColorDepth);
  ir::DrawPacket draw{};
  draw.vertex_shader = {true, 1, 0};
  draw.pixel_shader = {true, 2, 0};
  draw.primitive_type = PrimitiveType::TriangleList;
  const auto key = state.native_pipeline_key(draw);
  auto dynamic_state = state;
  dynamic_state.raster.viewport.x_offset += 100.0f;
  dynamic_state.raster.scissor_left += 7;
  dynamic_state.raster.surface_pitch += 64;
  dynamic_state.color_targets[0].base_tile += 1;
  dynamic_state.blend_constant[0] = 0.75f;
  dynamic_state.pixel_control.alpha_reference = 0.5f;
  dynamic_state.depth_target.stencil_reference = 23;
  dynamic_state.depth_target.stencil_back_reference = 42;
  dynamic_state.color_targets[1].format = 7;
  dynamic_state.color_targets[1].blend.color_source = BlendFactor::DestAlpha;
  dynamic_state.depth_target.stencil_front.fail = StencilOperation::Invert;
  assert(dynamic_state.native_pipeline_key(draw) == key);
  dynamic_state.color_targets[0].write_mask ^= 1u;
  assert(!(dynamic_state.native_pipeline_key(draw) == key));
}

void test_constant_buffer_abi() {
  using namespace xenon::gpu;
  ResourceStateTracker tracker;
  tracker.apply({0x4000, 0x3F800000});
  tracker.apply({0x4400, 0x40000000});
  tracker.apply({0x4900, 0xA5A5A5A5});
  tracker.apply({0x4908, 0x00001234});
  // Fetch slot 0 as three vertex fetch constants: select 0 = words 0/1,
  // select 1 = words 2/3, select 2 = words 4/5. Word 0 carries type (3) in
  // its low bits; word 1's low two bits are the endian swap mode.
  tracker.apply({0x4800, 0xABCDEF03});
  tracker.apply({0x4801, 2u | (16u << 2)});  // 8-in-32, 16 dwords
  tracker.apply({0x4802, 0x12340003});
  tracker.apply({0x4803, 0x3Du << 13});      // endian 0; also texture exp_adjust
  tracker.apply({0x4804, 0x56780003});
  tracker.apply({0x4805, 1u | (8u << 2)});   // 8-in-16
  tracker.apply({0x2000, 1u << 16});
  tracker.apply({0x210E, std::bit_cast<std::uint32_t>(0.5f)});
  tracker.apply({0x2202, 6u | (1u << 3) | (1u << 4) | (2u << 24) |
                             (2u << 26) | (2u << 28) | (2u << 30)});
  std::vector<std::byte> data(xenon::gpu::kShaderConstantBufferBytes);
  assert(tracker.write_constant_buffer(data));
  const auto word = [&](std::size_t offset) {
    std::uint32_t value{};
    std::memcpy(&value, data.data() + offset, sizeof(value));
    return value;
  };
  assert(word(0) == 0x3F800000);
  assert(word(4096) == 0x40000000);
  assert(word(8192) == 0xA5A5A5A5);
  assert(word(8320) == 0x00001234);
  // Vertex fetch constants: dword-aligned base with the type bits replaced
  // by that constant's endian mode, selects 0/1/2 in .x/.z/.w.
  assert(word(8832) == (0xABCDEF00u | 2u));
  // .y: texture exp_adjust (-3, word 3 bits 13:18) in bits 0-5, the
  // coordinate transforms of word 0's clamp modes (0xABCDEF03: X 3 mirror
  // once to edge -> 3, Y 7 mirror once to border -> 3, Z 5 mirror once
  // halfway -> 2) in bits 6-11, and the fetch-constant LOD bias (word 4 =
  // 0x56780003, bits 12:21 = 0x380 = -128/32 as a signed 10-bit value) in
  // the high 16 bits.
  assert(word(8836) ==
         ((static_cast<std::uint32_t>(-128) << 16) | ((3u | (3u << 2) | (2u << 4)) << 6) | 0x3Du));
  assert(word(8840) == (0x12340000u | 0u));
  assert(word(8844) == (0x56780000u | 1u));
  assert(word(xenon::gpu::kDrawStateOffset) == 3u);
  assert(word(9348) == static_cast<std::uint32_t>(CompareFunction::GreaterEqual));
  assert(word(9352) == 2u);
  assert(word(9356) == 0xAAu);
  assert(word(9360) == std::bit_cast<std::uint32_t>(0.5f));
}

// Regression (Ace Combat 6 logos): Direct3D draws each logo quad of one
// vertex buffer with its StartVertex in VGT_INDX_OFFSET (4, 8, 12, ...).
// Without it every quad fetched vertices 0-3 - the full-screen background
// with its fade alpha - so the logos stretched and overlapped. The offset
// and the VGT_MIN/MAX_VTX_INDX clamp reach the shader in XenonDrawState[1].
void test_constant_buffer_carries_vertex_index_offset_and_clamp() {
  using namespace xenon::gpu;
  ResourceStateTracker tracker;
  tracker.apply({0x2102, 12u});         // VGT_INDX_OFFSET
  tracker.apply({0x2101, 4u});          // VGT_MIN_VTX_INDX
  tracker.apply({0x2100, 0x00FFFFFFu}); // VGT_MAX_VTX_INDX
  std::vector<std::byte> data(xenon::gpu::kShaderConstantBufferBytes);
  assert(tracker.write_constant_buffer(data));
  const auto word = [&](std::size_t offset) {
    std::uint32_t value{};
    std::memcpy(&value, data.data() + offset, sizeof(value));
    return value;
  };
  assert(word(9364) == 12u);
  assert(word(9368) == 4u);
  assert(word(9372) == 0x00FFFFFFu);
}

// Regression (Ace Combat 6 age-rating screen): Direct3D's Clear draws a
// 640x360 4x MSAA rectangle in render-target pixels (-0.5..639.5) with
// PA_CL_VTE_CNTL's X/Y transform off. Applying the game's 640/640, -360/360
// viewport anyway left most of the target uncleared, so earlier screens
// showed through. A disabled scale or offset is the identity, the vertex
// shader receives the transform with the Direct3D half-pixel center and the
// window offset folded in, and the W0/XY/Z vertex formats.
void test_viewport_transform_follows_vte_enables() {
  using namespace xenon::gpu;
  ResourceStateTracker tracker;
  tracker.apply({0x210F, std::bit_cast<std::uint32_t>(640.0f)});
  tracker.apply({0x2110, std::bit_cast<std::uint32_t>(640.0f)});
  tracker.apply({0x2111, std::bit_cast<std::uint32_t>(-360.0f)});
  tracker.apply({0x2112, std::bit_cast<std::uint32_t>(360.0f)});
  tracker.apply({0x2113, std::bit_cast<std::uint32_t>(0.5f)});
  tracker.apply({0x2114, std::bit_cast<std::uint32_t>(0.25f)});
  const auto float_word = [](const std::vector<std::byte>& data, std::size_t offset) {
    float value{};
    std::memcpy(&value, data.data() + offset, sizeof(value));
    return value;
  };
  std::vector<std::byte> data(xenon::gpu::kShaderConstantBufferBytes);

  // Pre-transformed: X/Y/Z transform off, XY and Z already divided by W0.
  tracker.apply({0x2206, (1u << 8) | (1u << 9)});
  auto state = tracker.snapshot();
  assert(state.raster.viewport.x_scale == 1.0f && state.raster.viewport.x_offset == 0.0f);
  assert(state.raster.viewport.y_scale == 1.0f && state.raster.viewport.y_offset == 0.0f);
  assert(state.raster.viewport.z_scale == 1.0f && state.raster.viewport.z_offset == 0.0f);
  assert(tracker.write_constant_buffer(data));
  // Direct3D pixel centers (PA_SU_VTX_CNTL bit 0 clear): pixel i is at i.
  assert(float_word(data, 9376) == 1.0f && float_word(data, 9380) == 1.0f);
  assert(float_word(data, 9384) == 0.5f && float_word(data, 9388) == 0.5f);
  std::uint32_t formats{};
  std::memcpy(&formats, data.data() + 9392, sizeof(formats));
  assert(formats == 3u);

  // Direct3D's usual state: everything enabled, W0 given as W0. OpenGL
  // pixel centers and a vertex window offset of (16, -8).
  tracker.apply({0x2206, 0x43Fu});
  tracker.apply({0x2302, 1u});
  tracker.apply({0x2205, 1u << 16});
  tracker.apply({0x2080, 16u | ((static_cast<std::uint32_t>(-8) & 0x7FFFu) << 16)});
  state = tracker.snapshot();
  assert(state.raster.viewport.x_scale == 640.0f && state.raster.viewport.y_scale == -360.0f);
  assert(state.raster.viewport.z_scale == 0.5f && state.raster.viewport.z_offset == 0.25f);
  assert(tracker.write_constant_buffer(data));
  assert(float_word(data, 9376) == 640.0f && float_word(data, 9380) == -360.0f);
  assert(float_word(data, 9384) == 656.0f && float_word(data, 9388) == 352.0f);
  std::memcpy(&formats, data.data() + 9392, sizeof(formats));
  assert(formats == 4u);
  // Words 13/14 belong to the host (pixels to NDC) and start cleared.
  assert(float_word(data, 9396) == 0.0f && float_word(data, 9400) == 0.0f);
}

void test_copy_resolve_state() {
  using namespace xenon::gpu;
  ResourceStateTracker tracker;
  tracker.apply({0x2208, static_cast<std::uint32_t>(EdramMode::Copy)});
  tracker.apply({0x2318, 4u | (6u << 4) | (1u << 8) | (1u << 9) |
                             (1u << 20)});
  tracker.apply({0x2319, 0x01234000u});
  tracker.apply({0x231A, 1280u | (720u << 16)});
  tracker.apply({0x231B, 5u | (1u << 3) | (3u << 4) | (38u << 7) |
                             (2u << 13) | (0x3Eu << 16) | (1u << 24)});
  tracker.apply({0x231D, 0x12ABCDEFu});
  tracker.apply({0x231E, 0x89ABCDEFu});
  tracker.apply({0x231F, 0x01234567u});
  const auto state = tracker.snapshot();
  assert(state.edram_mode == EdramMode::Copy);
  assert(state.copy.copies_depth());
  assert(state.copy.sample_select == CopySampleSelect::Samples0123);
  assert(state.copy.command == CopyCommand::Convert);
  assert(state.copy.color_clear_enabled && state.copy.depth_clear_enabled);
  assert(state.copy.depth_clear == 0x12ABCDEFu);
  assert((state.copy.color_clear ==
          std::array<std::uint32_t, 2>{0x89ABCDEFu, 0x01234567u}));
  assert(state.copy.destination_base == 0x01234000u);
  assert(state.copy.destination_pitch == 1280);
  assert(state.copy.destination_height == 720);
  assert(state.copy.destination_endian == Endian128::Swap8In128);
  assert(state.copy.destination_array && state.copy.destination_slice == 3);
  assert(state.copy.destination_format == 38);
  assert(state.copy.destination_number_format == 2);
  assert(state.copy.destination_exponent_bias == -2);
  assert(state.copy.destination_red_blue_swap);

  assert(sanitize_copy_sample_select(CopySampleSelect::Samples0123,
                                     MsaaSamples::X4, false) ==
         CopySampleSelect::Samples0123);
  assert(sanitize_copy_sample_select(CopySampleSelect::Samples0123,
                                     MsaaSamples::X4, true) ==
         CopySampleSelect::Sample0);
  assert(sanitize_copy_sample_select(CopySampleSelect::Sample3,
                                     MsaaSamples::X2, false) ==
         CopySampleSelect::Sample1);
  assert(sanitize_copy_sample_select(CopySampleSelect::Samples23,
                                     MsaaSamples::X2, false) ==
         CopySampleSelect::Samples01);
  assert(sanitize_copy_sample_select(CopySampleSelect::Sample3,
                                     MsaaSamples::X1, false) ==
         CopySampleSelect::Sample0);
  assert(is_full_color_resolve(CopySampleSelect::Sample3, MsaaSamples::X1));
  assert(is_full_color_resolve(CopySampleSelect::Samples23, MsaaSamples::X2));
  assert(!is_full_color_resolve(CopySampleSelect::Sample1, MsaaSamples::X2));
  assert(is_full_color_resolve(CopySampleSelect::Samples0123,
                               MsaaSamples::X4));
  assert(!is_full_color_resolve(CopySampleSelect::Samples01,
                                MsaaSamples::X4));
  assert(float_to_d3d_fixed_16_8(0.5f / 256.0f) == 0);
  assert(float_to_d3d_fixed_16_8(1.5f / 256.0f) == 2);
  assert(float_to_d3d_fixed_16_8(-0.5f / 256.0f) == 0);
  assert(float_to_d3d_fixed_16_8(-1.5f / 256.0f) == -2);
  assert(float_to_d3d_fixed_16_8(
             std::numeric_limits<float>::quiet_NaN()) == 0);
  assert(float_to_d3d_fixed_16_8(
             std::numeric_limits<float>::infinity()) == 0x7FFFFF);
  assert(float_to_d3d_fixed_16_8(
             -std::numeric_limits<float>::infinity()) == -0x800000);

  // Resolve geometry is the conventional three float2 vertices in vf0.
  std::vector<std::byte> memory(0x1100);
  const std::array<float, 6> vertices{-0.5f, -0.5f, 15.5f,
                                      -0.5f, -0.5f, 15.5f};
  std::memcpy(memory.data() + 0x1000, vertices.data(), sizeof(vertices));
  write_fetch(tracker, 0, 0, 3u | 0x1000u);
  write_fetch(tracker, 0, 1, std::uint32_t(Endian::None) | (6u << 2));
  tracker.apply({0x2000, 64u});
  tracker.apply({0x200E, 0u});
  tracker.apply({0x200F, 64u | (64u << 16)});
  apply_unbounded_window_scissor(tracker);
  auto rectangle = decode_resolve_rectangle(tracker.snapshot(), memory);
  assert(rectangle.valid);
  assert(rectangle.left == 0 && rectangle.top == 0);
  assert(rectangle.right == 16 && rectangle.bottom == 16);
  const auto snapshot_rectangle = decode_resolve_rectangle(
      tracker.snapshot(),
      std::span<const std::byte>(memory).subspan(0x1000, sizeof(vertices)),
      0x1000u);
  assert(snapshot_rectangle.valid);
  assert(snapshot_rectangle.left == rectangle.left &&
         snapshot_rectangle.top == rectangle.top &&
         snapshot_rectangle.right == rectangle.right &&
         snapshot_rectangle.bottom == rectangle.bottom);

  auto plan_state = tracker.snapshot();
  plan_state.raster.msaa_samples_log2 = 2;
  plan_state.copy.source_select = 0;
  plan_state.copy.sample_select = CopySampleSelect::Sample2;
  auto resolve_plan = plan_resolve(plan_state, memory);
  assert(resolve_plan.valid && !resolve_plan.depth);
  assert(resolve_plan.samples == MsaaSamples::X4);
  assert(resolve_plan.guest_sample_mask == 0x4);
  assert(resolve_plan.selected_sample_count == 1);
  assert(resolve_plan.host_sample_for_guest[2] == 2);
  assert(!resolve_plan.native_color_average);
  plan_state.copy.sample_select = CopySampleSelect::Samples01;
  resolve_plan = plan_resolve(plan_state, memory);
  assert(resolve_plan.valid && !resolve_plan.native_color_average);
  assert(resolve_plan.guest_sample_mask == 0x3);
  assert(resolve_plan.selected_sample_count == 2);
  assert(resolve_plan.host_sample_for_guest[0] == 0);
  assert(resolve_plan.host_sample_for_guest[1] == 1);
  plan_state.copy.sample_select = CopySampleSelect::Samples23;
  resolve_plan = plan_resolve(plan_state, memory);
  assert(resolve_plan.valid && !resolve_plan.native_color_average);
  assert(resolve_plan.guest_sample_mask == 0xC);
  assert(resolve_plan.selected_sample_count == 2);
  assert(resolve_plan.host_sample_for_guest[2] == 2);
  assert(resolve_plan.host_sample_for_guest[3] == 3);
  plan_state.copy.sample_select = CopySampleSelect::Samples0123;
  resolve_plan = plan_resolve(plan_state, memory);
  assert(resolve_plan.valid && !resolve_plan.native_color_average);
  assert(resolve_plan.guest_sample_mask == 0xF);

  // Depth resolves never average. Pair/full selections sanitize to one guest
  // sample before the native backend sees the plan.
  plan_state.copy.source_select = 4;
  plan_state.copy.sample_select = CopySampleSelect::Samples0123;
  resolve_plan = plan_resolve(plan_state, memory);
  assert(resolve_plan.valid && resolve_plan.depth);
  assert(!resolve_plan.native_color_average);
  assert(resolve_plan.copy.sample_select == CopySampleSelect::Sample0);
  assert(resolve_plan.guest_sample_mask == 0x1);
  assert(resolve_plan.selected_sample_count == 1);
  plan_state.copy.sample_select = CopySampleSelect::Samples23;
  resolve_plan = plan_resolve(plan_state, memory);
  assert(resolve_plan.valid && resolve_plan.depth);
  assert(resolve_plan.copy.sample_select == CopySampleSelect::Sample2);
  assert(resolve_plan.guest_sample_mask == 0x4);
  assert(resolve_plan.selected_sample_count == 1);

  tracker.apply({0x2080, 8u | (8u << 16)});
  tracker.apply({0x2205, 1u << 16});
  rectangle = decode_resolve_rectangle(tracker.snapshot(), memory);
  assert(rectangle.valid);
  assert(rectangle.left == 8 && rectangle.top == 8);
  assert(rectangle.right == 24 && rectangle.bottom == 24);

  // Resolve coordinates use D3D fixed-point conversion even for non-finite
  // inputs: NaN becomes zero instead of invalidating the whole rectangle.
  const float nan = std::numeric_limits<float>::quiet_NaN();
  std::memcpy(memory.data() + 0x1000, &nan, sizeof(nan));
  rectangle = decode_resolve_rectangle(tracker.snapshot(), memory);
  assert(rectangle.valid);
  assert(rectangle.left == 8 && rectangle.top == 8);
  assert(rectangle.right == 24 && rectangle.bottom == 24);

  // A well-formed resolve fully clipped by the scissor is an empty command,
  // not malformed geometry.
  tracker.apply({0x200E, 32u | (32u << 16)});
  rectangle = decode_resolve_rectangle(tracker.snapshot(), memory);
  assert(rectangle.valid && rectangle.empty());
  assert(rectangle.left == 32 && rectangle.top == 32);
  assert(rectangle.right == 32 && rectangle.bottom == 32);
}

void test_color_target_plan() {
  using namespace xenon::gpu;
  DrawResourceState state{};
  state.edram_mode = EdramMode::ColorDepth;
  for (std::size_t i = 0; i < state.color_targets.size(); ++i)
    state.color_targets[i].base_tile = static_cast<std::uint32_t>(i * 300u);

  auto plan = plan_color_targets(state, 0xF);
  assert(!plan.any());
  assert(plan.attachment_count == 0);
  assert(plan.contiguous);

  state.color_targets[0].enabled = true;
  state.color_targets[1].enabled = true;
  state.color_targets[3].enabled = true;
  plan = plan_color_targets(state, 0xF);
  assert(plan.any());
  assert(plan.enabled_mask == 0b1011u);
  assert(plan.attachment_count == 4);
  assert(!plan.contiguous);
  assert(plan.enabled[0] && plan.enabled[1] && !plan.enabled[2] && plan.enabled[3]);

  state.color_targets[2].enabled = true;
  plan = plan_color_targets(state, 0xF);
  assert(plan.enabled_mask == 0b1111u);
  assert(plan.attachment_count == 4);
  assert(plan.contiguous);

  state.edram_mode = EdramMode::DepthOnly;
  plan = plan_color_targets(state, 0xF);
  assert(!plan.any());
  assert(plan.attachment_count == 0);
}

// Regression (AC6's first cutscene was black): its scene shaders export oC0
// only, with RB_COLOR_MASK left open and RB_COLOR1-3_INFO at tile 0, the
// same EDRAM as color target 0. Binding all four aliased one surface through
// four host slots, and D3D12 dropped every scene draw. Only exported colors
// with distinct EDRAM bases are written.
void test_color_target_plan_follows_shader_exports() {
  using namespace xenon::gpu;
  DrawResourceState state{};
  state.edram_mode = EdramMode::ColorDepth;
  for (auto& target : state.color_targets) {
    target.enabled = true;
    target.write_mask = 0xF;
    target.base_tile = 0;
  }

  auto plan = plan_color_targets(state, 0b0001u);
  assert(plan.enabled_mask == 0b0001u);
  assert(plan.attachment_count == 1);
  assert(plan.contiguous);

  // An MRT shader writing all four into one base still binds only slot 0.
  plan = plan_color_targets(state, 0b1111u);
  assert(plan.enabled_mask == 0b0001u);
  assert(plan.attachment_count == 1);

  // Distinct bases: each exported color is its own target; a slot the
  // shader does not export stays unbound even with its mask open.
  state.color_targets[1].base_tile = 300;
  state.color_targets[2].base_tile = 0;
  state.color_targets[3].base_tile = 900;
  plan = plan_color_targets(state, 0b1011u);
  assert(plan.enabled_mask == 0b1011u);
  assert(plan.attachment_count == 4);
  assert(!plan.contiguous);
  plan = plan_color_targets(state, 0b1111u);
  assert(plan.enabled_mask == 0b1011u);  // slot 2 repeats slot 0's base

  // No color exports: a depth-only pass through a color-depth mode.
  plan = plan_color_targets(state, 0u);
  assert(!plan.any());

  ShaderReflection reflection{};
  reflection.exports = {62u, 0u, 2u, 61u};
  assert(shader_color_output_mask(reflection) == 0b0101u);
}

// The host depth transform follows PA_CL_CLIP_CNTL as Xenia's
// GetHostViewportInfo does: Direct3D clip space passes Z through to the
// guest's depth range, OpenGL-style -W...W is remapped to 0...W, a reversed
// range is put in order with Z flipped, a depth-writing pixel shader gets
// 0...1, and with clipping off the vertex shader applies the whole Z
// transform. Xenon used to ignore CLIP_CNTL and give a reversed range to the
// host swapped but unflipped, inverting depth.
void test_host_depth_transform() {
  using namespace xenon::gpu;
  const auto near = [](float a, float b) { return std::abs(a - b) < 1e-6f; };
  const auto depth_at = [](const HostDepthTransform& t, float z_over_w) {
    return t.z_min + (z_over_w * t.ndc_scale + t.ndc_offset) * (t.z_max - t.z_min);
  };
  RasterState raster{};
  raster.viewport.z_scale = 0.5f;
  raster.viewport.z_offset = 0.25f;

  auto t = host_depth_transform(raster, false);
  assert(near(t.z_min, 0.25f) && near(t.z_max, 0.75f));
  assert(near(t.ndc_scale, 1.0f) && near(t.ndc_offset, 0.0f));

  // -W...W: NDC -1 and 1 reach the guest's offset -/+ scale.
  raster.dx_clip_space = false;
  t = host_depth_transform(raster, false);
  // Offset - scale is below 0: the host range starts at 0, where NDC -1 lands.
  assert(near(t.z_min, 0.0f) && near(t.z_max, 0.75f));
  assert(near(t.ndc_scale, 0.5f) && near(t.ndc_offset, 0.5f));
  raster.viewport.z_scale = 0.25f;
  raster.viewport.z_offset = 0.5f;
  t = host_depth_transform(raster, false);
  assert(near(t.z_min, 0.25f) && near(t.z_max, 0.75f));
  assert(near(depth_at(t, -1.0f), 0.25f) && near(depth_at(t, 1.0f), 0.75f));
  assert(near(depth_at(t, 0.0f), 0.5f));

  // A reversed range (negative scale): ordered for the host, Z flipped, so
  // every depth lands where the guest's own transform puts it.
  raster.dx_clip_space = true;
  raster.viewport.z_scale = -1.0f;
  raster.viewport.z_offset = 1.0f;
  t = host_depth_transform(raster, false);
  assert(t.z_min <= t.z_max);
  assert(near(t.z_min, 0.0f) && near(t.z_max, 1.0f));
  for (const float z : {0.0f, 0.3f, 1.0f}) assert(near(depth_at(t, z), 1.0f - z));

  // A shader that writes depth gets the whole range.
  t = host_depth_transform(raster, true);
  assert(near(t.z_min, 0.0f) && near(t.z_max, 1.0f));

  // Clipping disabled: 0...1, and the vertex shader applies scale and offset.
  raster.clip_disabled = true;
  raster.viewport.z_scale = 0.5f;
  raster.viewport.z_offset = 0.25f;
  t = host_depth_transform(raster, false);
  assert(near(t.z_min, 0.0f) && near(t.z_max, 1.0f));
  assert(near(t.ndc_scale, 0.5f) && near(t.ndc_offset, 0.25f));
  assert(near(depth_at(t, 1.0f), 0.75f));

  // A NaN offset is clamped, as the host viewport requires.
  raster.clip_disabled = false;
  raster.viewport.z_offset = std::numeric_limits<float>::quiet_NaN();
  t = host_depth_transform(raster, false);
  assert(t.z_min >= 0.0f && t.z_min <= 1.0f && t.z_max >= 0.0f && t.z_max <= 1.0f);
}

// PA_CL_CLIP_CNTL is decoded into the raster state and keys the pipeline,
// since clipping off is native rasterizer state (no depth clip).
void test_clip_control_is_decoded() {
  using namespace xenon::gpu;
  ResourceStateTracker tracker;
  tracker.apply({0x2204, (1u << 16) | (1u << 19)});
  auto state = tracker.snapshot();
  assert(state.raster.clip_disabled && state.raster.dx_clip_space);
  const auto disabled_hash = state.pipeline_hash(xenon::gpu::ir::DrawPacket{});
  tracker.apply({0x2204, 0u});
  state = tracker.snapshot();
  assert(!state.raster.clip_disabled && !state.raster.dx_clip_space);
  assert(state.pipeline_hash(xenon::gpu::ir::DrawPacket{}) != disabled_hash);
}

void test_host_polygon_mode() {
  using namespace xenon::gpu;
  RasterState raster{};
  raster.front_polygon_type = 0;
  raster.back_polygon_type = 2;
  assert(host_polygon_mode(raster) == HostPolygonMode::Fill);

  raster.polygon_mode = 1;
  assert(host_polygon_mode(raster) == HostPolygonMode::Point);
  raster.front_polygon_type = 1;
  assert(host_polygon_mode(raster) == HostPolygonMode::Line);
  raster.cull_front = true;
  assert(host_polygon_mode(raster) == HostPolygonMode::Fill);

  // Reserved/non-dual Xenos values are normal filled triangles.
  raster.polygon_mode = 2;
  raster.cull_front = false;
  raster.front_polygon_type = 0;
  assert(host_polygon_mode(raster) == HostPolygonMode::Fill);
}

// Z_WRITE_ENABLE without Z_ENABLE writes nothing, and a Z test that always
// passes without writing does nothing: neither may bind EDRAM depth. AC6's
// boot logo quad sets Z_WRITE_ENABLE alone; binding depth for it bounced the
// depth tiles between two surfaces through the CPU on every frame.
void test_depth_control_without_effect_is_disabled() {
  using namespace xenon::gpu;
  ResourceStateTracker tracker;
  const auto depth = [&](std::uint32_t control) {
    tracker.apply({0x2200, control});
    return tracker.snapshot().depth_target;
  };
  constexpr std::uint32_t z_enable = 1u << 1, z_write = 1u << 2;
  constexpr std::uint32_t always = 7u << 4, less_equal = 3u << 4;
  auto state = depth(z_write | less_equal);
  assert(!state.test_enabled && !state.write_enabled && !state.stencil_enabled);
  state = depth(z_enable | always);
  assert(!state.test_enabled && !state.write_enabled);
  state = depth(z_enable | z_write | always);
  assert(state.test_enabled && state.write_enabled);
  state = depth(z_enable | less_equal);
  assert(state.test_enabled && !state.write_enabled);
  state = depth(z_write | 1u);  // stencil only
  assert(!state.test_enabled && !state.write_enabled && state.stencil_enabled);
}

void test_preferred_polygon_offset() {
  using namespace xenon::gpu;
  RasterState raster{};
  raster.polygon_offset_front_enabled = true;
  raster.polygon_offset_back_enabled = true;
  raster.polygon_offset_parallel_enabled = true;
  raster.polygon_offset_front_scale = 16.0f;
  raster.polygon_offset_front_offset = 2.0f;
  raster.polygon_offset_back_scale = 32.0f;
  raster.polygon_offset_back_offset = 4.0f;
  auto offset = preferred_polygon_offset(
      raster, HostPrimitiveTopology::TriangleList);
  assert(offset.enabled && offset.scale == 16.0f && offset.offset == 2.0f);
  raster.cull_front = true;
  offset = preferred_polygon_offset(raster, HostPrimitiveTopology::TriangleList);
  assert(offset.enabled && offset.scale == 32.0f && offset.offset == 4.0f);
  offset = preferred_polygon_offset(raster, HostPrimitiveTopology::LineList);
  assert(offset.enabled && offset.scale == 16.0f && offset.offset == 2.0f);

  assert(scaled_polygon_offset_constant(
             1.0f, DepthRenderTargetFormat::D24S8) == 16777215.0f);
  assert(scaled_polygon_offset_constant(
             1.0f, DepthRenderTargetFormat::D24FS8) == 16777216.0f);
  assert(integer_polygon_offset(
             1.0f / 16777215.0f, DepthRenderTargetFormat::D24S8) == 1);
  assert(integer_polygon_offset(
             1.0f / 16777216.0f, DepthRenderTargetFormat::D24FS8) == 8);
  assert(integer_polygon_offset(
             -1.0f / 16777216.0f, DepthRenderTargetFormat::D24FS8) == -8);
}

}  // namespace

// Regression (AC6 spent 3.5 s per frame moving whole EDRAM surfaces): the
// drawable rectangle is the window scissor, offset by the window offset unless
// disabled, intersected with the screen scissor. Using the screen scissor
// alone (0,0-8192,8192 under Direct3D) made every render target 8192 rows
// tall, so each one covered all of EDRAM and aliased every other.
void test_window_scissor_bounds_the_drawable_rectangle() {
  using namespace xenon::gpu;
  ResourceStateTracker tracker;
  tracker.apply({0x2000, 1280u | (2u << 16)});              // pitch 1280, 4x MSAA
  tracker.apply({0x200E, 0u});                              // screen scissor 0,0
  tracker.apply({0x200F, 8192u | (8192u << 16)});           // ... to 8192,8192
  tracker.apply({0x2081, 1u << 31});                        // window 0,0, offset off
  tracker.apply({0x2082, 1280u | (720u << 16)});            // ... to 1280,720
  auto state = tracker.snapshot();
  assert(state.raster.scissor_left == 0 && state.raster.scissor_top == 0);
  assert(state.raster.scissor_right == 1280 && state.raster.scissor_bottom == 720);

  // The window offset moves the window scissor unless bit 31 disables it.
  tracker.apply({0x2080, 16u | (32u << 16)});
  tracker.apply({0x2081, 0u});
  tracker.apply({0x2082, 100u | (200u << 16)});
  state = tracker.snapshot();
  assert(state.raster.scissor_left == 16 && state.raster.scissor_top == 32);
  assert(state.raster.scissor_right == 116 && state.raster.scissor_bottom == 232);

  // The screen scissor still clips, the horizontal extent stops at the
  // surface pitch, and an empty intersection collapses instead of inverting.
  tracker.apply({0x2081, 1u << 31});
  tracker.apply({0x2082, 4000u | (720u << 16)});
  tracker.apply({0x200E, 8u | (8u << 16)});
  tracker.apply({0x200F, 8192u | (600u << 16)});
  state = tracker.snapshot();
  assert(state.raster.scissor_left == 8 && state.raster.scissor_top == 8);
  assert(state.raster.scissor_right == 1280 && state.raster.scissor_bottom == 600);
  tracker.apply({0x200E, 700u | (650u << 16)});
  state = tracker.snapshot();
  assert(state.raster.scissor_top == 600 && state.raster.scissor_bottom == 600);

  // Direct3D with its scissor test off leaves the window scissor at 8192;
  // with clipping enabled the viewport bounds how far down the draw reaches
  // (AC6: viewport 1280x720 on a 640-pitch, 4x MSAA tile).
  tracker.apply({0x200E, 0u});
  tracker.apply({0x200F, 8192u | (8192u << 16)});
  tracker.apply({0x2081, 1u << 31});
  tracker.apply({0x2082, 8192u | (8192u << 16)});
  tracker.apply({0x2000, 640u | (2u << 16)});
  tracker.apply({0x2206, (1u << 2) | (1u << 3)});            // Y scale and offset enabled
  tracker.apply({0x2111, std::bit_cast<std::uint32_t>(-360.0f)});
  tracker.apply({0x2112, std::bit_cast<std::uint32_t>(360.0f)});
  state = tracker.snapshot();
  assert(state.raster.scissor_bottom == 8192);
  assert(state.raster.drawable_bottom == 720 && "0.5 + 360 + |-360|, truncated");
  // Without the Y enables the draw is bounded by the scissor alone.
  tracker.apply({0x2206, 0u});
  state = tracker.snapshot();
  assert(state.raster.drawable_bottom == 8192);
  // With clipping disabled geometry can reach anywhere the scissor allows.
  tracker.apply({0x2206, (1u << 2) | (1u << 3)});
  tracker.apply({0x2204, 1u << 16});
  state = tracker.snapshot();
  assert(state.raster.drawable_bottom == 8192);
}

// Regression (AC6 campaign opening black): the luminance pass draws a
// full-screen rectangle list while the scene's back-face culling is still set.
// The rectangle was culled, its R32F target stayed empty and tone mapping
// turned the frame black. Culling applies only to polygonal primitive types,
// as on the reference renderers.
void test_rectangle_lists_are_never_face_culled() {
  using namespace xenon::gpu;
  RasterState raster{};
  raster.cull_back = true;
  raster.front_face_clockwise = true;
  for (const auto type : {PrimitiveType::RectangleList, PrimitiveType::PointList,
                          PrimitiveType::LineList, PrimitiveType::LineStrip,
                          PrimitiveType::LineLoop}) {
    assert(!primitive_is_polygonal(type));
    const auto host = host_raster_state(raster, type);
    assert(!host.cull_front && !host.cull_back);
    assert(host.front_face_clockwise);  // everything else is kept
  }
  for (const auto type : {PrimitiveType::TriangleList, PrimitiveType::TriangleFan,
                          PrimitiveType::TriangleStrip, PrimitiveType::TriangleWithWFlags,
                          PrimitiveType::QuadList, PrimitiveType::QuadStrip,
                          PrimitiveType::Polygon}) {
    assert(primitive_is_polygonal(type));
    assert(host_raster_state(raster, type).cull_back);
  }
  raster.cull_front = true;  // both faces culled still culls polygons only
  assert(!host_raster_state(raster, PrimitiveType::RectangleList).cull_front);
  assert(host_raster_state(raster, PrimitiveType::TriangleList).cull_front);
}

// The tracker keeps its decoded snapshot between draws and decodes again
// only what register writes changed. After any sequence of writes - render
// target, raster and copy registers, fetch constants, float constants - the
// snapshot equals one decoded from scratch by a tracker given the same
// writes.
void test_snapshot_matches_a_fresh_decode_after_any_writes() {
  using namespace xenon::gpu;
  ResourceStateTracker incremental;
  std::vector<ir::RegisterWrite> writes;
  std::uint64_t seed = 0x9E3779B97F4A7C15ull;
  const auto next = [&] {
    seed ^= seed << 13;
    seed ^= seed >> 7;
    seed ^= seed << 17;
    return seed;
  };
  // Register ranges a draw's state comes from, and the float constants.
  const std::array<std::pair<std::uint32_t, std::uint32_t>, 5> ranges{{
      {0x2000u, 0x2400u},
      {ResourceStateTracker::kFetchConstantBase,
       ResourceStateTracker::kFetchConstantBase + ResourceStateTracker::kFetchConstantDwords},
      {0x4000u, 0x4800u},
      {0x4900u, 0x4928u},
      {0x2100u, 0x2110u},
  }};
  ir::DrawPacket draw{};
  draw.primitive_type = PrimitiveType::TriangleList;
  for (int round = 0; round < 400; ++round) {
    const auto count = 1u + next() % 12u;
    for (std::uint32_t i = 0; i < count; ++i) {
      const auto& range = ranges[next() % ranges.size()];
      const auto index = range.first + static_cast<std::uint32_t>(next() % (range.second - range.first));
      // Fetch constants with valid type bits often enough to decode.
      auto value = static_cast<std::uint32_t>(next());
      if (index >= ResourceStateTracker::kFetchConstantBase && (next() & 1u)) value |= 3u;
      const ir::RegisterWrite write{index, value};
      incremental.apply(write);
      writes.push_back(write);
    }
    if (next() % 3u) continue;  // not every round of writes is followed by a draw
    ResourceStateTracker fresh;
    for (const auto& write : writes) fresh.apply(write);
    const auto cached = incremental.snapshot();
    const auto decoded = fresh.snapshot();
    assert(cached.generation == decoded.generation);
    assert(cached.pipeline_hash(draw) == decoded.pipeline_hash(draw));
    assert(cached.edram_mode == decoded.edram_mode);
    assert(cached.raster.scissor_left == decoded.raster.scissor_left &&
           cached.raster.scissor_right == decoded.raster.scissor_right &&
           cached.raster.scissor_top == decoded.raster.scissor_top &&
           cached.raster.scissor_bottom == decoded.raster.scissor_bottom);
    assert(cached.depth_target.base_tile == decoded.depth_target.base_tile &&
           cached.depth_target.format == decoded.depth_target.format);
    assert(cached.copy.destination_base == decoded.copy.destination_base);
    for (unsigned slot = 0; slot < 32; ++slot) {
      assert(cached.textures[slot].has_value() == decoded.textures[slot].has_value());
      if (cached.textures[slot])
        assert(cached.textures[slot]->hash() == decoded.textures[slot]->hash());
      for (unsigned select = 0; select < 3; ++select) {
        const auto& a = cached.vertex_buffers[slot][select];
        const auto& b = decoded.vertex_buffers[slot][select];
        assert(a.has_value() == b.has_value());
        if (a)
          assert(a->physical_address == b->physical_address && a->endian == b->endian &&
                 a->size_dwords == b->size_dwords);
      }
    }
  }
}

// Regression: PsParamGen (SQ_PROGRAM_CNTL.PARAM_GEN, SQ_CONTEXT_MISC
// PARAM_GEN_POS) selects a different pixel shader, but the pipeline key did
// not see it, so a draw with it on and one with it off - or at another
// interpolator - shared one pipeline and one of them ran the wrong shader.
void test_pipeline_key_follows_param_gen() {
  using namespace xenon::gpu;
  ResourceStateTracker tracker;
  ir::DrawPacket draw{};
  draw.vertex_shader = {true, 1, 0};
  draw.pixel_shader = {true, 2, 0};
  draw.primitive_type = PrimitiveType::TriangleList;
  const auto key = [&](std::uint32_t program_control, std::uint32_t context_misc) {
    tracker.apply({0x2180, program_control});
    tracker.apply({0x2181, context_misc});
    return tracker.snapshot().native_pipeline_key(draw);
  };
  constexpr std::uint32_t param_gen = 1u << 18;
  const auto off = key(0u, 3u << 8);
  const auto at_3 = key(param_gen, 3u << 8);
  const auto at_5 = key(param_gen, 5u << 8);
  assert(!(at_3 == off));
  assert(!(at_5 == off));
  assert(!(at_5 == at_3));
  // A position past the 16 interpolators replaces none: the shader as loaded.
  assert(key(param_gen, 16u << 8) == off);
  // PARAM_GEN_POS means nothing while PARAM_GEN is off.
  assert(key(0u, 5u << 8) == off);
}

// Which draws bind their depth target (F1, G2): a depth target on the EDRAM
// base of a color target the draw writes is dropped (AC6's clears put color
// 0 and D24S8 depth both at tile 0, and binding both moved the color tiles
// into the depth image); a multipass vertex shader binds none; and so does a
// draw outside ColorDepth/DepthOnly, or with no pitch or scissor to size it.
void test_depth_target_binding() {
  using namespace xenon::gpu;
  DrawResourceState state{};
  state.edram_mode = EdramMode::ColorDepth;
  state.raster.surface_pitch = 640;
  state.raster.scissor_bottom = 360;
  state.color_targets[0].enabled = true;
  state.color_targets[0].write_mask = 0xF;
  state.color_targets[0].base_tile = 0;
  state.depth_target.base_tile = 720;
  state.depth_target.test_enabled = true;
  state.depth_target.write_enabled = true;
  const auto plan = plan_color_targets(state, 0b0001u);
  assert(plan.enabled[0]);
  assert(depth_target_bound(state, plan));

  // Depth on color 0's base: color is bound, depth is not.
  state.depth_target.base_tile = 0;
  assert(!depth_target_bound(state, plan));
  // A color target the shader does not export does not take the base.
  assert(depth_target_bound(state, plan_color_targets(state, 0u)));
  // Any bound MRT slot on the depth base takes it, not only slot 0.
  state.color_targets[0].base_tile = 300;
  state.color_targets[1] = state.color_targets[0];
  state.color_targets[1].base_tile = 0;
  const auto mrt = plan_color_targets(state, 0b0011u);
  assert(mrt.enabled[0] && mrt.enabled[1]);
  assert(!depth_target_bound(state, mrt));
  state.color_targets[1] = {};
  state.color_targets[0].base_tile = 0;
  state.depth_target.base_tile = 720;

  // A multipass vertex shader only exports to memory.
  state.program.vertex_export_mode = 7;
  assert(!depth_target_bound(state, ColorTargetPlan{}));
  state.program.vertex_export_mode = 0;

  // Depth-only passes bind depth; modes that write no surface do not.
  state.edram_mode = EdramMode::DepthOnly;
  assert(depth_target_bound(state, plan_color_targets(state, 0b0001u)));
  for (const auto mode : {EdramMode::NoOperation, EdramMode::Copy}) {
    state.edram_mode = mode;
    assert(!depth_target_bound(state, plan_color_targets(state, 0b0001u)));
  }
  state.edram_mode = EdramMode::ColorDepth;

  // No surface extent to size it.
  state.raster.surface_pitch = 0;
  assert(!depth_target_bound(state, plan));
  state.raster.surface_pitch = 640;
  state.raster.scissor_bottom = 0;
  assert(!depth_target_bound(state, plan));
  state.raster.scissor_bottom = 360;

  // Nothing tested or written: no depth target; stencil alone is enough.
  state.depth_target.test_enabled = false;
  state.depth_target.write_enabled = false;
  assert(!depth_target_bound(state, plan));
  state.depth_target.stencil_enabled = true;
  assert(depth_target_bound(state, plan));
}

// The host pipeline key (G1, G2, G3): two draws whose register state hashes
// the same (native_pipeline_key does not see edram_mode, pitch or scissor)
// still get different pipelines when one binds a depth target and the other
// does not, or when they run different pixel shader variants; and no two
// different input sets cancel out, as XORing formats and constants into
// shared bit positions could.
void test_host_pipeline_key_separates_its_inputs() {
  using namespace xenon::gpu;
  // The memexport scenario of G2: a draw with no color target and depth
  // testing on, once in DepthOnly (depth bound) and once with no EDRAM mode.
  DrawResourceState state{};
  state.edram_mode = EdramMode::DepthOnly;
  state.raster.surface_pitch = 640;
  state.raster.scissor_bottom = 360;
  state.depth_target.test_enabled = true;
  ir::DrawPacket draw{};
  draw.vertex_shader = {true, 1, 0};
  draw.pixel_shader = {true, 2, 0};
  auto unbound = state;
  unbound.edram_mode = EdramMode::NoOperation;
  assert(state.pipeline_hash(draw) == unbound.pipeline_hash(draw));
  HostPipelineInputs with_depth{};
  with_depth.memexport_writable = true;
  with_depth.depth_bound = depth_target_bound(state, ColorTargetPlan{});
  with_depth.depth_format = 45;  // DXGI_FORMAT_D24_UNORM_S8_UINT
  HostPipelineInputs without_depth = with_depth;
  without_depth.depth_bound = depth_target_bound(unbound, ColorTargetPlan{});
  without_depth.depth_format = 0;
  assert(with_depth.depth_bound && !without_depth.depth_bound);
  assert(host_pipeline_key(state.pipeline_hash(draw), with_depth) !=
         host_pipeline_key(unbound.pipeline_hash(draw), without_depth));
  // The depth format counts only when a depth target is bound.
  auto other_format = with_depth;
  other_format.depth_format = 40;  // DXGI_FORMAT_D32_FLOAT
  assert(host_pipeline_key(1u, other_format) != host_pipeline_key(1u, with_depth));
  auto stale_format = without_depth;
  stale_format.depth_format = 45;
  assert(host_pipeline_key(1u, stale_format) == host_pipeline_key(1u, without_depth));

  // Every combination below is a different pipeline, so every key differs.
  std::vector<std::uint64_t> keys;
  for (std::uint8_t topology = 0; topology < 3; ++topology)
    for (std::uint8_t colors = 0; colors < 3; ++colors)
      for (const std::uint64_t slot_format : {28ull, 87ull})
        for (const bool depth : {false, true})
          for (const std::uint64_t variant : {0ull, 0x5041524D47454E00ull ^ (3ull << 40),
                                              0x5041524D47454E00ull ^ (5ull << 40)})
            for (const bool memexport : {false, true}) {
              if (!colors && slot_format != 28ull) continue;  // no slot to vary
              HostPipelineInputs inputs{};
              inputs.topology = topology;
              inputs.color_count = colors;
              // The last bound slot takes the varied format, the others 28.
              for (int slot = 0; slot < colors; ++slot)
                inputs.color_formats[static_cast<std::size_t>(slot)] =
                    slot + 1 == colors ? slot_format : 28ull;
              inputs.depth_bound = depth;
              inputs.depth_format = 45;
              inputs.pixel_variant = variant != 0;
              inputs.pixel_variant_key = variant;
              inputs.memexport_writable = memexport;
              keys.push_back(host_pipeline_key(0x1234u, inputs));
            }
  for (const bool expansion : {false, true})
    for (const bool sprites : {false, true}) {
      if (!expansion && !sprites) continue;
      HostPipelineInputs inputs{};
      inputs.rectangle_expansion = expansion;
      inputs.point_sprites = sprites;
      keys.push_back(host_pipeline_key(0x1234u, inputs));
    }
  // A color slot beyond the count is not part of the pipeline.
  HostPipelineInputs one_color{};
  one_color.color_count = 1;
  one_color.color_formats = {28u, 87u, 87u, 87u};
  auto one_color_clean = one_color;
  one_color_clean.color_formats = {28u, 0u, 0u, 0u};
  assert(host_pipeline_key(0x1234u, one_color) == host_pipeline_key(0x1234u, one_color_clean));
  std::sort(keys.begin(), keys.end());
  assert(std::adjacent_find(keys.begin(), keys.end()) == keys.end());
  // The register state is part of the key.
  assert(host_pipeline_key(1u, HostPipelineInputs{}) != host_pipeline_key(2u, HostPipelineInputs{}));
}

int main() {
  test_snapshot_matches_a_fresh_decode_after_any_writes();
  test_rectangle_lists_are_never_face_culled();
  test_window_scissor_bounds_the_drawable_rectangle();
  test_guest_memory_coherency_ranges();
  test_memexport_stream_planning();
  test_memexport_dynamic_and_invalid_streams_stay_explicit();
  test_texture_descriptor();
  test_texture_filter_overrides_apply_to_the_sampler();
  test_vertex_and_render_state();
  test_constant_buffer_abi();
  test_constant_buffer_carries_vertex_index_offset_and_clamp();
  test_viewport_transform_follows_vte_enables();
  test_copy_resolve_state();
  test_color_target_plan();
  test_color_target_plan_follows_shader_exports();
  test_host_depth_transform();
  test_clip_control_is_decoded();
  test_host_polygon_mode();
  test_preferred_polygon_offset();
  test_depth_control_without_effect_is_disabled();
  test_pipeline_key_follows_param_gen();
  test_depth_target_binding();
  test_host_pipeline_key_separates_its_inputs();
  std::cout << "xenon_resource_ir_tests: ok\n";
}

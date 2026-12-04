#include "xenon/gpu/resource_ir.hpp"

#include "xenon/gpu/perf_stats.hpp"
#include "xenon/gpu/sampler_address.hpp"
#include "xenon/gpu/texture.hpp"
#include "xenon/memory/types.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace xenon::gpu {
namespace {

std::uint32_t bits(std::uint32_t value, unsigned first, unsigned count) noexcept {
  return (value >> first) & ((std::uint32_t{1} << count) - 1u);
}

std::int32_t signed_bits(std::uint32_t value, unsigned first,
                         unsigned count) noexcept {
  const auto raw = bits(value, first, count);
  const auto sign = std::uint32_t{1} << (count - 1u);
  return static_cast<std::int32_t>((raw ^ sign) - sign);
}

// The viewport transform as PA_CL_VTE_CNTL (0x2206) enables it: a scale or
// offset whose enable bit is clear is the identity (scale 1, offset 0).
// Direct3D's pre-transformed draws - its Clear among them - turn the X/Y
// transform off and give vertices in render-target pixels.
ViewportState effective_viewport(const std::uint32_t* registers) noexcept {
  const auto vte = registers[0x2206];
  const auto pick = [&](unsigned bit, std::uint32_t index, float identity) {
    return bits(vte, bit, 1) ? std::bit_cast<float>(registers[index]) : identity;
  };
  ViewportState viewport{};
  viewport.x_scale = pick(0, 0x210F, 1.0f);
  viewport.x_offset = pick(1, 0x2110, 0.0f);
  viewport.y_scale = pick(2, 0x2111, 1.0f);
  viewport.y_offset = pick(3, 0x2112, 0.0f);
  viewport.z_scale = pick(4, 0x2113, 1.0f);
  viewport.z_offset = pick(5, 0x2114, 0.0f);
  return viewport;
}

std::uint64_t hash_value(std::uint64_t hash, std::uint64_t value) noexcept {
  for (unsigned i = 0; i < 8; ++i) {
    hash ^= static_cast<std::uint8_t>(value >> (i * 8u));
    hash *= 1099511628211ull;
  }
  return hash;
}

// Memory export accepts the Xenos color/resolve format subset, not every
// texture format encoding. Keep unknown/reserved encodings explicit rather
// than silently treating a byte-addressable texture format as exportable.
bool is_memexport_color_format(std::uint8_t format) noexcept {
  switch (format) {
    case 2:
    case 3:
    case 4:
    case 5:
    case 6:
    case 7:
    case 8:
    case 9:
    case 10:
    case 14:
    case 15:
    case 16:
    case 17:
    case 24:
    case 25:
    case 26:
    case 30:
    case 31:
    case 32:
    case 36:
    case 37:
    case 38:
    case 50:
    case 54:
    case 55:
    case 56:
      return true;
    default:
      return false;
  }
}

bool is_memexport_number_format(std::uint8_t format) noexcept {
  // unsigned/signed repeating fraction, unsigned/signed integer, float.
  return format <= 3u || format == 7u;
}

}  // namespace

std::uint64_t VertexBufferDescriptor::hash() const noexcept {
  auto hash = hash_value(14695981039346656037ull, physical_address);
  hash = hash_value(hash, size_dwords);
  hash = hash_value(hash, static_cast<std::uint64_t>(endian));
  return hash_value(hash, valid);
}

std::uint64_t TextureDescriptor::hash() const noexcept {
  auto hash = hash_value(14695981039346656037ull, base_address);
  hash = hash_value(hash, mip_address);
  hash = hash_value(hash, width);
  hash = hash_value(hash, height);
  hash = hash_value(hash, depth);
  hash = hash_value(hash, pitch);
  hash = hash_value(hash, format);
  hash = hash_value(hash, static_cast<std::uint64_t>(endian));
  hash = hash_value(hash, static_cast<std::uint64_t>(dimension));
  hash = hash_value(hash, mip_min_level);
  hash = hash_value(hash, mip_max_level);
  hash = hash_value(hash, swizzle);
  for (auto value : signs) hash = hash_value(hash, value);
  for (auto value : clamps) hash = hash_value(hash, value);
  hash = hash_value(hash, mag_filter);
  hash = hash_value(hash, min_filter);
  hash = hash_value(hash, mip_filter);
  hash = hash_value(hash, aniso_filter);
  hash = hash_value(hash, border_color);
  hash = hash_value(hash, static_cast<std::uint16_t>(lod_bias));
  hash = hash_value(hash, static_cast<std::uint8_t>(exp_adjust));
  hash = hash_value(hash, stacked);
  hash = hash_value(hash, tiled);
  hash = hash_value(hash, packed_mips);
  return hash_value(hash, valid);
}

NativePipelineKey DrawResourceState::native_pipeline_key(
    const ir::DrawPacket& draw) const noexcept {
  std::uint64_t hash = 14695981039346656037ull;
  hash = hash_value(hash, draw.vertex_shader.hash);
  hash = hash_value(hash, draw.pixel_shader.hash);
  for (const auto& target : color_targets) {
    hash = hash_value(hash, target.enabled);
    if (!target.enabled) continue;
    hash = hash_value(hash, target.format);
    hash = hash_value(hash, target.write_mask);
    hash = hash_value(hash, target.blend.enabled);
    if (target.blend.enabled) {
      hash = hash_value(hash, static_cast<std::uint64_t>(target.blend.color_source));
      hash = hash_value(hash, static_cast<std::uint64_t>(target.blend.color_destination));
      hash = hash_value(hash, static_cast<std::uint64_t>(target.blend.color_operation));
      hash = hash_value(hash, static_cast<std::uint64_t>(target.blend.alpha_source));
      hash = hash_value(hash, static_cast<std::uint64_t>(target.blend.alpha_destination));
      hash = hash_value(hash, static_cast<std::uint64_t>(target.blend.alpha_operation));
    }
  }
  const bool depth_active = depth_target.test_enabled ||
                            depth_target.write_enabled ||
                            depth_target.stencil_enabled;
  hash = hash_value(hash, depth_active);
  if (depth_active) hash = hash_value(hash, depth_target.format);
  hash = hash_value(hash, depth_target.test_enabled);
  hash = hash_value(hash, depth_target.write_enabled);
  if (depth_target.test_enabled)
    hash = hash_value(hash, static_cast<std::uint64_t>(depth_target.function));
  hash = hash_value(hash, depth_target.stencil_enabled);
  const auto hash_stencil = [&](const StencilFaceState& stencil) {
    hash = hash_value(hash, static_cast<std::uint64_t>(stencil.function));
    hash = hash_value(hash, static_cast<std::uint64_t>(stencil.fail));
    hash = hash_value(hash, static_cast<std::uint64_t>(stencil.depth_pass));
    hash = hash_value(hash, static_cast<std::uint64_t>(stencil.depth_fail));
  };
  if (depth_target.stencil_enabled) {
    hash = hash_value(hash, depth_target.backface_stencil_enabled);
    // D3D12 stencil masks are PSO state. References are dynamic on both native
    // APIs and deliberately excluded.
    hash = hash_value(hash, depth_target.stencil_read_mask);
    hash = hash_value(hash, depth_target.stencil_write_mask);
    hash_stencil(depth_target.stencil_front);
    if (depth_target.backface_stencil_enabled) {
      hash = hash_value(hash, depth_target.stencil_back_read_mask);
      hash = hash_value(hash, depth_target.stencil_back_write_mask);
      hash_stencil(depth_target.stencil_back);
    }
  }
  hash = hash_value(hash, raster.msaa_samples_log2);
  hash = hash_value(hash, raster.clip_disabled);
  hash = hash_value(hash, program.multipass());
  // PsParamGen (SQ_PROGRAM_CNTL.PARAM_GEN, SQ_CONTEXT_MISC.PARAM_GEN_POS)
  // selects a different pixel shader: the interpolator it replaces, or none.
  hash = hash_value(hash, program.param_gen_interpolator());
  hash = hash_value(hash, raster.cull_front);
  hash = hash_value(hash, raster.cull_back);
  hash = hash_value(hash, raster.front_face_clockwise);
  hash = hash_value(hash, raster.multisample_enabled);
  hash = hash_value(hash, raster.polygon_mode);
  hash = hash_value(hash, raster.front_polygon_type);
  hash = hash_value(hash, raster.back_polygon_type);
  hash = hash_value(hash, raster.polygon_offset_front_enabled);
  hash = hash_value(hash, raster.polygon_offset_back_enabled);
  hash = hash_value(hash, raster.polygon_offset_parallel_enabled);
  if (raster.polygon_offset_front_enabled ||
      raster.polygon_offset_parallel_enabled) {
    hash = hash_value(hash, std::bit_cast<std::uint32_t>(raster.polygon_offset_front_scale));
    hash = hash_value(hash, std::bit_cast<std::uint32_t>(raster.polygon_offset_front_offset));
  }
  if (raster.polygon_offset_back_enabled) {
    hash = hash_value(hash, std::bit_cast<std::uint32_t>(raster.polygon_offset_back_scale));
    hash = hash_value(hash, std::bit_cast<std::uint32_t>(raster.polygon_offset_back_offset));
  }
  return {hash};
}

ColorTargetPlan plan_color_targets(const DrawResourceState& state,
                                   std::uint8_t shader_color_outputs) noexcept {
  ColorTargetPlan plan{};
  if (state.edram_mode != EdramMode::ColorDepth) return plan;

  int highest_enabled = -1;
  for (std::size_t i = 0; i < state.color_targets.size(); ++i) {
    bool enabled = state.color_targets[i].enabled && ((shader_color_outputs >> i) & 1u) != 0;
    for (std::size_t lower = 0; enabled && lower < i; ++lower)
      if (plan.enabled[lower] &&
          state.color_targets[lower].base_tile == state.color_targets[i].base_tile)
        enabled = false;
    plan.enabled[i] = enabled;
    if (enabled) {
      plan.enabled_mask |= static_cast<std::uint8_t>(1u << i);
      highest_enabled = static_cast<int>(i);
    }
  }
  if (highest_enabled < 0) return plan;

  plan.attachment_count = static_cast<std::uint8_t>(highest_enabled + 1);
  for (std::uint8_t i = 0; i < plan.attachment_count; ++i) {
    if (!plan.enabled[i]) {
      plan.contiguous = false;
      break;
    }
  }
  return plan;
}

bool depth_target_bound(const DrawResourceState& state,
                        const ColorTargetPlan& color_plan) noexcept {
  if (state.program.multipass()) return false;
  if (state.edram_mode != EdramMode::ColorDepth && state.edram_mode != EdramMode::DepthOnly)
    return false;
  if (!state.raster.surface_pitch || state.raster.scissor_bottom <= 0) return false;
  const auto& depth = state.depth_target;
  if (!depth.test_enabled && !depth.write_enabled && !depth.stencil_enabled) return false;
  const auto slots = (std::min)(std::size_t{color_plan.attachment_count}, state.color_targets.size());
  for (std::size_t slot = 0; slot < slots; ++slot)
    if (color_plan.enabled[slot] && state.color_targets[slot].base_tile == depth.base_tile)
      return false;
  return true;
}

std::uint64_t host_pipeline_key(std::uint64_t state_hash,
                                const HostPipelineInputs& inputs) noexcept {
  auto hash = hash_value(state_hash, inputs.topology);
  hash = hash_value(hash, inputs.rectangle_expansion);
  hash = hash_value(hash, inputs.point_sprites);
  hash = hash_value(hash, inputs.color_count);
  const auto colors = (std::min)(std::size_t{inputs.color_count}, inputs.color_formats.size());
  for (std::size_t slot = 0; slot < colors; ++slot)
    hash = hash_value(hash, inputs.color_formats[slot]);
  hash = hash_value(hash, inputs.depth_bound);
  if (inputs.depth_bound) hash = hash_value(hash, inputs.depth_format);
  hash = hash_value(hash, inputs.pixel_variant);
  if (inputs.pixel_variant) hash = hash_value(hash, inputs.pixel_variant_key);
  return hash_value(hash, inputs.memexport_writable);
}

HostDepthTransform host_depth_transform(const RasterState& raster,
                                        bool pixel_shader_writes_depth) noexcept {
  HostDepthTransform transform{};
  const auto& viewport = raster.viewport;
  if (raster.clip_disabled) {
    // Nothing is clipped: the whole Z transform runs in the vertex shader and
    // depth is only clamped to 0...1.
    transform.ndc_scale = viewport.z_scale;
    transform.ndc_offset = viewport.z_offset;
    return transform;
  }
  float offset = viewport.z_offset;
  float scale = viewport.z_scale;
  if (!raster.dx_clip_space) {
    // -W...W becomes 0...W; the guest's scale and offset map -W...W, so the
    // host range starts a scale lower and spans twice the scale.
    offset = viewport.z_offset - viewport.z_scale;
    scale = viewport.z_scale * 2.0f;
    transform.ndc_scale = 0.5f;
    transform.ndc_offset = 0.5f;
  }
  if (pixel_shader_writes_depth) return transform;
  const auto saturate = [](float value) {
    return value > 0.0f ? (value < 1.0f ? value : 1.0f) : 0.0f;  // NaN -> 0
  };
  transform.z_min = saturate(offset);
  transform.z_max = saturate(offset + scale);
  if (transform.z_min > transform.z_max) {
    std::swap(transform.z_min, transform.z_max);
    transform.ndc_scale = -transform.ndc_scale;
    transform.ndc_offset = 1.0f - transform.ndc_offset;
  }
  return transform;
}

std::uint8_t shader_color_output_mask(const ShaderReflection& reflection) noexcept {
  std::uint8_t mask = 0;
  for (const auto index : reflection.exports)
    if (index <= 3u) mask = static_cast<std::uint8_t>(mask | (1u << index));
  return mask;
}

bool primitive_is_polygonal(PrimitiveType type) noexcept {
  switch (type) {
    case PrimitiveType::TriangleList:
    case PrimitiveType::TriangleFan:
    case PrimitiveType::TriangleStrip:
    case PrimitiveType::TriangleWithWFlags:
    case PrimitiveType::QuadList:
    case PrimitiveType::QuadStrip:
    case PrimitiveType::Polygon:
      return true;
    default:
      return false;
  }
}

RasterState host_raster_state(const RasterState& raster, PrimitiveType type) noexcept {
  RasterState host = raster;
  if (!primitive_is_polygonal(type)) {
    host.cull_front = false;
    host.cull_back = false;
  }
  return host;
}

HostPolygonMode host_polygon_mode(const RasterState& raster) noexcept {
  // Xenos polygon mode 1 is the actual dual-mode enable. Values 0, 2 and 3
  // render normal filled triangles; at least one retail title is known to use
  // the otherwise-reserved value 2 with triangle polygon types.
  if (raster.polygon_mode != 1u) return HostPolygonMode::Fill;

  // PolygonType encoding: points=0, lines=1, triangles=2. Host APIs expose a
  // single polygon mode, so among visible faces choose the least filled mode.
  std::uint8_t polygon_type = 2u;
  if (!raster.cull_front)
    polygon_type = std::min<std::uint8_t>(polygon_type,
                                          raster.front_polygon_type);
  if (!raster.cull_back)
    polygon_type = std::min<std::uint8_t>(polygon_type,
                                          raster.back_polygon_type);
  switch (polygon_type) {
    case 0: return HostPolygonMode::Point;
    case 1: return HostPolygonMode::Line;
    default: return HostPolygonMode::Fill;
  }
}

PolygonOffsetState preferred_polygon_offset(
    const RasterState& raster, HostPrimitiveTopology topology) noexcept {
  if (topology != HostPrimitiveTopology::TriangleList) {
    return {raster.polygon_offset_front_scale,
            raster.polygon_offset_front_offset,
            raster.polygon_offset_parallel_enabled};
  }
  if (raster.polygon_offset_front_enabled && !raster.cull_front) {
    return {raster.polygon_offset_front_scale,
            raster.polygon_offset_front_offset, true};
  }
  if (raster.polygon_offset_back_enabled && !raster.cull_back) {
    return {raster.polygon_offset_back_scale,
            raster.polygon_offset_back_offset, true};
  }
  return {};
}

float scaled_polygon_offset_constant(
    float offset, DepthRenderTargetFormat format) noexcept {
  constexpr float kUnorm24Factor = 16777215.0f;
  constexpr float kFloat24Factor = 16777216.0f;
  return offset * (format == DepthRenderTargetFormat::D24FS8
                       ? kFloat24Factor
                       : kUnorm24Factor);
}

std::int32_t integer_polygon_offset(
    float offset, DepthRenderTargetFormat format) noexcept {
  if (!std::isfinite(offset) || offset == 0.0f) return 0;
  const bool float24 = format == DepthRenderTargetFormat::D24FS8;
  const float magnitude = std::ceil(
      std::abs(offset) * (float24 ? 2097152.0f : 16777215.0f));
  double integer_magnitude = float24 ? static_cast<double>(magnitude) * 8.0
                                     : static_cast<double>(magnitude);
  integer_magnitude = std::min(
      integer_magnitude,
      static_cast<double>(std::numeric_limits<std::int32_t>::max()));
  const auto result = static_cast<std::int32_t>(integer_magnitude);
  return offset < 0.0f ? -result : result;
}

CopySampleSelect sanitize_copy_sample_select(
    CopySampleSelect selection, MsaaSamples samples, bool depth) noexcept {
  auto value = static_cast<std::uint8_t>(selection);
  if (samples == MsaaSamples::X4) {
    value = std::min<std::uint8_t>(
        value, static_cast<std::uint8_t>(CopySampleSelect::Samples0123));
    if (depth) {
      if (value == static_cast<std::uint8_t>(CopySampleSelect::Samples01) ||
          value == static_cast<std::uint8_t>(CopySampleSelect::Samples0123)) {
        value = static_cast<std::uint8_t>(CopySampleSelect::Sample0);
      } else if (value ==
                 static_cast<std::uint8_t>(CopySampleSelect::Samples23)) {
        value = static_cast<std::uint8_t>(CopySampleSelect::Sample2);
      }
    }
  } else if (samples == MsaaSamples::X2) {
    if (value == static_cast<std::uint8_t>(CopySampleSelect::Sample2))
      value = static_cast<std::uint8_t>(CopySampleSelect::Sample0);
    else if (value == static_cast<std::uint8_t>(CopySampleSelect::Sample3))
      value = static_cast<std::uint8_t>(CopySampleSelect::Sample1);
    else if (value > static_cast<std::uint8_t>(CopySampleSelect::Samples01))
      value = static_cast<std::uint8_t>(CopySampleSelect::Samples01);
    if (depth && value ==
                     static_cast<std::uint8_t>(CopySampleSelect::Samples01)) {
      value = static_cast<std::uint8_t>(CopySampleSelect::Sample0);
    }
  } else {
    value = static_cast<std::uint8_t>(CopySampleSelect::Sample0);
  }
  return static_cast<CopySampleSelect>(value);
}

bool is_full_color_resolve(CopySampleSelect selection,
                           MsaaSamples samples) noexcept {
  selection = sanitize_copy_sample_select(selection, samples, false);
  switch (samples) {
    case MsaaSamples::X1:
      return selection == CopySampleSelect::Sample0;
    case MsaaSamples::X2:
      return selection == CopySampleSelect::Samples01;
    case MsaaSamples::X4:
      return selection == CopySampleSelect::Samples0123;
  }
  return false;
}

ResolvePlan plan_resolve(const DrawResourceState& state,
                         std::span<const std::byte> physical_memory,
                         std::uint32_t physical_base) {
  ResolvePlan result{};
  result.copy = state.copy;
  result.depth = state.copy.copies_depth();
  result.source_color_slot = result.depth ? 0 : state.copy.source_select;
  const auto sample_log2 = state.raster.msaa_samples_log2;
  if (sample_log2 > static_cast<std::uint8_t>(MsaaSamples::X4)) {
    result.error = "invalid Xenos resolve MSAA mode";
    return result;
  }
  result.samples = static_cast<MsaaSamples>(sample_log2);
  if (!result.depth && result.source_color_slot >= 4) {
    result.error = "invalid Xenos resolve color source";
    return result;
  }
  result.rectangle =
      decode_resolve_rectangle(state, physical_memory, physical_base);
  if (!result.rectangle.valid) {
    result.error = "invalid Xenos resolve rectangle";
    return result;
  }
  const auto selection = sanitize_copy_sample_select(
      state.copy.sample_select, result.samples, result.depth);
  result.copy.sample_select = selection;
  switch (selection) {
    case CopySampleSelect::Sample0: result.guest_sample_mask = 0x1; break;
    case CopySampleSelect::Sample1: result.guest_sample_mask = 0x2; break;
    case CopySampleSelect::Sample2: result.guest_sample_mask = 0x4; break;
    case CopySampleSelect::Sample3: result.guest_sample_mask = 0x8; break;
    case CopySampleSelect::Samples01: result.guest_sample_mask = 0x3; break;
    case CopySampleSelect::Samples23: result.guest_sample_mask = 0xC; break;
    case CopySampleSelect::Samples0123: result.guest_sample_mask = 0xF; break;
  }
  const auto physical_count = 1u << sample_log2;
  result.guest_sample_mask &= static_cast<std::uint8_t>((1u << physical_count) - 1u);
  for (std::uint8_t guest = 0; guest < physical_count; ++guest) {
    if (!(result.guest_sample_mask & (1u << guest))) continue;
    const auto mapped = map_guest_sample_to_host(result.samples, guest);
    if (!mapped) {
      result.error = "Xenos resolve sample has no native mapping";
      return result;
    }
    result.host_sample_for_guest[guest] =
        static_cast<std::uint8_t>(mapped->sample);
    ++result.selected_sample_count;
  }
  // Keep all multi-sample resolves on the explicit selected-sample path.
  // Native API resolves may round half-way channel values differently across
  // D3D12 and Vulkan drivers, while Xenon-visible resolve bytes must be
  // deterministic.
  // Backends use the shared host-format codec for all multi-sample averaging.
  // Keeping this false prevents either native API from applying
  // implementation-defined resolve rounding.
  result.native_color_average = false;
  result.valid = result.selected_sample_count != 0;
  if (!result.valid) result.error = "Xenos resolve selected no samples";
  return result;
}

std::int32_t float_to_d3d_fixed_16_8(float value) noexcept {
  if (std::isnan(value)) return 0;
  constexpr std::int32_t kMinimum = -(1 << 23);
  constexpr std::int32_t kMaximum = (1 << 23) - 1;
  if (value <= -32768.0f) return kMinimum;
  if (value >= 32768.0f) return kMaximum;

  // Multiplication by a power of two is exact for finite binary32 values in
  // this range. Resolve halfway cases explicitly so behavior is independent
  // of the host floating-point environment's current rounding mode.
  const double scaled = static_cast<double>(value) * 256.0;
  const double lower = std::floor(scaled);
  const double fraction = scaled - lower;
  double rounded = lower;
  if (fraction > 0.5 ||
      (fraction == 0.5 &&
       (static_cast<std::int64_t>(lower) & std::int64_t{1}))) {
    rounded = lower + 1.0;
  }
  return static_cast<std::int32_t>(std::clamp(
      rounded, static_cast<double>(kMinimum), static_cast<double>(kMaximum)));
}

ResolveRectangle decode_resolve_rectangle(
    const DrawResourceState& state,
    std::span<const std::byte> physical_memory,
    std::uint32_t physical_base) noexcept {
  ResolveRectangle result{};
  if (state.edram_mode != EdramMode::Copy ||
      (state.copy.command != CopyCommand::Raw &&
       state.copy.command != CopyCommand::Convert)) {
    return result;
  }
  const auto& fetch = state.vertex_buffers[0][0];
  constexpr auto kVertexBytes = 6u * sizeof(std::uint32_t);
  if (!fetch || !fetch->valid || fetch->size_dwords != 6 ||
      fetch->physical_address < physical_base ||
      std::uint64_t(fetch->physical_address) + kVertexBytes >
          std::uint64_t{physical_base} + physical_memory.size()) {
    return result;
  }

  const auto fetch_offset = fetch->physical_address - physical_base;
  std::array<std::int32_t, 6> vertices{};
  for (std::size_t i = 0; i < vertices.size(); ++i) {
    std::uint32_t word{};
    std::memcpy(&word, physical_memory.data() + fetch_offset +
                           i * sizeof(word), sizeof(word));
    const float value = std::bit_cast<float>(gpu_swap(word, fetch->endian)) +
                        (state.raster.d3d_pixel_center ? 0.5f : 0.0f);
    vertices[i] = float_to_d3d_fixed_16_8(value);
  }
  const auto to_pixel = [](std::int32_t fixed) {
    return static_cast<std::int32_t>(
        std::floor(static_cast<double>(fixed + 127) / 256.0));
  };
  auto x0 = to_pixel(std::min({vertices[0], vertices[2], vertices[4]}));
  auto y0 = to_pixel(std::min({vertices[1], vertices[3], vertices[5]}));
  auto x1 = to_pixel(std::max({vertices[0], vertices[2], vertices[4]}));
  auto y1 = to_pixel(std::max({vertices[1], vertices[3], vertices[5]}));
  if (state.raster.vertex_window_offset_enabled) {
    x0 += state.raster.window_offset_x;
    x1 += state.raster.window_offset_x;
    y0 += state.raster.window_offset_y;
    y1 += state.raster.window_offset_y;
  }

  const auto scissor_left = std::max(0, state.raster.scissor_left);
  const auto scissor_top = std::max(0, state.raster.scissor_top);
  const auto scissor_right = std::max(scissor_left, state.raster.scissor_right);
  const auto scissor_bottom = std::max(scissor_top, state.raster.scissor_bottom);
  x0 = std::clamp(x0, scissor_left, scissor_right);
  y0 = std::clamp(y0, scissor_top, scissor_bottom);
  x1 = std::clamp(x1, scissor_left, scissor_right);
  y1 = std::clamp(y1, scissor_top, scissor_bottom);

  constexpr std::int32_t kAlignment = 8;
  constexpr std::int32_t kMaximumExtent = (1 << 14) - kAlignment;
  x0 &= ~(kAlignment - 1);
  y0 &= ~(kAlignment - 1);
  x1 = (x1 + kAlignment - 1) & ~(kAlignment - 1);
  y1 = (y1 + kAlignment - 1) & ~(kAlignment - 1);
  const auto pitch = std::int32_t(state.raster.surface_pitch) &
                     ~(kAlignment - 1);
  x0 = std::min(x0, pitch);
  x1 = std::min(x1, pitch);
  if (y1 - y0 > kMaximumExtent) y1 = y0 + kMaximumExtent;
  result = {x0, y0, x1, y1, true};
  return result;
}

void ResourceStateTracker::reset() noexcept {
  registers_.fill(0);
  generation_ = 0;
  constant_block_generation_.fill(0);
  ++resets_;
  targets_dirty_ = true;
  textures_dirty_ = ~0u;
  vertex_buffers_dirty_.fill(~0u);
}

void ResourceStateTracker::apply(const ir::RegisterWriteRun& run) noexcept {
  for (std::uint32_t i = 0; i < run.count; ++i) apply(run.write(i));
}

void ResourceStateTracker::apply(const ir::RegisterWrite& write) noexcept {
  if (write.index >= registers_.size()) return;
  registers_[write.index] = write.value;
  ++generation_;
  // The constant buffer block the write's packed bytes live in (see
  // write_constant_buffer(): float4[512], uint4[8] bools, uint4[32] loops,
  // uint4[32] fetch constants, then the draw state, which is always rewritten).
  if (write.index >= 0x4000u && write.index < 0x4800u) {
    constant_block_generation_[((write.index - 0x4000u) * 4u) / kConstantBlockBytes] = generation_;
  } else if (write.index >= 0x4900u && write.index < 0x4908u) {
    constant_block_generation_[(8192u + (write.index - 0x4900u) * 4u) / kConstantBlockBytes] =
        generation_;
  } else if (write.index >= 0x4908u && write.index < 0x4928u) {
    constant_block_generation_[(8320u + (write.index - 0x4908u) * 16u) / kConstantBlockBytes] =
        generation_;
  } else if (write.index >= kFetchConstantBase && write.index < kFetchConstantBase + kFetchConstantDwords) {
    if (const auto slot = (write.index - kFetchConstantBase) / 6u; slot < 32u)
      constant_block_generation_[(8832u + slot * 16u) / kConstantBlockBytes] = generation_;
  }
  // What the write changes of snapshot(): a fetch constant dword its texture
  // slot (six dwords each) and vertex fetch (two); the float constants
  // (0x4000-0x47FF) nothing; anything else the target/raster/copy state.
  if (write.index >= kFetchConstantBase &&
      write.index < kFetchConstantBase + kFetchConstantDwords) {
    const auto offset = write.index - kFetchConstantBase;
    if (offset / 6u < 32u) textures_dirty_ |= 1u << (offset / 6u);
    if (const auto fetch = offset / 2u; fetch < 96u)
      vertex_buffers_dirty_[fetch / 32u] |= 1u << (fetch % 32u);
  } else if (write.index < 0x4000u || write.index >= kFetchConstantBase + kFetchConstantDwords) {
    targets_dirty_ = true;
  }
}

std::optional<VertexBufferDescriptor> ResourceStateTracker::vertex_buffer(
    std::uint32_t fetch_constant, std::uint32_t select) const noexcept {
  if (fetch_constant >= 32 || select >= 3) return std::nullopt;
  const auto offset = kFetchConstantBase + fetch_constant * 6u + select * 2u;
  const auto w0 = registers_[offset];
  const auto w1 = registers_[offset + 1u];
  if ((w0 & 3u) != 3u) return std::nullopt;
  VertexBufferDescriptor result{};
  result.physical_address = (w0 >> 2) << 2;
  result.endian = static_cast<Endian>(w1 & 3u);
  result.size_dwords = bits(w1, 2, 24);
  result.valid = result.size_dwords != 0;
  return result.valid ? std::optional{result} : std::nullopt;
}

std::optional<TextureDescriptor> ResourceStateTracker::texture(
    std::uint32_t fetch_constant) const noexcept {
  if (fetch_constant >= 32) return std::nullopt;
  const auto offset = kFetchConstantBase + fetch_constant * 6u;
  return decode_texture_fetch_constant(
      {registers_[offset + 0u], registers_[offset + 1u], registers_[offset + 2u],
       registers_[offset + 3u], registers_[offset + 4u], registers_[offset + 5u]});
}

TextureDescriptor with_filter_override(TextureDescriptor descriptor,
                                       const TextureFilterOverride& filters) noexcept {
  if (filters.mag_filter != kTextureFilterUseFetchConstant)
    descriptor.mag_filter = filters.mag_filter;
  if (filters.min_filter != kTextureFilterUseFetchConstant)
    descriptor.min_filter = filters.min_filter;
  if (filters.mip_filter != kTextureFilterUseFetchConstant)
    descriptor.mip_filter = filters.mip_filter;
  if (filters.aniso_filter != kAnisoFilterUseFetchConstant)
    descriptor.aniso_filter = filters.aniso_filter;
  return descriptor;
}

std::optional<TextureDescriptor> decode_texture_fetch_constant(
    const std::array<std::uint32_t, 6>& words) noexcept {
  const auto [w0, w1, w2, w3, w4, w5] = words;
  if ((w0 & 3u) != 2u) return std::nullopt;

  TextureDescriptor result{};
  result.signs = {static_cast<std::uint8_t>(bits(w0, 2, 2)),
                  static_cast<std::uint8_t>(bits(w0, 4, 2)),
                  static_cast<std::uint8_t>(bits(w0, 6, 2)),
                  static_cast<std::uint8_t>(bits(w0, 8, 2))};
  result.clamps = {static_cast<std::uint8_t>(bits(w0, 10, 3)),
                   static_cast<std::uint8_t>(bits(w0, 13, 3)),
                   static_cast<std::uint8_t>(bits(w0, 16, 3))};
  result.pitch = bits(w0, 22, 9) << 5;
  result.tiled = bits(w0, 31, 1) != 0;
  result.format = static_cast<std::uint8_t>(bits(w1, 0, 6));
  result.endian = static_cast<Endian>(bits(w1, 6, 2));
  result.stacked = bits(w1, 10, 1) != 0;
  result.base_address = bits(w1, 12, 20) << 12;
  result.dimension = static_cast<TextureDimension>(bits(w5, 9, 2));
  switch (result.dimension) {
    case TextureDimension::OneD:
      result.width = bits(w2, 0, 24) + 1u;
      break;
    case TextureDimension::TwoDOrStacked:
    case TextureDimension::Cube:
      result.width = bits(w2, 0, 13) + 1u;
      result.height = bits(w2, 13, 13) + 1u;
      result.depth = bits(w2, 26, 6) + 1u;
      break;
    case TextureDimension::ThreeD:
      result.width = bits(w2, 0, 11) + 1u;
      result.height = bits(w2, 11, 11) + 1u;
      result.depth = bits(w2, 22, 10) + 1u;
      break;
  }
  result.swizzle = static_cast<std::uint16_t>(bits(w3, 1, 12));
  result.mag_filter = static_cast<std::uint8_t>(bits(w3, 19, 2));
  result.min_filter = static_cast<std::uint8_t>(bits(w3, 21, 2));
  result.mip_filter = static_cast<std::uint8_t>(bits(w3, 23, 2));
  result.aniso_filter = static_cast<std::uint8_t>(bits(w3, 25, 3));
  result.exp_adjust = static_cast<std::int8_t>(signed_bits(w3, 13, 6));
  result.mip_min_level = static_cast<std::uint8_t>(bits(w4, 2, 4));
  result.mip_max_level = static_cast<std::uint8_t>(
      std::max(bits(w4, 2, 4), bits(w4, 6, 4)));
  result.lod_bias = static_cast<std::int16_t>(signed_bits(w4, 12, 10));
  result.border_color = static_cast<std::uint8_t>(bits(w5, 0, 2));
  result.packed_mips = bits(w5, 11, 1) != 0;
  result.mip_address = bits(w5, 12, 20) << 12;
  result.valid = result.width != 0;
  return result.valid ? std::optional{result} : std::nullopt;
}

DrawResourceState ResourceStateTracker::snapshot() const noexcept {
  if (targets_dirty_) {
    auto targets = snapshot_targets();
    targets.textures = decoded_.textures;
    targets.vertex_buffers = decoded_.vertex_buffers;
    decoded_ = targets;
    targets_dirty_ = false;
  }
  for (auto dirty = textures_dirty_; dirty; dirty &= dirty - 1u) {
    const auto slot = static_cast<unsigned>(std::countr_zero(dirty));
    decoded_.textures[slot] = texture(slot);
  }
  textures_dirty_ = 0u;
  for (unsigned word = 0; word < vertex_buffers_dirty_.size(); ++word) {
    for (auto dirty = vertex_buffers_dirty_[word]; dirty; dirty &= dirty - 1u) {
      const auto fetch = word * 32u + static_cast<unsigned>(std::countr_zero(dirty));
      decoded_.vertex_buffers[fetch / 3u][fetch % 3u] = vertex_buffer(fetch / 3u, fetch % 3u);
    }
    vertex_buffers_dirty_[word] = 0u;
  }
  decoded_.generation = generation_;
  return decoded_;
}

DrawResourceState ResourceStateTracker::snapshot_targets() const noexcept {
  DrawResourceState result{};
  result.generation = generation_;
  result.edram_mode = static_cast<EdramMode>(bits(registers_[0x2208], 0, 3));
  const auto surface = registers_[0x2000];
  result.raster.surface_pitch = static_cast<std::uint16_t>(bits(surface, 0, 14));
  result.raster.msaa_samples_log2 = static_cast<std::uint8_t>(bits(surface, 16, 2));
  // The drawable rectangle is the window scissor (PA_SC_WINDOW_SCISSOR_TL/BR,
  // 0x2081/0x2082, which Direct3D sets to the render target), offset by
  // PA_SC_WINDOW_OFFSET unless bit 31 of the top-left disables it, and
  // intersected with the screen scissor (PA_SC_SCREEN_SCISSOR_TL/BR,
  // 0x200E/0x200F, which Direct3D leaves at 0,0-8192,8192); an empty
  // intersection collapses to a zero-sized rectangle, and the horizontal
  // extent never exceeds the surface pitch. As in xenia's GetScissor. Using
  // the screen scissor alone made every AC6 render target 8192 rows tall, so
  // all of them overlapped all of EDRAM.
  {
    const auto window_tl = registers_[0x2081];
    const auto window_br = registers_[0x2082];
    std::int32_t left = static_cast<std::int32_t>(bits(window_tl, 0, 15));
    std::int32_t top = static_cast<std::int32_t>(bits(window_tl, 16, 15));
    std::int32_t right = static_cast<std::int32_t>(bits(window_br, 0, 15));
    std::int32_t bottom = static_cast<std::int32_t>(bits(window_br, 16, 15));
    if (bits(window_tl, 31, 1) == 0u) {
      const auto offset = registers_[0x2080];
      const auto offset_x = signed_bits(offset, 0, 15);
      const auto offset_y = signed_bits(offset, 16, 15);
      left += offset_x;
      right += offset_x;
      top += offset_y;
      bottom += offset_y;
    }
    const auto screen_tl = registers_[0x200E];
    const auto screen_br = registers_[0x200F];
    left = std::max(left, signed_bits(screen_tl, 0, 15));
    top = std::max(top, signed_bits(screen_tl, 16, 15));
    right = std::min(right, signed_bits(screen_br, 0, 15));
    bottom = std::min(bottom, signed_bits(screen_br, 16, 15));
    if (result.raster.surface_pitch != 0u) {
      left = std::min(left, std::int32_t{result.raster.surface_pitch});
      right = std::min(right, std::int32_t{result.raster.surface_pitch});
    }
    result.raster.scissor_left = std::min(left, right);
    result.raster.scissor_top = std::min(top, bottom);
    result.raster.scissor_right = right;
    result.raster.scissor_bottom = bottom;
  }
  const auto mode = registers_[0x2205];
  result.raster.cull_front = bits(mode, 0, 2) == 1 || bits(mode, 0, 2) == 3;
  result.raster.cull_back = bits(mode, 0, 2) == 2 || bits(mode, 0, 2) == 3;
  result.raster.front_face_clockwise = bits(mode, 2, 1) != 0;
  result.raster.polygon_offset_front_enabled = bits(mode, 11, 1) != 0;
  result.raster.polygon_offset_back_enabled = bits(mode, 12, 1) != 0;
  result.raster.polygon_offset_parallel_enabled = bits(mode, 13, 1) != 0;
  result.primitive_assembly.reset_enabled = bits(mode, 21, 1) != 0;
  result.primitive_assembly.reset_index = registers_[0x2103] & 0x00FFFFFFu;
  result.raster.polygon_mode = static_cast<std::uint8_t>(bits(mode, 3, 2));
  result.raster.front_polygon_type = static_cast<std::uint8_t>(bits(mode, 5, 3));
  result.raster.back_polygon_type = static_cast<std::uint8_t>(bits(mode, 8, 3));
  result.raster.multisample_enabled = bits(mode, 15, 1) != 0;
  result.raster.vertex_window_offset_enabled = bits(mode, 16, 1) != 0;
  const auto window_offset = registers_[0x2080];
  result.raster.window_offset_x = signed_bits(window_offset, 0, 15);
  result.raster.window_offset_y = signed_bits(window_offset, 16, 15);
  result.raster.d3d_pixel_center = bits(registers_[0x2302], 0, 1) == 0;
  result.raster.viewport = effective_viewport(registers_.data());
  result.raster.clip_disabled = bits(registers_[0x2204], 16, 1) != 0u;
  result.raster.dx_clip_space = bits(registers_[0x2204], 19, 1) != 0u;
  result.raster.user_clip_planes = result.raster.clip_disabled
                                       ? std::uint8_t{0}
                                       : static_cast<std::uint8_t>(bits(registers_[0x2204], 0, 6));
  const auto program_control = registers_[0x2180];
  result.program.vertex_export_mode = static_cast<std::uint8_t>(bits(program_control, 24, 3));
  result.program.param_gen = bits(program_control, 18, 1) != 0u;
  result.program.param_gen_position = static_cast<std::uint8_t>(bits(registers_[0x2181], 8, 8));
  // How far down the draw can reach (as xenia's DrawExtentEstimator::
  // EstimateMaxY, without inspecting vertices). With clipping enabled
  // (PA_CL_CLIP_CNTL.clip_disable, bit 16, clear) geometry ends at the
  // viewport bottom: the window offset when PA_SU_SC_MODE_CNTL applies it to
  // vertices, half a pixel for D3D pixel centers, then the Y offset plus the
  // |Y scale|. Only the viewport-transformed case (PA_CL_VTE_CNTL Y scale and
  // offset, bits 2 and 3, both enabled - what Direct3D sets) is bounded here:
  // that is the case the host renderer also maps through the viewport, and a
  // render target must never be smaller than what the renderer draws into.
  {
    std::int32_t bottom = std::max(result.raster.scissor_bottom, 0);
    const auto vte = registers_[0x2206];
    const auto y_scale = std::abs(result.raster.viewport.y_scale);
    if (bits(registers_[0x2204], 16, 1) == 0u && bits(vte, 2, 1) != 0u &&
        bits(vte, 3, 1) != 0u && y_scale > 0.0001f) {
      float viewport_bottom = result.raster.viewport.y_offset + y_scale;
      if (result.raster.vertex_window_offset_enabled)
        viewport_bottom += static_cast<float>(result.raster.window_offset_y);
      if (result.raster.d3d_pixel_center) viewport_bottom += 0.5f;
      if (!(viewport_bottom > 0.0f)) viewport_bottom = 0.0f;  // negative or NaN
      bottom = static_cast<std::int32_t>(std::min(static_cast<float>(bottom), viewport_bottom));
    }
    result.raster.drawable_bottom = bottom;
  }
  result.raster.polygon_offset_front_scale =
      std::bit_cast<float>(registers_[0x2380]);
  result.raster.polygon_offset_front_offset =
      std::bit_cast<float>(registers_[0x2381]);
  result.raster.polygon_offset_back_scale =
      std::bit_cast<float>(registers_[0x2382]);
  result.raster.polygon_offset_back_offset =
      std::bit_cast<float>(registers_[0x2383]);

  const auto color_control = registers_[0x2202];
  result.pixel_control.alpha_function =
      static_cast<CompareFunction>(bits(color_control, 0, 3));
  result.pixel_control.alpha_test_enabled = bits(color_control, 3, 1) != 0;
  result.pixel_control.alpha_to_mask_enabled = bits(color_control, 4, 1) != 0;
  result.pixel_control.alpha_reference =
      std::bit_cast<float>(registers_[0x210E]);
  for (unsigned i = 0; i < 4; ++i) {
    result.pixel_control.alpha_to_mask_offsets[i] =
        static_cast<std::uint8_t>(bits(color_control, 24 + i * 2, 2));
  }

  const auto copy_control = registers_[0x2318];
  const auto copy_pitch = registers_[0x231A];
  const auto copy_info = registers_[0x231B];
  result.copy.source_select =
      static_cast<std::uint8_t>(bits(copy_control, 0, 3));
  result.copy.sample_select = static_cast<CopySampleSelect>(
      bits(copy_control, 4, 3));
  result.copy.color_clear_enabled = bits(copy_control, 8, 1) != 0;
  result.copy.depth_clear_enabled = bits(copy_control, 9, 1) != 0;
  result.copy.depth_clear = registers_[0x231D];
  result.copy.color_clear = {registers_[0x231E], registers_[0x231F]};
  result.copy.command = static_cast<CopyCommand>(bits(copy_control, 20, 2));
  result.copy.destination_base = registers_[0x2319];
  result.copy.destination_pitch =
      static_cast<std::uint16_t>(bits(copy_pitch, 0, 14));
  result.copy.destination_height =
      static_cast<std::uint16_t>(bits(copy_pitch, 16, 14));
  result.copy.destination_endian =
      static_cast<Endian128>(bits(copy_info, 0, 3));
  result.copy.destination_array = bits(copy_info, 3, 1) != 0;
  result.copy.destination_slice =
      static_cast<std::uint8_t>(bits(copy_info, 4, 3));
  result.copy.destination_format =
      static_cast<std::uint8_t>(bits(copy_info, 7, 6));
  result.copy.destination_number_format =
      static_cast<std::uint8_t>(bits(copy_info, 13, 3));
  result.copy.destination_exponent_bias =
      static_cast<std::int8_t>(signed_bits(copy_info, 16, 6));
  result.copy.destination_red_blue_swap = bits(copy_info, 24, 1) != 0;

  const auto color_mask = registers_[0x2104];
  for (unsigned i = 0; i < result.blend_constant.size(); ++i)
    result.blend_constant[i] = std::bit_cast<float>(registers_[0x2105 + i]);
  constexpr std::array<std::uint32_t, 4> color_info_registers{0x2001, 0x2003,
                                                              0x2004, 0x2005};
  constexpr std::array<std::uint32_t, 4> blend_registers{0x2201, 0x2209,
                                                         0x220A, 0x220B};
  for (unsigned i = 0; i < 4; ++i) {
    const auto info = registers_[color_info_registers[i]];
    auto& target = result.color_targets[i];
    target.base_tile = static_cast<std::uint16_t>(bits(info, 0, 12) & 0x7FFu);
    target.format = static_cast<std::uint8_t>(bits(info, 16, 4));
    target.exponent_bias = static_cast<std::int8_t>(signed_bits(info, 20, 6));
    target.write_mask = static_cast<std::uint8_t>(bits(color_mask, i * 4u, 4));
    const auto blend = registers_[blend_registers[i]];
    target.blend.color_source = static_cast<BlendFactor>(bits(blend, 0, 5));
    target.blend.color_operation = static_cast<BlendOperation>(bits(blend, 5, 3));
    target.blend.color_destination = static_cast<BlendFactor>(bits(blend, 8, 5));
    target.blend.alpha_source = static_cast<BlendFactor>(bits(blend, 16, 5));
    target.blend.alpha_operation = static_cast<BlendOperation>(bits(blend, 21, 3));
    target.blend.alpha_destination = static_cast<BlendFactor>(bits(blend, 24, 5));
    target.blend.enabled =
        target.blend.color_source != BlendFactor::One ||
        target.blend.color_destination != BlendFactor::Zero ||
        target.blend.color_operation != BlendOperation::Add ||
        target.blend.alpha_source != BlendFactor::One ||
        target.blend.alpha_destination != BlendFactor::Zero ||
        target.blend.alpha_operation != BlendOperation::Add;
    target.enabled = target.write_mask != 0;
  }
  const auto depth_info = registers_[0x2002];
  const auto depth_control = registers_[0x2200];
  result.depth_target.base_tile =
      static_cast<std::uint16_t>(bits(depth_info, 0, 12) & 0x7FFu);
  result.depth_target.format = static_cast<std::uint8_t>(bits(depth_info, 16, 1));
  // Z_WRITE_ENABLE takes effect only with Z_ENABLE, and a test that always
  // passes without writing does nothing, so neither binds EDRAM depth (as in
  // xenia's GetNormalizedDepthControl). Draws like AC6's logo quad set
  // Z_WRITE_ENABLE alone.
  result.depth_target.function = static_cast<CompareFunction>(bits(depth_control, 4, 3));
  const bool z_enable = bits(depth_control, 1, 1) != 0;
  result.depth_target.write_enabled = z_enable && bits(depth_control, 2, 1) != 0;
  result.depth_target.test_enabled =
      z_enable && (result.depth_target.write_enabled ||
                   result.depth_target.function != CompareFunction::Always);
  result.depth_target.stencil_enabled = bits(depth_control, 0, 1) != 0;
  result.depth_target.backface_stencil_enabled = bits(depth_control, 7, 1) != 0;
  result.depth_target.stencil_front.function =
      static_cast<CompareFunction>(bits(depth_control, 8, 3));
  result.depth_target.stencil_front.fail =
      static_cast<StencilOperation>(bits(depth_control, 11, 3));
  result.depth_target.stencil_front.depth_pass =
      static_cast<StencilOperation>(bits(depth_control, 14, 3));
  result.depth_target.stencil_front.depth_fail =
      static_cast<StencilOperation>(bits(depth_control, 17, 3));
  result.depth_target.stencil_back.function =
      static_cast<CompareFunction>(bits(depth_control, 20, 3));
  result.depth_target.stencil_back.fail =
      static_cast<StencilOperation>(bits(depth_control, 23, 3));
  result.depth_target.stencil_back.depth_pass =
      static_cast<StencilOperation>(bits(depth_control, 26, 3));
  result.depth_target.stencil_back.depth_fail =
      static_cast<StencilOperation>(bits(depth_control, 29, 3));
  const auto stencil_front = registers_[0x210D];
  result.depth_target.stencil_reference = static_cast<std::uint8_t>(stencil_front);
  result.depth_target.stencil_read_mask = static_cast<std::uint8_t>(stencil_front >> 8u);
  result.depth_target.stencil_write_mask = static_cast<std::uint8_t>(stencil_front >> 16u);
  const auto stencil_back = registers_[0x210C];
  result.depth_target.stencil_back_reference = static_cast<std::uint8_t>(stencil_back);
  result.depth_target.stencil_back_read_mask = static_cast<std::uint8_t>(stencil_back >> 8u);
  result.depth_target.stencil_back_write_mask = static_cast<std::uint8_t>(stencil_back >> 16u);
  return result;
}

MemExportPlan ResourceStateTracker::plan_memexport(
    const DecodedShader& shader) const {
  MemExportPlan plan{};
  plan.export_mask = shader.reflection.memory_export_mask;
  if (!plan.has_writes()) return plan;
  plan.requires_dynamic_address_analysis =
      shader.reflection.requires_dynamic_memexport_address;

  // The common SDK pattern makes the stream constant statically recoverable
  // from the eA MAD. Other legal constructions need execution-time address
  // analysis, so keep them explicit instead of guessing a range.
  if (!shader.reflection.writes_export_address ||
      shader.reflection.memexport_stream_constants.empty()) {
    plan.requires_dynamic_address_analysis = true;
    return plan;
  }

  constexpr std::uint32_t kVsFloatConstantBase = 0x4000u;
  constexpr std::uint32_t kPsFloatConstantBase = 0x4400u;
  const auto constant_base = shader.stage == ShaderStage::Pixel
                                 ? kPsFloatConstantBase
                                 : kVsFloatConstantBase;

  for (const auto constant_index :
       shader.reflection.memexport_stream_constants) {
    MemExportStreamDescriptor stream{};
    stream.constant_index = constant_index;
    if (constant_index >= 256u) {
      stream.error = "Xenos memexport stream constant index is outside the stage bank";
      plan.streams.push_back(std::move(stream));
      continue;
    }

    const auto register_index = constant_base + std::uint32_t(constant_index) * 4u;
    const std::uint32_t d0 = registers_[register_index + 0u];
    const std::uint32_t d1 = registers_[register_index + 1u];
    const std::uint32_t d2 = registers_[register_index + 2u];
    const std::uint32_t d3 = registers_[register_index + 3u];

    // The Xenos pass-through-export stream constant deliberately embeds
    // normalized-float guard bits. These checks are also important for shaders
    // whose memexport path is not taken and whose constants were never set up.
    if ((d0 >> 30u) != 0x1u || d1 != 0x4B000000u ||
        (d2 >> 20u) != 0x4B0u || (d3 >> 23u) != 0x96u) {
      stream.error = "Xenos memexport stream constant guard bits are invalid";
      plan.streams.push_back(std::move(stream));
      continue;
    }

    stream.base_address_dwords = d0 & 0x3FFFFFFFu;
    const std::uint64_t base_bytes64 =
        std::uint64_t(stream.base_address_dwords) * 4u;
    if (base_bytes64 > UINT32_MAX) {
      stream.error = "Xenos memexport base address overflows 32-bit guest addressing";
      plan.streams.push_back(std::move(stream));
      continue;
    }
    stream.base_address_bytes = static_cast<std::uint32_t>(base_bytes64);
    const auto endian = static_cast<std::uint8_t>(d2 & 0x7u);
    if (endian > static_cast<std::uint8_t>(Endian128::Swap8In128)) {
      stream.error = "Xenos memexport stream uses a reserved 128-bit endian mode";
      plan.streams.push_back(std::move(stream));
      continue;
    }
    stream.endian = static_cast<Endian128>(endian);
    stream.format = static_cast<std::uint8_t>((d2 >> 8u) & 0x3Fu);
    stream.number_format = static_cast<std::uint8_t>((d2 >> 16u) & 0x7u);
    stream.red_blue_swap = ((d2 >> 19u) & 1u) != 0;
    stream.index_count = d3 & 0x7FFFFFu;
    if (!stream.index_count) {
      stream.error = "Xenos memexport stream has zero elements";
      plan.streams.push_back(std::move(stream));
      continue;
    }
    if (!is_memexport_number_format(stream.number_format)) {
      stream.error = "Xenos memexport stream uses a reserved surface number format";
      plan.streams.push_back(std::move(stream));
      continue;
    }
    if (!is_memexport_color_format(stream.format)) {
      stream.error = "Xenos memexport stream uses a non-exportable color format";
      plan.streams.push_back(std::move(stream));
      continue;
    }

    const auto& format = texture_format_info(stream.format);
    if (format.storage != TextureStorage::Uncompressed ||
        format.block_width != 1u || format.block_height != 1u ||
        !format.bits_per_pixel || (format.bits_per_pixel & 7u)) {
      stream.error = "Xenos memexport color format has no byte-addressable layout";
      plan.streams.push_back(std::move(stream));
      continue;
    }
    stream.element_size_bytes =
        static_cast<std::uint8_t>(format.bits_per_pixel >> 3u);

    const auto size64 = stream.size_bytes();
    if (size64 > UINT32_MAX ||
        base_bytes64 + size64 > memory::kPhysicalMemorySize) {
      stream.error = "Xenos memexport stream range is outside physical guest memory";
      plan.streams.push_back(std::move(stream));
      continue;
    }

    stream.valid = true;
    const auto range_size = static_cast<std::uint32_t>(size64);
    auto existing = std::find_if(
        plan.ranges.begin(), plan.ranges.end(),
        [&](const MemExportRange& range) {
          return range.base_address_dwords == stream.base_address_dwords;
        });
    if (existing == plan.ranges.end()) {
      plan.ranges.push_back({stream.base_address_dwords, range_size});
    } else {
      existing->size_bytes = std::max(existing->size_bytes, range_size);
    }
    plan.streams.push_back(std::move(stream));
  }

  // A shader can legally synthesize eA dynamically. If no statically valid
  // stream survived validation, the execution path must not assume that there
  // is no memexport; it needs dynamic address analysis instead.
  if (plan.ranges.empty()) plan.requires_dynamic_address_analysis = true;
  return plan;
}

void ResourceStateTracker::pack_misc_constants(std::byte* destination) const noexcept {
  std::memset(destination + 8192, 0, kDrawStateOffset - 8192);
  // uint4[8], with the eight architectural boolean words packed into the
  // first two vectors exactly as xenon_bool indexes them.
  std::memcpy(destination + 8192, registers_.data() + 0x4900, 32);
  // uint4[32] loop constants. Each architectural scalar occupies .x.
  for (std::size_t i = 0; i < 32; ++i) {
    std::memcpy(destination + 8320 + i * 16,
                registers_.data() + 0x4908 + i, sizeof(std::uint32_t));
  }
  // Each 6-dword fetch-constant slot holds either one texture fetch constant
  // or three 2-dword vertex fetch constants (selected by a vertex fetch's
  // const_index_sel). Vertex fetch constant n's word 0 is type:2 | dword
  // address:30 and word 1 starts with its 2-bit endian swap mode. Since the
  // base address is dword-aligned, each vertex fetch constant is packed as
  // (word0 & ~3) | endian, for selects 0/1/2 in .x/.z/.w respectively.
  // .y holds the texture fetch constant's scalars: the signed result
  // exponent adjustment (word 3 bits 13:18) in bits 0-5, the coordinate
  // transforms of the clamp modes no host has (xenos_coordinate_transforms()
  // of word 0 bits 10:18) in bits 6-11, and the signed fetch-constant LOD
  // bias (word 4 bits 12:21, in 1/32 units) in bits 16-31. The LOD bias is
  // applied only here, in the shader: host samplers carry none.
  for (std::size_t i = 0; i < 32; ++i) {
    const auto slot = kFetchConstantBase + i * 6;
    const auto pack_vertex = [&](std::size_t select) -> std::uint32_t {
      return (registers_[slot + select * 2u] & ~3u) |
             (registers_[slot + select * 2u + 1u] & 3u);
    };
    const auto exp_adjust = signed_bits(registers_[slot + 3], 13, 6);
    const auto lod_bias = signed_bits(registers_[slot + 4], 12, 10);
    const std::array<std::uint32_t, 4> packed{
        pack_vertex(0u),
        (static_cast<std::uint32_t>(exp_adjust) & 0x3Fu) |
            (xenos_coordinate_transforms(
                 {static_cast<std::uint8_t>(bits(registers_[slot], 10, 3)),
                  static_cast<std::uint8_t>(bits(registers_[slot], 13, 3)),
                  static_cast<std::uint8_t>(bits(registers_[slot], 16, 3))})
             << 6u) |
            (static_cast<std::uint32_t>(lod_bias) << 16u),
        pack_vertex(1u), pack_vertex(2u)};
    std::memcpy(destination + 8832 + i * 16, packed.data(), sizeof(packed));
  }
}

void ResourceStateTracker::pack_draw_state(std::byte* destination) const noexcept {
  // The rest of the stable constant ABI is per-draw native translation state
  // (XenonDrawState). Keep this generic rather than specializing shaders for
  // alpha reference or alpha-to-mask offsets.
  std::array<std::uint32_t, (kShaderConstantBufferBytes - kDrawStateOffset) / 4u> draw_state{};
  const auto color_control = registers_[0x2202];
  draw_state[0] = (bits(color_control, 3, 1) ? 1u : 0u) |
                  (bits(color_control, 4, 1) ? 2u : 0u);
  draw_state[1] = bits(color_control, 0, 3);
  draw_state[2] = 1u << std::min(2u, bits(registers_[0x2000], 16, 2));
  for (unsigned i = 0; i < 4; ++i) {
    draw_state[3] |= bits(color_control, 24 + i * 2u, 2) << (i * 2u);
  }
  draw_state[4] = registers_[0x210E];
  // VGT_INDX_OFFSET, VGT_MIN_VTX_INDX and VGT_MAX_VTX_INDX: the vertex
  // grouper adds the offset to every index (auto-generated or fetched) and
  // clamps the sum to [min, max] before the vertex shader sees it in r0.x.
  // Direct3D's StartVertex/BaseVertexIndex is this offset.
  draw_state[5] = registers_[0x2102];
  draw_state[6] = registers_[0x2101];
  draw_state[7] = registers_[0x2100];
  // The guest viewport transform, applied by the vertex shader so that a
  // disabled transform (pre-transformed pixel coordinates) is not clipped by
  // a host viewport: render-target pixel = position.xy * scale + offset.
  // The offset carries the window offset when PA_SU_SC_MODE_CNTL applies it
  // to vertices, and half a pixel for Direct3D pixel centers (PA_SU_VTX_CNTL
  // bit 0 clear), whose pixel i is centered at i rather than the host's
  // i + 0.5. Words 13/14 (2 / render target width, height) are the host's.
  const auto viewport = effective_viewport(registers_.data());
  const float center = bits(registers_[0x2302], 0, 1) == 0u ? 0.5f : 0.0f;
  const bool window_offset = bits(registers_[0x2205], 16, 1) != 0u;
  const auto window = registers_[0x2080];
  draw_state[8] = std::bit_cast<std::uint32_t>(viewport.x_scale);
  draw_state[9] = std::bit_cast<std::uint32_t>(viewport.y_scale);
  draw_state[10] = std::bit_cast<std::uint32_t>(
      viewport.x_offset + center +
      (window_offset ? static_cast<float>(signed_bits(window, 0, 15)) : 0.0f));
  draw_state[11] = std::bit_cast<std::uint32_t>(
      viewport.y_offset + center +
      (window_offset ? static_cast<float>(signed_bits(window, 16, 15)) : 0.0f));
  // PA_CL_VTE_CNTL VTX_XY_FMT, VTX_Z_FMT, VTX_W0_FMT (bits 8-10).
  draw_state[12] = bits(registers_[0x2206], 8, 3);
  // Words 16 and 17 (XenonDrawState[4].xy): the Z part of the host depth
  // transform, here for a pixel shader that does not write depth (the backend
  // writes the draw's own). Word 18 holds the draw's primitive class and point
  // size source (backend-written, see kDrawStateFlag*).
  RasterState raster{};
  raster.viewport = viewport;
  raster.clip_disabled = bits(registers_[0x2204], 16, 1) != 0u;
  raster.dx_clip_space = bits(registers_[0x2204], 19, 1) != 0u;
  raster.user_clip_planes =
      raster.clip_disabled ? std::uint8_t{0}
                           : static_cast<std::uint8_t>(bits(registers_[0x2204], 0, 6));
  const auto depth_transform = host_depth_transform(raster, false);
  draw_state[16] = std::bit_cast<std::uint32_t>(depth_transform.ndc_scale);
  draw_state[17] = std::bit_cast<std::uint32_t>(depth_transform.ndc_offset);
  // Word 19 and XenonDrawState[5..10]: the enabled user clip planes and the
  // planes themselves (PA_CL_UCP_0..5, registers 0x2388-0x239F), in guest
  // clip space.
  draw_state[19] = raster.user_clip_planes;
  for (std::size_t i = 0; i < 24; ++i) draw_state[20 + i] = registers_[0x2388 + i];
  // XenonDrawState[11]: point sprite diameters in pixels - the constant
  // width and height (PA_SU_POINT_SIZE, radii in 12.4 fixed point), then the
  // minimum and maximum a vertex-exported size is clamped to
  // (PA_SU_POINT_MINMAX).
  const auto point_size = registers_[0x2280];
  const auto point_limits = registers_[0x2281];
  draw_state[44] = std::bit_cast<std::uint32_t>(float(bits(point_size, 16, 16)) * (2.0f / 16.0f));
  draw_state[45] = std::bit_cast<std::uint32_t>(float(bits(point_size, 0, 16)) * (2.0f / 16.0f));
  draw_state[46] = std::bit_cast<std::uint32_t>(float(bits(point_limits, 0, 16)) * (2.0f / 16.0f));
  draw_state[47] = std::bit_cast<std::uint32_t>(float(bits(point_limits, 16, 16)) * (2.0f / 16.0f));
  std::memcpy(destination + kDrawStateOffset, draw_state.data(),
              draw_state.size() * sizeof(std::uint32_t));
}

bool ResourceStateTracker::write_constant_buffer(
    std::span<std::byte> destination) const noexcept {
  constexpr std::size_t kSize = kShaderConstantBufferBytes;
  if (destination.size() < kSize) return false;
  std::fill_n(destination.begin(), kSize, std::byte{});
  // float4[512]
  std::memcpy(destination.data(), registers_.data() + 0x4000, 8192);
  pack_misc_constants(destination.data());
  pack_draw_state(destination.data());
  return true;
}

ResourceStateTracker::ConstantBlockMask ResourceStateTracker::constant_blocks_changed(
    const ConstantSync& sync) const noexcept {
  constexpr ConstantBlockMask kAll = (ConstantBlockMask{1} << kConstantBlockCount) - 1u;
  // The draw state tail: from the block holding kDrawStateOffset to the end.
  constexpr ConstantBlockMask kTail = kAll & ~((ConstantBlockMask{1} << (kDrawStateOffset / kConstantBlockBytes)) - 1u);
  if (!sync.valid || sync.resets != resets_) return kAll;
  return kTail | register_blocks_changed(sync);
}

ResourceStateTracker::ConstantBlockMask ResourceStateTracker::register_blocks_changed(
    const ConstantSync& sync) const noexcept {
  ConstantBlockMask mask = 0;
  for (std::size_t block = 0; block < kConstantBlockCount; ++block)
    if (constant_block_generation_[block] > sync.generation) mask |= ConstantBlockMask{1} << block;
  return mask;
}

bool ResourceStateTracker::update_constant_buffer(std::span<std::byte> staging, ConstantSync& sync,
                                                  ConstantBlockMask& changed) const noexcept {
  if (staging.size() < kShaderConstantBufferBytes) return false;
  changed = constant_blocks_changed(sync);
  const bool refill = !sync.valid || sync.resets != resets_;
  const auto written = refill ? ~ConstantBlockMask{0} : register_blocks_changed(sync);
  constexpr std::size_t kFloatBlocks = 8192 / kConstantBlockBytes;
  constexpr std::size_t kMiscFirst = 8192 / kConstantBlockBytes;
  std::uint64_t filled = 0;
  // float4[512]: copied block by block, only the changed ones.
  for (std::size_t block = 0; block < kFloatBlocks; ++block) {
    if (!(written & (ConstantBlockMask{1} << block))) continue;
    std::memcpy(staging.data() + block * kConstantBlockBytes,
                registers_.data() + 0x4000 + block * (kConstantBlockBytes / 4u), kConstantBlockBytes);
    ++filled;
  }
  // Bools, loops and fetch constants (blocks 32 to the one before the draw
  // state's first, plus the shared one): small, rebuilt when any of them moved.
  constexpr ConstantBlockMask kMiscBlocks =
      ((ConstantBlockMask{1} << ((kDrawStateOffset - 1u) / kConstantBlockBytes + 1u)) - 1u) &
      ~((ConstantBlockMask{1} << kMiscFirst) - 1u);
  if (written & kMiscBlocks) {
    pack_misc_constants(staging.data());
    ++filled;
  }
  pack_draw_state(staging.data());
  perf::add(perf::Counter::ConstantBlocksFilled, filled);
  sync.generation = generation_;
  sync.resets = resets_;
  sync.valid = true;
  return true;
}

}  // namespace xenon::gpu

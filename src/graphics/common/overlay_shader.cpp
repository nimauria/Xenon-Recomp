#include "xenon/gpu/overlay_shader.hpp"

#include <cstring>
#include <string_view>

namespace xenon::gpu {
namespace {

std::uint64_t hash_text(std::string_view text) noexcept {
  std::uint64_t hash = 1469598103934665603ull;
  for (const unsigned char c : text) {
    hash ^= c;
    hash *= 1099511628211ull;
  }
  return hash;
}

// Shared by both stages: the constants, the packed data (t0) and the colour
// helpers. Vulkan reads the constants as push constants, D3D12 as root
// constants at b0.
constexpr std::string_view kCommon = R"hlsl(struct OverlayConstants {
  uint layout_width; uint layout_height; uint target_width; uint target_height;
  uint flags; uint vertex_offset; uint atlas_offset; uint atlas_width;
  uint atlas_height; uint index_count; uint reserved0; uint reserved1;
};
#ifdef __spirv__
[[vk::push_constant]] OverlayConstants ov;
#else
ConstantBuffer<OverlayConstants> ov : register(b0);
#endif
ByteAddressBuffer data : register(t0);

struct VsOut {
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
  float4 color : COLOR0;
};
)hlsl";

}  // namespace

LoweredShader make_overlay_vertex_shader() {
  LoweredShader result{};
  result.stage = ShaderStage::Vertex;
  result.entry_point = "main";
  result.profile = "vs_6_0";
  result.hlsl = std::string(kCommon) + R"hlsl(
float srgb_to_linear(float c) {
  return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

VsOut main(uint id : SV_VertexID) {
  const uint index = data.Load(id * 4u);
  const uint base = ov.vertex_offset + index * 20u;
  const float x = asfloat(data.Load(base));
  const float y = asfloat(data.Load(base + 4u));
  const float u = asfloat(data.Load(base + 8u));
  const float v = asfloat(data.Load(base + 12u));
  const uint word = data.Load(base + 16u);
  float4 color = float4(float(word & 255u), float((word >> 8) & 255u),
                        float((word >> 16) & 255u), float(word >> 24)) / 255.0;
  if ((ov.flags & 1u) != 0u && color.a > 0.0) {
    // The colour is premultiplied: linearise the straight colour, then scale
    // it back, so an sRGB target re-encodes to the stored bytes.
    float3 straight = color.rgb / color.a;
    color.rgb = float3(srgb_to_linear(straight.r), srgb_to_linear(straight.g),
                       srgb_to_linear(straight.b)) * color.a;
  }
  // Layout pixels to the target, then to clip space.
  const float px = x * float(ov.target_width) / float(ov.layout_width);
  const float py = y * float(ov.target_height) / float(ov.layout_height);
  const float nx = px / float(ov.target_width) * 2.0 - 1.0;
#ifdef __spirv__
  const float ny = py / float(ov.target_height) * 2.0 - 1.0;
#else
  const float ny = 1.0 - py / float(ov.target_height) * 2.0;
#endif
  VsOut o;
  o.position = float4(nx, ny, 0.0, 1.0);
  o.uv = float2(u, v);
  o.color = color;
  return o;
}
)hlsl";
  result.source_hash = hash_text("xenon.overlay.vertex.v1");
  result.translation_hash = hash_text(result.hlsl);
  result.complete = true;
  return result;
}

LoweredShader make_overlay_pixel_shader() {
  LoweredShader result{};
  result.stage = ShaderStage::Pixel;
  result.entry_point = "main";
  result.profile = "ps_6_0";
  result.hlsl = std::string(kCommon) + R"hlsl(
float atlas_texel(int x, int y) {
  x = clamp(x, 0, int(ov.atlas_width) - 1);
  y = clamp(y, 0, int(ov.atlas_height) - 1);
  const uint offset = ov.atlas_offset + uint(y) * ov.atlas_width + uint(x);
  const uint word = data.Load(offset & ~3u);
  return float((word >> ((offset & 3u) * 8u)) & 255u) / 255.0;
}

float4 main(VsOut input) : SV_Target0 {
  if (input.uv.x < 0.0) return input.color;
  if (ov.atlas_width == 0u || ov.atlas_height == 0u) return float4(0.0, 0.0, 0.0, 0.0);
  // Bilinear coverage; atlas texel centres are at +0.5.
  const float2 p = input.uv - 0.5;
  const int x0 = int(floor(p.x));
  const int y0 = int(floor(p.y));
  const float fx = p.x - float(x0);
  const float fy = p.y - float(y0);
  const float top = lerp(atlas_texel(x0, y0), atlas_texel(x0 + 1, y0), fx);
  const float bottom = lerp(atlas_texel(x0, y0 + 1), atlas_texel(x0 + 1, y0 + 1), fx);
  return input.color * lerp(top, bottom, fy);
}
)hlsl";
  result.source_hash = hash_text("xenon.overlay.pixel.v1");
  result.translation_hash = hash_text(result.hlsl);
  result.complete = true;
  return result;
}

OverlayPackedData pack_overlay(const OverlayFrame& frame) {
  OverlayPackedData packed{};
  if (frame.indices.empty() || frame.vertices.empty() || frame.width == 0 || frame.height == 0) {
    return packed;
  }
  const std::size_t index_bytes = frame.indices.size() * 4u;
  const std::size_t vertex_bytes = frame.vertices.size() * sizeof(OverlayVertex);
  std::size_t atlas_bytes = 0;
  if (frame.atlas) atlas_bytes = frame.atlas->alpha.size();
  const std::size_t atlas_offset = index_bytes + vertex_bytes;
  const std::size_t total = ((atlas_offset + atlas_bytes + 3u) & ~std::size_t{3}) + 8u;
  packed.bytes.assign(total, std::byte{0});
  std::memcpy(packed.bytes.data(), frame.indices.data(), index_bytes);
  std::memcpy(packed.bytes.data() + index_bytes, frame.vertices.data(), vertex_bytes);
  if (atlas_bytes != 0) {
    std::memcpy(packed.bytes.data() + atlas_offset, frame.atlas->alpha.data(), atlas_bytes);
  }
  packed.constants.layout_width = frame.width;
  packed.constants.layout_height = frame.height;
  packed.constants.vertex_offset = static_cast<std::uint32_t>(index_bytes);
  packed.constants.atlas_offset = static_cast<std::uint32_t>(atlas_offset);
  packed.constants.atlas_width = frame.atlas ? frame.atlas->width : 0u;
  packed.constants.atlas_height = frame.atlas ? frame.atlas->height : 0u;
  packed.constants.index_count = static_cast<std::uint32_t>(frame.indices.size());
  return packed;
}

}  // namespace xenon::gpu

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "xenon/gpu/shader_ir.hpp"
#include "xenon/gpu/depth_format.hpp"
#include "xenon/gpu/edram_surface.hpp"

namespace xenon::gpu {

enum class ShaderBinaryFormat : std::uint8_t { Dxil, Spirv };

enum class PixelDepthOutputMode : std::uint8_t {
  Native,
  Float20e4NearestEven,
  Float20e4Truncate,
};

struct ShaderLoweringOptions {
  std::string entry_point{"main"};
  std::uint32_t temporary_register_limit{64};
  bool emit_debug_comments{};
  PixelDepthOutputMode pixel_depth_output{PixelDepthOutputMode::Native};
  bool force_sample_frequency{};
  // Pixel shader of a DepthOnly-mode draw (pixel_shader_runs() false): the
  // guest program is not executed. The host shader exports no color and
  // applies no alpha test, alpha to mask or kill; it writes the rasterized
  // depth (rounded per pixel_depth_output) and touches no guest memory.
  bool depth_only_pass{};
  // Use the guest-memory UAV/storage-buffer ABI even when this shader does not
  // itself memexport. Required when another stage in the same draw writes the
  // shared mirror while this stage may read it.
  bool force_guest_memory_rw{};
  // Pixel shader: the interpolator PsParamGen replaces (0xFF for none), and
  // whether the draw is of points (sprite coordinates in its ZW).
  std::uint8_t param_gen_interpolator{0xFF};
  bool param_gen_point{};
  // Guest memory bound as `guest_memory_segment_count` segments of
  // 1 << guest_memory_segment_shift bytes (guest_memory_segments.hpp), for
  // backends whose descriptors cannot span the whole aperture. A count of 1
  // is the single binding and leaves the generated HLSL unchanged.
  std::uint8_t guest_memory_segment_shift{};
  std::uint8_t guest_memory_segment_count{1};
};

struct LoweredShader {
  ShaderStage stage{ShaderStage::Vertex};
  std::uint64_t source_hash{};
  std::uint64_t translation_hash{};
  std::string entry_point{};
  std::string profile{};
  std::string hlsl{};
  ShaderReflection reflection{};
  std::vector<std::string> diagnostics{};
  bool complete{};
  // Part 7 of the AC6 Runtime Readiness pass ("GPU capability / silent
  // fallback audit"): structured counts alongside the human-readable
  // diagnostics above, filled in at the exact point lower() recognizes each
  // case, so a caller can fold specific unsupported-operation categories
  // into GpuUnsupportedCounters without fragile string matching on
  // diagnostics' free-text messages.
  std::uint32_t unsupported_instructions{};
  std::uint32_t unsupported_features{};
  std::uint32_t unsupported_fetch_formats{};
};

class HlslShaderLowerer {
 public:
  [[nodiscard]] static LoweredShader lower(
      const DecodedShader& shader, const ShaderLoweringOptions& options = {});
};

// Creates the host-only stage that expands one Xenos RectangleList primitive
// (three post-VS corners) to a four-corner triangle strip. This is shared by
// Vulkan and D3D12 and contains no guest command processing.
[[nodiscard]] LoweredShader make_rectangle_list_geometry_shader();
// Expands each point to a sprite (see the shader's comment).
[[nodiscard]] LoweredShader make_point_sprite_geometry_shader();

// Host-only shaders used by both backends for exact EDRAM ownership transfer.
// Unlike a native resolve, the read shader loads one explicitly mapped sample;
// the write shader updates only that sample via SV_SampleIndex.
[[nodiscard]] LoweredShader make_transfer_fullscreen_vertex_shader();
[[nodiscard]] LoweredShader make_color_sample_read_shader(MsaaSamples samples);
[[nodiscard]] LoweredShader make_color_sample_write_shader();
[[nodiscard]] LoweredShader make_depth_sample_read_shader(MsaaSamples samples);
[[nodiscard]] LoweredShader make_depth_sample_write_shader();
[[nodiscard]] LoweredShader make_depth_only_sample_write_shader();
[[nodiscard]] LoweredShader make_stencil_mask_write_shader();
// Direct EDRAM tile transfer between two native color images of the same
// format: drawn into the destination at sample frequency, each sample loads
// the source sample holding the same EDRAM word (EdramTransferConstants; the
// CPU reference is edram_transfer_source()). The constants are D3D12 root
// constants at b0 or Vulkan push constants. `integer`: both images are bound
// through their integer views (color_host_transfers_as_integer()), so the
// copy keeps every bit.
[[nodiscard]] LoweredShader make_edram_color_transfer_shader(MsaaSamples source_host_samples,
                                                             bool integer = false);
// The same transfer between two native depth images of one format. The
// source depth plane is t0 and its stencil plane t1 (stencil in .y); the
// constants are EdramDepthTransferConstants. Which output the pass writes:
// depth and SV_StencilRef together where stencil export exists; otherwise
// depth (the pipeline replaces stencil with 0), then one pass per stencil
// bit that keeps only samples whose source stencil has the bit
// EdramDepthTransferConstants::stencil[0] names (the pipeline writes that
// bit alone).
// A D24S8 image's depth is re-encoded as the code it holds, written as
// `unorm24_write` stores it on this device (passing the sampled value through
// would land a code off on devices whose conversion differs); D24FS8's float
// depth passes through.
enum class EdramDepthTransferPass : std::uint8_t { DepthAndStencil, Depth, StencilBit };
[[nodiscard]] LoweredShader make_edram_depth_transfer_shader(MsaaSamples source_host_samples,
                                                             EdramDepthTransferPass pass,
                                                             DepthRenderTargetFormat format,
                                                             Unorm24DepthWrite unorm24_write);
// HLSL defining `float xe_unorm24_depth_out(uint code)`: the depth a shader
// writes for a D24 attachment to store `code` under `write`, bit-exact with
// unorm24_depth_for_write().
[[nodiscard]] std::string unorm24_depth_write_hlsl(Unorm24DepthWrite write);
// HLSL defining `uint xe_pack_unorm24(float depth)`: the 24-bit code a sampled
// D24 depth stands for on this device (unorm24_code_from_sampled), bit-exact
// with it.
[[nodiscard]] std::string unorm24_depth_read_hlsl(Unorm24DepthWrite write);
// The transfers between two different views edram_converting_transfer_supported()
// accepts: each destination sample takes the EDRAM word of the source sample
// the shared mapping selects - packed from the source's host value as its
// format stores it - and writes that word unpacked as the destination's
// format. A color source is t0; a depth source is t0 (depth) and t1 (stencil,
// in .y). A color image color_host_transfers_as_integer() accepts is read and
// written through its integer view. The color variant's constants are EdramTransferConstants, the depth
// variant's EdramDepthTransferConstants, with the passes of the depth transfer.
[[nodiscard]] LoweredShader make_edram_converting_color_transfer_shader(
    MsaaSamples source_host_samples, EdramTransferEndpoint source,
    ColorRenderTargetFormat destination,
    Unorm24DepthWrite unorm24_write = Unorm24DepthWrite::Midpoint);
// HLSL for the EDRAM word codecs (xe_pack_unorm24 as `unorm24_write`'s device
// samples depth, xe_pack_float20e4, their unpacks and the color packs) the
// converting transfers use, bit-exact with pack_depth_stencil() and
// unpack_depth_stencil(); GPU resolves share them.
[[nodiscard]] std::string edram_word_codec_hlsl(
    Unorm24DepthWrite unorm24_write = Unorm24DepthWrite::Midpoint);
// A D24S8 destination's depth is written as `unorm24_write` stores the word's
// code on this device.
[[nodiscard]] LoweredShader make_edram_converting_depth_transfer_shader(
    MsaaSamples source_host_samples, EdramTransferEndpoint source,
    DepthRenderTargetFormat destination, EdramDepthTransferPass pass,
    Unorm24DepthWrite unorm24_write);
// Canonical EDRAM loads on the GPU (edram_canonical_load_supported()): the
// converting transfers with canonical storage as their source - each
// destination sample's EDRAM word read from the 10 MiB EDRAM image bound as
// a raw buffer at t0, in the layout edram_sample_address() gives - instead of
// the CPU's per-sample conversion and upload. Constants as the converting
// transfers' (only the destination half and the extent's stride and
// destination depth flag are read); the depth variant's passes are theirs.
[[nodiscard]] LoweredShader make_edram_canonical_color_load_shader(
    ColorRenderTargetFormat destination);
[[nodiscard]] LoweredShader make_edram_canonical_depth_load_shader(
    DepthRenderTargetFormat destination, EdramDepthTransferPass pass,
    Unorm24DepthWrite unorm24_write);

// The reverse: a native image's EDRAM words packed into canonical storage on
// the GPU (Phase 3: ownership flushes without a per-sample readback and CPU
// conversion). A compute shader, one thread per host pixel and sample of a
// region (8x8 groups, z = host sample): the sample's EDRAM word - packed as
// the converting transfers pack it - is stored into the 10 MiB EDRAM image,
// a raw buffer at u0 in space 1, at edram_sample_address()'s offset. The
// source image is bound as the converting transfers bind it (t0, depth t0 and
// t1). Constants as theirs, with the source half holding the region's left,
// top, width and height. For the formats edram_canonical_load_supported()
// accepts.
[[nodiscard]] LoweredShader make_edram_canonical_store_shader(
    MsaaSamples source_host_samples, EdramTransferEndpoint source,
    Unorm24DepthWrite unorm24_write = Unorm24DepthWrite::Midpoint);

struct ShaderCompileOptions {
  ShaderBinaryFormat format{ShaderBinaryFormat::Dxil};
  bool debug{};
  bool optimize{true};
  bool warnings_as_errors{true};
  std::string spirv_environment{"vulkan1.3"};
  bool spirv_stencil_export{};
};

struct CompiledShader {
  ShaderStage stage{ShaderStage::Vertex};
  ShaderBinaryFormat format{ShaderBinaryFormat::Dxil};
  std::uint64_t source_hash{};
  std::uint64_t cache_key{};
  std::string entry_point{};
  std::string profile{};
  std::vector<std::byte> binary{};
  std::vector<std::string> diagnostics{};
  bool succeeded{};
};

}  // namespace xenon::gpu

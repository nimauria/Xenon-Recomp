#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

#include "xenon/gpu/ir.hpp"
#include "xenon/gpu/edram_surface.hpp"
#include "xenon/gpu/primitive_processor.hpp"
#include "xenon/gpu/register_file.hpp"

namespace xenon::gpu {

enum class CompareFunction : std::uint8_t {
  Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always
};
enum class StencilOperation : std::uint8_t {
  Keep, Zero, Replace, IncrementClamp, DecrementClamp, Invert,
  IncrementWrap, DecrementWrap
};
enum class BlendFactor : std::uint8_t {
  Zero = 0, One = 1, SrcColor = 4, InvSrcColor = 5, SrcAlpha = 6,
  InvSrcAlpha = 7, DestColor = 8, InvDestColor = 9, DestAlpha = 10,
  InvDestAlpha = 11, ConstantColor = 12, InvConstantColor = 13,
  ConstantAlpha = 14, InvConstantAlpha = 15, SrcAlphaSaturate = 16
};
enum class BlendOperation : std::uint8_t {
  Add, Subtract, Minimum, Maximum, ReverseSubtract
};

struct BlendState {
  BlendFactor color_source{BlendFactor::One};
  BlendFactor color_destination{BlendFactor::Zero};
  BlendOperation color_operation{BlendOperation::Add};
  BlendFactor alpha_source{BlendFactor::One};
  BlendFactor alpha_destination{BlendFactor::Zero};
  BlendOperation alpha_operation{BlendOperation::Add};
  bool enabled{};
};

struct StencilFaceState {
  CompareFunction function{CompareFunction::Always};
  StencilOperation fail{StencilOperation::Keep};
  StencilOperation depth_pass{StencilOperation::Keep};
  StencilOperation depth_fail{StencilOperation::Keep};
};

enum class TextureDimension : std::uint8_t { OneD, TwoDOrStacked, ThreeD, Cube };

struct VertexBufferDescriptor {
  std::uint32_t physical_address{};
  std::uint32_t size_dwords{};
  Endian endian{Endian::None};
  bool valid{};
  [[nodiscard]] std::uint64_t hash() const noexcept;
};

struct TextureDescriptor {
  std::uint32_t base_address{};
  std::uint32_t mip_address{};
  std::uint32_t width{};
  std::uint32_t height{1};
  std::uint32_t depth{1};
  std::uint32_t pitch{};
  std::uint8_t format{};
  Endian endian{Endian::None};
  TextureDimension dimension{TextureDimension::TwoDOrStacked};
  std::uint8_t mip_min_level{};
  std::uint8_t mip_max_level{};
  std::uint16_t swizzle{};
  std::array<std::uint8_t, 4> signs{};
  std::array<std::uint8_t, 3> clamps{};
  std::uint8_t mag_filter{};
  std::uint8_t min_filter{};
  std::uint8_t mip_filter{};
  std::uint8_t aniso_filter{};
  std::uint8_t border_color{};
  std::int16_t lod_bias{};
  std::int8_t exp_adjust{};
  bool stacked{};
  bool tiled{};
  bool packed_mips{};
  bool valid{};
  [[nodiscard]] std::uint64_t hash() const noexcept;
};

struct RenderTargetDescriptor {
  std::uint16_t base_tile{};
  std::uint8_t format{};
  std::int8_t exponent_bias{};
  std::uint8_t write_mask{};
  BlendState blend{};
  bool enabled{};
};

struct DepthTargetDescriptor {
  std::uint16_t base_tile{};
  std::uint8_t format{};
  bool test_enabled{};
  bool write_enabled{};
  CompareFunction function{CompareFunction::Always};
  StencilFaceState stencil_front{};
  StencilFaceState stencil_back{};
  std::uint8_t stencil_reference{};
  std::uint8_t stencil_read_mask{0xFF};
  std::uint8_t stencil_write_mask{0xFF};
  std::uint8_t stencil_back_reference{};
  std::uint8_t stencil_back_read_mask{0xFF};
  std::uint8_t stencil_back_write_mask{0xFF};
  bool stencil_enabled{};
  bool backface_stencil_enabled{};
};

struct ViewportState {
  float x_scale{};
  float x_offset{};
  float y_scale{};
  float y_offset{};
  float z_scale{1.0f};
  float z_offset{};
};

struct PixelControlState {
  CompareFunction alpha_function{CompareFunction::Always};
  float alpha_reference{};
  std::array<std::uint8_t, 4> alpha_to_mask_offsets{};
  bool alpha_test_enabled{};
  bool alpha_to_mask_enabled{};
};

enum class CopyCommand : std::uint8_t {
  Raw = 0,
  Convert = 1,
  ConstantOne = 2,
  Null = 3,
};

enum class CopySampleSelect : std::uint8_t {
  Sample0 = 0,
  Sample1 = 1,
  Sample2 = 2,
  Sample3 = 3,
  Samples01 = 4,
  Samples23 = 5,
  Samples0123 = 6,
};

struct CopyResolveState {
  std::uint32_t destination_base{};
  std::uint16_t destination_pitch{};
  std::uint16_t destination_height{};
  std::uint8_t source_select{};
  CopySampleSelect sample_select{CopySampleSelect::Sample0};
  CopyCommand command{CopyCommand::Raw};
  Endian128 destination_endian{Endian128::None};
  std::uint8_t destination_slice{};
  std::uint8_t destination_format{};
  std::uint8_t destination_number_format{};
  std::int8_t destination_exponent_bias{};
  bool destination_array{};
  bool destination_red_blue_swap{};
  bool color_clear_enabled{};
  bool depth_clear_enabled{};
  std::array<std::uint32_t, 2> color_clear{};
  std::uint32_t depth_clear{};

  [[nodiscard]] bool copies_depth() const noexcept { return source_select >= 4; }
};

struct PolygonOffsetState {
  float scale{};
  float offset{};
  bool enabled{};
};

enum class HostPolygonMode : std::uint8_t {
  Fill,
  Line,
  Point,
};

struct PrimitiveAssemblyState {
  bool reset_enabled{};
  std::uint32_t reset_index{};
};

struct RasterState {
  std::uint16_t surface_pitch{};
  std::uint8_t msaa_samples_log2{};
  std::int32_t scissor_left{};
  std::int32_t scissor_top{};
  std::int32_t scissor_right{};
  std::int32_t scissor_bottom{};
  bool cull_front{};
  bool cull_back{};
  bool front_face_clockwise{};
  bool multisample_enabled{};
  bool vertex_window_offset_enabled{};
  bool d3d_pixel_center{true};
  std::int32_t window_offset_x{};
  std::int32_t window_offset_y{};
  bool polygon_offset_front_enabled{};
  bool polygon_offset_back_enabled{};
  bool polygon_offset_parallel_enabled{};
  std::uint8_t polygon_mode{};
  std::uint8_t front_polygon_type{};
  std::uint8_t back_polygon_type{};
  float polygon_offset_front_scale{};
  float polygon_offset_front_offset{};
  float polygon_offset_back_scale{};
  float polygon_offset_back_offset{};
  ViewportState viewport{};
  // PA_CL_CLIP_CNTL: CLIP_DISABLE (bit 16) and DX_CLIP_SPACE_DEF (bit 19,
  // clip-space Z in 0...W rather than -W...W).
  bool clip_disabled{};
  bool dx_clip_space{true};
  // PA_CL_CLIP_CNTL UCP_ENA_0-5: the user clip planes (PA_CL_UCP_n) in use;
  // none while clipping is disabled.
  std::uint8_t user_clip_planes{};
  // The lowest pixel row (exclusive) this draw can reach: the scissor bottom,
  // further limited by the viewport bottom while clipping is enabled. Render
  // targets are sized from it; the scissor alone is 8192 under Direct3D when
  // its scissor test is off.
  std::int32_t drawable_bottom{};
};

struct NativePipelineKey {
  std::uint64_t value{};
  friend bool operator==(const NativePipelineKey&, const NativePipelineKey&) = default;
};


struct MemExportStreamDescriptor {
  std::uint16_t constant_index{};
  std::uint32_t base_address_dwords{};
  std::uint32_t base_address_bytes{};
  std::uint32_t index_count{};
  Endian128 endian{Endian128::None};
  std::uint8_t format{};
  std::uint8_t number_format{};
  std::uint8_t element_size_bytes{};
  bool red_blue_swap{};
  bool valid{};
  std::string error{};

  [[nodiscard]] std::uint64_t size_bytes() const noexcept {
    return std::uint64_t(index_count) * element_size_bytes;
  }
};

struct MemExportRange {
  std::uint32_t base_address_dwords{};
  std::uint32_t size_bytes{};
};

// Backend-neutral CPU-side planning for Xenos shader memory export. This does
// not perform a readback: it validates the conventional stream constants and
// identifies the guest ranges that GPU writes may touch so native backends can
// keep the data GPU-resident and synchronize CPU visibility only on demand.
struct MemExportPlan {
  std::vector<MemExportStreamDescriptor> streams{};
  std::vector<MemExportRange> ranges{};
  std::uint8_t export_mask{};
  bool requires_dynamic_address_analysis{};
  bool valid{true};
  std::string error{};

  [[nodiscard]] bool has_writes() const noexcept { return export_mask != 0; }
};

// SQ_PROGRAM_CNTL and SQ_CONTEXT_MISC as a draw uses them.
struct ShaderProgramState {
  // SQ_PROGRAM_CNTL VS_EXPORT_MODE (bits 24-26).
  std::uint8_t vertex_export_mode{};
  // SQ_PROGRAM_CNTL PARAM_GEN (bit 18) and SQ_CONTEXT_MISC PARAM_GEN_POS
  // (bits 8-15): the pixel shader register the hardware fills with the
  // pixel's parameters (PsParamGen) instead of an interpolant.
  bool param_gen{};
  std::uint8_t param_gen_position{};

  // A multipass vertex shader only exports to memory; nothing rasterizes.
  [[nodiscard]] bool multipass() const noexcept { return vertex_export_mode == 7u; }
  // The sprite export modes put the point size in the second position
  // export's X.
  [[nodiscard]] bool vertex_point_size() const noexcept {
    return vertex_export_mode == 2u || vertex_export_mode == 5u;
  }
  // The interpolator replaced by PsParamGen, or kNoParamGen.
  static constexpr std::uint8_t kNoParamGen = 0xFF;
  [[nodiscard]] std::uint8_t param_gen_interpolator() const noexcept {
    return param_gen && param_gen_position < 16u ? param_gen_position : kNoParamGen;
  }
};

// The shader constant buffer: float constants, bool and loop constants,
// fetch constants, then per-draw native translation state
// (XenonDrawState[24]). A multiple of 256 bytes, as Direct3D 12 constant
// buffer views require.
inline constexpr std::size_t kShaderConstantBufferBytes = 9728;
inline constexpr std::size_t kDrawStateOffset = 9344;

struct DrawResourceState {
  EdramMode edram_mode{EdramMode::NoOperation};
  ShaderProgramState program{};
  std::array<RenderTargetDescriptor, 4> color_targets{};
  std::array<float, 4> blend_constant{};
  PixelControlState pixel_control{};
  CopyResolveState copy{};
  DepthTargetDescriptor depth_target{};
  PrimitiveAssemblyState primitive_assembly{};
  RasterState raster{};
  std::array<std::optional<TextureDescriptor>, 32> textures{};
  std::array<std::array<std::optional<VertexBufferDescriptor>, 3>, 32>
      vertex_buffers{};
  std::uint64_t generation{};
  [[nodiscard]] NativePipelineKey native_pipeline_key(
      const ir::DrawPacket& draw) const noexcept;
  [[nodiscard]] std::uint64_t pipeline_hash(
      const ir::DrawPacket& draw) const noexcept {
    return native_pipeline_key(draw).value;
  }
};

struct ResolveRectangle {
  std::int32_t left{};
  std::int32_t top{};
  std::int32_t right{};
  std::int32_t bottom{};
  bool valid{};

  [[nodiscard]] bool empty() const noexcept {
    return valid && (left >= right || top >= bottom);
  }
};

// Fully decoded, backend-neutral resolve policy. Native backends consume this
// instead of reinterpreting Xenos sample-selection and copy-control fields.
struct ResolvePlan {
  CopyResolveState copy{};
  ResolveRectangle rectangle{};
  MsaaSamples samples{MsaaSamples::X1};
  std::array<std::uint8_t, 4> host_sample_for_guest{0xFF, 0xFF, 0xFF, 0xFF};
  std::uint8_t guest_sample_mask{};
  std::uint8_t selected_sample_count{};
  std::uint8_t source_color_slot{};
  bool depth{};
  bool native_color_average{};
  bool valid{};
  std::string error{};
};

// Host-backend-neutral description of which Xenos color export locations are
// active for a draw. attachment_count deliberately preserves the highest
// enabled Xenos MRT slot + 1 rather than compacting the array: pixel shader
// export eN / SV_TargetN must remain attached to native color slot N.
struct ColorTargetPlan {
  std::array<bool, 4> enabled{};
  std::uint8_t enabled_mask{};
  std::uint8_t attachment_count{};
  bool contiguous{true};

  [[nodiscard]] bool any() const noexcept { return enabled_mask != 0; }
};

// A Xenos color target is written only when the pixel shader exports that
// color (bit N of shader_color_outputs is export oCN) and its write mask is
// non-zero; a target whose EDRAM base repeats a lower slot's is not bound
// either. Titles leave RB_COLOR_MASK open and RB_COLOR1-3_INFO pointing at
// tile 0 behind single-output shaders (AC6's cutscene scene), and binding
// those would alias one surface through several host slots.
[[nodiscard]] ColorTargetPlan plan_color_targets(
    const DrawResourceState& state, std::uint8_t shader_color_outputs) noexcept;

// The color exports (oC0-oC3) a pixel shader writes, as a 4-bit mask.
[[nodiscard]] std::uint8_t shader_color_output_mask(
    const ShaderReflection& reflection) noexcept;

// Whether a draw binds its depth/stencil target: a rasterizing draw (not a
// multipass vertex shader, which only exports to memory) in ColorDepth or
// DepthOnly mode, with a surface pitch and a scissor to size the target, that
// tests or writes depth or stencil. A depth target on the EDRAM base of a
// color target the draw writes (color_plan) is not bound: one set of EDRAM
// tiles cannot be held by a color and a depth image at once, and depth, the
// earlier pipeline stage, is the one dropped, as Xenia's render target cache
// does. AC6's Direct3D clears set color and D24S8 depth both at tile 0.
[[nodiscard]] bool depth_target_bound(const DrawResourceState& state,
                                      const ColorTargetPlan& color_plan) noexcept;

// Whether a draw runs its guest pixel shader: only in the ColorDepth EDRAM
// mode (RB_MODECONTROL). In DepthOnly the render backend takes the rasterized
// depth and the pixel shader is not executed - no color export, alpha test,
// alpha to mask, kill, oDepth or memory export - as Xenia and rexglue model
// it (xenos::EdramMode). Direct3D relies on it: its depth/stencil-only Clear
// sets DepthOnly and leaves RB_COLORCONTROL as the title had it, alpha test
// included, while every ColorDepth clear writes RB_COLORCONTROL itself (AC6's
// 208x144 radio/kill-cam inset clears its depth under the scene's alpha test
// GREATER with a clear color alpha of 0).
[[nodiscard]] constexpr bool pixel_shader_runs(const DrawResourceState& state) noexcept {
  return state.edram_mode == EdramMode::ColorDepth;
}

// What a draw's host pipeline depends on beyond its register state
// (DrawResourceState::native_pipeline_key): the host topology and the
// geometry expansion it needs, the native formats of the bound color targets,
// whether a depth target is bound and in which native format, the pixel
// shader variant the draw selected, and whether the shaders run with
// writable guest memory. Formats are API enumerations (DXGI_FORMAT,
// VkFormat) widened to 64 bits.
struct HostPipelineInputs {
  std::uint8_t topology{};
  bool rectangle_expansion{};
  bool point_sprites{};
  std::uint8_t color_count{};
  std::array<std::uint64_t, 4> color_formats{};
  bool depth_bound{};
  std::uint64_t depth_format{};
  // The pixel shader variant (float20e4 depth, per-sample, writable memory,
  // PsParamGen) by its variant key; none when the draw runs the shader as
  // loaded.
  bool pixel_variant{};
  std::uint64_t pixel_variant_key{};
  bool memexport_writable{};
};

// The key a draw's host pipeline is cached under. Every input is hashed in
// (FNV-1a over its bytes), never XORed into bit positions another input also
// uses: two draws share a pipeline only when every input matches.
[[nodiscard]] std::uint64_t host_pipeline_key(std::uint64_t state_hash,
                                              const HostPipelineInputs& inputs) noexcept;

// Xenos dual polygon mode can request a different representation for front and
// back faces. Modern pipelines expose one fill mode, so choose the most
// conservative visible representation (point < line < fill), matching the
// generic strategy used by native Xenos renderers. Non-dual/reserved modes are
// filled triangles.
[[nodiscard]] HostPolygonMode host_polygon_mode(
    const RasterState& raster) noexcept;

// Whether Xenos treats a primitive type as polygons, which face culling (and
// the per-face polygon state) applies to: the triangle, quad and polygon
// types. Points, lines and rectangle lists are not; a rectangle list is drawn
// whatever the cull mode, as the reference renderers do (games leave scene
// culling on for full-screen rectangle passes).
[[nodiscard]] bool primitive_is_polygonal(PrimitiveType type) noexcept;

// The rasterizer state a host pipeline gets for a draw: the guest's, with
// face culling off for a primitive type culling does not apply to.
[[nodiscard]] RasterState host_raster_state(const RasterState& raster,
                                            PrimitiveType type) noexcept;

// How guest clip-space Z becomes host depth, as Xenia derives it
// (draw_util::GetHostViewportInfo): the vertex shader first takes
// z * ndc_scale + w * ndc_offset - remapping an OpenGL-style -W...W to
// 0...W, flipping a reversed range, or applying the whole viewport Z
// transform when clipping is off - and the host viewport then maps 0...W to
// z_min...z_max, in guest depth units (a D24FS8 target halves them,
// host_viewport_depth). Host viewports need z_min <= z_max. A pixel shader
// that writes depth gets the full 0...1 range, which its depth is clamped to.
struct HostDepthTransform {
  float z_min{};
  float z_max{1.0f};
  float ndc_scale{1.0f};
  float ndc_offset{};
};
[[nodiscard]] HostDepthTransform host_depth_transform(const RasterState& raster,
                                                      bool pixel_shader_writes_depth) noexcept;

[[nodiscard]] PolygonOffsetState preferred_polygon_offset(
    const RasterState& raster, HostPrimitiveTopology topology) noexcept;

// Converts the Xenos absolute polygon offset to the units expected by modern
// floating-point host APIs. D24FS8 has three fewer mantissa bits than float32,
// while D24S8 uses the full unsigned 24-bit depth range.
[[nodiscard]] float scaled_polygon_offset_constant(
    float offset, DepthRenderTargetFormat format) noexcept;

// Converts the Xenos absolute polygon offset to the integer ULP count used by
// D3D12 rasterizer state. Float24 offsets are kept in multiples of eight so
// shader-side float24 quantization cannot erase the separation.
[[nodiscard]] std::int32_t integer_polygon_offset(
    float offset, DepthRenderTargetFormat format) noexcept;

[[nodiscard]] CopySampleSelect sanitize_copy_sample_select(
    CopySampleSelect selection, MsaaSamples samples, bool depth) noexcept;

// Identifies selections that cover every physical color sample. Backends must
// still use the shared Xenon averaging codec for deterministic results.
[[nodiscard]] bool is_full_color_resolve(CopySampleSelect selection,
                                         MsaaSamples samples) noexcept;

// D3D rasterization converts window coordinates to signed 16.8 fixed point
// with round-to-nearest-even, NaN-to-zero and saturation. Keeping this helper
// host-independent prevents one-pixel resolve/scissor differences.
[[nodiscard]] std::int32_t float_to_d3d_fixed_16_8(float value) noexcept;

// Extracts the covered copy-mode rectangle from the conventional three-float2
// Xenos resolve vertex stream, applies pixel-center/window/scissor state, and
// expands it to the hardware's 8x8 resolve granularity.
[[nodiscard]] ResolveRectangle decode_resolve_rectangle(
    const DrawResourceState& state,
    std::span<const std::byte> physical_memory,
    std::uint32_t physical_base = 0u) noexcept;

[[nodiscard]] ResolvePlan plan_resolve(
    const DrawResourceState& state,
    std::span<const std::byte> physical_memory,
    std::uint32_t physical_base = 0u);

// The sampler state a draw samples a fetch constant's texture with when its
// shaders' fetches override the constant's filters (Xenos fetch instructions
// carry their own mag/min/mip/aniso filters, "use the fetch constant's" by
// default): each field the override sets replaces the constant's.
[[nodiscard]] TextureDescriptor with_filter_override(TextureDescriptor descriptor,
                                                     const TextureFilterOverride& filters) noexcept;

// The filters one fetch constant is sampled with across a draw's shaders,
// `pixel` first: its own when they agree; otherwise marked conflicting, the
// pixel shader's kept (a host sampler per slot gives every fetch the same).
[[nodiscard]] std::optional<TextureFilterOverride> merge_texture_filters(
    const std::optional<TextureFilterOverride>& pixel,
    const std::optional<TextureFilterOverride>& vertex) noexcept;

// Decodes a texture fetch constant (six dwords, as in the fetch-constant
// registers or a Direct3D texture header in memory). Nullopt when the
// constant is not a texture fetch.
[[nodiscard]] std::optional<TextureDescriptor> decode_texture_fetch_constant(
    const std::array<std::uint32_t, 6>& words) noexcept;

class ResourceStateTracker {
 public:
  static constexpr std::uint32_t kFetchConstantBase = 0x4800;
  static constexpr std::uint32_t kFetchConstantDwords = 0x100;

  void reset() noexcept;
  void apply(const ir::RegisterWrite& write) noexcept;
  void apply(const ir::RegisterWriteRun& run) noexcept;
  [[nodiscard]] std::optional<TextureDescriptor> texture(
      std::uint32_t fetch_constant) const noexcept;
  [[nodiscard]] std::optional<VertexBufferDescriptor> vertex_buffer(
      std::uint32_t fetch_constant, std::uint32_t select) const noexcept;
  // The state every draw sees. Kept decoded between draws: only the parts
  // whose registers were written since the last snapshot are decoded again
  // (shader constant writes, most of a draw's, touch none of it).
  [[nodiscard]] DrawResourceState snapshot() const noexcept;
  // snapshot() without the texture and vertex fetch constants: the render
  // target, depth, raster and copy state alone, for per-draw observers. It
  // reads only registers 0x2000-0x3FFF and 0x4900 on (see apply()).
  [[nodiscard]] DrawResourceState snapshot_targets() const noexcept;
  [[nodiscard]] std::uint32_t register_value(std::uint32_t index) const noexcept {
    return index < registers_.size() ? registers_[index] : 0u;
  }
  [[nodiscard]] MemExportPlan plan_memexport(
      const DecodedShader& shader) const;
  // Packs the architectural constant register banks into the stable GPU 08
  // HLSL resource ABI. Returns false if the destination is too small.
  [[nodiscard]] bool write_constant_buffer(std::span<std::byte> destination) const noexcept;
  [[nodiscard]] std::uint64_t generation() const noexcept { return generation_; }

  // The constant buffer is tracked in 256-byte blocks, 38 of them. A register
  // write marks the block(s) its packed bytes live in with the write's
  // generation; a consumer remembers the generation it last synchronised to
  // (ConstantSync) and so learns which blocks changed since without anything
  // being consumed from the tracker (several consumers, and draws that stage
  // but never reach the GPU, are all safe).
  static constexpr std::size_t kConstantBlockBytes = 256;
  static constexpr std::size_t kConstantBlockCount =
      (kShaderConstantBufferBytes + kConstantBlockBytes - 1) / kConstantBlockBytes;
  static constexpr std::size_t kDrawStateFirstBlock = kDrawStateOffset / kConstantBlockBytes;
  static_assert(kConstantBlockCount <= 64, "block masks are 64 bits");
  using ConstantBlockMask = std::uint64_t;
  struct ConstantSync {
    std::uint64_t generation{};
    std::uint64_t resets{};
    bool valid{};
    void invalidate() noexcept { valid = false; }
  };
  // The blocks written since `sync` (every block when it is not valid). The
  // draw-state tail (blocks holding kDrawStateOffset on) is always included:
  // it is derived from many registers and patched per draw by the backend.
  [[nodiscard]] ConstantBlockMask constant_blocks_changed(const ConstantSync& sync) const noexcept;
  // Brings `staging` (the buffer `sync` describes: it must hold exactly what
  // the previous call left, or `sync` must be invalid) up to date with the
  // registers, rewriting only the changed blocks, and advances `sync`. The
  // result is the mask of blocks that changed; false when `staging` is too
  // small. Equivalent to write_constant_buffer() into a buffer holding the
  // result of the previous call.
  [[nodiscard]] bool update_constant_buffer(std::span<std::byte> staging, ConstantSync& sync,
                                            ConstantBlockMask& changed) const noexcept;

 private:
  // write_constant_buffer()'s sections: bools, loops and fetch constants
  // (bytes 8192..kDrawStateOffset), and the draw state tail.
  [[nodiscard]] ConstantBlockMask register_blocks_changed(const ConstantSync& sync) const noexcept;
  void pack_misc_constants(std::byte* destination) const noexcept;
  void pack_draw_state(std::byte* destination) const noexcept;
  std::array<std::uint32_t, RegisterFile::kRegisterCount> registers_{};
  std::uint64_t generation_{};
  // The generation of the last write to each 256-byte block of the constant
  // buffer (apply()).
  std::array<std::uint64_t, kConstantBlockCount> constant_block_generation_{};
  // reset() count: a consumer synchronised before a reset must refill.
  std::uint64_t resets_{};
  // snapshot()'s decoded state and what was written since it was decoded:
  // the target/raster/copy registers, and each texture slot (six fetch
  // constant dwords) and vertex fetch (two) by bit.
  mutable DrawResourceState decoded_{};
  mutable bool targets_dirty_{true};
  mutable std::uint32_t textures_dirty_{~0u};
  mutable std::array<std::uint32_t, 3> vertex_buffers_dirty_{~0u, ~0u, ~0u};
};

}  // namespace xenon::gpu

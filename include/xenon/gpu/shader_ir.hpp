#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "xenon/gpu/shader.hpp"

namespace xenon::gpu {

enum class ShaderInstructionKind : std::uint8_t { Alu, VertexFetch, TextureFetch };
enum class AddressingMode : std::uint8_t { LoopRelative, Absolute };
enum class AllocationType : std::uint8_t { None, Position, InterpolatorsOrColors, Memory };

struct Predicate {
  bool enabled{};
  bool condition{};
  bool clean{};
};

struct DecodedControlFlow {
  std::uint32_t index{};
  ControlFlowOpcode opcode{ControlFlowOpcode::Nop};
  std::uint32_t target{};
  std::uint32_t count{};
  std::uint32_t sequence{};
  std::uint32_t bool_constant{};
  std::uint32_t loop_constant{};
  AddressingMode addressing{AddressingMode::LoopRelative};
  Predicate predicate{};
  bool condition{};
  bool unconditional{};
  bool repeat{};
  bool yield{};
  AllocationType allocation{AllocationType::None};
  std::uint32_t allocation_size{};
};

struct AluSource {
  std::uint32_t index{};
  // Absolute component selects, two bits per component with X lowest (0xE4 is
  // .xyzw). The decoder resolves the microcode's component-relative encoding.
  std::uint8_t swizzle{};
  bool temporary{};
  bool relative{};
  bool absolute_value{};
  bool negate{};
};

struct AluInstruction {
  std::uint32_t address{};
  std::uint8_t vector_opcode{};
  std::uint8_t scalar_opcode{};
  std::uint8_t vector_destination{};
  std::uint8_t scalar_destination{};
  std::uint8_t vector_write_mask{};
  std::uint8_t scalar_write_mask{};
  bool export_data{};
  bool vector_destination_relative{};
  bool scalar_destination_relative{};
  bool vector_clamp{};
  bool scalar_clamp{};
  bool absolute_constants{};
  bool constant_address_register_relative{};
  Predicate predicate{};
  // Source 1-3. Scalar operations read source 3: `a` is its swizzled W and `b`
  // its swizzled X. The mulsc/addsc/subsc opcodes (42-47) read `a` from the
  // constant in source 3 and `b` from temporary scalar_constant_temporary.
  std::array<AluSource, 3> sources{};
  std::uint8_t scalar_constant_temporary{};
};

struct VertexFetchInstruction {
  std::uint32_t address{};
  std::uint8_t source_register{};
  std::uint8_t source_swizzle{};
  std::uint8_t destination_register{};
  std::uint16_t destination_swizzle{};
  std::uint8_t fetch_constant{};
  std::uint8_t fetch_constant_select{};
  std::uint8_t prefetch_count{};
  std::uint8_t data_format{};
  std::uint8_t stride_dwords{};
  std::int32_t offset_dwords{};
  std::int8_t exponent_adjust{};
  bool source_relative{};
  bool destination_relative{};
  bool mini_fetch{};
  bool signed_data{};
  bool normalized{};
  bool index_rounded{};
  Predicate predicate{};
};

// A texture fetch instruction's sampler filters (Xenos TextureFilter: 0
// point, 1 linear, 2 base map, 3 use the fetch constant's; AnisoFilter: 0
// off, 1-5 1:1 to 16:1, 7 use the fetch constant's). A field other than "use
// the fetch constant's" overrides the fetch constant for that fetch.
inline constexpr std::uint8_t kTextureFilterUseFetchConstant = 3;
inline constexpr std::uint8_t kAnisoFilterUseFetchConstant = 7;
// Distinct (fetch constant, filters) pairs one shader may sample with
// (ShaderReflection::sampler_bindings): the host has 32 sampler slots.
inline constexpr std::size_t kMaxSamplerBindings = 32;

struct TextureFilterOverride {
  std::uint8_t fetch_constant{};
  std::uint8_t mag_filter{kTextureFilterUseFetchConstant};
  std::uint8_t min_filter{kTextureFilterUseFetchConstant};
  std::uint8_t mip_filter{kTextureFilterUseFetchConstant};
  std::uint8_t aniso_filter{kAnisoFilterUseFetchConstant};

  [[nodiscard]] bool overrides() const noexcept {
    return mag_filter != kTextureFilterUseFetchConstant ||
           min_filter != kTextureFilterUseFetchConstant ||
           mip_filter != kTextureFilterUseFetchConstant ||
           aniso_filter != kAnisoFilterUseFetchConstant;
  }
  [[nodiscard]] bool same_filters(const TextureFilterOverride& other) const noexcept {
    return mag_filter == other.mag_filter && min_filter == other.min_filter &&
           mip_filter == other.mip_filter && aniso_filter == other.aniso_filter;
  }
};

struct TextureFetchInstruction {
  std::uint32_t address{};
  std::uint8_t opcode{};
  std::uint8_t source_register{};
  std::uint8_t source_swizzle{};
  std::uint8_t destination_register{};
  std::uint16_t destination_swizzle{};
  std::uint8_t fetch_constant{};
  std::uint8_t dimension{};
  std::int8_t lod_bias_sixteenths{};
  std::array<std::int8_t, 3> offsets_half_texels{};
  bool source_relative{};
  bool destination_relative{};
  bool unnormalized_coordinates{};
  bool fetch_valid_only{};
  bool use_computed_lod{};
  bool use_register_lod{};
  bool use_register_gradients{};
  // The instruction's own filters (TextureFilterOverride's encoding).
  std::uint8_t mag_filter{kTextureFilterUseFetchConstant};
  std::uint8_t min_filter{kTextureFilterUseFetchConstant};
  std::uint8_t mip_filter{kTextureFilterUseFetchConstant};
  std::uint8_t aniso_filter{kAnisoFilterUseFetchConstant};
  // For the fetches that sample (tfetch, getCompTexLOD, getWeights): the
  // shader's sampler binding (ShaderReflection::sampler_bindings) holding
  // its fetch constant and filters.
  std::uint8_t sampler_binding{};
  Predicate predicate{};
};

struct DecodedInstruction {
  ShaderInstructionKind kind{ShaderInstructionKind::Alu};
  bool serialize{};
  AluInstruction alu{};
  VertexFetchInstruction vertex_fetch{};
  TextureFetchInstruction texture_fetch{};
};

struct ShaderReflection {
  std::vector<std::uint16_t> float_constants{};
  std::vector<std::uint8_t> bool_constants{};
  std::vector<std::uint8_t> loop_constants{};
  std::vector<std::uint8_t> vertex_fetch_constants{};
  // The vertex fetch constants actually read, as fetch constant * 3 + select
  // (three 2-dword vertex fetch constants share each 6-dword slot).
  std::vector<std::uint8_t> vertex_fetches{};
  std::vector<std::uint8_t> texture_fetch_constants{};
  // The shader's sampler bindings: each distinct (fetch constant, filters)
  // pair its sampling fetches (tfetch, getCompTexLOD, getWeights) use, in
  // first-use order, "use the fetch constant's" included;
  // TextureFetchInstruction::sampler_binding indexes it. Fetches of one
  // constant with different filters get bindings of their own, which a draw
  // gives separate host samplers (plan_sampler_bindings()). At most 32.
  std::vector<TextureFilterOverride> sampler_bindings{};
  std::vector<std::uint8_t> exports{};
  // Float-constant indices used by the conventional Xenos eA memexport
  // address setup pattern (mad eA, r#, const0100, c#). Stage selection is
  // applied later by ResourceStateTracker when reading the architectural
  // constant banks.
  std::vector<std::uint16_t> memexport_stream_constants{};
  std::uint32_t temporary_register_count{};
  std::uint32_t position_exports{};
  std::uint32_t interpolator_exports{};
  std::uint32_t color_exports{};
  std::uint32_t memory_exports{};
  std::uint8_t memory_export_mask{};
  bool writes_export_address{};
  // At least one eA write did not match the statically recoverable SDK MAD
  // pattern, so execution-time analysis may be needed even if other stream
  // constants were recovered successfully.
  bool requires_dynamic_memexport_address{};
  bool uses_predication{};
  bool uses_loops{};
  bool uses_dynamic_addressing{};
  bool kills_pixels{};
  bool writes_depth{};
};

struct DecodedShader {
  ShaderStage stage{ShaderStage::Vertex};
  std::uint64_t source_hash{};
  std::uint32_t start_slot{};
  std::vector<DecodedControlFlow> control_flow{};
  std::vector<DecodedInstruction> instructions{};
  ShaderReflection reflection{};
  std::vector<std::string> diagnostics{};
  bool complete{};
};

class ShaderDecoder {
 public:
  [[nodiscard]] static DecodedShader decode(const ShaderProgram& program);
};

}  // namespace xenon::gpu

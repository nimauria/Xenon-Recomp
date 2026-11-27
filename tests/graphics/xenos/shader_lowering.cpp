#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "xenon/gpu/shader_ir.hpp"
#include "xenon/gpu/shader_translation.hpp"

namespace {

xenon::gpu::DecodedShader make_pixel_shader(bool writes_depth) {
  using namespace xenon::gpu;
  DecodedShader shader{};
  shader.stage = ShaderStage::Pixel;
  shader.source_hash = 0x1020304050607080ull;
  shader.complete = true;
  shader.reflection.temporary_register_count = 1;
  shader.reflection.writes_depth = writes_depth;

  DecodedControlFlow cf{};
  cf.index = 0;
  cf.opcode = ControlFlowOpcode::ExecEnd;
  cf.target = 0;
  cf.count = writes_depth ? 1u : 0u;
  shader.control_flow.push_back(cf);

  if (writes_depth) {
    DecodedInstruction instruction{};
    instruction.kind = ShaderInstructionKind::Alu;
    instruction.alu.address = 0;
    instruction.alu.export_data = true;
    instruction.alu.vector_destination = 61;
    instruction.alu.scalar_destination = 7;  // Must be ignored for an export.
    instruction.alu.vector_write_mask = 0x1;
    instruction.alu.scalar_write_mask = 0x2;
    for (auto& source : instruction.alu.sources) {
      source.temporary = true;
      source.index = 0;
      source.swizzle = 0;
    }
    shader.instructions.push_back(instruction);
  }
  return shader;
}



xenon::gpu::DecodedShader make_memexport_vertex_shader() {
  using namespace xenon::gpu;
  DecodedShader shader{};
  shader.stage = ShaderStage::Vertex;
  shader.source_hash = 0x4D454D4558504F52ull;
  shader.complete = true;
  shader.reflection.temporary_register_count = 1;
  shader.reflection.memory_exports = 1;
  shader.reflection.memory_export_mask = 0x1;
  shader.reflection.writes_export_address = true;
  shader.reflection.memexport_stream_constants.push_back(4);

  DecodedControlFlow exec{};
  exec.index = 0;
  exec.opcode = ControlFlowOpcode::Exec;
  exec.target = 0;
  exec.count = 2;
  shader.control_flow.push_back(exec);

  DecodedControlFlow allocation{};
  allocation.index = 1;
  allocation.opcode = ControlFlowOpcode::Alloc;
  allocation.allocation = AllocationType::Memory;
  allocation.allocation_size = 1;
  shader.control_flow.push_back(allocation);

  DecodedControlFlow end{};
  end.index = 2;
  end.opcode = ControlFlowOpcode::ExecEnd;
  end.target = 2;
  end.count = 0;
  shader.control_flow.push_back(end);

  DecodedInstruction address{};
  address.kind = ShaderInstructionKind::Alu;
  address.alu.address = 0;
  address.alu.export_data = true;
  address.alu.vector_destination = 32;
  address.alu.vector_write_mask = 0xF;
  for (auto& source : address.alu.sources) {
    source.temporary = true;
    source.index = 0;
  }
  shader.instructions.push_back(address);

  DecodedInstruction data = address;
  data.alu.address = 1;
  data.alu.vector_destination = 33;
  shader.instructions.push_back(data);
  return shader;
}

void test_explicit_guest_depth_export() {
  using namespace xenon::gpu;
  const auto lowered = HlslShaderLowerer::lower(make_pixel_shader(true));
  assert(lowered.complete);
  assert(lowered.hlsl.find("float depth : SV_Depth") != std::string::npos);
  assert(lowered.hlsl.find("float xenon_depth = e[61].x") != std::string::npos);
  assert(lowered.hlsl.find("e[61].x = pv.x") != std::string::npos);
  assert(lowered.hlsl.find("e[61].y = ps_new.y") != std::string::npos);
  assert(lowered.hlsl.find("e[7].y = ps_new.y") == std::string::npos);
  assert(lowered.hlsl.find("xenon_quantize_float20e4(xenon_depth") ==
         std::string::npos);
}

void test_implicit_float20_depth_variant() {
  using namespace xenon::gpu;
  ShaderLoweringOptions options{};
  options.pixel_depth_output = PixelDepthOutputMode::Float20e4NearestEven;
  options.force_sample_frequency = true;
  const auto lowered = HlslShaderLowerer::lower(make_pixel_shader(false), options);
  assert(lowered.complete);
  assert(lowered.hlsl.find("uint sample_index : SV_SampleIndex") !=
         std::string::npos);
  assert(lowered.hlsl.find("float xenon_depth = input.position.z") !=
         std::string::npos);
  // Regression (AC6 black campaign opening): the host D24FS8 buffer holds
  // half the guest depth, as clears and loads write it, so the variant must
  // round in guest space and store half: interpolated Z (from the halved
  // viewport range) is doubled first, then the 20e4 value is halved.
  assert(lowered.hlsl.find("xenon_depth *= 2.0;") != std::string::npos);
  assert(lowered.hlsl.find("xenon_depth = xenon_quantize_float20e4(xenon_depth, true) * 0.5;") !=
         std::string::npos);
  assert(lowered.hlsl.find("input.sample_index == 0xFFFFFFFFu") !=
         std::string::npos);
}

// A shader exporting depth on a D24FS8 target: oDepth is guest depth, so it
// is clamped as the viewport would clamp it, not doubled, before rounding.
void test_exported_depth_float20_variant() {
  using namespace xenon::gpu;
  ShaderLoweringOptions options{};
  options.pixel_depth_output = PixelDepthOutputMode::Float20e4NearestEven;
  const auto lowered = HlslShaderLowerer::lower(make_pixel_shader(true), options);
  assert(lowered.complete);
  assert(lowered.hlsl.find("float xenon_depth = e[61].x") != std::string::npos);
  assert(lowered.hlsl.find("xenon_depth = saturate(xenon_depth);") != std::string::npos);
  assert(lowered.hlsl.find("xenon_depth *= 2.0;") == std::string::npos);
  assert(lowered.hlsl.find("xenon_quantize_float20e4(xenon_depth, true) * 0.5;") !=
         std::string::npos);
}

void test_float20_truncation_variant() {
  using namespace xenon::gpu;
  ShaderLoweringOptions options{};
  options.pixel_depth_output = PixelDepthOutputMode::Float20e4Truncate;
  const auto lowered = HlslShaderLowerer::lower(make_pixel_shader(false), options);
  assert(lowered.complete);
  assert(lowered.hlsl.find("xenon_depth = xenon_quantize_float20e4(xenon_depth, false) * 0.5;") !=
         std::string::npos);

  assert(lowered.hlsl.find("SV_SampleIndex") == std::string::npos);
}


// The DepthOnly EDRAM mode does not run the guest pixel shader
// (ShaderLoweringOptions::depth_only_pass): no guest program, color export,
// alpha test, alpha to mask, kill or oDepth reaches the host stage, which
// writes the rasterized depth (rounded for D24FS8) or nothing at all. AC6's
// inset depth clears ran in DepthOnly under alpha test GREATER with alpha 0;
// applying the alpha test dropped them.
void test_depth_only_pass_skips_the_guest_program() {
  using namespace xenon::gpu;
  ShaderLoweringOptions options{};
  options.depth_only_pass = true;
  options.pixel_depth_output = PixelDepthOutputMode::Float20e4NearestEven;
  options.force_sample_frequency = true;
  // A shader exporting oDepth: its export is ignored for the rasterized depth.
  const auto lowered = HlslShaderLowerer::lower(make_pixel_shader(true), options);
  assert(lowered.complete);
  assert(lowered.hlsl.find("discard") == std::string::npos);
  assert(lowered.hlsl.find("xenon_alpha_to_mask(e[0]") == std::string::npos);
  assert(lowered.hlsl.find("e[61]") == std::string::npos);
  assert(lowered.hlsl.find("SV_Target") == std::string::npos);
  assert(lowered.hlsl.find("output.coverage = 0xFFFFFFFFu;") != std::string::npos);
  assert(lowered.hlsl.find("float xenon_depth = input.position.z") != std::string::npos);
  assert(lowered.hlsl.find("xenon_depth *= 2.0;") != std::string::npos);
  assert(lowered.hlsl.find("xenon_quantize_float20e4(xenon_depth, true) * 0.5;") !=
         std::string::npos);
  assert(lowered.hlsl.find("input.sample_index == 0xFFFFFFFFu") != std::string::npos);
  assert(lowered.hlsl.find("#define XENON_MEMORY_RW") == std::string::npos);
  // The inputs link as a guest pixel shader's do.
  assert(lowered.hlsl.find("float4 i15 : TEXCOORD15;") != std::string::npos);
  assert(lowered.hlsl.find("float depth : SV_Depth;") != std::string::npos);

  // Native depth: the rasterized depth needs no export.
  ShaderLoweringOptions native{};
  native.depth_only_pass = true;
  const auto plain = HlslShaderLowerer::lower(make_pixel_shader(false), native);
  assert(plain.complete);
  assert(plain.hlsl.find("SV_Depth") == std::string::npos);
  assert(plain.hlsl.find("discard") == std::string::npos);

  // The guest program is not executed, so one that cannot be lowered does
  // not stop the pass.
  auto incomplete = make_pixel_shader(false);
  incomplete.complete = false;
  assert(HlslShaderLowerer::lower(incomplete, native).complete);
  assert(!HlslShaderLowerer::lower(incomplete).complete);

  // Without the option the alpha test stays in the translated shader.
  auto color = make_pixel_shader(false);
  color.reflection.exports = {0};
  assert(HlslShaderLowerer::lower(color).hlsl.find("discard") != std::string::npos);
}

void test_memexport_gpu_write_lowering() {
  using namespace xenon::gpu;
  const auto lowered = HlslShaderLowerer::lower(make_memexport_vertex_shader());
  assert(lowered.complete);
  assert(lowered.hlsl.find("#define XENON_MEMORY_RW 1") != std::string::npos);
  assert(lowered.hlsl.find("RWByteAddressBuffer XenonGuestMemory : register(u0)") !=
         std::string::npos);
  assert(lowered.hlsl.find("xenon_memexport_flush") != std::string::npos);
  assert(lowered.hlsl.find("InterlockedAnd") != std::string::npos);
  assert(lowered.hlsl.find("XenonGuestMemory.Store4") != std::string::npos);
  assert(lowered.hlsl.find("memexport_written_mask |= 1u") != std::string::npos);
  assert(lowered.hlsl.find("memexport_written_mask=0u; e[32]=0.0.xxxx") !=
         std::string::npos);
}

void test_non_memexport_guest_memory_stays_read_only() {
  using namespace xenon::gpu;
  const auto lowered = HlslShaderLowerer::lower(make_pixel_shader(false));
  assert(lowered.complete);
  assert(lowered.hlsl.find("ByteAddressBuffer XenonGuestMemory : register(t0)") !=
         std::string::npos);
  assert(lowered.hlsl.find("#define XENON_MEMORY_RW 1") ==
         std::string::npos);
}


xenon::gpu::DecodedInstruction make_alu(std::uint32_t address) {
  using namespace xenon::gpu;
  DecodedInstruction instruction{};
  instruction.kind = ShaderInstructionKind::Alu;
  instruction.alu.address = address;
  instruction.alu.scalar_opcode = 50;
  for (auto& source : instruction.alu.sources) {
    source.temporary = true;
    source.swizzle = 0xE4;
  }
  return instruction;
}

xenon::gpu::DecodedShader make_alu_shader(xenon::gpu::ShaderStage stage,
                                          std::vector<xenon::gpu::DecodedInstruction> alus) {
  using namespace xenon::gpu;
  DecodedShader shader{};
  shader.stage = stage;
  shader.source_hash = 0x414C5553ull;
  shader.complete = true;
  shader.reflection.temporary_register_count = 4;
  DecodedControlFlow cf{};
  cf.opcode = ControlFlowOpcode::ExecEnd;
  cf.count = static_cast<std::uint32_t>(alus.size());
  shader.control_flow.push_back(cf);
  shader.instructions = std::move(alus);
  return shader;
}

// Microcode through the decoder: the AC6 boot logo's dp2add position
// transform and frcs, plus a mulsc. Scalar operations must read source 3
// (with `a` its swizzled W), never source 1.
void test_decoded_scalar_operations_read_source_three() {
  using namespace xenon::gpu;
  const std::vector<std::uint32_t> words = {
      // exec_end, four ALU instructions at slot 1.
      1u | (4u << 12), std::uint32_t(ControlFlowOpcode::ExecEnd) << 12, 0u,
      // dp2add e62.x, r0.yz, c40.xy, c40.w
      62u | (1u << 15) | (1u << 16) | (50u << 26), 0x1Bu | (0xB0u << 8) | (0xC5u << 16),
      40u | (40u << 8) | (17u << 24) | (1u << 31),
      // frcs r0.x, r0.x (vector max with an empty write mask)
      (1u << 20) | (11u << 26), 0x6Cu, (2u << 24) | (7u << 29),
      // mulsc r4.x, c9.w, r23.x
      (4u << 8) | (1u << 20) | (43u << 26), 0x14u,
      9u | (2u << 24) | (1u << 29) | (1u << 30) | (1u << 31),
      // sin r3.x, r1.y with the vector unit reading other registers
      (3u << 8) | (1u << 20) | (48u << 26), 0x01u | (0u << 8) | (0u << 16),
      1u | (2u << 8) | (0u << 16) | (2u << 24) | (7u << 29)};
  const auto decoded = ShaderDecoder::decode(ShaderProgram(ShaderStage::Vertex, words));
  assert(decoded.complete);
  const auto lowered = HlslShaderLowerer::lower(decoded);
  if (!lowered.complete) {
    for (const auto& diagnostic : lowered.diagnostics) std::cerr << diagnostic << '\n';
  }
  assert(lowered.complete);
  const auto& hlsl = lowered.hlsl;
  // No temporary is addressed relative to aL: each is a variable of its own
  // (the array cost SPIR-V legalization most of a compile).
  assert(hlsl.find("float4 r[64]") == std::string::npos);
  assert(hlsl.find("float4 r_0=0.0.xxxx, r_1=0.0.xxxx") != std::string::npos);
  assert(hlsl.find("float4 s0 = r_0.yzzz;") != std::string::npos);
  assert(hlsl.find("float4 s1 = XenonFloatConstants[((40) & 255)].xyyy;") != std::string::npos);
  assert(hlsl.find("float4 s2 = XenonFloatConstants[((40) & 255)].wwww;") != std::string::npos);
  assert(hlsl.find("float4 s2 = r_0.xxxx;") != std::string::npos);
  // Each instruction carries its own operation: frcs takes source 3's W.
  assert(hlsl.find("scalar op 11") != std::string::npos);
  assert(hlsl.find("v = x - floor(x);") != std::string::npos);
  assert(hlsl.find("float4 s2 = XenonFloatConstants[((9) & 255)].xzww;") != std::string::npos);
  assert(hlsl.find("float4 s3t = r_23.xzww;") != std::string::npos);
  assert(hlsl.find("scalar op 43") != std::string::npos);
  assert(hlsl.find("float4 b = s3t;") != std::string::npos);
  assert(hlsl.find("v = xenon_legacy_mul(x, b.x);") != std::string::npos);
  // sin reads r1's swizzled W: relative field 1 in X makes it .yyzw... and the
  // W field 0 makes `a` = (0 + 3) & 3 = W.
  assert(hlsl.find("float4 s2 = r_1.yyzw;") != std::string::npos);
  assert(hlsl.find("scalar op 48") != std::string::npos);
  assert(hlsl.find("v = sin(x);") != std::string::npos);
  // The scalar operand is always source 3 (s2), never the vector unit's s0.
  assert(hlsl.find("float x = s2.w;") != std::string::npos);
  assert(hlsl.find("float x = s0") == std::string::npos);
  // No instruction calls a generic every-opcode function any more.
  assert(hlsl.find("xenon_vector_op") == std::string::npos);
  assert(hlsl.find("xenon_scalar_op") == std::string::npos);
}

// Export write masks: both bits give 1.0, neither bit with scalar_dest_rel
// gives 0.0, otherwise each unit writes its own components.
void test_export_constant_components() {
  using namespace xenon::gpu;
  auto alu = make_alu(0);
  alu.alu.export_data = true;
  alu.alu.vector_destination = 62;
  alu.alu.vector_write_mask = 0x3;
  alu.alu.scalar_write_mask = 0x6;
  alu.alu.scalar_destination_relative = true;
  const auto lowered =
      HlslShaderLowerer::lower(make_alu_shader(ShaderStage::Vertex, {alu}));
  assert(lowered.complete);
  const auto& hlsl = lowered.hlsl;
  assert(hlsl.find("e[62].x = pv.x;") != std::string::npos);
  assert(hlsl.find("e[62].y = (1.0).xxxx.y;") != std::string::npos);
  assert(hlsl.find("e[62].y = pv.y;") == std::string::npos);
  assert(hlsl.find("e[62].y = ps_new.y;") == std::string::npos);
  assert(hlsl.find("e[62].z = ps_new.z;") != std::string::npos);
  assert(hlsl.find("e[62].w = (0.0).xxxx.w;") != std::string::npos);

  alu.alu.scalar_destination_relative = false;
  const auto unchanged =
      HlslShaderLowerer::lower(make_alu_shader(ShaderStage::Vertex, {alu}));
  assert(unchanged.hlsl.find("e[62].w =") == std::string::npos);
}

// A vector kill must discard even though the co-issued scalar operation runs
// after it.
void test_vector_kill_is_not_cleared_by_scalar_operation() {
  using namespace xenon::gpu;
  auto alu = make_alu(0);
  alu.alu.vector_opcode = 24;  // kill_eq
  const auto lowered =
      HlslShaderLowerer::lower(make_alu_shader(ShaderStage::Pixel, {alu}));
  assert(lowered.complete);
  // The vector unit sets vector_killed; the scalar unit only ever writes
  // scalar_killed, so it cannot clear the vector kill.
  const auto set = lowered.hlsl.find("vector_killed = any(s0 == s1);");
  assert(set != std::string::npos);
  // Nothing after the vector operation assigns vector_killed again.
  assert(lowered.hlsl.find("vector_killed =", set + 1) == std::string::npos);
  assert(lowered.hlsl.find("bool vector_killed = false, scalar_killed = false;") <
         set);
  assert(lowered.hlsl.find("if (vector_killed || scalar_killed) discard;") !=
         std::string::npos);
}

// Relative temporaries add aL. Relative constants add a0 only when the ALU
// instruction's const_address_register_relative bit is set.
void test_relative_addressing_registers() {
  using namespace xenon::gpu;
  auto alu = make_alu(0);
  alu.alu.vector_write_mask = 0xF;
  alu.alu.vector_destination = 1;
  alu.alu.sources[0].relative = true;
  alu.alu.sources[1].temporary = false;
  alu.alu.sources[1].index = 12;
  alu.alu.sources[1].relative = true;
  alu.alu.constant_address_register_relative = true;
  auto loop_relative = alu;
  loop_relative.alu.address = 1;
  loop_relative.alu.constant_address_register_relative = false;
  const auto lowered = HlslShaderLowerer::lower(
      make_alu_shader(ShaderStage::Vertex, {alu, loop_relative}));
  assert(lowered.complete);
  const auto& hlsl = lowered.hlsl;
  assert(hlsl.find("float4 s0 = r[(0 + aL) & 63].xyzw;") != std::string::npos);
  // A shader that indexes its temporaries keeps them in an array, every
  // reference included.
  assert(hlsl.find("float4 r[64];") != std::string::npos);
  assert(hlsl.find("r_0") == std::string::npos);
  assert(hlsl.find("XenonFloatConstants[((12 + a0) & 255)]") != std::string::npos);
  assert(hlsl.find("XenonFloatConstants[((12 + aL) & 255)]") != std::string::npos);
  assert(hlsl.find("+ ar") == std::string::npos);
}

// The scalar helper follows the Xenos result values: setp_* write 0.0 when the
// predicate becomes true, and maxas loads a0 from `a`, not the maximum.
void test_scalar_helper_semantics() {
  using namespace xenon::gpu;
  const auto lower_ops = [](unsigned vector_opcode, unsigned scalar_opcode) {
    auto alu = make_alu(0);
    alu.alu.vector_opcode = static_cast<std::uint8_t>(vector_opcode);
    alu.alu.scalar_opcode = static_cast<std::uint8_t>(scalar_opcode);
    const auto lowered = HlslShaderLowerer::lower(make_alu_shader(ShaderStage::Vertex, {alu}));
    assert(lowered.complete);
    return lowered.hlsl;
  };
  // setp_eq: the predicate becomes x == 0, and the result is 0.0 when it does.
  assert(lower_ops(0, 27).find("p0 = x == 0.0; v = p0 ? 0.0 : 1.0;") != std::string::npos);
  // maxas rounds `a` (source 3's W) into a0; maxasf floors it. The result is
  // the maximum.
  assert(lower_ops(0, 23).find("a0 = (int)clamp(floor(x + 0.5), -256.0, 255.0); v = x >= y ? x : y;") !=
         std::string::npos);
  assert(lower_ops(0, 24).find("a0 = (int)clamp(floor(x), -256.0, 255.0); v = x >= y ? x : y;") !=
         std::string::npos);
  // rsq_ff / sqrt take the operand as it is, never its absolute value.
  for (const unsigned op : {20u, 21u, 22u, 40u}) {
    const auto hlsl = lower_ops(0, op);
    assert(hlsl.find("rsqrt(abs(") == std::string::npos);
    assert(hlsl.find("sqrt(abs(") == std::string::npos);
  }
  // setp_inv and friends never invert p0 in place.
  for (unsigned op = 27; op <= 34; ++op) assert(lower_ops(0, op).find("p0=!p0") == std::string::npos);
  // cube reads the direction from source 1 as .z_xy.
  assert(lower_ops(18, 50).find("float x = s0.z, y = s0.w, z = s0.x;") != std::string::npos);
}

void test_forced_writable_guest_memory_variant() {
  using namespace xenon::gpu;
  ShaderLoweringOptions options{};
  options.force_guest_memory_rw = true;
  const auto lowered = HlslShaderLowerer::lower(make_pixel_shader(false), options);
  assert(lowered.complete);
  assert(lowered.hlsl.find("RWByteAddressBuffer XenonGuestMemory : register(u0)") !=
         std::string::npos);
  assert(lowered.hlsl.find("xenon_memexport_flush") == std::string::npos);
}


}  // namespace

int main() {
  test_explicit_guest_depth_export();
  test_implicit_float20_depth_variant();
  test_float20_truncation_variant();
  test_exported_depth_float20_variant();
  test_depth_only_pass_skips_the_guest_program();
  test_memexport_gpu_write_lowering();
  test_non_memexport_guest_memory_stays_read_only();
  test_forced_writable_guest_memory_variant();
  test_decoded_scalar_operations_read_source_three();
  test_export_constant_components();
  test_vector_kill_is_not_cleared_by_scalar_operation();
  test_relative_addressing_registers();
  test_scalar_helper_semantics();
  std::cout << "xenon_shader_lowering_tests: ok\n";
}

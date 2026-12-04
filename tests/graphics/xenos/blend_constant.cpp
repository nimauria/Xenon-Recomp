#include <array>
#include <cassert>
#include <iostream>

#include "xenon/gpu/blend_constant.hpp"
#include "xenon/gpu/failure_log.hpp"

using xenon::gpu::BlendFactor;
using xenon::gpu::BlendState;
using xenon::gpu::shared_blend_factor_constant;

namespace {

constexpr std::array<float, 4> kConstant{0.1f, 0.2f, 0.3f, 0.75f};

BlendState blend(BlendFactor source, BlendFactor destination, bool enabled = true) {
  BlendState state{};
  state.color_source = source;
  state.color_destination = destination;
  state.alpha_source = BlendFactor::One;
  state.alpha_destination = BlendFactor::Zero;
  state.enabled = enabled;
  return state;
}

// Regression: D3D12 maps guest CONSTANT_ALPHA to BLEND_FACTOR, which reads the
// constant's RGB. The guest constant was passed through, so a colour slot
// fading by the constant's alpha blended by its red, green and blue instead.
void test_constant_alpha_broadcasts_alpha() {
  const std::array<BlendState, 1> blends{
      blend(BlendFactor::ConstantAlpha, BlendFactor::InvConstantAlpha)};
  const auto host = shared_blend_factor_constant(blends, kConstant);
  assert(host.exact);
  for (const float channel : host.value) assert(channel == 0.75f);
  std::cout << "  [PASS] constant alpha in a colour slot sets (a, a, a, a)\n";
}

void test_constant_colour_and_other_factors_pass_through() {
  const std::array<BlendState, 2> colour{
      blend(BlendFactor::ConstantColor, BlendFactor::InvConstantColor),
      blend(BlendFactor::SrcAlpha, BlendFactor::InvSrcAlpha)};
  auto host = shared_blend_factor_constant(colour, kConstant);
  assert(host.exact && host.value == kConstant);

  // Constant alpha only in the alpha equation: BLEND_FACTOR's alpha is right.
  BlendState alpha_only = blend(BlendFactor::One, BlendFactor::Zero);
  alpha_only.alpha_source = BlendFactor::ConstantAlpha;
  host = shared_blend_factor_constant(std::array<BlendState, 1>{alpha_only}, kConstant);
  assert(host.exact && host.value == kConstant);

  // A disabled slot's factors are not used.
  const std::array<BlendState, 1> disabled{
      blend(BlendFactor::ConstantAlpha, BlendFactor::Zero, false)};
  host = shared_blend_factor_constant(disabled, kConstant);
  assert(host.exact && host.value == kConstant);
  std::cout << "  [PASS] constant colour, alpha-equation and disabled slots keep the constant\n";
}

void test_both_constant_factors_are_reported() {
  const std::array<BlendState, 2> both{
      blend(BlendFactor::ConstantAlpha, BlendFactor::Zero),
      blend(BlendFactor::One, BlendFactor::ConstantColor)};
  const auto host = shared_blend_factor_constant(both, kConstant);
  assert(!host.exact && host.value == kConstant);
  std::cout << "  [PASS] constant colour and alpha together are reported as inexact\n";
}

// GpuUnsupportedCensus keys: distinct blend configurations stay distinct, and
// separate front/back stencil state is a conflict only where the host cannot
// express it.
void test_census_keys_and_stencil_conflicts() {
  using namespace xenon::gpu;
  const std::array<BlendState, 1> a{blend(BlendFactor::ConstantAlpha, BlendFactor::ConstantColor)};
  const std::array<BlendState, 1> b{blend(BlendFactor::ConstantColor, BlendFactor::ConstantAlpha)};
  assert(blend_census_key(a) != blend_census_key(b));
  assert(!describe_inexact_blend(a).empty());
  GpuUnsupportedCensus census;
  for (int i = 0; i < 3; ++i)
    census.record(GpuUnsupportedKind::BlendState, blend_census_key(a),
                  [&] { return describe_inexact_blend(a); });
  census.record(GpuUnsupportedKind::BlendState, blend_census_key(b),
                [&] { return describe_inexact_blend(b); });
  const auto entries = census.configurations();
  assert(entries.size() == 2 && entries[0].count == 3 && entries[1].count == 1);
  for (std::uint64_t i = 0; i < GpuUnsupportedCensus::kMaxConfigurations + 5; ++i)
    census.record(GpuUnsupportedKind::SamplerBehavior, {i, 0}, [] { return "x"; });
  assert(census.configurations().size() == GpuUnsupportedCensus::kMaxConfigurations);
  assert(census.unlisted(GpuUnsupportedKind::SamplerBehavior) == 7);
  assert(census.unlisted(GpuUnsupportedKind::BlendState) == 0);

  DepthTargetDescriptor depth{};
  depth.stencil_enabled = true;
  depth.stencil_back_reference = 1;
  assert(stencil_face_conflict(depth, false) == 0);  // back face state off: front applies
  depth.backface_stencil_enabled = true;
  assert(stencil_face_conflict(depth, false) == kStencilReferencesDiffer);
  assert(stencil_face_conflict(depth, true) == 0);
  depth.stencil_back_write_mask = 0x0F;
  assert(stencil_face_conflict(depth, false) ==
         (kStencilReferencesDiffer | kStencilWriteMasksDiffer));
  std::cout << "  [PASS] distinct configurations are counted apart; stencil conflicts\n";
}

}  // namespace

int main() {
  std::cout << "Shared blend-factor constant tests\n";
  test_constant_alpha_broadcasts_alpha();
  test_constant_colour_and_other_factors_pass_through();
  test_both_constant_factors_are_reported();
  test_census_keys_and_stencil_conflicts();
  return 0;
}

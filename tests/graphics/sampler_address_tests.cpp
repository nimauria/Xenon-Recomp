// Xenos texture clamp modes and border colours in host terms
// (xenon/gpu/sampler_address.hpp, sampler_state.hpp), shared by the D3D12 and
// Vulkan backends and the shader translator.

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>

#include "xenon/gpu/sampler_address.hpp"
#include "xenon/gpu/sampler_state.hpp"

namespace gpu = xenon::gpu;

namespace {

// The texel a point sample of a `size`-texel row reads at normalized
// coordinate `c` under the addressing Xenon gives clamp mode `clamp`: the
// shader's coordinate transform, then the host address mode. -1: the border.
int sampled_texel(std::uint8_t clamp, float c, int size) {
  const auto addressing = gpu::xenos_axis_addressing(clamp);
  switch (addressing.transform) {
    case gpu::SamplerCoordinateTransform::None: break;
    case gpu::SamplerCoordinateTransform::Clamp: c = std::clamp(c, 0.0f, 1.0f); break;
    case gpu::SamplerCoordinateTransform::MirrorClamp: c = (std::min)(std::fabs(c), 1.0f); break;
    case gpu::SamplerCoordinateTransform::Mirror: c = std::fabs(c); break;
  }
  const int texel = static_cast<int>(std::floor(c * float(size)));
  switch (addressing.host) {
    case gpu::SamplerAddress::Wrap: return ((texel % size) + size) % size;
    case gpu::SamplerAddress::Mirror: {
      const int period = 2 * size;
      const int m = ((texel % period) + period) % period;
      return m < size ? m : period - 1 - m;
    }
    case gpu::SamplerAddress::ClampToEdge: return std::clamp(texel, 0, size - 1);
    case gpu::SamplerAddress::ClampToBorder: return texel < 0 || texel >= size ? -1 : texel;
  }
  return -2;
}

// The eight SQ_TEX_CLAMP modes sample the texels their definitions give
// (point filtering, 4-texel row). Regression: the halfway and mirror-border
// modes used to take the nearest host mode, so AC6's mirror-once-to-border
// sampling repeated the edge texel where the border belongs.
void test_every_xenos_clamp_mode_samples_its_definition() {
  constexpr int n = 4;
  assert(sampled_texel(0, -0.1f, n) == 3 && sampled_texel(0, 1.1f, n) == 0);   // wrap
  assert(sampled_texel(1, -0.1f, n) == 0 && sampled_texel(1, 1.1f, n) == 3);   // mirror
  assert(sampled_texel(2, -3.0f, n) == 0 && sampled_texel(2, 3.0f, n) == 3);   // edge
  // 3 mirror once to the last texel: one reflection, then the edge.
  assert(sampled_texel(3, -0.3f, n) == 1 && sampled_texel(3, -3.0f, n) == 3 &&
         sampled_texel(3, 3.0f, n) == 3);
  // 4 clamp halfway (GL_CLAMP): never beyond the edge's half-border sample;
  // point filtering inside [0, 1) reads the image.
  assert(sampled_texel(4, 0.1f, n) == 0 && sampled_texel(4, -3.0f, n) == 0 &&
         sampled_texel(4, 3.0f, n) == -1);
  // 5 mirror once halfway.
  assert(sampled_texel(5, -0.3f, n) == 1 && sampled_texel(5, -3.0f, n) == -1);
  // 6 clamp to border.
  assert(sampled_texel(6, -0.1f, n) == -1 && sampled_texel(6, 0.9f, n) == 3);
  // 7 mirror once to border: one reflection, then the border.
  assert(sampled_texel(7, -0.3f, n) == 1 && sampled_texel(7, -1.3f, n) == -1 &&
         sampled_texel(7, 1.3f, n) == -1);
  static_assert(gpu::xenos_coordinate_transforms({0, 1, 2}) == 0);
  static_assert(gpu::xenos_coordinate_transforms({3, 4, 5}) == (3u | (1u << 2) | (2u << 4)));
  static_assert(gpu::xenos_coordinate_transforms({6, 7, 7}) == ((3u << 2) | (3u << 4)));
}

void test_border_colours_and_limitations() {
  assert(!gpu::xenos_border_is_white(0));  // ABGR black
  assert(gpu::xenos_border_is_white(1));   // ABGR white
  assert(!gpu::xenos_border_is_white(2));  // ACBYCR black
  assert(!gpu::xenos_border_is_white(3));  // ACBCRY black
  gpu::TextureDescriptor state{};
  state.border_color = 2;
  // A YCbCr border is only a limitation where the border is read.
  assert(gpu::sampler_limitations(state, {}) == 0);
  state.clamps = {6, 2, 2};
  assert(gpu::sampler_limitations(state, {}) == gpu::kSamplerYcbcrBorderColour);
  state.border_color = 1;
  assert(gpu::sampler_limitations(state, {}) == 0);
  state.aniso_filter = 3;
  assert(gpu::sampler_limitations(state, {false, true}) == gpu::kSamplerAnisotropyUnavailable);
  state.mip_filter = 0;
  assert(gpu::sampler_limitations(state, {true, false}) ==
         gpu::kSamplerAnisotropyPointMipUnavailable);
  state.mip_filter = 1;
  assert(gpu::sampler_limitations(state, {true, false}) == 0);
  // Stacked textures of several layers are reported: no layer is selected.
  state.dimension = gpu::TextureDimension::TwoDOrStacked;
  state.stacked = true;
  state.depth = 1;
  assert(gpu::sampler_limitations(state, {}) == 0);
  state.depth = 4;
  assert(gpu::sampler_limitations(state, {}) == gpu::kSamplerStackedLayerUnavailable);
  assert(!gpu::describe_sampler_limitations(state, gpu::kSamplerYcbcrBorderColour).empty());
  assert(gpu::xenos_max_anisotropy(1) == 1 && gpu::xenos_max_anisotropy(5) == 16 &&
         gpu::xenos_max_anisotropy(7) == 16);
}

}  // namespace

int main() {
  test_every_xenos_clamp_mode_samples_its_definition();
  test_border_colours_and_limitations();
  std::cout << "Sampler address tests passed\n";
  return 0;
}

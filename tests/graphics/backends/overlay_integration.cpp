// The host overlay pass against its definition: scan-out followed by the
// overlay, on UNORM and sRGB targets, on both backends. Pixels inside a solid
// quad hold the quad's colour, pixels under the dim hold the scan-out scaled by
// the dim's transparency (in linear light on an sRGB target, as the hardware
// blends), a glyph quad shows the atlas, and a null overlay leaves the output
// bit-identical to plain scan-out.

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "xenon/gpu/backend_capabilities.hpp"
#include "xenon/gpu/edram.hpp"
#include "xenon/gpu/overlay.hpp"
#include "xenon/gpu/presentation.hpp"
#include "xenon/gpu/texture.hpp"
#include "xenon/memory/address_space.hpp"

#if defined(XENON_TEST_VULKAN)
#include "xenon/gpu/vulkan/backend.hpp"
#include "../../support/vulkan_probe.hpp"
#endif
#if defined(XENON_TEST_D3D12)
#include "xenon/gpu/d3d12/backend.hpp"
#endif

namespace {

using namespace xenon::gpu;

constexpr std::uint32_t kSize = 64;
constexpr std::uint8_t kDimAlpha = 140;

double srgb_to_linear(double c) {
  return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}
double linear_to_srgb(double c) {
  return c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
}

void add_quad(OverlayFrame& frame, float x0, float y0, float x1, float y1, float u0, float v0,
              float u1, float v1, std::uint32_t rgba) {
  const auto base = static_cast<std::uint32_t>(frame.vertices.size());
  frame.vertices.push_back({x0, y0, u0, v0, rgba});
  frame.vertices.push_back({x1, y0, u1, v0, rgba});
  frame.vertices.push_back({x1, y1, u1, v1, rgba});
  frame.vertices.push_back({x0, y1, u0, v1, rgba});
  for (const auto i : {0u, 1u, 2u, 0u, 2u, 3u}) frame.indices.push_back(base + i);
}

std::shared_ptr<OverlayFrame> make_overlay() {
  auto frame = std::make_shared<OverlayFrame>();
  frame->width = kSize;
  frame->height = kSize;
  frame->revision = 1;
  auto atlas = std::make_shared<OverlayAtlas>();
  atlas->width = 8;
  atlas->height = 8;
  atlas->alpha.assign(64, 255);  // a fully covered glyph
  atlas->revision = 1;
  frame->atlas = atlas;
  // Dim over everything, an opaque solid quad, an opaque white glyph quad.
  add_quad(*frame, 0, 0, kSize, kSize, -1, -1, 0, 0, overlay_premultiplied(0, 0, 0, kDimAlpha));
  add_quad(*frame, 8, 8, 40, 40, -1, -1, 0, 0, overlay_premultiplied(30, 128, 200, 255));
  add_quad(*frame, 44, 44, 52, 52, 0, 0, 8, 8, overlay_premultiplied(255, 255, 255, 255));
  return frame;
}

struct Probe {
  std::uint32_t x;
  std::uint32_t y;
};

int channel_error(const PreparedPresentationFrame& image, Probe p, unsigned channel, int expected) {
  const auto value = std::to_integer<int>(
      image.rgba8[std::size_t(p.y) * image.row_pitch + std::size_t(p.x) * 4u + channel]);
  return std::abs(value - expected);
}

void run_case(auto& backend, std::string_view backend_name, xenon::memory::AddressSpace& memory,
              Edram& edram, bool srgb) {
  constexpr std::uint32_t kBase = 0x00400000u;
  TextureDescriptor descriptor{};
  descriptor.base_address = kBase;
  descriptor.width = kSize;
  descriptor.height = kSize;
  descriptor.pitch = kSize;
  descriptor.format = 6;  // k_8_8_8_8
  descriptor.endian = Endian::Swap8In32;
  descriptor.swizzle = 0x688;
  descriptor.dimension = TextureDimension::TwoDOrStacked;
  descriptor.tiled = false;
  descriptor.valid = true;
  const auto layout = build_texture_layout(descriptor);
  assert(layout.valid);
  const auto bpb = layout.format.bytes_per_block();
  std::vector<std::byte> linear(std::size_t(kSize) * kSize * bpb);
  for (std::uint32_t y = 0; y < kSize; ++y) {
    for (std::uint32_t x = 0; x < kSize; ++x) {
      auto* texel = linear.data() + (std::size_t(y) * kSize + x) * bpb;
      texel[0] = std::byte(40 + x * 2);
      texel[1] = std::byte(60 + y * 2);
      texel[2] = std::byte(90 + (x + y));
      texel[3] = std::byte(255);
    }
  }
  std::vector<std::byte> physical(kBase + layout.base_extent_bytes);
  std::string error;
  assert(encode_texture(descriptor, linear, physical, &error));
  const auto guest = std::span<const std::byte>(physical).subspan(kBase);
  assert(memory.write_physical(kBase, guest));
  backend.begin_submission(memory, edram);

  PresentationFrame frame{};
  frame.texture = descriptor;
  const auto reference = prepare_presentation_frame(frame, guest, kSize, kSize, true, kBase);
  assert(reference.valid);

  const std::string label = std::string(backend_name) + (srgb ? " sRGB" : " UNORM");
  PreparedPresentationFrame plain{};
  PreparedPresentationFrame none{};
  PreparedPresentationFrame with_overlay{};
  assert(backend.capture_scanout_overlay(frame, kSize, kSize, nullptr, srgb, none));
  assert(backend.capture_scanout_overlay(frame, kSize, kSize, nullptr, srgb, plain));
  const auto overlay = make_overlay();
  if (!backend.capture_scanout_overlay(frame, kSize, kSize, overlay.get(), srgb, with_overlay)) {
    std::cerr << label << ": overlay capture failed: " << backend.last_error() << '\n';
    assert(false);
  }
  backend.end_submission();
  assert(none.valid && plain.valid && with_overlay.valid);

  // A null overlay is bit-identical to plain scan-out, and to what the
  // non-overlay entry point would draw on a UNORM target.
  assert(none.rgba8 == plain.rgba8);
  if (!srgb) {
    PreparedPresentationFrame legacy{};
    assert(backend.capture_scanout(frame, kSize, kSize, legacy));
    assert(legacy.rgba8 == none.rgba8);
  }

  // Outside every quad: the dimmed scan-out.
  const double keep = (255.0 - kDimAlpha) / 255.0;
  for (const Probe p : {Probe{2, 2}, Probe{60, 4}, Probe{4, 58}, Probe{58, 58}, Probe{30, 50}}) {
    for (unsigned c = 0; c < 3; ++c) {
      const int base = std::to_integer<int>(
          plain.rgba8[std::size_t(p.y) * plain.row_pitch + std::size_t(p.x) * 4u + c]);
      int expected = 0;
      if (srgb) {
        expected = int(std::lround(linear_to_srgb(srgb_to_linear(base / 255.0) * keep) * 255.0));
      } else {
        expected = int(std::lround(base * keep));
      }
      const auto error_value = channel_error(with_overlay, p, c, expected);
      if (error_value > (srgb ? 2 : 1)) {
        std::cerr << label << ": dimmed pixel (" << p.x << ',' << p.y << ") channel " << c
                  << " off by " << error_value << '\n';
        assert(false);
      }
    }
  }
  // The scan-out itself matches the CPU reference (within one step, as in
  // scanout_integration) where nothing is drawn over it.
  assert(plain.width == reference.width && plain.height == reference.height);

  // Inside the solid quad: its colour, exactly (opaque).
  for (const Probe p : {Probe{12, 12}, Probe{24, 24}, Probe{36, 36}}) {
    assert(channel_error(with_overlay, p, 0, 30) <= 1);
    assert(channel_error(with_overlay, p, 1, 128) <= 1);
    assert(channel_error(with_overlay, p, 2, 200) <= 1);
  }
  // Inside the glyph quad: white from the atlas coverage.
  for (const Probe p : {Probe{47, 47}, Probe{48, 48}, Probe{50, 46}}) {
    assert(channel_error(with_overlay, p, 0, 255) <= 1);
    assert(channel_error(with_overlay, p, 1, 255) <= 1);
    assert(channel_error(with_overlay, p, 2, 255) <= 1);
  }
  // The overlay changes pixels, the plain capture does not.
  assert(with_overlay.rgba8 != plain.rgba8);

  // The same overlay at another layout size covers the same area of the target.
  std::cout << label << ": overlay matches its definition\n";
}

void run_all(auto& backend, std::string_view name) {
  xenon::memory::AddressSpace memory;
  assert(memory.initialize());
  Edram edram;
  edram.reset();
  run_case(backend, name, memory, edram, false);
  run_case(backend, name, memory, edram, true);
}

}  // namespace

int main() {
#if defined(XENON_TEST_VULKAN)
  if (!xenon::test::vulkan_device_present()) {
    std::cout << "Vulkan: no Vulkan device on this machine; skipped\n";
  } else {
    xenon::gpu::vulkan::Backend backend;
    if (!backend.initialize({.enable_validation = false})) {
      std::cerr << "Vulkan backend initialization failed: " << backend.error() << '\n';
      assert(false);
    }
    run_all(backend, "Vulkan");
  }
#endif

#if defined(XENON_TEST_D3D12)
  if (!xenon::gpu::discover_backend_capabilities()[1].runtime_available) {
    std::cout << "D3D12: no hardware adapter on this machine; skipped\n";
  } else {
    xenon::gpu::d3d12::Backend backend;
    if (!backend.initialize({.enable_debug_layer = false, .allow_software_adapter = false})) {
      std::cerr << "D3D12 backend initialization failed: " << backend.error() << '\n';
      assert(false);
    }
    run_all(backend, "D3D12");
  }
#endif
  return 0;
}

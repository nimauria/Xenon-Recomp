#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#if defined(XENON_TEST_VULKAN)
#define VK_USE_PLATFORM_WIN32_KHR 1
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <thread>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <iostream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "xenon/gpu/backend_capabilities.hpp"
#include "xenon/gpu/depth_format.hpp"
#include "xenon/gpu/edram.hpp"
#include "xenon/gpu/presentation.hpp"
#include "xenon/gpu/texture.hpp"

#if defined(XENON_TEST_DXC)
#include "xenon/gpu/dxc_shader_compiler.hpp"
#endif

#if defined(XENON_TEST_D3D12)
#include "xenon/gpu/d3d12/backend.hpp"
#include "xenon/gpu/d3d12/command_queue.hpp"
#include "xenon/gpu/d3d12/depth_target.hpp"
#include "xenon/gpu/d3d12/context.hpp"
#include "xenon/gpu/d3d12/guest_memory_mirror.hpp"
#include "xenon/gpu/d3d12/memory.hpp"
#include "xenon/gpu/d3d12/pipeline.hpp"
#include "xenon/gpu/d3d12/resource_layout.hpp"
#include "xenon/gpu/d3d12/render_target.hpp"
#include "xenon/gpu/d3d12/texture.hpp"
#include "xenon/memory/address_space.hpp"
#endif

#if defined(XENON_TEST_VULKAN)
#include "xenon/gpu/vulkan/backend.hpp"
#include "xenon/gpu/vulkan/command_queue.hpp"
#include "xenon/gpu/vulkan/depth_target.hpp"
#include "xenon/gpu/vulkan/context.hpp"
#include "xenon/gpu/vulkan/guest_memory_mirror.hpp"
#include "xenon/gpu/vulkan/memory.hpp"
#include "xenon/gpu/vulkan/pipeline.hpp"
#include "xenon/gpu/vulkan/resource_layout.hpp"
#include "xenon/gpu/vulkan/render_target.hpp"
#include "xenon/gpu/vulkan/texture.hpp"
#include "xenon/memory/address_space.hpp"
#include "../../support/vulkan_probe.hpp"
#endif

#if defined(_WIN32) && defined(XENON_TEST_D3D12)
#include <dxgi1_3.h>
#include <dxgidebug.h>
#include <wrl/client.h>
#endif

#if defined(_WIN32) && (defined(XENON_TEST_D3D12) || defined(XENON_TEST_VULKAN))
namespace {
HWND create_presentation_test_window(std::uint32_t width,
                                     std::uint32_t height) {
  static const wchar_t* kClassName = L"XenonPresentationGpuTest";
  static ATOM window_class = [] {
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kClassName;
    return RegisterClassW(&wc);
  }();
  assert(window_class != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS);
  return CreateWindowExW(0, kClassName, L"Xenon presentation test",
                         WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                         static_cast<int>(width), static_cast<int>(height),
                         nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
}

xenon::gpu::PresentationFrame make_presentation_test_frame(
    xenon::memory::AddressSpace& memory) {
  xenon::gpu::TextureDescriptor descriptor{};
  descriptor.base_address = 0x00200000u;
  descriptor.width = 4;
  descriptor.height = 4;
  descriptor.depth = 1;
  descriptor.pitch = 4;
  descriptor.format = 6;  // Xenos 8_8_8_8.
  descriptor.dimension = xenon::gpu::TextureDimension::TwoDOrStacked;
  descriptor.mip_min_level = 0;
  descriptor.mip_max_level = 0;
  descriptor.valid = true;
  std::vector<std::byte> linear(4u * 4u * 4u);
  for (std::uint32_t y = 0; y < 4; ++y) {
    for (std::uint32_t x = 0; x < 4; ++x) {
      auto* pixel = reinterpret_cast<std::uint8_t*>(
          linear.data() + (y * 4u + x) * 4u);
      pixel[0] = static_cast<std::uint8_t>(x * 80u);
      pixel[1] = static_cast<std::uint8_t>(y * 80u);
      pixel[2] = 0x40u;
      pixel[3] = 0xFFu;
    }
  }
  std::string error;
  const auto layout = xenon::gpu::build_texture_layout(descriptor);
  assert(layout.valid && !layout.subresources.empty());
  std::uint64_t encoded_end = descriptor.base_address;
  for (const auto& subresource : layout.subresources) {
    encoded_end = (std::max)(encoded_end,
                             subresource.guest_address +
                                 subresource.guest_size_bytes);
  }
  std::vector<std::byte> encoded(static_cast<std::size_t>(encoded_end));
  assert(xenon::gpu::encode_texture(
      descriptor, linear, encoded, &error));
  assert(memory.write_physical(
      descriptor.base_address,
      std::span<const std::byte>(encoded).subspan(
          descriptor.base_address,
          static_cast<std::size_t>(encoded_end - descriptor.base_address))));
  xenon::gpu::PresentationFrame frame{};
  frame.texture = descriptor;
  return frame;
}

bool acceptable_present_status(xenon::gpu::PresentStatus status) {
  return status == xenon::gpu::PresentStatus::Success ||
         status == xenon::gpu::PresentStatus::Suboptimal;
}
}  // namespace
#endif

#if defined(XENON_TEST_DXC)
namespace {

xenon::gpu::LoweredShader test_vertex_shader() {
  xenon::gpu::LoweredShader shader{};
  shader.stage = xenon::gpu::ShaderStage::Vertex;
  shader.source_hash = 0x1001;
  shader.translation_hash = 0x2001;
  shader.entry_point = "main";
  shader.profile = "vs_6_0";
  shader.hlsl = R"(
struct Output { float4 position : SV_Position; };
Output main(uint vertex_id : SV_VertexID) {
  float2 p[3] = { float2(-0.75, -0.75), float2(0.0, 0.75), float2(0.75, -0.75) };
  Output result;
  result.position = float4(p[vertex_id], 0.0, 1.0);
  return result;
})";
  shader.complete = true;
  return shader;
}

xenon::gpu::LoweredShader test_pixel_shader() {
  xenon::gpu::LoweredShader shader{};
  shader.stage = xenon::gpu::ShaderStage::Pixel;
  shader.source_hash = 0x1002;
  shader.translation_hash = 0x2002;
  shader.entry_point = "main";
  shader.profile = "ps_6_0";
  shader.hlsl = R"(
struct Output {
  float4 c0 : SV_Target0;
  float4 c1 : SV_Target1;
};
Output main() {
  Output result;
  result.c0 = float4(0.0, 1.0, 0.0, 1.0);
  result.c1 = float4(0.0, 0.0, 1.0, 1.0);
  return result;
})";
  shader.complete = true;
  return shader;
}

// Host APIs may round a float-to-UNORM24 depth conversion to either
// neighbouring integer when the scaled value is not exact (Vulkan "Conversion
// from Floating-Point to Normalized Fixed-Point"; Mesa llvmpipe rounds 0.875
// up to 0xE00000). Depth Xenon writes uses the device's calibrated encoding
// and must come back exact; only a host clear to an arbitrary float
// (`unorm24_clear_tolerance`) may land a code either side. Stencil and
// D24FS8, which is stored as host float32, always match exactly.
bool depth_samples_match(xenon::gpu::DepthRenderTargetFormat format,
                         const std::vector<std::uint32_t>& actual,
                         const std::vector<std::uint32_t>& expected,
                         std::string_view backend_label, std::uint32_t sample,
                         bool unorm24_clear_tolerance = false) {
  const bool unorm24 = format == xenon::gpu::DepthRenderTargetFormat::D24S8;
  bool match = actual.size() == expected.size();
  for (std::size_t pixel = 0; match && pixel < actual.size(); ++pixel) {
    const auto a = actual[pixel], e = expected[pixel];
    const auto a_depth = a >> 8u, e_depth = e >> 8u;
    const auto depth_error = a_depth > e_depth ? a_depth - e_depth : e_depth - a_depth;
    if ((a & 0xFFu) == (e & 0xFFu) &&
        depth_error <= (unorm24 && unorm24_clear_tolerance ? 1u : 0u))
      continue;
    std::cerr << backend_label << " depth mismatch: format="
              << static_cast<unsigned>(format) << " sample=" << sample
              << " pixel=" << pixel << " expected=0x" << std::hex << e
              << " actual=0x" << a << std::dec << '\n';
    match = false;
  }
  if (actual.size() != expected.size())
    std::cerr << backend_label << " depth readback returned " << actual.size()
              << " pixels, expected " << expected.size() << '\n';
  return match;
}

// Regression (CI: WARP and llvmpipe stored a post-resolve depth clear of
// 0x556677 one code low): the device must have a D24 depth-write encoding
// under which every calibration code is stored exactly - what the backends
// measure at initialize() - and it is the one returned.
template <typename DepthTarget, typename Queue, typename Create>
xenon::gpu::Unorm24DepthWrite exact_unorm24_depth_write(Queue& queue, Create&& create,
                                                        std::string_view backend_label) {
  constexpr std::uint32_t kWidth = 320u, kHeight = 208u;
  DepthTarget probe;
  assert(create(probe, xenon::gpu::EdramSurfaceLayout{0u, kWidth, kHeight,
                                                      xenon::gpu::MsaaSamples::X1, false, true}));
  const auto words = xenon::gpu::unorm24_depth_calibration_words(kWidth * kHeight);
  const auto measured = xenon::gpu::calibrate_unorm24_depth_write(
      words, [&](xenon::gpu::Unorm24DepthWrite write, std::span<const std::uint32_t> source,
                 std::vector<std::uint32_t>& stored) {
        probe.set_unorm24_depth_write(write);
        std::uint32_t pitch{};
        return probe.upload_sample(queue, 0u, 0u, 0u, kWidth, kHeight, source, kWidth * 4u) &&
               probe.readback_sample(queue, 0u, 0u, 0u, kWidth, kHeight, stored, pitch);
      });
  assert(measured);
  const auto name = xenon::gpu::unorm24_depth_write_name(measured->write);
  std::cout << backend_label << " D24 depth writes: " << name;
  if (!measured->exact) {
    std::cout << " leaves " << measured->mismatches << " codes wrong (0x" << std::hex
              << (measured->first_expected >> 8u) << " stored as 0x"
              << (measured->first_stored >> 8u) << std::dec << ")\n";
    // What this device does instead, per encoding: how many codes go wrong
    // in each sixteenth of the range, by how much, and the first few.
    for (const auto write : xenon::gpu::kUnorm24DepthWrites) {
      probe.set_unorm24_depth_write(write);
      std::vector<std::uint32_t> stored;
      std::uint32_t pitch{};
      if (!probe.upload_sample(queue, 0u, 0u, 0u, kWidth, kHeight, words, kWidth * 4u) ||
          !probe.readback_sample(queue, 0u, 0u, 0u, kWidth, kHeight, stored, pitch))
        continue;
      std::array<std::uint32_t, 16> by_range{};
      std::array<std::uint32_t, 3> by_delta{};  // -1, +1, other
      std::uint32_t shown = 0;
      std::cout << "  " << xenon::gpu::unorm24_depth_write_name(write) << ":";
      for (std::size_t i = 0; i < words.size(); ++i) {
        const auto want = words[i] >> 8u, got = stored[i] >> 8u;
        if (want == got) continue;
        ++by_range[want >> 20u];
        ++by_delta[got + 1u == want ? 0 : got == want + 1u ? 1 : 2];
        if (shown++ < 12u)
          std::cout << std::hex << " 0x" << want << "->0x" << got << std::dec;
      }
      std::cout << "\n    by sixteenth:";
      for (const auto count : by_range) std::cout << ' ' << count;
      std::cout << "\n    one low " << by_delta[0] << ", one high " << by_delta[1] << ", other "
                << by_delta[2] << '\n';
    }
  } else {
    std::cout << '\n';
  }
  assert(measured->exact);
  auto codec = measured->write;
  // Sampling is the other half of the device's depth behaviour: decode what
  // the shaders sample back to the codes written, as the backends do.
  if constexpr (requires(DepthTarget& image, std::vector<float>& depth) {
                  image.readback_sampled_depth(queue, 0u, 0u, 0u, 0u, depth);
                }) {
    probe.set_unorm24_depth_write(measured->write);
    std::vector<float> sampled;
    assert(probe.upload_sample(queue, 0u, 0u, 0u, kWidth, kHeight, words, kWidth * 4u));
    assert(probe.readback_sampled_depth(queue, 0u, 0u, kWidth, kHeight, sampled));
    const auto read = xenon::gpu::calibrate_unorm24_depth_read(words, sampled);
    std::cout << backend_label << " D24 depth sampling: "
              << (read.reciprocal ? "float32 reciprocal" : "nearest float");
    if (read.indistinguishable != 0u)
      std::cout << "; " << read.indistinguishable
                << " calibration codes share a sampled depth with another";
    if (!read.exact)
      std::cout << "; " << read.mismatches << " codes wrong (0x" << std::hex << read.first_expected
                << " decoded as 0x" << read.first_decoded << std::dec << ")";
    std::cout << '\n';
    assert(read.exact);
    codec = xenon::gpu::unorm24_with_sampling(codec, read.reciprocal);
  }
  return codec;
}

template <typename DepthTarget, typename Queue>
void validate_depth_sample_transfer_matrix(
    DepthTarget& target, Queue& queue,
    xenon::gpu::DepthRenderTargetFormat depth_format,
    xenon::gpu::MsaaSamples guest_msaa, bool force_x2_on_x4,
    std::string_view backend_label) {
  constexpr std::uint32_t kWidth = 4;
  constexpr std::uint32_t kHeight = 4;
  constexpr float kClearHostDepth = 0.375f;
  constexpr std::uint8_t kClearStencil = 0xC7;

  assert(target.clear(queue, kClearHostDepth, kClearStencil));
  const auto guest_sample_count = 1u << static_cast<unsigned>(guest_msaa);
  std::array<std::vector<std::uint32_t>, 4> expected{};
  constexpr std::array<float, 9> depths{
      0.0f, 0.125f, 0.5f, 0.875f, 1.0f,
      1.25f, 1.5f, 1.75f, 1.99999f};

  for (std::uint32_t sample = 0; sample < guest_sample_count; ++sample) {
    expected[sample].resize(kWidth * kHeight);
    for (std::size_t pixel = 0; pixel < expected[sample].size(); ++pixel) {
      auto depth = depths[(pixel + sample * 3u) % depths.size()];
      if (depth_format == xenon::gpu::DepthRenderTargetFormat::D24S8)
        depth = (std::min)(depth, 1.0f);
      expected[sample][pixel] = xenon::gpu::pack_depth_stencil(
          depth_format, depth,
          static_cast<std::uint8_t>(0x11u + sample * 0x38u + pixel));
    }
    const bool uploaded = target.upload_sample(
        queue, sample, 0, 0, kWidth, kHeight, expected[sample], kWidth * 4u);
    if (!uploaded)
      std::cerr << backend_label << " depth upload failed: "
                << target.error() << '\n';
    assert(uploaded);
  }

  for (std::uint32_t sample = 0; sample < guest_sample_count; ++sample) {
    std::vector<std::uint32_t> returned;
    std::uint32_t pitch{};
    const bool read = target.readback_sample(
        queue, sample, 0, 0, kWidth, kHeight, returned, pitch);
    if (!read)
      std::cerr << backend_label << " depth readback failed: "
                << target.error() << '\n';
    assert(read);
    assert(pitch == kWidth * 4u);
    assert(depth_samples_match(depth_format, returned, expected[sample],
                               backend_label, sample));
  }

  const auto read_native = [&](std::uint32_t host_sample,
                               const std::vector<std::uint32_t>& wanted,
                               bool host_clear = false) {
    std::vector<std::uint32_t> returned;
    std::uint32_t pitch{};
    assert(target.readback_native_sample(
        queue, host_sample, 0, 0, kWidth, kHeight, returned, pitch));
    assert(pitch == kWidth * 4u);
    assert(depth_samples_match(depth_format, returned, wanted, backend_label,
                               host_sample, host_clear));
  };

  if (guest_msaa == xenon::gpu::MsaaSamples::X1) {
    assert(target.host_msaa() == xenon::gpu::MsaaSamples::X1);
    read_native(0, expected[0]);
  } else if (guest_msaa == xenon::gpu::MsaaSamples::X4) {
    assert(target.host_msaa() == xenon::gpu::MsaaSamples::X4);
    for (std::uint32_t sample = 0; sample < 4; ++sample)
      read_native(sample, expected[sample]);
  } else {
    assert(guest_msaa == xenon::gpu::MsaaSamples::X2);
    if (force_x2_on_x4)
      assert(target.host_msaa() == xenon::gpu::MsaaSamples::X4);

    if (target.host_msaa() == xenon::gpu::MsaaSamples::X2) {
      // Native D3D10+/Vulkan 2x sample order is reversed relative to Xenos.
      read_native(1, expected[0]);
      read_native(0, expected[1]);
    } else {
      assert(target.host_msaa() == xenon::gpu::MsaaSamples::X4);
      // Xenos 2x uses host samples 0 and 3 when a 4x attachment is used as
      // fallback. Samples 1 and 2 are padding and must remain untouched.
      read_native(0, expected[0]);
      read_native(3, expected[1]);
      const auto clear_word = xenon::gpu::host_to_depth_stencil(
          depth_format, kClearHostDepth, kClearStencil);
      const std::vector<std::uint32_t> untouched(kWidth * kHeight, clear_word);
      read_native(1, untouched, true);
      read_native(2, untouched, true);
    }
  }
}

}  // namespace
#endif

namespace {
bool g_test_finished = false;

#if defined(_WIN32)
// DirectX debug layers deliver a message to an attached debugger by raising
// one of these codes. With no debugger, the exception is unhandled and ends
// the process silently, so CI saw only "Failed". Report each one with any
// readable (length, text) parameter pair, continue so later steps still run,
// and fail the test at the end: a debug-layer message is never a pass.
std::atomic<int> g_directx_debug_notifications{0};

bool readable(ULONG_PTR address, ULONG_PTR length) {
  MEMORY_BASIC_INFORMATION info{};
  if (!address || !length ||
      VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) == 0)
    return false;
  constexpr DWORD kReadable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                              PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                              PAGE_EXECUTE_WRITECOPY;
  const auto end = reinterpret_cast<ULONG_PTR>(info.BaseAddress) + info.RegionSize;
  return info.State == MEM_COMMIT && (info.Protect & kReadable) != 0 &&
         (info.Protect & PAGE_GUARD) == 0 && address + length <= end;
}

LONG CALLBACK report_directx_debug_notification(EXCEPTION_POINTERS* info) {
  const auto* record = info->ExceptionRecord;
  if (record->ExceptionCode < 0x87Au || record->ExceptionCode > 0x87Fu)
    return EXCEPTION_CONTINUE_SEARCH;
  ++g_directx_debug_notifications;
  std::fprintf(stderr, "DirectX debug-layer notification 0x%08lX, parameters:",
               static_cast<unsigned long>(record->ExceptionCode));
  for (DWORD i = 0; i < record->NumberParameters; ++i)
    std::fprintf(stderr, " 0x%llX",
                 static_cast<unsigned long long>(record->ExceptionInformation[i]));
  std::fputc('\n', stderr);
  for (DWORD i = 0; i + 1 < record->NumberParameters; ++i) {
    const auto length = record->ExceptionInformation[i];
    const auto address = record->ExceptionInformation[i + 1];
    if (length == 0 || length > 4096) continue;
    if (readable(address, length)) {
      std::fprintf(stderr, "  text[%lu]: %.*s\n", static_cast<unsigned long>(i),
                   static_cast<int>(length), reinterpret_cast<const char*>(address));
    }
    if (readable(address, length * sizeof(wchar_t))) {
      std::fprintf(stderr, "  wide[%lu]: %.*ls\n", static_cast<unsigned long>(i),
                   static_cast<int>(length), reinterpret_cast<const wchar_t*>(address));
    }
  }
  return EXCEPTION_CONTINUE_EXECUTION;
}
#endif

#if defined(_WIN32) && defined(XENON_TEST_D3D12)
// The debug layers also store each message they raise, with its text, in
// the process-wide DXGI info queue. Print and clear what a step left there,
// so a notification above can be matched to its description and ID.
void report_debug_layer_messages(const char* step) {
  Microsoft::WRL::ComPtr<IDXGIInfoQueue> queue;
  if (FAILED(DXGIGetDebugInterface1(0, IID_PPV_ARGS(&queue)))) return;
  static constexpr const char* kSeverity[] = {"corruption", "error", "warning", "info",
                                              "message"};
  const UINT64 count = queue->GetNumStoredMessages(DXGI_DEBUG_ALL);
  for (UINT64 i = 0; i < count; ++i) {
    SIZE_T length = 0;
    if (FAILED(queue->GetMessage(DXGI_DEBUG_ALL, i, nullptr, &length)) || length == 0) continue;
    std::vector<std::byte> storage(length);
    auto* message = reinterpret_cast<DXGI_INFO_QUEUE_MESSAGE*>(storage.data());
    if (FAILED(queue->GetMessage(DXGI_DEBUG_ALL, i, message, &length))) continue;
    const auto severity = static_cast<std::size_t>(message->Severity);
    std::fprintf(stderr, "%s: debug-layer %s, category %d, id %d: %.*s\n", step,
                 severity < std::size(kSeverity) ? kSeverity[severity] : "unknown",
                 static_cast<int>(message->Category), static_cast<int>(message->ID),
                 static_cast<int>(message->DescriptionByteLength), message->pDescription);
  }
  queue->ClearStoredMessages(DXGI_DEBUG_ALL);
}
#endif
}  // namespace

#if defined(XENON_TEST_D3D12) && defined(XENON_TEST_VULKAN)
// The two backends give one Xenos sampling state and blend factor the same
// host meaning.
void test_sampler_and_blend_mappings_agree() {
  using namespace xenon::gpu;
  const d3d12::D3D12HostFeatures features{true, true, true};
  for (std::uint8_t clamp = 0; clamp < 8; ++clamp) {
    TextureDescriptor state{};
    state.clamps = {clamp, clamp, clamp};
    state.border_color = clamp & 1u;
    state.mag_filter = clamp & 1u;
    state.min_filter = (clamp >> 1u) & 1u;
    state.mip_filter = clamp % 3u;
    state.mip_min_level = 1;
    state.mip_max_level = 5;
    state.lod_bias = -40;
    state.aniso_filter = clamp > 5 ? 3 : 0;
    const auto d = d3d12::describe_sampler(state, features);
    const auto v = vulkan::describe_sampler(state, true);
    // D3D12_TEXTURE_ADDRESS_MODE is 1 wrap, 2 mirror, 3 clamp, 4 border;
    // VkSamplerAddressMode is 0, 1, 2, 3 for the same.
    assert(static_cast<int>(d.AddressU) == static_cast<int>(v.addressModeU) + 1);
    assert(static_cast<int>(d.AddressV) == static_cast<int>(v.addressModeV) + 1);
    assert(static_cast<int>(d.AddressW) == static_cast<int>(v.addressModeW) + 1);
    assert((d.BorderColor[0] == 1.0f) == (v.borderColor == VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE));
    assert(d.MinLOD == v.minLod && d.MaxLOD == v.maxLod);
    assert(d.MipLODBias == 0.0f && v.mipLodBias == 0.0f);
    if (state.aniso_filter) {
      assert(v.anisotropyEnable && float(d.MaxAnisotropy) == v.maxAnisotropy);
    } else {
      assert(!v.anisotropyEnable);
      assert((D3D12_DECODE_MAG_FILTER(d.Filter) == D3D12_FILTER_TYPE_LINEAR) ==
             (v.magFilter == VK_FILTER_LINEAR));
      assert((D3D12_DECODE_MIN_FILTER(d.Filter) == D3D12_FILTER_TYPE_LINEAR) ==
             (v.minFilter == VK_FILTER_LINEAR));
      assert((D3D12_DECODE_MIP_FILTER(d.Filter) == D3D12_FILTER_TYPE_LINEAR) ==
             (v.mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR));
    }
  }
  struct Pair {
    D3D12_BLEND d3d;
    VkBlendFactor vk;
  };
  constexpr std::array<Pair, 15> pairs{{
      {D3D12_BLEND_ZERO, VK_BLEND_FACTOR_ZERO},
      {D3D12_BLEND_ONE, VK_BLEND_FACTOR_ONE},
      {D3D12_BLEND_SRC_COLOR, VK_BLEND_FACTOR_SRC_COLOR},
      {D3D12_BLEND_INV_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR},
      {D3D12_BLEND_SRC_ALPHA, VK_BLEND_FACTOR_SRC_ALPHA},
      {D3D12_BLEND_INV_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA},
      {D3D12_BLEND_DEST_COLOR, VK_BLEND_FACTOR_DST_COLOR},
      {D3D12_BLEND_INV_DEST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR},
      {D3D12_BLEND_DEST_ALPHA, VK_BLEND_FACTOR_DST_ALPHA},
      {D3D12_BLEND_INV_DEST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA},
      {D3D12_BLEND_BLEND_FACTOR, VK_BLEND_FACTOR_CONSTANT_COLOR},
      {D3D12_BLEND_INV_BLEND_FACTOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR},
      {D3D12_BLEND_ALPHA_FACTOR, VK_BLEND_FACTOR_CONSTANT_ALPHA},
      {D3D12_BLEND_INV_ALPHA_FACTOR, VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA},
      {D3D12_BLEND_SRC_ALPHA_SAT, VK_BLEND_FACTOR_SRC_ALPHA_SATURATE},
  }};
  constexpr std::array factors{
      BlendFactor::Zero,          BlendFactor::One,           BlendFactor::SrcColor,
      BlendFactor::InvSrcColor,   BlendFactor::SrcAlpha,      BlendFactor::InvSrcAlpha,
      BlendFactor::DestColor,     BlendFactor::InvDestColor,  BlendFactor::DestAlpha,
      BlendFactor::InvDestAlpha,  BlendFactor::ConstantColor, BlendFactor::InvConstantColor,
      BlendFactor::ConstantAlpha, BlendFactor::InvConstantAlpha,
      BlendFactor::SrcAlphaSaturate};
  for (std::size_t i = 0; i < factors.size(); ++i) {
    assert(d3d12::native_color_blend_factor(factors[i], true) == pairs[i].d3d);
    assert(vulkan::native_color_blend_factor(factors[i]) == pairs[i].vk);
    // In the alpha equation a colour factor reads alpha, and either constant
    // factor reads the constant's alpha.
    const auto d = d3d12::native_alpha_blend_factor(factors[i]);
    const auto v = vulkan::native_alpha_blend_factor(factors[i]);
    assert(d != D3D12_BLEND_SRC_COLOR && d != D3D12_BLEND_DEST_COLOR &&
           d != D3D12_BLEND_ALPHA_FACTOR);
    assert(v != VK_BLEND_FACTOR_SRC_COLOR && v != VK_BLEND_FACTOR_DST_COLOR);
  }
  // Without ALPHA_FACTOR the constant-alpha colour factors use BLEND_FACTOR
  // with a broadcast constant (shared_blend_factor_constant()).
  assert(d3d12::native_color_blend_factor(BlendFactor::ConstantAlpha, false) ==
         D3D12_BLEND_BLEND_FACTOR);
  assert(d3d12::native_color_blend_factor(BlendFactor::InvConstantAlpha, false) ==
         D3D12_BLEND_INV_BLEND_FACTOR);
  std::cout << "D3D12 and Vulkan sampler and blend mappings agree" << std::endl;
}
#else
void test_sampler_and_blend_mappings_agree() {}
#endif

int main() {
  test_sampler_and_blend_mappings_agree();
  // Flush every line: a GPU runtime that ends the process abnormally must not
  // take the record of how far the test got with it.
  std::cout << std::unitbuf;
#if defined(_WIN32)
  // Name the way the process ends when a native GPU runtime takes it down:
  // a structured exception, std::terminate, or an exit() before the end.
  SetUnhandledExceptionFilter([](EXCEPTION_POINTERS* info) -> LONG {
    std::fprintf(stderr, "unhandled exception 0x%08lX at %p\n",
                 static_cast<unsigned long>(info->ExceptionRecord->ExceptionCode),
                 info->ExceptionRecord->ExceptionAddress);
    return EXCEPTION_CONTINUE_SEARCH;
  });
  std::set_terminate([] {
    std::fputs("std::terminate called\n", stderr);
    std::abort();
  });
  std::atexit([] {
    if (!g_test_finished) std::fputs("process exited before the test finished\n", stderr);
  });
  AddVectoredExceptionHandler(1, report_directx_debug_notification);
#endif
  // This is a rendered-pixel validation, not merely API capability discovery.
  const auto capabilities = xenon::gpu::discover_backend_capabilities();
  assert(capabilities.size() == 2);
  assert(capabilities[0].kind == xenon::gpu::BackendKind::Vulkan);
  assert(capabilities[1].kind == xenon::gpu::BackendKind::Direct3D12);
#if defined(_WIN32)
  assert(!capabilities[0].detail.empty());
  if (capabilities[0].runtime_available)
    assert(capabilities[0].api_version != 0);
#endif
#if defined(XENON_TEST_VULKAN)
  if (!xenon::test::vulkan_device_present()) {
    std::cout << "Vulkan: no Vulkan device on this machine; Vulkan checks skipped\n";
  } else {
  assert(capabilities[0].runtime_available);
  assert(capabilities[0].development_files_available);
  xenon::gpu::vulkan::Context vulkan_context;
  assert(vulkan_context.initialize({.enable_validation = true}));
  assert(vulkan_context.properties().device_type !=
         VK_PHYSICAL_DEVICE_TYPE_OTHER);
  xenon::gpu::vulkan::CommandQueue vulkan_queue;
  assert(vulkan_queue.initialize(vulkan_context.device(),
                                 vulkan_context.graphics_queue(),
                                 vulkan_context.graphics_queue_family()));
  std::vector<std::pair<std::uint32_t, std::uint32_t>> vulkan_batch_slots;
  const auto vulkan_batch_commands =
      xenon::gpu::vulkan::CommandQueue::kBatchCommandCount;
  const auto vulkan_async_commands =
      vulkan_batch_commands * xenon::gpu::vulkan::CommandQueue::kFrameCount + 2u;
  for (std::uint32_t i = 0; i < vulkan_async_commands; ++i) {
    assert(vulkan_queue.execute_async(
        [&](VkCommandBuffer, std::uint32_t frame, std::uint32_t draw_slot) {
          vulkan_batch_slots.emplace_back(frame, draw_slot);
        }));
  }
  for (std::size_t i = 0; i < vulkan_batch_slots.size(); ++i) {
    const auto expected_frame = static_cast<std::uint32_t>(
        (i / vulkan_batch_commands) %
        xenon::gpu::vulkan::CommandQueue::kFrameCount);
    const auto expected_slot =
        static_cast<std::uint32_t>(i % vulkan_batch_commands);
    assert(vulkan_batch_slots[i].first == expected_frame);
    assert(vulkan_batch_slots[i].second == expected_slot);
  }
  assert(vulkan_queue.flush());
  const auto vulkan_async_value = vulkan_queue.last_submitted_value();
  assert(vulkan_async_value != 0);
  assert(vulkan_queue.wait_idle());
  assert(vulkan_queue.completed_value() >= vulkan_async_value);
  xenon::memory::AddressSpace vulkan_guest_memory;
  assert(vulkan_guest_memory.initialize());
  xenon::gpu::vulkan::GuestMemoryMirror vulkan_mirror;
  assert(vulkan_mirror.initialize(vulkan_context.physical_device(),
                                  vulkan_context.device(), vulkan_queue,
                                  vulkan_guest_memory));
  assert(!vulkan_mirror.device_range_valid(0x2000u, 4u));
  assert(vulkan_mirror.synchronize_range(0x2000u, 4u));
  assert(vulkan_mirror.device_range_valid(0x2000u, 4u));
  assert(!vulkan_mirror.device_range_valid(0x3000u, 4u));
  assert(vulkan_mirror.synchronize());
  // The dirty ranges one draw needs are recorded as one copy batch (one barrier
  // pair, one ordered command), not one per range; staged work is recorded
  // before the next submission even without an explicit flush.
  {
    constexpr std::uint32_t kBase = 0x400000u, kStride = 0x10000u, kRanges = 5u;
    for (std::uint32_t i = 0; i < kRanges; ++i) {
      const std::array<std::byte, 4> pattern{std::byte(0xA0u + i), std::byte(1), std::byte(2),
                                              std::byte(3)};
      assert(vulkan_guest_memory.write_physical(kBase + i * kStride, pattern));
    }
    assert(vulkan_mirror.flush_pending_uploads());
    const auto batches_before = vulkan_mirror.upload_batches();
    const auto ranges_before = vulkan_mirror.upload_ranges();
    for (std::uint32_t i = 0; i < kRanges; ++i)
      assert(vulkan_mirror.synchronize_range(kBase + i * kStride, 4u));
    assert(vulkan_mirror.uploads_pending());
    assert(vulkan_mirror.upload_batches() == batches_before);
    assert(vulkan_mirror.flush_pending_uploads());
    assert(!vulkan_mirror.uploads_pending());
    assert(vulkan_mirror.upload_batches() == batches_before + 1u);
    assert(vulkan_mirror.upload_ranges() == ranges_before + kRanges);
    for (std::uint32_t i = 0; i < kRanges; ++i)
      assert(vulkan_mirror.device_range_valid(kBase + i * kStride, 4u));
    // A submission flushes what is staged.
    for (std::uint32_t i = 0; i < kRanges; ++i) {
      const std::array<std::byte, 4> pattern{std::byte(0xB0u + i), std::byte(1), std::byte(2),
                                              std::byte(3)};
      assert(vulkan_guest_memory.write_physical(kBase + i * kStride, pattern));
      assert(vulkan_mirror.synchronize_range(kBase + i * kStride, 4u));
    }
    assert(vulkan_mirror.uploads_pending());
    assert(vulkan_queue.wait_idle());
    assert(!vulkan_mirror.uploads_pending());
    assert(vulkan_mirror.upload_batches() == batches_before + 2u);
    assert(vulkan_mirror.upload_ranges() == ranges_before + 2u * kRanges);
  }
  xenon::gpu::vulkan::ResourceLayout vulkan_resources;
  assert(vulkan_resources.initialize(vulkan_context.physical_device(),
                                     vulkan_context.device()));
  assert(vulkan_resources.ready());
  // XEN-001: under the Vulkan-minimum storage range (the _vulkan_128mib run)
  // guest memory is bound as eight 64 MiB segments; otherwise as one.
  {
    const char* forced = std::getenv("XENON_VULKAN_MAX_STORAGE_BUFFER_RANGE");
    const auto& segments = vulkan_resources.segmentation();
    if (forced && std::strtoull(forced, nullptr, 0) == 134217728ull) {
      assert(segments.segmented() && segments.count == 8u && segments.shift == 26u);
    } else {
      VkPhysicalDeviceProperties properties{};
      vkGetPhysicalDeviceProperties(vulkan_context.physical_device(), &properties);
      if (properties.limits.maxStorageBufferRange >= xenon::memory::kPhysicalMemorySize)
        assert(!segments.segmented() && segments.count == 1u);
    }
  }
  assert(vulkan_resources.bind_guest_memory(
      vulkan_mirror.buffer(), xenon::memory::kPhysicalMemorySize));
  xenon::gpu::TextureDescriptor vulkan_texture_descriptor{};
  vulkan_texture_descriptor.base_address = 0x8000;
  vulkan_texture_descriptor.width = 4;
  vulkan_texture_descriptor.height = 4;
  vulkan_texture_descriptor.depth = 1;
  vulkan_texture_descriptor.pitch = 32;
  vulkan_texture_descriptor.format = 6;
  vulkan_texture_descriptor.valid = true;
  for (std::uint32_t y = 0; y < 4; ++y)
    for (std::uint32_t x = 0; x < 4; ++x) {
      const std::uint32_t pixel = 0xFF000000u | (y << 8) | x;
      assert(vulkan_guest_memory.write_physical(
          vulkan_texture_descriptor.base_address + y * 128 + x * 4,
          std::as_bytes(std::span(&pixel, 1))));
    }
  const auto vulkan_decoded = xenon::gpu::decode_texture(
      vulkan_texture_descriptor,
      {vulkan_guest_memory.physical_data(), xenon::memory::kPhysicalMemorySize});
  assert(vulkan_decoded.valid);
  xenon::gpu::vulkan::TextureImage vulkan_texture;
  assert(vulkan_texture.initialize(vulkan_context.physical_device(),
                                   vulkan_context.device(), vulkan_queue,
                                   vulkan_decoded));
  // XEN-004: Vulkan samplers come from the sampling state the draw binds
  // (the fetch constant with the shader's per-fetch filter overrides, or a
  // texture mod's mip range), as D3D12's do - not from the state the texture
  // image was created with.
  xenon::gpu::vulkan::SamplerCache vulkan_samplers;
  assert(vulkan_samplers.initialize(vulkan_context.physical_device(), vulkan_context.device()));
  const auto vulkan_sampler = vulkan_samplers.get(vulkan_texture_descriptor);
  assert(vulkan_sampler != VK_NULL_HANDLE);
  assert(vulkan_samplers.get(vulkan_texture_descriptor) == vulkan_sampler);
  {
    auto overridden = vulkan_texture_descriptor;
    overridden.mag_filter = overridden.mag_filter ? 0u : 1u;  // a tfetch filter override
    const auto other = vulkan_samplers.get(overridden);
    assert(other != VK_NULL_HANDLE && other != vulkan_sampler && vulkan_samplers.size() == 2u);
    const auto info = xenon::gpu::vulkan::describe_sampler(overridden, true);
    assert(info.magFilter == (overridden.mag_filter ? VK_FILTER_LINEAR : VK_FILTER_NEAREST));
    // The fetch constant's LOD bias is the shader's: a sampler bias would
    // add it twice, and states differing only in it share a sampler.
    auto biased = overridden;
    biased.lod_bias = 64;
    assert(xenon::gpu::vulkan::describe_sampler(biased, true).mipLodBias == 0.0f);
    assert(vulkan_samplers.get(biased) == other && vulkan_samplers.size() == 2u);
    // Base-map mip filtering samples only the fetch's minimum level.
    auto base_map = vulkan_texture_descriptor;
    base_map.mip_filter = 2u;
    base_map.mip_min_level = 1u;
    base_map.mip_max_level = 4u;
    const auto base_info = xenon::gpu::vulkan::describe_sampler(base_map, true);
    assert(base_info.minLod == 1.0f && base_info.maxLod == 1.0f);
    assert(base_info.mipmapMode == VK_SAMPLER_MIPMAP_MODE_NEAREST);
    base_map.mip_filter = 1u;
    const auto linear_info = xenon::gpu::vulkan::describe_sampler(base_map, true);
    assert(linear_info.minLod == 1.0f && linear_info.maxLod == 4.0f);
    assert(linear_info.mipmapMode == VK_SAMPLER_MIPMAP_MODE_LINEAR);
  }
  assert(vulkan_resources.bind_texture(0, xenon::gpu::TextureDimension::TwoDOrStacked,
                                       vulkan_texture.view()));
  assert(vulkan_resources.bind_sampler(0, vulkan_sampler));
  // Regression (AC6 on Vulkan ran its menus at 17 fps): resolve readbacks
  // were read by the CPU from uncached host-visible memory, ~40 ms each. A
  // buffer the CPU reads back takes cached memory wherever the device has it.
  {
    VkPhysicalDeviceMemoryProperties memory_properties{};
    vkGetPhysicalDeviceMemoryProperties(vulkan_context.physical_device(), &memory_properties);
    constexpr VkMemoryPropertyFlags kCachedCoherent = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                                      VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                                      VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    bool device_has_cached = false;
    for (std::uint32_t i = 0; i < memory_properties.memoryTypeCount; ++i)
      device_has_cached |=
          (memory_properties.memoryTypes[i].propertyFlags & kCachedCoherent) == kCachedCoherent;
    xenon::gpu::vulkan::Buffer readback;
    assert(readback.initialize(vulkan_context.physical_device(), vulkan_context.device(), 65536,
                               VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                   VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                               xenon::gpu::vulkan::Buffer::kCpuReadback));
    assert((readback.memory_properties() & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0u);
    if (device_has_cached)
      assert((readback.memory_properties() & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != 0u);
    std::cout << "Vulkan readback memory cached: "
              << ((readback.memory_properties() & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) ? "yes" : "no")
              << std::endl;
  }
  // GPU V3: draw constants live in one dynamic uniform buffer per frame; a
  // draw with nothing rebound since an earlier draw of the same batch reuses
  // that draw's descriptor set with its own constants offset.
  {
    const auto written_before = vulkan_resources.sets_written();
    const auto uploaded_before = vulkan_resources.constants_uploaded();
    const auto reused_before = vulkan_resources.constants_reused();
    const auto first = vulkan_resources.prepare_draw(1, 0);
    const auto second = vulkan_resources.prepare_draw(1, 1);
    assert(first.set != VK_NULL_HANDLE && second.set == first.set);
    // Identical constants share the earlier draw's slot: one upload.
    assert(second.constants_offset == first.constants_offset);
    // A change gets a slot of its own; the earlier draws keep theirs.
    vulkan_resources.constants()[0] = std::byte{0x5A};
    const auto changed = vulkan_resources.prepare_draw(1, 2);
    assert(changed.constants_offset > first.constants_offset);
    assert(vulkan_resources.prepare_draw(1, 3).constants_offset == changed.constants_offset);
    assert(vulkan_resources.constants_uploaded() == uploaded_before + 2u);
    assert(vulkan_resources.constants_reused() == reused_before + 2u);
    // Binding the same view and sampler again changes nothing.
    assert(vulkan_resources.bind_texture(0, xenon::gpu::TextureDimension::TwoDOrStacked,
                                         vulkan_texture.view()));
    assert(vulkan_resources.bind_sampler(0, vulkan_sampler));
    const auto third = vulkan_resources.prepare_draw(1, 4);
    assert(third.set == first.set);
    assert(vulkan_resources.bind_texture(1, xenon::gpu::TextureDimension::TwoDOrStacked,
                                         vulkan_texture.view()));
    assert(vulkan_resources.bind_sampler(1, vulkan_sampler));
    const auto fourth = vulkan_resources.prepare_draw(1, 5);
    assert(fourth.set != VK_NULL_HANDLE && fourth.set != first.set);
    assert(vulkan_resources.prepare_draw(1, 6).set == fourth.set);
    // A new batch on frame 1 starts again at slot 0 and writes its own set.
    const auto restarted = vulkan_resources.prepare_draw(1, 0);
    assert(restarted.set == first.set && restarted.constants_offset == first.constants_offset);
    assert(vulkan_resources.prepare_draw(2, 7).set != fourth.set);
    // Sets: the first draw, the texture 0 and texture 1 rebindings, and
    // frame 2's own; the draws that changed only constants wrote none.
    assert(vulkan_resources.sets_written() == written_before + 4u);
  }
  xenon::gpu::EdramSurfaceLayout vulkan_surface{
      0, 64, 64, xenon::gpu::MsaaSamples::X1, false, false};
  xenon::gpu::vulkan::RenderTargetImage vulkan_target;
  assert(vulkan_target.initialize(vulkan_context.physical_device(),
                                  vulkan_context.device(), vulkan_queue,
                                  vulkan_surface,
                                  xenon::gpu::ColorRenderTargetFormat::R8G8B8A8));
  std::vector<std::byte> vulkan_ownership_upload(64u * 64u * 4u);
  for (std::size_t i = 0; i < vulkan_ownership_upload.size(); ++i)
    vulkan_ownership_upload[i] = std::byte(i & 0xFFu);
  assert(vulkan_target.upload(vulkan_queue, vulkan_ownership_upload, 64u * 4u));
  std::vector<std::byte> vulkan_ownership_readback;
  std::uint32_t vulkan_ownership_pitch{};
  assert(vulkan_target.readback(vulkan_queue, 0, 0, 2, 2,
                                vulkan_ownership_readback,
                                vulkan_ownership_pitch));
  assert(vulkan_ownership_pitch == 8u);
  assert(std::memcmp(vulkan_ownership_readback.data(),
                     vulkan_ownership_upload.data(), 8u) == 0);
  assert(std::memcmp(vulkan_ownership_readback.data() + 8u,
                     vulkan_ownership_upload.data() + 64u * 4u, 8u) == 0);
  VkClearColorValue vulkan_clear{};
  vulkan_clear.float32[0] = 0.25f;
  vulkan_clear.float32[3] = 1.0f;
  assert(vulkan_target.clear(vulkan_queue, vulkan_clear));
  xenon::gpu::EdramSurfaceLayout vulkan_surface_1{
      16, 64, 64, xenon::gpu::MsaaSamples::X1, false, false};
  xenon::gpu::vulkan::RenderTargetImage vulkan_target_1;
  assert(vulkan_target_1.initialize(
      vulkan_context.physical_device(), vulkan_context.device(), vulkan_queue,
      vulkan_surface_1, xenon::gpu::ColorRenderTargetFormat::R8G8B8A8));
  assert(vulkan_target_1.clear(vulkan_queue, vulkan_clear));
  xenon::gpu::EdramSurfaceLayout vulkan_depth_surface{
      64, 64, 64, xenon::gpu::MsaaSamples::X1, false, true};
  xenon::gpu::vulkan::DepthTargetImage vulkan_depth;
  assert(vulkan_depth.initialize(vulkan_context.physical_device(),
                                  vulkan_context.device(), vulkan_depth_surface,
                                  xenon::gpu::DepthRenderTargetFormat::D24S8));
  assert(vulkan_depth.clear(vulkan_queue, 1.0f, 0));
  std::vector<std::uint32_t> vulkan_depth_readback;
  std::uint32_t vulkan_depth_pitch{};
  assert(vulkan_depth.readback_sample(vulkan_queue, 0, 0, 0, 4, 4,
                                      vulkan_depth_readback,
                                      vulkan_depth_pitch));
  assert(vulkan_depth_pitch == 16 && vulkan_depth_readback.size() == 16);
  for (const auto packed : vulkan_depth_readback)
    assert(packed == xenon::gpu::pack_depth_stencil(
                         xenon::gpu::DepthRenderTargetFormat::D24S8,
                         1.0f, 0));
#if defined(XENON_TEST_DXC)
  const auto vulkan_unorm24_write = exact_unorm24_depth_write<xenon::gpu::vulkan::DepthTargetImage>(
      vulkan_queue,
      [&](xenon::gpu::vulkan::DepthTargetImage& image, const xenon::gpu::EdramSurfaceLayout& surface) {
        return image.initialize(vulkan_context.physical_device(), vulkan_context.device(), surface,
                                xenon::gpu::DepthRenderTargetFormat::D24S8);
      },
      "Vulkan");
  for (const auto depth_format : {
           xenon::gpu::DepthRenderTargetFormat::D24S8,
           xenon::gpu::DepthRenderTargetFormat::D24FS8}) {
    struct Case {
      xenon::gpu::MsaaSamples msaa;
      bool native_2x;
      bool force_x2_on_x4;
    };
    constexpr std::array cases{
        Case{xenon::gpu::MsaaSamples::X1, true, false},
        Case{xenon::gpu::MsaaSamples::X2, true, false},
        Case{xenon::gpu::MsaaSamples::X2, false, true},
        Case{xenon::gpu::MsaaSamples::X4, true, false},
    };
    for (std::size_t case_index = 0; case_index < cases.size(); ++case_index) {
      const auto& test_case = cases[case_index];
      xenon::gpu::EdramSurfaceLayout transfer_surface{
          80u + 32u * static_cast<unsigned>(depth_format) +
              static_cast<std::uint32_t>(case_index) * 4u,
          4, 4, test_case.msaa, false, true};
      xenon::gpu::vulkan::DepthTargetImage transfer_target;
      assert(transfer_target.initialize(
          vulkan_context.physical_device(), vulkan_context.device(),
          transfer_surface, depth_format, test_case.native_2x));
      transfer_target.set_unorm24_depth_write(vulkan_unorm24_write);
      validate_depth_sample_transfer_matrix(
          transfer_target, vulkan_queue, depth_format, test_case.msaa,
          test_case.force_x2_on_x4, "Vulkan");
    }
  }
  xenon::gpu::EdramSurfaceLayout vulkan_msaa_surface{
      96, 8, 8, xenon::gpu::MsaaSamples::X4, false, false};
  xenon::gpu::vulkan::RenderTargetImage vulkan_msaa_target;
  assert(vulkan_msaa_target.initialize(
      vulkan_context.physical_device(), vulkan_context.device(), vulkan_queue,
      vulkan_msaa_surface, xenon::gpu::ColorRenderTargetFormat::R8G8B8A8));
  VkClearColorValue vulkan_msaa_clear{};
  vulkan_msaa_clear.float32[3] = 1.0f;
  assert(vulkan_msaa_target.clear(vulkan_queue, vulkan_msaa_clear));
  constexpr std::array<std::array<std::uint8_t, 4>, 4> sample_colors{{
      {{255, 0, 0, 255}}, {{0, 255, 0, 255}},
      {{0, 0, 255, 255}}, {{255, 255, 255, 255}}}};
  for (std::uint32_t guest_sample = 0; guest_sample < 4; ++guest_sample) {
    std::vector<std::byte> upload(8u * 8u * 4u);
    for (std::size_t pixel = 0; pixel < 64; ++pixel)
      std::memcpy(upload.data() + pixel * 4,
                  sample_colors[guest_sample].data(), 4);
    assert(vulkan_msaa_target.upload_sample(
        vulkan_queue, guest_sample, 0, 0, 8, 8, upload, 8u * 4u));
  }
  for (std::uint32_t guest_sample = 0; guest_sample < 4; ++guest_sample) {
    std::vector<std::byte> selected;
    std::uint32_t selected_pitch{};
    assert(vulkan_msaa_target.readback_sample(
        vulkan_queue, guest_sample, 0, 0, 8, 8, selected, selected_pitch));
    assert(selected_pitch == 32u && selected.size() == 256u);
    for (std::size_t pixel = 0; pixel < 64; ++pixel)
      assert(std::memcmp(selected.data() + pixel * 4,
                         sample_colors[guest_sample].data(), 4) == 0);
  }
  xenon::gpu::EdramSurfaceLayout vulkan_x2_surface{
      112, 8, 8, xenon::gpu::MsaaSamples::X2, false, false};
  for (const bool native_2x : {true, false}) {
    xenon::gpu::vulkan::RenderTargetImage target;
    assert(target.initialize(vulkan_context.physical_device(),
                             vulkan_context.device(), vulkan_queue,
                             vulkan_x2_surface,
                             xenon::gpu::ColorRenderTargetFormat::R8G8B8A8,
                             native_2x));
    assert(target.clear(vulkan_queue, vulkan_msaa_clear));
    for (std::uint32_t guest_sample = 0; guest_sample < 2; ++guest_sample) {
      std::vector<std::byte> upload(8u * 8u * 4u);
      for (std::size_t pixel = 0; pixel < 64; ++pixel)
        std::memcpy(upload.data() + pixel * 4,
                    sample_colors[guest_sample].data(), 4);
      assert(target.upload_sample(vulkan_queue, guest_sample, 0, 0, 8, 8,
                                  upload, 32));
    }
    for (std::uint32_t guest_sample = 0; guest_sample < 2; ++guest_sample) {
      std::vector<std::byte> selected;
      std::uint32_t pitch{};
      assert(target.readback_sample(vulkan_queue, guest_sample, 0, 0, 8, 8,
                                    selected, pitch));
      for (std::size_t pixel = 0; pixel < 64; ++pixel)
        assert(std::memcmp(selected.data() + pixel * 4,
                           sample_colors[guest_sample].data(), 4) == 0);
    }
    // Part 8 of the AC6 Runtime Readiness pass: when native 2x is
    // unavailable, Xenos X2 falls back to a 4x attachment using host
    // samples 0 and 3 (see validate_depth_sample_transfer_matrix's
    // identical depth check) - host samples 1 and 2 are padding and must
    // remain at the clear color (R8G8B8A8: {0,0,0,255} for this clear).
    // Depth already asserted this; color previously did not.
    if (!native_2x) {
      assert(target.host_msaa() == xenon::gpu::MsaaSamples::X4);
      constexpr std::array<std::uint8_t, 4> kClearColor{0, 0, 0, 255};
      std::vector<std::byte> native0, native3, padding1, padding2;
      std::uint32_t pitch{};
      assert(target.readback_native_sample(vulkan_queue, 0, 0, 0, 8, 8, native0, pitch));
      assert(target.readback_native_sample(vulkan_queue, 3, 0, 0, 8, 8, native3, pitch));
      assert(target.readback_native_sample(vulkan_queue, 1, 0, 0, 8, 8, padding1, pitch));
      assert(target.readback_native_sample(vulkan_queue, 2, 0, 0, 8, 8, padding2, pitch));
      for (std::size_t pixel = 0; pixel < 64; ++pixel) {
        assert(std::memcmp(native0.data() + pixel * 4, sample_colors[0].data(), 4) == 0);
        assert(std::memcmp(native3.data() + pixel * 4, sample_colors[1].data(), 4) == 0);
        assert(std::memcmp(padding1.data() + pixel * 4, kClearColor.data(), 4) == 0);
        assert(std::memcmp(padding2.data() + pixel * 4, kClearColor.data(), 4) == 0);
      }
    }
  }
  xenon::gpu::DxcShaderCompiler vulkan_compiler;
  assert(vulkan_compiler.available());
  xenon::gpu::ShaderCompileOptions vulkan_compile_options{};
  vulkan_compile_options.format = xenon::gpu::ShaderBinaryFormat::Spirv;
  const auto vulkan_vs = vulkan_compiler.compile(test_vertex_shader(),
                                                  vulkan_compile_options);
  const auto vulkan_ps = vulkan_compiler.compile(test_pixel_shader(),
                                                  vulkan_compile_options);
  assert(vulkan_vs.succeeded && vulkan_ps.succeeded);
  xenon::gpu::RasterState vulkan_raster{};
  xenon::gpu::vulkan::GraphicsPipeline vulkan_pipeline;
  const std::array vulkan_formats{vulkan_target.format(),
                                  vulkan_target_1.format()};
  const std::array<std::uint8_t, 2> vulkan_write_masks{0xFu, 0xFu};
  const std::array<xenon::gpu::BlendState, 2> vulkan_blend_states{};
  xenon::gpu::DepthTargetDescriptor vulkan_depth_state{};
  vulkan_depth_state.test_enabled = true;
  vulkan_depth_state.write_enabled = true;
  vulkan_depth_state.function = xenon::gpu::CompareFunction::Less;
  assert(vulkan_pipeline.initialize(
      vulkan_context.device(), vulkan_resources.pipeline_layout(), vulkan_vs,
      vulkan_ps, nullptr, vulkan_formats, xenon::gpu::MsaaSamples::X1,
      xenon::gpu::HostPrimitiveTopology::TriangleList, vulkan_raster,
      vulkan_write_masks, vulkan_blend_states, vulkan_depth.format(),
      &vulkan_depth_state));
  assert(vulkan_queue.execute([&](VkCommandBuffer command) {
    vulkan_target.transition_to_color_attachment(command);
    vulkan_target_1.transition_to_color_attachment(command);
    vulkan_depth.transition_to_depth_attachment(command);
    std::array<VkRenderingAttachmentInfo, 2> attachments{};
    attachments[0].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    attachments[0].imageView = vulkan_target.view();
    attachments[0].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachments[1].sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    attachments[1].imageView = vulkan_target_1.view();
    attachments[1].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea.extent = {vulkan_target.width(), vulkan_target.height()};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 2;
    rendering.pColorAttachments = attachments.data();
    VkRenderingAttachmentInfo depth_attachment{
        VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth_attachment.imageView = vulkan_depth.view();
    depth_attachment.imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depth_attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    depth_attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    rendering.pDepthAttachment = &depth_attachment;
    rendering.pStencilAttachment = &depth_attachment;
    vkCmdBeginRendering(command, &rendering);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS,
                      vulkan_pipeline.pipeline());
    const VkViewport viewport{0.0f, 0.0f, float(vulkan_target.width()),
                              float(vulkan_target.height()), 0.0f, 1.0f};
    const VkRect2D scissor{{0, 0}, {vulkan_target.width(), vulkan_target.height()}};
    vkCmdSetViewport(command, 0, 1, &viewport);
    vkCmdSetScissor(command, 0, 1, &scissor);
    vkCmdDraw(command, 3, 1, 0, 0);
    vkCmdEndRendering(command);
  }));
  std::vector<std::byte> vulkan_region;
  std::uint32_t vulkan_region_pitch{};
  assert(vulkan_target.readback(vulkan_queue, 31, 31, 33, 33,
                                vulkan_region, vulkan_region_pitch));
  assert(vulkan_region_pitch == 8 && vulkan_region.size() == 16);
  assert(std::to_integer<unsigned>(vulkan_region[5]) > 200u);
  xenon::gpu::vulkan::Buffer vulkan_draw_readback;
  xenon::gpu::vulkan::Buffer vulkan_draw_readback_1;
  constexpr VkDeviceSize kVulkanDrawBytes = 64u * 64u * 4u;
  assert(vulkan_draw_readback.initialize(
      vulkan_context.physical_device(), vulkan_context.device(),
      kVulkanDrawBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
  assert(vulkan_draw_readback_1.initialize(
      vulkan_context.physical_device(), vulkan_context.device(),
      kVulkanDrawBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
  assert(vulkan_queue.execute([&](VkCommandBuffer command) {
    std::array<VkImageMemoryBarrier2, 2> barriers{};
    for (auto& barrier : barriers) {
      barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
      barrier.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
      barrier.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
      barrier.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
      barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
      barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    }
    barriers[0].image = vulkan_target.image();
    barriers[1].image = vulkan_target_1.image();
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.imageMemoryBarrierCount = 2;
    dependency.pImageMemoryBarriers = barriers.data();
    vkCmdPipelineBarrier2(command, &dependency);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {64, 64, 1};
    vkCmdCopyImageToBuffer(command, vulkan_target.image(),
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           vulkan_draw_readback.buffer(), 1, &copy);
    vkCmdCopyImageToBuffer(command, vulkan_target_1.image(),
                           VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           vulkan_draw_readback_1.buffer(), 1, &copy);
    std::array<VkBufferMemoryBarrier2, 2> readback_barriers{};
    for (auto& barrier : readback_barriers) {
      barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
      barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
      barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
      barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
      barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
      barrier.size = kVulkanDrawBytes;
    }
    readback_barriers[0].buffer = vulkan_draw_readback.buffer();
    readback_barriers[1].buffer = vulkan_draw_readback_1.buffer();
    dependency.imageMemoryBarrierCount = 0;
    dependency.pImageMemoryBarriers = nullptr;
    dependency.bufferMemoryBarrierCount = 2;
    dependency.pBufferMemoryBarriers = readback_barriers.data();
    vkCmdPipelineBarrier2(command, &dependency);
  }));
  std::span<std::byte> vulkan_draw_pixels;
  std::span<std::byte> vulkan_draw_pixels_1;
  assert(vulkan_draw_readback.map(vulkan_draw_pixels));
  assert(vulkan_draw_readback_1.map(vulkan_draw_pixels_1));
  const auto vulkan_center = (32u * 64u + 32u) * 4u;
  assert(std::to_integer<unsigned>(vulkan_draw_pixels[vulkan_center + 1u]) > 200u);
  assert(std::to_integer<unsigned>(vulkan_draw_pixels_1[vulkan_center + 2u]) > 200u);
  vulkan_draw_readback.unmap();
  vulkan_draw_readback_1.unmap();
#endif
  constexpr std::uint32_t kVulkanProbeAddress = 0x4321;
  const std::array vulkan_probe{std::byte{0x6B}};
  assert(vulkan_guest_memory.write_physical(kVulkanProbeAddress,
                                            vulkan_probe));
  assert(vulkan_mirror.synchronize());
  xenon::gpu::vulkan::Buffer vulkan_readback;
  assert(vulkan_readback.initialize(
      vulkan_context.physical_device(), vulkan_context.device(), 1,
      VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
  assert(vulkan_queue.execute([&](VkCommandBuffer command) {
    VkBufferCopy copy{kVulkanProbeAddress, 0, 1};
    vkCmdCopyBuffer(command, vulkan_mirror.buffer(), vulkan_readback.buffer(),
                    1, &copy);
    VkBufferMemoryBarrier2 barrier{
        VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    barrier.buffer = vulkan_readback.buffer();
    barrier.size = 1;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.bufferMemoryBarrierCount = 1;
    dependency.pBufferMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(command, &dependency);
  }));
  std::span<std::byte> vulkan_mapped;
  assert(vulkan_readback.map(vulkan_mapped));
  assert(vulkan_mapped[0] == std::byte{0x6B});
  vulkan_readback.unmap();

  // GPU-authored guest memory must survive a smaller CPU write in the same
  // physical page, and must only be downloaded when CPU visibility is asked
  // for explicitly.
  constexpr std::uint32_t kVulkanGpuOwnedAddress = 0x5000;
  xenon::gpu::vulkan::Buffer vulkan_gpu_write;
  assert(vulkan_gpu_write.initialize(
      vulkan_context.physical_device(), vulkan_context.device(), 4,
      VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
  std::span<std::byte> vulkan_gpu_write_bytes;
  assert(vulkan_gpu_write.map(vulkan_gpu_write_bytes));
  vulkan_gpu_write_bytes[0] = std::byte{0xD1};
  vulkan_gpu_write_bytes[1] = std::byte{0xD2};
  vulkan_gpu_write_bytes[2] = std::byte{0xD3};
  vulkan_gpu_write_bytes[3] = std::byte{0xD4};
  assert(vulkan_queue.execute([&](VkCommandBuffer command) {
    VkBufferMemoryBarrier2 before{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    before.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    before.srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    before.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    before.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    before.buffer = vulkan_mirror.buffer();
    before.offset = kVulkanGpuOwnedAddress;
    before.size = 4;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.bufferMemoryBarrierCount = 1;
    dependency.pBufferMemoryBarriers = &before;
    vkCmdPipelineBarrier2(command, &dependency);
    VkBufferCopy copy{0, kVulkanGpuOwnedAddress, 4};
    vkCmdCopyBuffer(command, vulkan_gpu_write.buffer(), vulkan_mirror.buffer(), 1, &copy);
    VkBufferMemoryBarrier2 after{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    after.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    after.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    after.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    after.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
    after.buffer = vulkan_mirror.buffer();
    after.offset = kVulkanGpuOwnedAddress;
    after.size = 4;
    dependency.pBufferMemoryBarriers = &after;
    vkCmdPipelineBarrier2(command, &dependency);
  }));
  vulkan_mirror.mark_gpu_write(kVulkanGpuOwnedAddress, 4);
  assert(vulkan_mirror.has_gpu_dirty(kVulkanGpuOwnedAddress, 4));
  const std::array vulkan_cpu_byte{std::byte{0xEE}};
  assert(vulkan_guest_memory.write_physical(kVulkanGpuOwnedAddress + 1,
                                            vulkan_cpu_byte));
  assert(vulkan_mirror.synchronize());
  assert(vulkan_mirror.make_cpu_visible(kVulkanGpuOwnedAddress, 4));
  const std::array<std::byte, 4> vulkan_expected_gpu_cpu{
      std::byte{0xD1}, std::byte{0xEE}, std::byte{0xD3}, std::byte{0xD4}};
  assert(std::memcmp(vulkan_guest_memory.physical_data(kVulkanGpuOwnedAddress),
                     vulkan_expected_gpu_cpu.data(), 4) == 0);
  assert(!vulkan_mirror.has_gpu_dirty(kVulkanGpuOwnedAddress, 4));

  std::cout << "Vulkan device: "
            << vulkan_context.properties().device_name << '\n';
  }
#endif
#if defined(XENON_TEST_D3D12)
  xenon::gpu::d3d12::Context context;
  if (context.initialize({.enable_debug_layer = true})) {
    xenon::gpu::d3d12::CommandQueue queue;
    assert(queue.initialize(context.device()));
    std::vector<std::pair<std::uint32_t, std::uint32_t>> d3d_batch_slots;
    const auto d3d_batch_commands =
        xenon::gpu::d3d12::CommandQueue::kBatchCommandCount;
    const auto d3d_async_commands =
        d3d_batch_commands * xenon::gpu::d3d12::CommandQueue::kFrameCount + 2u;
    for (std::uint32_t i = 0; i < d3d_async_commands; ++i) {
      assert(queue.execute_async(
          [&](ID3D12GraphicsCommandList*, std::uint32_t frame,
              std::uint32_t draw_slot) {
            d3d_batch_slots.emplace_back(frame, draw_slot);
          }));
    }
    for (std::size_t i = 0; i < d3d_batch_slots.size(); ++i) {
      const auto expected_frame = static_cast<std::uint32_t>(
          (i / d3d_batch_commands) %
          xenon::gpu::d3d12::CommandQueue::kFrameCount);
      const auto expected_slot =
          static_cast<std::uint32_t>(i % d3d_batch_commands);
      assert(d3d_batch_slots[i].first == expected_frame);
      assert(d3d_batch_slots[i].second == expected_slot);
    }
    assert(queue.flush());
    const auto d3d_async_value = queue.last_submitted_value();
    assert(d3d_async_value != 0);
    assert(queue.wait_idle());
    assert(queue.completed_value() >= d3d_async_value);
    assert(queue.execute([](ID3D12GraphicsCommandList*) {}));
    xenon::gpu::d3d12::Buffer upload;
    assert(upload.initialize(context.device(), 4096, D3D12_HEAP_TYPE_UPLOAD,
                             D3D12_RESOURCE_STATE_GENERIC_READ));
    std::span<std::byte> mapped;
    assert(upload.map(mapped) && mapped.size() == 4096);
    mapped[0] = std::byte{0x5A};
    upload.unmap();

    // Exercise the real 512 MiB Xbox physical-memory mirror, including a
    // post-initialization dirty-page update and GPU-to-CPU verification.
    xenon::memory::AddressSpace guest_memory;
    assert(guest_memory.initialize());
    xenon::gpu::d3d12::GuestMemoryMirror mirror;
    assert(mirror.initialize(context.device(), queue, guest_memory));
    assert(!mirror.device_range_valid(0x2000u, 4u));
    assert(mirror.synchronize_range(0x2000u, 4u));
    assert(mirror.device_range_valid(0x2000u, 4u));
    assert(!mirror.device_range_valid(0x3000u, 4u));
    assert(mirror.synchronize());
    // The dirty ranges one draw needs are recorded as one copy batch (one barrier
    // pair, one ordered command), not one per range; staged work is recorded
    // before the next submission even without an explicit flush.
    {
      constexpr std::uint32_t kBase = 0x400000u, kStride = 0x10000u, kRanges = 5u;
      for (std::uint32_t i = 0; i < kRanges; ++i) {
        const std::array<std::byte, 4> pattern{std::byte(0xA0u + i), std::byte(1), std::byte(2),
                                                std::byte(3)};
        assert(guest_memory.write_physical(kBase + i * kStride, pattern));
      }
      assert(mirror.flush_pending_uploads());
      const auto batches_before = mirror.upload_batches();
      const auto ranges_before = mirror.upload_ranges();
      for (std::uint32_t i = 0; i < kRanges; ++i)
        assert(mirror.synchronize_range(kBase + i * kStride, 4u));
      assert(mirror.uploads_pending());
      assert(mirror.upload_batches() == batches_before);
      assert(mirror.flush_pending_uploads());
      assert(!mirror.uploads_pending());
      assert(mirror.upload_batches() == batches_before + 1u);
      assert(mirror.upload_ranges() == ranges_before + kRanges);
      for (std::uint32_t i = 0; i < kRanges; ++i)
        assert(mirror.device_range_valid(kBase + i * kStride, 4u));
      // A submission flushes what is staged.
      for (std::uint32_t i = 0; i < kRanges; ++i) {
        const std::array<std::byte, 4> pattern{std::byte(0xB0u + i), std::byte(1), std::byte(2),
                                                std::byte(3)};
        assert(guest_memory.write_physical(kBase + i * kStride, pattern));
        assert(mirror.synchronize_range(kBase + i * kStride, 4u));
      }
      assert(mirror.uploads_pending());
      assert(queue.wait_idle());
      assert(!mirror.uploads_pending());
      assert(mirror.upload_batches() == batches_before + 2u);
      assert(mirror.upload_ranges() == ranges_before + 2u * kRanges);
    }
    xenon::gpu::d3d12::ResourceLayout resources;
    assert(resources.initialize(context.device()));
    assert(resources.ready());
    assert(resources.bind_guest_memory(mirror.resource(),
                                       xenon::memory::kPhysicalMemorySize));
    xenon::gpu::TextureDescriptor texture_descriptor{};
    texture_descriptor.base_address = 0xC000;
    texture_descriptor.width = 4;
    texture_descriptor.height = 4;
    texture_descriptor.depth = 1;
    texture_descriptor.pitch = 32;
    texture_descriptor.format = 6;
    texture_descriptor.valid = true;
    for (std::uint32_t y = 0; y < 4; ++y)
      for (std::uint32_t x = 0; x < 4; ++x) {
        const std::uint32_t pixel = 0xFF000000u | (y << 8) | x;
        assert(guest_memory.write_physical(
            texture_descriptor.base_address + y * 128 + x * 4,
            std::as_bytes(std::span(&pixel, 1))));
      }
    const auto decoded = xenon::gpu::decode_texture(
        texture_descriptor,
        {guest_memory.physical_data(), xenon::memory::kPhysicalMemorySize});
    assert(decoded.valid);
    xenon::gpu::d3d12::TextureImage texture;
    assert(texture.initialize(context.device(), queue, decoded));
    assert(resources.bind_texture(0, xenon::gpu::TextureDimension::TwoDOrStacked,
                                  texture.resource(), texture.format(), 1,
                                  texture_descriptor));
    assert(resources.bind_sampler(0, texture_descriptor));
    // GPU V3: a frame's descriptor tables live in one heap pair, bound once
    // per command list. A draw with nothing rebound since an earlier draw of
    // the same batch reuses that draw's tables; a rebinding gets a fresh copy
    // in the next free region of the batch; a new batch on the frame never
    // reuses the previous batch's tables; another frame uses its own heaps.
    {
      constexpr std::uint64_t kBatch = 100, kNextBatch = 101, kOtherFrameBatch = 102;
      const auto copied_before = resources.tables_copied();
      const auto reused_before = resources.tables_reused();
      const auto constants_uploaded_before = resources.constants_uploaded();
      const auto constants_reused_before = resources.constants_reused();
      const auto first = resources.prepare_draw(1, 0, kBatch);
      const auto second = resources.prepare_draw(1, 1, kBatch);
      assert(first.valid && second.valid && !first.exhausted);
      assert(first.resources.ptr && first.samplers.ptr && first.constants);
      assert(second.resources.ptr == first.resources.ptr);
      assert(second.samplers.ptr == first.samplers.ptr);
      // Identical constants share the earlier draw's slot (one upload).
      assert(second.constants == first.constants);
      // Binding the same view and sampler again changes nothing.
      assert(resources.bind_texture(0, xenon::gpu::TextureDimension::TwoDOrStacked,
                                    texture.resource(), texture.format(), 1,
                                    texture_descriptor));
      assert(resources.bind_sampler(0, texture_descriptor));
      const auto third = resources.prepare_draw(1, 2, kBatch);
      assert(third.resources.ptr == first.resources.ptr);
      // A new binding (slot 1's view and sampler) is copied into the batch's
      // next region.
      assert(resources.bind_texture(1, xenon::gpu::TextureDimension::TwoDOrStacked,
                                    texture.resource(), texture.format(), 1,
                                    texture_descriptor));
      assert(resources.bind_sampler(1, texture_descriptor));
      assert(third.constants == first.constants);
      // A constant change gets a slot of its own; draws before it keep theirs.
      resources.constants()[0] = std::byte{0x5A};
      const auto fourth = resources.prepare_draw(1, 3, kBatch);
      assert(fourth.constants != first.constants);
      const auto resource_stride = std::uint64_t(xenon::gpu::d3d12::ResourceLayout::kResourceCount) *
                                   context.device()->GetDescriptorHandleIncrementSize(
                                       D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
      assert(fourth.resources.ptr == first.resources.ptr + resource_stride);
      assert(fourth.samplers.ptr != first.samplers.ptr);
      assert(fourth.memory_export.ptr > fourth.resources.ptr);
      // Each draw slot keeps its own constants.
      assert(fourth.constants == first.constants + 3u * xenon::gpu::kShaderConstantBufferBytes);
      const auto fifth = resources.prepare_draw(1, 4, kBatch);
      assert(fifth.resources.ptr == fourth.resources.ptr);
      assert(fifth.constants == fourth.constants);
      assert(resources.constants_uploaded() == constants_uploaded_before + 2u);
      assert(resources.constants_reused() == constants_reused_before + 3u);
      // A new batch on frame 1 copies its tables again, from the first region.
      const auto restarted = resources.prepare_draw(1, 0, kNextBatch);
      assert(restarted.resources.ptr == first.resources.ptr);
      // Even at a later slot, a new batch never reuses the last batch's
      // tables: the regions they lived in are being rewritten.
      const auto copied_at_restart = resources.tables_copied();
      const auto late = resources.prepare_draw(1, 9, kNextBatch + 10u);
      assert(late.valid && resources.tables_copied() == copied_at_restart + 1u);
      const auto other = resources.prepare_draw(2, 5, kOtherFrameBatch);
      assert(other.resources.ptr ==
             resources.resource_heap(2)->GetGPUDescriptorHandleForHeapStart().ptr);
      assert(resources.resource_heap(1) != resources.resource_heap(2));
      assert(resources.tables_copied() == copied_before + 5u);
      assert(resources.tables_reused() == reused_before + 3u);

      // A batch holds at most kSamplerRegions distinct sampler tables (the
      // shader-visible sampler heap's 2048 descriptors): the next draw that
      // needs one is refused as exhausted - its batch must be submitted - and
      // the next batch has room again.
      constexpr std::uint64_t kFullBatch = 200;
      auto varied = texture_descriptor;
      std::uint32_t slot = 0;
      bool exhausted = false;
      for (std::uint32_t draw = 0;
           draw <= xenon::gpu::d3d12::ResourceLayout::kSamplerRegions; ++draw) {
        // A new sampler state each draw.
        varied.mip_min_level = static_cast<std::uint8_t>(draw % 16u);
        varied.mip_max_level = 15u;
        varied.mag_filter = static_cast<std::uint8_t>((draw / 16u) & 1u);
        varied.min_filter = static_cast<std::uint8_t>((draw / 32u) & 1u);
        varied.clamps[0] = static_cast<std::uint8_t>(draw / 64u * 2u);
        assert(resources.bind_sampler(0, varied));
        const auto tables = resources.prepare_draw(0, slot++, kFullBatch);
        if (draw < xenon::gpu::d3d12::ResourceLayout::kSamplerRegions) {
          assert(tables.valid && !tables.exhausted);
        } else {
          assert(!tables.valid && tables.exhausted);
          exhausted = true;
        }
      }
      assert(exhausted);
      const auto next = resources.prepare_draw(0, 0, kFullBatch + 1u);
      assert(next.valid && !next.exhausted);
    }
    xenon::gpu::EdramSurfaceLayout d3d_surface{
        0, 64, 64, xenon::gpu::MsaaSamples::X1, false, false};
    xenon::gpu::d3d12::RenderTargetImage d3d_target;
    assert(d3d_target.initialize(context.device(), d3d_surface,
                                 xenon::gpu::ColorRenderTargetFormat::R8G8B8A8));
    std::vector<std::byte> d3d_ownership_upload(64u * 64u * 4u);
    for (std::size_t i = 0; i < d3d_ownership_upload.size(); ++i)
      d3d_ownership_upload[i] = std::byte(i & 0xFFu);
    assert(d3d_target.upload(queue, d3d_ownership_upload, 64u * 4u));
    std::vector<std::byte> d3d_ownership_readback;
    std::uint32_t d3d_ownership_pitch{};
    assert(d3d_target.readback(queue, 0, 0, 2, 2,
                               d3d_ownership_readback,
                               d3d_ownership_pitch));
    assert(d3d_ownership_pitch == 8u);
    assert(std::memcmp(d3d_ownership_readback.data(),
                       d3d_ownership_upload.data(), 8u) == 0);
    assert(std::memcmp(d3d_ownership_readback.data() + 8u,
                       d3d_ownership_upload.data() + 64u * 4u, 8u) == 0);
    const float d3d_clear[4]{0.25f, 0.0f, 0.0f, 1.0f};
    assert(d3d_target.clear(queue, d3d_clear));
    xenon::gpu::EdramSurfaceLayout d3d_surface_1{
        16, 64, 64, xenon::gpu::MsaaSamples::X1, false, false};
    xenon::gpu::d3d12::RenderTargetImage d3d_target_1;
    assert(d3d_target_1.initialize(
        context.device(), d3d_surface_1,
        xenon::gpu::ColorRenderTargetFormat::R8G8B8A8));
    assert(d3d_target_1.clear(queue, d3d_clear));
    xenon::gpu::EdramSurfaceLayout d3d_depth_surface{
        64, 64, 64, xenon::gpu::MsaaSamples::X1, false, true};
    xenon::gpu::d3d12::DepthTargetImage d3d_depth;
    assert(d3d_depth.initialize(context.device(), d3d_depth_surface,
                                 xenon::gpu::DepthRenderTargetFormat::D24S8));
    assert(d3d_depth.clear(queue, 1.0f, 0));
#if defined(XENON_TEST_DXC)
    const auto d3d12_unorm24_write = exact_unorm24_depth_write<xenon::gpu::d3d12::DepthTargetImage>(
        queue,
        [&](xenon::gpu::d3d12::DepthTargetImage& image,
            const xenon::gpu::EdramSurfaceLayout& surface) {
          return image.initialize(context.device(), surface,
                                  xenon::gpu::DepthRenderTargetFormat::D24S8);
        },
        "D3D12");
    for (const auto depth_format : {
             xenon::gpu::DepthRenderTargetFormat::D24S8,
             xenon::gpu::DepthRenderTargetFormat::D24FS8}) {
      struct Case {
        xenon::gpu::MsaaSamples msaa;
        bool native_2x;
        bool force_x2_on_x4;
      };
      constexpr std::array cases{
          Case{xenon::gpu::MsaaSamples::X1, true, false},
          Case{xenon::gpu::MsaaSamples::X2, true, false},
          Case{xenon::gpu::MsaaSamples::X2, false, true},
          Case{xenon::gpu::MsaaSamples::X4, true, false},
      };
      for (std::size_t case_index = 0; case_index < cases.size(); ++case_index) {
        const auto& test_case = cases[case_index];
        xenon::gpu::EdramSurfaceLayout transfer_surface{
            80u + 32u * static_cast<unsigned>(depth_format) +
                static_cast<std::uint32_t>(case_index) * 4u,
            4, 4, test_case.msaa, false, true};
        xenon::gpu::d3d12::DepthTargetImage transfer_target;
        assert(transfer_target.initialize(context.device(), transfer_surface,
                                          depth_format, test_case.native_2x));
        transfer_target.set_unorm24_depth_write(d3d12_unorm24_write);
        validate_depth_sample_transfer_matrix(
            transfer_target, queue, depth_format, test_case.msaa,
            test_case.force_x2_on_x4, "D3D12");
      }
    }
    xenon::gpu::EdramSurfaceLayout d3d_msaa_surface{
        96, 8, 8, xenon::gpu::MsaaSamples::X4, false, false};
    xenon::gpu::d3d12::RenderTargetImage d3d_msaa_target;
    assert(d3d_msaa_target.initialize(
        context.device(), d3d_msaa_surface,
        xenon::gpu::ColorRenderTargetFormat::R8G8B8A8));
    const float d3d_msaa_clear[4]{0, 0, 0, 1};
    assert(d3d_msaa_target.clear(queue, d3d_msaa_clear));
    constexpr std::array<std::array<std::uint8_t, 4>, 4> d3d_sample_colors{{
        {{255, 0, 0, 255}}, {{0, 255, 0, 255}},
        {{0, 0, 255, 255}}, {{255, 255, 255, 255}}}};
    for (std::uint32_t guest_sample = 0; guest_sample < 4; ++guest_sample) {
      std::vector<std::byte> sample_upload(8u * 8u * 4u);
      for (std::size_t pixel = 0; pixel < 64; ++pixel)
        std::memcpy(sample_upload.data() + pixel * 4,
                    d3d_sample_colors[guest_sample].data(), 4);
      assert(d3d_msaa_target.upload_sample(
          queue, guest_sample, 0, 0, 8, 8, sample_upload, 8u * 4u));
    }
    for (std::uint32_t guest_sample = 0; guest_sample < 4; ++guest_sample) {
      std::vector<std::byte> selected;
      std::uint32_t selected_pitch{};
      assert(d3d_msaa_target.readback_sample(
          queue, guest_sample, 0, 0, 8, 8, selected, selected_pitch));
      assert(selected_pitch == 32u && selected.size() == 256u);
      for (std::size_t pixel = 0; pixel < 64; ++pixel)
        assert(std::memcmp(selected.data() + pixel * 4,
                           d3d_sample_colors[guest_sample].data(), 4) == 0);
    }
    xenon::gpu::EdramSurfaceLayout d3d_x2_surface{
        112, 8, 8, xenon::gpu::MsaaSamples::X2, false, false};
    for (const bool native_2x : {true, false}) {
      xenon::gpu::d3d12::RenderTargetImage target;
      assert(target.initialize(
          context.device(), d3d_x2_surface,
          xenon::gpu::ColorRenderTargetFormat::R8G8B8A8, native_2x));
      assert(target.clear(queue, d3d_msaa_clear));
      for (std::uint32_t guest_sample = 0; guest_sample < 2; ++guest_sample) {
        std::vector<std::byte> upload(8u * 8u * 4u);
        for (std::size_t pixel = 0; pixel < 64; ++pixel)
          std::memcpy(upload.data() + pixel * 4,
                      d3d_sample_colors[guest_sample].data(), 4);
        assert(target.upload_sample(queue, guest_sample, 0, 0, 8, 8,
                                    upload, 32));
      }
      for (std::uint32_t guest_sample = 0; guest_sample < 2; ++guest_sample) {
        std::vector<std::byte> selected;
        std::uint32_t pitch{};
        assert(target.readback_sample(queue, guest_sample, 0, 0, 8, 8,
                                      selected, pitch));
        for (std::size_t pixel = 0; pixel < 64; ++pixel)
          assert(std::memcmp(selected.data() + pixel * 4,
                             d3d_sample_colors[guest_sample].data(), 4) == 0);
      }
      // Part 8 of the AC6 Runtime Readiness pass: see the identical Vulkan
      // check above - host samples 1/2 are padding when X2 falls back to a
      // native X4 attachment and must remain at the clear color.
      if (!native_2x) {
        assert(target.host_msaa() == xenon::gpu::MsaaSamples::X4);
        constexpr std::array<std::uint8_t, 4> kClearColor{0, 0, 0, 255};
        std::vector<std::byte> native0, native3, padding1, padding2;
        std::uint32_t pitch{};
        assert(target.readback_native_sample(queue, 0, 0, 0, 8, 8, native0, pitch));
        assert(target.readback_native_sample(queue, 3, 0, 0, 8, 8, native3, pitch));
        assert(target.readback_native_sample(queue, 1, 0, 0, 8, 8, padding1, pitch));
        assert(target.readback_native_sample(queue, 2, 0, 0, 8, 8, padding2, pitch));
        for (std::size_t pixel = 0; pixel < 64; ++pixel) {
          assert(std::memcmp(native0.data() + pixel * 4, d3d_sample_colors[0].data(), 4) == 0);
          assert(std::memcmp(native3.data() + pixel * 4, d3d_sample_colors[1].data(), 4) == 0);
          assert(std::memcmp(padding1.data() + pixel * 4, kClearColor.data(), 4) == 0);
          assert(std::memcmp(padding2.data() + pixel * 4, kClearColor.data(), 4) == 0);
        }
      }
    }
    xenon::gpu::DxcShaderCompiler d3d_compiler;
    assert(d3d_compiler.available());
    const auto d3d_vs = d3d_compiler.compile(test_vertex_shader());
    const auto d3d_ps = d3d_compiler.compile(test_pixel_shader());
    assert(d3d_vs.succeeded && d3d_ps.succeeded);
    xenon::gpu::RasterState d3d_raster{};
    xenon::gpu::d3d12::GraphicsPipeline d3d_pipeline;
    const std::array d3d_formats{d3d_target.format(), d3d_target_1.format()};
    const std::array<std::uint8_t, 2> d3d_write_masks{0xFu, 0xFu};
    const std::array<xenon::gpu::BlendState, 2> d3d_blend_states{};
    xenon::gpu::DepthTargetDescriptor d3d_depth_state{};
    d3d_depth_state.test_enabled = true;
    d3d_depth_state.write_enabled = true;
    d3d_depth_state.function = xenon::gpu::CompareFunction::Less;
    // Runtimes without OPTIONS14 (Windows 10, Server 2022) must still build
    // this pipeline through the legacy description; report which path ran.
    D3D12_FEATURE_DATA_D3D12_OPTIONS14 d3d_options14{};
    const bool d3d_independent_stencil_masks =
        SUCCEEDED(context.device()->CheckFeatureSupport(
            D3D12_FEATURE_D3D12_OPTIONS14, &d3d_options14,
            sizeof(d3d_options14))) &&
        d3d_options14.IndependentFrontAndBackStencilRefMaskSupported;
    std::cout << "D3D12 independent front/back stencil masks: "
              << (d3d_independent_stencil_masks ? "supported" : "unsupported")
              << '\n';
    const bool d3d_pipeline_ready = d3d_pipeline.initialize(
        context.device(), resources.root_signature(), d3d_vs, d3d_ps,
        nullptr, d3d_formats, xenon::gpu::MsaaSamples::X1,
        xenon::gpu::HostPrimitiveTopology::TriangleList, d3d_raster,
        d3d_write_masks, d3d_blend_states, d3d_depth.format(),
        &d3d_depth_state);
    if (!d3d_pipeline_ready)
      std::cerr << "D3D12 pipeline: " << d3d_pipeline.error() << '\n';
    assert(d3d_pipeline_ready);
    std::cout << "D3D12 pipeline ready\n";
    const auto d3d_tables = resources.prepare_draw(0, 0, 1);
    assert(d3d_tables.resources.ptr && d3d_tables.samplers.ptr && d3d_tables.constants);
    assert(queue.execute([&](ID3D12GraphicsCommandList* list) {
      list->SetPipelineState(d3d_pipeline.pipeline());
      list->SetGraphicsRootSignature(resources.root_signature());
      ID3D12DescriptorHeap* heaps[]{resources.resource_heap(0), resources.sampler_heap(0)};
      list->SetDescriptorHeaps(2, heaps);
      list->SetGraphicsRootConstantBufferView(0, d3d_tables.constants);
      list->SetGraphicsRootDescriptorTable(1, d3d_tables.resources);
      list->SetGraphicsRootDescriptorTable(2, d3d_tables.samplers);
      const D3D12_VIEWPORT viewport{0.0f, 0.0f, float(d3d_target.width()),
                                    float(d3d_target.height()), 0.0f, 1.0f};
      const D3D12_RECT scissor{0, 0, static_cast<LONG>(d3d_target.width()),
                               static_cast<LONG>(d3d_target.height())};
      list->RSSetViewports(1, &viewport);
      list->RSSetScissorRects(1, &scissor);
      const std::array rtvs{d3d_target.rtv(), d3d_target_1.rtv()};
      const auto dsv = d3d_depth.dsv();
      list->OMSetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(),
                               FALSE, &dsv);
      list->IASetPrimitiveTopology(d3d_pipeline.native_topology());
      list->DrawInstanced(3, 1, 0, 0);
    }));
    std::vector<std::byte> d3d_region;
    std::uint32_t d3d_region_pitch{};
    assert(d3d_target.readback(queue, 31, 31, 33, 33, d3d_region,
                               d3d_region_pitch));
    assert(d3d_region_pitch == 8 && d3d_region.size() == 16);
    assert(std::to_integer<unsigned>(d3d_region[5]) > 200u);
    const auto draw_desc = d3d_target.resource()->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT draw_footprint{};
    UINT draw_rows{};
    UINT64 draw_row_bytes{};
    UINT64 draw_total_bytes{};
    context.device()->GetCopyableFootprints(&draw_desc, 0, 1, 0,
                                             &draw_footprint, &draw_rows,
                                             &draw_row_bytes, &draw_total_bytes);
    xenon::gpu::d3d12::Buffer d3d_draw_readback;
    xenon::gpu::d3d12::Buffer d3d_draw_readback_1;
    assert(d3d_draw_readback.initialize(context.device(), draw_total_bytes,
                                         D3D12_HEAP_TYPE_READBACK,
                                         D3D12_RESOURCE_STATE_COPY_DEST));
    assert(d3d_draw_readback_1.initialize(context.device(), draw_total_bytes,
                                           D3D12_HEAP_TYPE_READBACK,
                                           D3D12_RESOURCE_STATE_COPY_DEST));
    assert(queue.execute([&](ID3D12GraphicsCommandList* list) {
      std::array<D3D12_RESOURCE_BARRIER, 2> barriers{};
      const std::array<ID3D12Resource*, 2> draw_targets{
          d3d_target.resource(), d3d_target_1.resource()};
      for (std::size_t i = 0; i < barriers.size(); ++i) {
        auto& barrier = barriers[i];
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
        barrier.Transition.pResource = draw_targets[i];
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
      }
      list->ResourceBarrier(static_cast<UINT>(barriers.size()),
                            barriers.data());
      const D3D12_TEXTURE_COPY_LOCATION source{
          d3d_target.resource(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
          {.SubresourceIndex = 0}};
      const D3D12_TEXTURE_COPY_LOCATION source_1{
          d3d_target_1.resource(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
          {.SubresourceIndex = 0}};
      const D3D12_TEXTURE_COPY_LOCATION destination{
          d3d_draw_readback.resource(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
          {.PlacedFootprint = draw_footprint}};
      const D3D12_TEXTURE_COPY_LOCATION destination_1{
          d3d_draw_readback_1.resource(),
          D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
          {.PlacedFootprint = draw_footprint}};
      list->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
      list->CopyTextureRegion(&destination_1, 0, 0, 0, &source_1, nullptr);
    }));
    std::span<std::byte> d3d_draw_pixels;
    std::span<std::byte> d3d_draw_pixels_1;
    assert(d3d_draw_readback.map(d3d_draw_pixels));
    assert(d3d_draw_readback_1.map(d3d_draw_pixels_1));
    const auto d3d_center = std::size_t(draw_footprint.Footprint.RowPitch) * 32u + 32u * 4u;
    assert(std::to_integer<unsigned>(d3d_draw_pixels[d3d_center + 1u]) > 200u);
    assert(std::to_integer<unsigned>(d3d_draw_pixels_1[d3d_center + 2u]) > 200u);
    d3d_draw_readback.unmap();
    d3d_draw_readback_1.unmap();
#endif
    constexpr std::uint32_t kProbeAddress = 0x1234;
    const std::array probe{std::byte{0xA5}};
    assert(guest_memory.write_physical(kProbeAddress, probe));
    assert(mirror.synchronize());
    xenon::gpu::d3d12::Buffer readback;
    assert(readback.initialize(context.device(), 1, D3D12_HEAP_TYPE_READBACK,
                               D3D12_RESOURCE_STATE_COPY_DEST));
    assert(queue.execute([&](ID3D12GraphicsCommandList* list) {
      list->CopyBufferRegion(readback.resource(), 0, mirror.resource(),
                             kProbeAddress, 1);
    }));
    assert(readback.map(mapped) && mapped[0] == std::byte{0xA5});
    readback.unmap();

    constexpr std::uint32_t kGpuOwnedAddress = 0x6000;
    xenon::gpu::d3d12::Buffer gpu_write;
    assert(gpu_write.initialize(context.device(), 4, D3D12_HEAP_TYPE_UPLOAD,
                                D3D12_RESOURCE_STATE_GENERIC_READ));
    std::span<std::byte> gpu_write_bytes;
    assert(gpu_write.map(gpu_write_bytes));
    gpu_write_bytes[0] = std::byte{0xC1};
    gpu_write_bytes[1] = std::byte{0xC2};
    gpu_write_bytes[2] = std::byte{0xC3};
    gpu_write_bytes[3] = std::byte{0xC4};
    assert(queue.execute([&](ID3D12GraphicsCommandList* list) {
      D3D12_RESOURCE_BARRIER to_copy{};
      to_copy.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      to_copy.Transition.pResource = mirror.resource();
      to_copy.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
      to_copy.Transition.StateBefore = D3D12_RESOURCE_STATE_GENERIC_READ;
      to_copy.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
      list->ResourceBarrier(1, &to_copy);
      list->CopyBufferRegion(mirror.resource(), kGpuOwnedAddress,
                             gpu_write.resource(), 0, 4);
      std::swap(to_copy.Transition.StateBefore, to_copy.Transition.StateAfter);
      list->ResourceBarrier(1, &to_copy);
    }));
    mirror.mark_gpu_write(kGpuOwnedAddress, 4);
    assert(mirror.has_gpu_dirty(kGpuOwnedAddress, 4));
    const std::array cpu_byte{std::byte{0xEE}};
    assert(guest_memory.write_physical(kGpuOwnedAddress + 1, cpu_byte));
    assert(mirror.synchronize());
    assert(mirror.make_cpu_visible(kGpuOwnedAddress, 4));
    const std::array<std::byte, 4> expected_gpu_cpu{
        std::byte{0xC1}, std::byte{0xEE}, std::byte{0xC3}, std::byte{0xC4}};
    assert(std::memcmp(guest_memory.physical_data(kGpuOwnedAddress),
                       expected_gpu_cpu.data(), 4) == 0);
    assert(!mirror.has_gpu_dirty(kGpuOwnedAddress, 4));

    std::cout << "D3D12 adapter: " << context.properties().adapter_name << '\n';
  } else {
    std::cout << "D3D12 unavailable: " << context.error() << '\n';
  }
#endif
  std::cout << capabilities[0].detail << '\n';

#if defined(_WIN32) && defined(XENON_TEST_D3D12)
  {
    std::cout << "D3D12 presentation\n";
    HWND window = create_presentation_test_window(96, 64);
    assert(window != nullptr);
    {
      xenon::memory::AddressSpace memory;
      assert(memory.initialize());
      auto frame = make_presentation_test_frame(memory);
      xenon::gpu::Edram edram;
      xenon::gpu::d3d12::Backend backend;
      assert(backend.initialize());
      std::cout << "D3D12 presentation: backend initialized\n";
      backend.begin_submission(memory, edram);
      backend.end_submission();
      std::cout << "D3D12 presentation: submission bracketed\n";
      xenon::gpu::PresentationConfig config{};
      config.width = 96;
      config.height = 64;
      config.vsync = false;
      assert(backend.configure_presentation(window, config));
      assert(backend.presentation_ready());
      std::cout << "D3D12 presentation: swapchain configured\n";
      report_debug_layer_messages("D3D12 presentation: configure");
      assert(acceptable_present_status(backend.present(frame)));
      std::cout << "D3D12 presentation: first present\n";
      report_debug_layer_messages("D3D12 presentation: first present");
      MoveWindow(window, 0, 0, 128, 72, FALSE);
      assert(backend.resize_presentation(128, 72));
      assert(acceptable_present_status(backend.present(frame)));
      std::cout << "D3D12 presentation: resized present\n";
      report_debug_layer_messages("D3D12 presentation: resize and present");
      // Regression (AC6 crashed in the driver on going fullscreen): the
      // window thread resizes while the GPU thread presents. Resizes from
      // another thread are applied by the presents, never under them.
      {
        std::atomic<bool> resizing{true};
        std::thread window_thread([&] {
          for (int i = 0; i < 40; ++i) {
            const std::uint32_t width = (i & 1) ? 160u : 128u;
            const std::uint32_t height = (i & 1) ? 90u : 72u;
            assert(backend.resize_presentation(width, height));
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
          }
          resizing = false;
        });
        while (resizing) assert(acceptable_present_status(backend.present(frame)));
        window_thread.join();
        assert(acceptable_present_status(backend.present(frame)));
      }
      std::cout << "D3D12 presentation: resized from another thread while presenting\n";
      report_debug_layer_messages("D3D12 presentation: concurrent resize");
    }
    report_debug_layer_messages("D3D12 presentation: backend teardown");
    DestroyWindow(window);
    std::cout << "D3D12 presentation: torn down\n";
    report_debug_layer_messages("D3D12 presentation: window destroyed");
  }
#endif

#if defined(_WIN32) && defined(XENON_TEST_VULKAN)
  if (!xenon::test::vulkan_device_present()) {
    std::cout << "Vulkan presentation: no Vulkan device on this machine; skipped\n";
  } else {
    std::cout << "Vulkan presentation\n";
    HWND window = create_presentation_test_window(96, 64);
    assert(window != nullptr);
    {
      xenon::memory::AddressSpace memory;
      assert(memory.initialize());
      auto frame = make_presentation_test_frame(memory);
      xenon::gpu::Edram edram;
      xenon::gpu::vulkan::Backend backend;
      xenon::gpu::vulkan::ContextConfig context_config{};
      context_config.instance_extensions = {
          VK_KHR_SURFACE_EXTENSION_NAME,
          VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
      };
      assert(backend.initialize(context_config));
      VkWin32SurfaceCreateInfoKHR surface_info{
          VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
      surface_info.hinstance = GetModuleHandleW(nullptr);
      surface_info.hwnd = window;
      VkSurfaceKHR surface = VK_NULL_HANDLE;
      assert(vkCreateWin32SurfaceKHR(backend.instance(), &surface_info, nullptr,
                                     &surface) == VK_SUCCESS);
      backend.begin_submission(memory, edram);
      backend.end_submission();
      xenon::gpu::PresentationConfig config{};
      config.width = 96;
      config.height = 64;
      config.vsync = false;
      assert(backend.configure_presentation(surface, config, true));
      assert(backend.presentation_ready());
      assert(acceptable_present_status(backend.present(frame)));
      MoveWindow(window, 0, 0, 128, 72, FALSE);
      assert(backend.resize_presentation(128, 72));
      assert(acceptable_present_status(backend.present(frame)));
    }
    DestroyWindow(window);
  }
#endif
  g_test_finished = true;
#if defined(_WIN32)
  if (const int notifications = g_directx_debug_notifications.load()) {
    std::cerr << notifications << " DirectX debug-layer notification(s); failing\n";
    return 1;
  }
#endif
  std::cout << "xenon_backend_capability_tests: ok\n";
}

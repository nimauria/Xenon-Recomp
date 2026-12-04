// Device loss on a host GPU queue (§3.2): a value the GPU never completes is
// reported as Failed, never as complete, and nothing waits for it forever.

#include <cassert>
#include <cstdint>
#include <iostream>

#if defined(XENON_TEST_D3D12)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include "xenon/gpu/d3d12/backend.hpp"
#include "xenon/gpu/d3d12/command_queue.hpp"
#include "xenon/gpu/edram.hpp"
#include "xenon/memory/address_space.hpp"
#endif

namespace {

#if defined(XENON_TEST_D3D12)
using Microsoft::WRL::ComPtr;

// Regression: a removed D3D12 device makes every fence read UINT64_MAX, and
// the queue took that as "everything completed" - the readback publisher then
// copied readback buffers the GPU never wrote into guest memory, synchronous
// readbacks (render-target, depth, scan-out) mapped and used them, and the
// staging rings reused regions still in flight.
bool test_d3d12_removed_device_is_not_completion() {
  ComPtr<IDXGIFactory4> factory;
  if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;
  ComPtr<IDXGIAdapter> warp;
  if (FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))) return false;
  ComPtr<ID3D12Device> device;
  if (FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))))
    return false;
  ComPtr<ID3D12Device5> device5;
  if (FAILED(device.As(&device5))) return false;

  xenon::gpu::d3d12::CommandQueue queue;
  assert(queue.initialize(device.Get()));
  assert(queue.execute_async([](ID3D12GraphicsCommandList*, std::uint32_t, std::uint32_t) {}));
  const auto first = queue.retirement_value();
  assert(queue.flush());
  assert(queue.wait_for_completion(first));
  assert(queue.completed_value() == first);
  assert(queue.wait_completed_concurrent(first, 10u) == xenon::gpu::GpuCompletion::Complete);
  assert(!queue.lost());

  // Work recorded, then the device goes away before it can run.
  assert(queue.execute_async([](ID3D12GraphicsCommandList*, std::uint32_t, std::uint32_t) {}));
  const auto second = queue.retirement_value();
  assert(second > first);
  ComPtr<ID3D12Fence> probe;
  assert(SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&probe))));
  device5->RemoveDevice();
  static_cast<void>(queue.flush());
  // The root cause: after removal a fence that was never signalled reads
  // UINT64_MAX, which "GetCompletedValue() >= value" took for completion.
  assert(probe->GetCompletedValue() == UINT64_MAX);

  assert(queue.wait_completed_concurrent(second, 10u) == xenon::gpu::GpuCompletion::Failed);
  assert(queue.lost());
  // Progress stays where the GPU really got to.
  assert(queue.completed_value() == first);
  assert(!queue.wait_for_completion(second));
  assert(!queue.error().empty());
  // What did complete before the loss still reads as complete.
  assert(queue.wait_completed_concurrent(first, 0u) == xenon::gpu::GpuCompletion::Complete);
  // Teardown with a lost device does not hang.
  static_cast<void>(queue.wait_idle());
  queue.reset();
  return true;
}

// Regression: with the device removed the backend still reported the GPU's
// writes published, so fences and interrupts told the title that work which
// never ran had finished.
bool test_d3d12_removed_device_publishes_nothing() {
  xenon::memory::AddressSpace memory;
  assert(memory.initialize());
  xenon::gpu::Edram edram;
  edram.reset();
  xenon::gpu::d3d12::Backend backend;
  if (!backend.initialize({.enable_debug_layer = false, .allow_software_adapter = true}))
    return false;
  backend.begin_submission(memory, edram);
  backend.end_submission();
  assert(backend.publish_gpu_writes(true));
  ComPtr<ID3D12Device5> device;
  if (FAILED(backend.native_device()->QueryInterface(IID_PPV_ARGS(&device)))) return false;
  device->RemoveDevice();
  assert(!backend.publish_gpu_writes(false));
  assert(!backend.last_error().empty());
  assert(!backend.publish_gpu_writes(true));
  return true;  // and the backend is torn down without waiting for the GPU
}
#endif

}  // namespace

int main() {
#if defined(XENON_TEST_D3D12)
  if (!test_d3d12_removed_device_is_not_completion())
    std::cout << "xenon_gpu_queue_device_loss_tests: D3D12 WARP unavailable, skipped D3D12\n";
  if (!test_d3d12_removed_device_publishes_nothing())
    std::cout << "xenon_gpu_queue_device_loss_tests: no D3D12 backend, skipped publication\n";
#endif
  std::cout << "xenon_gpu_queue_device_loss_tests: ok\n";
  return 0;
}

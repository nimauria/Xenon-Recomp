#pragma once

// Shared by the xenon_gpu_pump_tests sources: the session test access, the
// pump harness, helpers used by more than one file and the test list.

#include "xenon/core/session.hpp"
#include "xenon/gpu/front_buffer_swap.hpp"
#include "xenon/kernel/event.hpp"
#include "xenon/kernel/time.hpp"
#include "xenon/kernel/wait.hpp"
#include "xenon/logging/diagnostic_events.hpp"

#include <array>
#include <mutex>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <variant>
#include <vector>

using xenon::cpu::CompiledLookupKind;
using xenon::cpu::ExecutionContext;
using xenon::cpu::ExecutionResult;
using xenon::cpu::FlowReason;
using xenon::cpu::GuestAddress;

namespace xenon::core {

// Same pattern as tests/core/thread_creation_tests.cpp's
// SessionExecutionTestAccess, defined independently for this test executable
// (each test executable is a separate program, so there is no ODR conflict)
// with the accessors these tests specifically need: enough private state to
// reach create_guest_process() without parsing a real XEX, plus direct
// access to the GPU pump thread's own bookkeeping so tests can assert on its
// lifecycle without relying only on indirect timing.
struct SessionExecutionTestAccess {
  static void configure(XenonSession& session,
                        std::shared_ptr<xenon::memory::AddressSpace> memory,
                        std::function<void(ExecutionContext&)> binder) {
    session.config_.enable_logging = false;
    session.config_.enable_graphics = true;
    session.config_.graphics_backend = "null";
    // This harness bypasses initialize()/load_game() entirely (see the class
    // doc comment), so state_ must be moved off Uninitialized by hand -
    // shutdown() no-ops immediately while state() reads Uninitialized (see
    // its own top-of-function guard), which would otherwise make every
    // "shutdown must stop/join cleanly" assertion below vacuously true.
    session.state_ = SessionState::Running;
    session.memory_ = memory;
    session.main_cpu_state_ = std::make_unique<xenon::cpu::CpuState>();
    session.loaded_xex_.emplace();
    session.loaded_xex_->image.entry_point = 0x1000u;
    session.loaded_xex_->image_base = 0x80000000u;
    session.compiled_registry_binder_ = std::move(binder);
    // Mirrors initialize()'s own ordering: init_gpu() must run before
    // create_guest_process() (it constructs gpu_/graphics_system_ and
    // allocates the pump thread's callback stack).
    assert(session.init_gpu() && "init_gpu() should succeed with the null backend");
  }

  static bool create_guest_process(XenonSession& session) {
    return session.create_guest_process();
  }

  [[nodiscard]] static bool gpu_pump_running(const XenonSession& session) noexcept {
    return session.gpu_pump_running_.load();
  }
  [[nodiscard]] static bool gpu_pump_thread_alive(const XenonSession& session) noexcept {
    return session.gpu_pump_thread_ != nullptr;
  }
  [[nodiscard]] static CallbackWatch::Snapshot gpu_callback(const XenonSession& session) noexcept {
    return session.gpu_callback_watch_.snapshot();
  }
  [[nodiscard]] static CallbackWatch::Snapshot gpu_vsync_callback(
      const XenonSession& session) noexcept {
    return session.gpu_vsync_callback_watch_.snapshot();
  }
  [[nodiscard]] static std::uint64_t gpu_interrupts_delivered(const XenonSession& session) noexcept {
    return session.gpu_interrupts_delivered_.load();
  }
  [[nodiscard]] static std::uint64_t scanout_latch_timeouts(const XenonSession& session) noexcept {
    return session.scanout_latch_timeouts_.load();
  }
  [[nodiscard]] static std::uint64_t scanout_new_frame_vblanks(const XenonSession& session) noexcept {
    return session.scanout_new_frame_vblanks_.load();
  }
  [[nodiscard]] static std::uint64_t scanout_repeated_vblanks(const XenonSession& session) noexcept {
    return session.scanout_repeated_vblanks_.load();
  }
  [[nodiscard]] static std::uint64_t scanout_frames_skipped(const XenonSession& session) noexcept {
    return session.scanout_frames_skipped_.load();
  }
  [[nodiscard]] static std::string present_results(XenonSession& session) {
    return session.describe_present_results();
  }
  // Replaces the backend init_gpu() chose; before create_guest_process().
  [[nodiscard]] static std::uint64_t overlay_refreshes(const XenonSession& session) noexcept {
    return session.overlay_refreshes_.load();
  }
  static void set_backend(XenonSession& session, std::unique_ptr<gpu::Backend> backend) {
    session.gpu_ = std::move(backend);
  }
};

}  // namespace xenon::core

using namespace xenon;

namespace gpu_pump_tests {

struct Registry {
  std::unordered_map<GuestAddress, xenon::cpu::NativeCompiledEntry> entries;
};

inline xenon::cpu::NativeCompiledEntry lookup(void* opaque, ExecutionContext&, GuestAddress target,
                                              CompiledLookupKind) {
  const auto& registry = *static_cast<const Registry*>(opaque);
  const auto it = registry.entries.find(target);
  return it == registry.entries.end() ? nullptr : it->second;
}

inline std::atomic<bool> g_gpu_interrupt_ran{false};
inline std::atomic<std::uint64_t> g_gpu_interrupt_r3{0xFFFFFFFFFFFFFFFFull};
inline std::atomic<std::uint64_t> g_gpu_interrupt_r4{0};

// A synthetic "compiled" guest interrupt callback: records the registers it
// was actually invoked with (proving the real VdSetGraphicsInterruptCallback
// ABI - r3 = 0/1 flag, r4 = context) and returns normally.
inline ExecutionResult gpu_interrupt_probe_entry(ExecutionContext& context) {
  g_gpu_interrupt_r3.store(context.state.gpr[3]);
  g_gpu_interrupt_r4.store(context.state.gpr[4]);
  g_gpu_interrupt_ran.store(true);
  context.state.gpr[3] = 0;
  context.state.lr = 0u;
  return {FlowReason::Return, 0u, 0u};
}

struct GpuPumpHarness {
  xenon::core::XenonSession session;
  Registry registry;

  explicit GpuPumpHarness(GuestAddress callback_addr = 0,
                          xenon::cpu::NativeCompiledEntry entry = nullptr) {
    auto memory = std::make_shared<xenon::memory::AddressSpace>(
        xenon::memory::GuestTranslationMode::Compact);
    assert(memory->initialize());
    if (entry) registry.entries.emplace(callback_addr, entry);
    xenon::core::SessionExecutionTestAccess::configure(
        session, std::move(memory), [this](ExecutionContext& context) {
      context.compiled_registry = &registry;
      context.compiled_lookup = &lookup;
    });
  }
};

// Runs `fn` on a background thread and waits up to `timeout` for it to
// finish, returning true if it completed in time. Used anywhere these tests
// wait on the pump thread's shutdown/join path so a real lifecycle bug
// manifests as a failed assertion, not a hung test binary.
template <typename Fn>
bool run_with_timeout(Fn&& fn, std::chrono::milliseconds timeout) {
  auto promise = std::make_shared<std::promise<void>>();
  auto future = promise->get_future();
  std::thread worker([fn = std::forward<Fn>(fn), promise]() mutable {
    fn();
    promise->set_value();
  });
  const auto status = future.wait_for(timeout);
  if (status == std::future_status::ready) {
    worker.join();
    return true;
  }
  // Something is genuinely stuck - detach rather than block the test binary
  // forever on join(); the assertion failure below is what matters.
  worker.detach();
  return false;
}

// A backend whose draws block until released, as a slow native draw or EDRAM
// transfer blocks the GPU worker.
class BlockingDrawBackend final : public gpu::Backend {
 public:
  std::atomic<bool> release{false};
  std::atomic<int> draws_entered{0};
  void begin_submission(memory::AddressSpace&, gpu::Edram&) override {}
  void consume(const gpu::ir::Command& command) override {
    if (!std::holds_alternative<gpu::ir::DrawPacket>(command)) return;
    draws_entered.fetch_add(1);
    while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  void end_submission() override {}
  bool make_guest_memory_cpu_visible(std::uint32_t, std::uint32_t) override { return true; }
  bool make_edram_canonical() override { return true; }
  bool invalidate_edram_native_state() override { return true; }
  gpu::PresentStatus present(const gpu::PresentationFrame&) override {
    return gpu::PresentStatus::NotConfigured;
  }
  bool resize_presentation(std::uint32_t, std::uint32_t) override { return false; }
  bool presentation_ready() const noexcept override { return false; }
};

// Each test is defined in the gpu_pump_*_tests.cpp file for its area; main()
// is in gpu_pump_tests.cpp.
void test_gpu_pump_thread_starts_and_stops_cleanly();
void test_gpu_pump_thread_drains_ring_buffer();
void test_gpu_pump_thread_presents_and_fires_interrupt_callback();
void test_pm4_interrupt_reaches_guest_callback_with_source_one();
void test_interrupt_callback_follows_function_handoffs();
void test_a_blocked_callback_is_reported_while_it_blocks();
void test_shutdown_ends_blocked_waits_in_callbacks_and_guest_threads();
void test_vsync_callback_wakes_a_waiting_guest_thread_each_frame();
void test_present_outcomes_are_counted_by_status();
void test_overlay_refresh_is_not_a_game_frame();
void test_a_front_buffer_without_a_fetch_constant_is_not_presented();
void test_vsync_keeps_arriving_while_the_gpu_worker_is_busy();
void test_read_pointer_returns_once_a_streamed_drain_is_decoded();
void test_read_pointer_waits_for_a_draw_reading_command_memory();
void test_published_ring_work_wakes_the_worker();
void test_vblank_interrupt_follows_the_scanout_it_ends();
void test_vblank_interrupt_waits_for_a_long_present();
void test_a_busy_worker_only_misses_flips_not_repeats();
void test_a_swap_in_the_ring_is_presented_where_it_executes();

}  // namespace gpu_pump_tests

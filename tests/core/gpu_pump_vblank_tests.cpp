// GPU pump vblank: interrupts against a busy worker and the scan-out latch.

#include "gpu_pump_test_support.hpp"

namespace gpu_pump_tests {

// Regression (Ace Combat 6): one thread drained the ring, rendered, presented
// and delivered the vsync interrupt, so a draw that took hundreds of
// milliseconds held back vsync, and with it the title's flip handshakes. On
// hardware vertical blank does not wait for the GPU: vsync interrupts keep
// arriving while the GPU worker is stuck in a draw.
void test_vsync_keeps_arriving_while_the_gpu_worker_is_busy() {
  g_gpu_interrupt_ran.store(false);
  constexpr GuestAddress kCallbackAddr = 0x5000u;
  GpuPumpHarness harness(kCallbackAddr, &gpu_interrupt_probe_entry);
  auto backend = std::make_unique<BlockingDrawBackend>();
  auto* blocking = backend.get();
  xenon::core::SessionExecutionTestAccess::set_backend(harness.session, std::move(backend));
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session));
  auto* memory = harness.session.memory();
  auto* kernel_process = harness.session.kernel_process();
  kernel_process->set_gpu_interrupt_callback(kCallbackAddr, 0u);

  // DRAW_INDX_2, auto-index, 3 vertices: big-endian ring words.
  constexpr std::uint32_t kRingBase = 0x2000u;
  const std::uint32_t words[] = {0xC0003600u, 0x00030084u};
  for (std::uint32_t i = 0; i < 2; ++i) {
    const std::array<std::byte, 4> bytes{
        static_cast<std::byte>(words[i] >> 24), static_cast<std::byte>(words[i] >> 16),
        static_cast<std::byte>(words[i] >> 8), static_cast<std::byte>(words[i])};
    assert(memory->write_physical(kRingBase + i * 4u, bytes));
  }
  kernel_process->configure_gpu_ring_buffer(kRingBase, 16u);
  // The guest learns how far the GPU has read from its write-back copy of
  // the read pointer (VdEnableRingBufferRPtrWriteBack).
  constexpr std::uint32_t kWritebackPhysical = 0x2400u;
  assert(memory->fill_physical(kWritebackPhysical, 4u, std::byte{0}));
  kernel_process->set_gpu_ring_buffer_rptr_writeback(kWritebackPhysical);
  const auto guest_read_pointer = [&] {
    std::array<std::byte, 4> bytes{};
    assert(memory->copy_physical_range(kWritebackPhysical, bytes));
    return std::to_integer<std::uint32_t>(bytes[0]) << 24 |
           std::to_integer<std::uint32_t>(bytes[1]) << 16 |
           std::to_integer<std::uint32_t>(bytes[2]) << 8 | std::to_integer<std::uint32_t>(bytes[3]);
  };
  kernel_process->set_gpu_ring_buffer_write_index(2u);

  for (int i = 0; i < 400 && blocking->draws_entered.load() == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  assert(blocking->draws_entered.load() == 1 && "the worker reached the draw");
  const auto before = xenon::core::SessionExecutionTestAccess::gpu_interrupts_delivered(harness.session);
  std::this_thread::sleep_for(std::chrono::milliseconds(250));
  const auto during = xenon::core::SessionExecutionTestAccess::gpu_interrupts_delivered(harness.session);
  // About 15 at 60 Hz; the old single thread delivered none.
  assert(during - before >= 5 && "vsync interrupts continue while a draw blocks the worker");
  // A short drain with the backend idle executes on the pump thread itself:
  // its read pointer goes back once the pump is past it.
  assert(guest_read_pointer() == 0u);
  blocking->release.store(true);
  for (int i = 0; i < 400 && guest_read_pointer() != 2u; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  assert(guest_read_pointer() == 2u);
  assert(kernel_process->gpu_ring_buffer().read_index == 2u);
  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed);
}

namespace {

std::atomic<bool> g_presenting{false};
std::atomic<int> g_scanout_presents{0};
std::atomic<int> g_vblank_callbacks{0};
std::atomic<int> g_vblank_callbacks_during_present{0};
std::atomic<int> g_present_ms{4};

// A vblank interrupt delivered while the frame it ends is still being presented.
ExecutionResult scanout_latch_probe_entry(ExecutionContext& context) {
  if (context.state.gpr[3] == 0u) {
    g_vblank_callbacks.fetch_add(1);
    if (g_presenting.load()) g_vblank_callbacks_during_present.fetch_add(1);
  }
  context.state.gpr[3] = 0;
  context.state.lr = 0u;
  return {FlowReason::Return, 0u, 0u};
}

// A present that takes a few milliseconds, as reading back and uploading a
// scan-out does.
class SlowPresentBackend final : public gpu::Backend {
 public:
  void begin_submission(memory::AddressSpace&, gpu::Edram&) override {}
  void consume(const gpu::ir::Command&) override {}
  void end_submission() override {}
  bool make_guest_memory_cpu_visible(std::uint32_t, std::uint32_t) override { return true; }
  bool make_edram_canonical() override { return true; }
  bool invalidate_edram_native_state() override { return true; }
  gpu::PresentStatus present(const gpu::PresentationFrame&) override {
    g_presenting.store(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(g_present_ms.load()));
    g_presenting.store(false);
    g_scanout_presents.fetch_add(1);
    return gpu::PresentStatus::Success;
  }
  bool resize_presentation(std::uint32_t, std::uint32_t) override { return true; }
  bool presentation_ready() const noexcept override { return true; }
};

}  // namespace

// Regression (Ace Combat 6 intro movie tore at the top): AC6 resolves every
// frame into one front buffer and renders the next once the vblank interrupt
// says the display has taken the current one. The vsync thread delivered the
// interrupt as it asked for the present, so the title's next resolve ran
// before - or during - the scan-out of the frame it overwrote. The display
// samples the front buffer at vertical blank: the interrupt is delivered once
// that frame has been presented.
void test_vblank_interrupt_follows_the_scanout_it_ends() {
  // As while a session runs guest code: at the default 15.6 ms tick the
  // present's few milliseconds, and the vsync thread's waits, last a tick.
  const xenon::kernel::HostTimerResolution timer_resolution{};
  g_presenting.store(false);
  g_scanout_presents.store(0);
  g_vblank_callbacks.store(0);
  g_vblank_callbacks_during_present.store(0);
  constexpr GuestAddress kCallbackAddr = 0x5000u;
  GpuPumpHarness harness(kCallbackAddr, &scanout_latch_probe_entry);
  xenon::core::SessionExecutionTestAccess::set_backend(harness.session,
                                                       std::make_unique<SlowPresentBackend>());
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session));
  auto* kernel_process = harness.session.kernel_process();
  kernel_process->set_gpu_interrupt_callback(kCallbackAddr, 0u);
  const std::array<std::uint32_t, 6> fetch{0x80000002u | 2u << 22, 0x3000u | 2u << 6 | 6u,
                                           63u | 63u << 13, 0u, 0u, 0x200u};
  // A new frame every vblank or so, each one presented.
  for (int frame = 0; frame < 40; ++frame) {
    kernel_process->set_gpu_front_buffer(0x3000u, 64u, 64u, 256u, 6u, fetch);
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
  }
  // While the worker is running, every vblank waits for its scan-out (the
  // timeout covers a worker stuck in a long drain, not this).
  const auto latch_timeouts =
      xenon::core::SessionExecutionTestAccess::scanout_latch_timeouts(harness.session);
  std::cout << "  scan-out latch timeouts while running: " << latch_timeouts << "\n";
  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed);
  assert(g_scanout_presents.load() >= 15 && g_vblank_callbacks.load() >= 15);
  assert(g_vblank_callbacks_during_present.load() == 0 &&
         "no vblank interrupt is delivered while its frame is still being presented");
  assert(latch_timeouts == 0u);
}

// Regression (failed once in a loaded full test run): the vsync thread waits
// 8 ms for the scan-out, then delivered the interrupt regardless - while the
// worker was still presenting, so the title could render into the buffer
// being scanned out. Presents here take 20 ms, past that wait every time:
// the interrupt still never lands mid-present. A present already under way
// is waited for; a vblank the worker had not started is given up on (after
// any earlier present still running ends) and not presented late.
void test_vblank_interrupt_waits_for_a_long_present() {
  const xenon::kernel::HostTimerResolution timer_resolution{};
  g_present_ms.store(20);
  g_presenting.store(false);
  g_scanout_presents.store(0);
  g_vblank_callbacks.store(0);
  g_vblank_callbacks_during_present.store(0);
  constexpr GuestAddress kCallbackAddr = 0x5000u;
  GpuPumpHarness harness(kCallbackAddr, &scanout_latch_probe_entry);
  xenon::core::SessionExecutionTestAccess::set_backend(harness.session,
                                                       std::make_unique<SlowPresentBackend>());
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session));
  auto* kernel_process = harness.session.kernel_process();
  kernel_process->set_gpu_interrupt_callback(kCallbackAddr, 0u);
  const std::array<std::uint32_t, 6> fetch{0x80000002u | 2u << 22, 0x3000u | 2u << 6 | 6u,
                                           63u | 63u << 13, 0u, 0u, 0x200u};
  for (int frame = 0; frame < 40; ++frame) {
    kernel_process->set_gpu_front_buffer(0x3000u, 64u, 64u, 256u, 6u, fetch);
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
  }
  const auto given_up =
      xenon::core::SessionExecutionTestAccess::scanout_latch_timeouts(harness.session);
  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed);
  g_present_ms.store(4);
  std::cout << "  20 ms presents: " << g_scanout_presents.load() << " presented, "
            << g_vblank_callbacks.load() << " vblank interrupts, " << given_up
            << " vblanks given up on" << std::endl;
  assert(g_scanout_presents.load() >= 10 && g_vblank_callbacks.load() >= 15);
  assert(g_vblank_callbacks_during_present.load() == 0 &&
         "no vblank interrupt is delivered while a present is still under way");
}

namespace {

// Holds the GPU worker inside a call it makes on every wake, as a long drain
// or guest callback does.
std::atomic<bool> g_hold_worker{false};
std::atomic<bool> g_worker_held{false};
std::atomic<int> g_stallable_presents{0};

class StallableBackend final : public gpu::Backend {
 public:
  void begin_submission(memory::AddressSpace&, gpu::Edram&) override {}
  void consume(const gpu::ir::Command&) override {}
  void end_submission() override {}
  bool make_guest_memory_cpu_visible(std::uint32_t, std::uint32_t) override { return true; }
  bool make_edram_canonical() override { return true; }
  bool invalidate_edram_native_state() override { return true; }
  gpu::PresentStatus present(const gpu::PresentationFrame&) override {
    g_stallable_presents.fetch_add(1);
    return gpu::PresentStatus::Success;
  }
  bool resize_presentation(std::uint32_t, std::uint32_t) override { return true; }
  bool presentation_ready() const noexcept override { return true; }
  std::uint64_t overlay_revision() const noexcept override {
    while (g_hold_worker.load()) {
      g_worker_held.store(true);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return gpu::Backend::overlay_revision();
  }
};

}  // namespace

// Regression (AC6 counted 3022 scan-out latch timeouts in one run): a vblank
// whose front buffer was already on screen waited for a busy GPU worker anyway,
// holding the interrupt back and counting a missed scan-out. Such a vblank
// repeats the frame; only a flip still waiting for the screen can miss it, and
// flips replaced before they reached it are counted as skipped.
void test_a_busy_worker_only_misses_flips_not_repeats() {
  using Access = xenon::core::SessionExecutionTestAccess;
  const xenon::kernel::HostTimerResolution timer_resolution{};
  g_hold_worker.store(false);
  g_worker_held.store(false);
  g_stallable_presents.store(0);
  GpuPumpHarness harness;
  Access::set_backend(harness.session, std::make_unique<StallableBackend>());
  assert(Access::create_guest_process(harness.session));
  auto* kernel_process = harness.session.kernel_process();
  const std::array<std::uint32_t, 6> fetch{0x80000002u | 2u << 22, 0x3000u | 2u << 6 | 6u,
                                           63u | 63u << 13, 0u, 0u, 0x200u};
  const auto flip = [&] {
    kernel_process->set_gpu_front_buffer(0x3000u, 64u, 64u, 256u, 6u, fetch);
  };
  const auto wait_for = [](const auto& condition) {
    for (int i = 0; i < 1000 && !condition(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    return condition();
  };
  flip();
  assert(wait_for([] { return g_stallable_presents.load() == 1; }));
  assert(wait_for([&] { return Access::scanout_new_frame_vblanks(harness.session) >= 1u; }));

  g_hold_worker.store(true);
  assert(wait_for([] { return g_worker_held.load(); }));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));  // a vblank already under way
  const auto timeouts = Access::scanout_latch_timeouts(harness.session);
  const auto repeated = Access::scanout_repeated_vblanks(harness.session);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  assert(Access::scanout_latch_timeouts(harness.session) == timeouts &&
         "nothing was waiting for the screen");
  assert(Access::scanout_repeated_vblanks(harness.session) >= repeated + 5u);

  flip();
  flip();
  flip();
  assert(wait_for([&] { return Access::scanout_latch_timeouts(harness.session) > timeouts; }) &&
         "a flip the worker cannot present is a missed scan-out");
  assert(Access::scanout_frames_skipped(harness.session) == 0u);
  g_hold_worker.store(false);
  assert(wait_for([] { return g_stallable_presents.load() == 2; }));
  assert(wait_for([&] { return Access::scanout_frames_skipped(harness.session) == 2u; }) &&
         "of the three flips only the last reached the screen");
  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed);
}

}  // namespace gpu_pump_tests

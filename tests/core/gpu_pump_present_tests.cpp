// GPU pump presentation: present statuses, overlay refreshes, front buffers
// without a layout and swaps executed from the ring.

#include "gpu_pump_test_support.hpp"

namespace gpu_pump_tests {

namespace {

// What the backend saw, kept beyond shutdown(), which destroys the backend.
struct PresentLog {
  std::atomic<int> presents{0};
  std::mutex frame_mutex;
  gpu::PresentationFrame last_frame{};
};

// Presents whose scanout fails. The pump used to discard present()'s
// status, so a window left black by failing presents was indistinguishable
// from one showing a black frame.
class FailingPresentBackend final : public gpu::Backend {
 public:
  explicit FailingPresentBackend(std::shared_ptr<PresentLog> log) : log_(std::move(log)) {}
  void begin_submission(memory::AddressSpace&, gpu::Edram&) override {}
  void consume(const gpu::ir::Command&) override {}
  void end_submission() override {}
  bool make_guest_memory_cpu_visible(std::uint32_t, std::uint32_t) override { return true; }
  bool make_edram_canonical() override { return true; }
  bool invalidate_edram_native_state() override { return true; }
  gpu::PresentStatus present(const gpu::PresentationFrame& frame) override {
    {
      std::scoped_lock lock(log_->frame_mutex);
      log_->last_frame = frame;
    }
    return ++log_->presents % 2 ? gpu::PresentStatus::Error : gpu::PresentStatus::Success;
  }
  std::string last_error() const override { return "swap chain is gone"; }
  bool resize_presentation(std::uint32_t, std::uint32_t) override { return true; }
  bool presentation_ready() const noexcept override { return true; }

 private:
  std::shared_ptr<PresentLog> log_;
};

}  // namespace

void test_present_outcomes_are_counted_by_status() {
  GpuPumpHarness harness;
  auto failing = std::make_shared<PresentLog>();
  xenon::core::SessionExecutionTestAccess::set_backend(
      harness.session, std::make_unique<FailingPresentBackend>(failing));
  assert(xenon::core::SessionExecutionTestAccess::present_results(harness.session).empty());
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session));
  // A tiled 64x64 k_8_8_8_8 front buffer at 0x3000, as VdSwap publishes it.
  const std::array<std::uint32_t, 6> fetch{0x80000002u | 2u << 22, 0x3000u | 2u << 6 | 6u,
                                           63u | 63u << 13, 0u, 0u, 0x200u};
  // Each swap is presented; a failed present is retried at the next vsync,
  // so every swap ends in one success: errors and successes alternate.
  for (int swap = 0; swap < 2; ++swap) {
    harness.session.kernel_process()->set_gpu_front_buffer(0x3000u, 64u, 64u, 256u, 6u, fetch);
    const int target = 2 * (swap + 1);
    for (int i = 0; i < 400 && failing->presents.load() < target; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  // An unchanged front buffer is not presented again.
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed);
  assert(failing->presents.load() == 4);
  const std::string expected = " (2 ok, 2 error; last failure: swap chain is gone)";
  assert(xenon::core::SessionExecutionTestAccess::present_results(harness.session) == expected);
  // What was presented is the texture the fetch constant describes.
  std::scoped_lock lock(failing->frame_mutex);
  const auto& texture = failing->last_frame.texture;
  assert(texture.valid && texture.tiled && texture.base_address == 0x3000u);
  assert(texture.width == 64u && texture.height == 64u && texture.pitch == 64u);
  assert(texture.format == 6u && texture.endian == gpu::Endian::Swap8In32);
}

namespace {

// Invariant I7: an overlay-only re-present (the guest is not presenting) draws
// the last front buffer again with the new overlay, and is never counted as a
// game frame. It happens only when the overlay changed.
class OverlayPresentBackend final : public gpu::Backend {
 public:
  explicit OverlayPresentBackend(std::shared_ptr<PresentLog> log) : log_(std::move(log)) {}
  void begin_submission(memory::AddressSpace&, gpu::Edram&) override {}
  void consume(const gpu::ir::Command&) override {}
  void end_submission() override {}
  bool make_guest_memory_cpu_visible(std::uint32_t, std::uint32_t) override { return true; }
  bool make_edram_canonical() override { return true; }
  bool invalidate_edram_native_state() override { return true; }
  gpu::PresentStatus present(const gpu::PresentationFrame&) override {
    ++log_->presents;
    note_overlay_presented(overlay().get());
    return gpu::PresentStatus::Success;
  }
  bool resize_presentation(std::uint32_t, std::uint32_t) override { return true; }
  bool presentation_ready() const noexcept override { return true; }

 private:
  std::shared_ptr<PresentLog> log_;
};

}  // namespace

void test_overlay_refresh_is_not_a_game_frame() {
  GpuPumpHarness harness;
  auto log = std::make_shared<PresentLog>();
  xenon::core::SessionExecutionTestAccess::set_backend(
      harness.session, std::make_unique<OverlayPresentBackend>(log));
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session));
  const std::array<std::uint32_t, 6> fetch{0x80000002u | 2u << 22, 0x3000u | 2u << 6 | 6u,
                                           63u | 63u << 13, 0u, 0u, 0x200u};
  harness.session.kernel_process()->set_gpu_front_buffer(0x3000u, 64u, 64u, 256u, 6u, fetch);
  for (int i = 0; i < 400 && log->presents.load() < 1; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  assert(log->presents.load() == 1);
  // Let the game's own present settle: nothing more is presented for an
  // unchanged front buffer, with or without an overlay revision pending.
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  assert(log->presents.load() == 1);
  const auto game_frames = xenon::core::SessionExecutionTestAccess::present_results(harness.session);
  assert(!game_frames.empty());
  assert(xenon::core::SessionExecutionTestAccess::overlay_refreshes(harness.session) == 0u);

  auto overlay = std::make_shared<gpu::OverlayFrame>();
  overlay->revision = 5;
  harness.session.set_overlay(overlay);
  for (int i = 0; i < 400 && harness.session.gpu()->overlay_revision_presented() != 5u; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  assert(harness.session.gpu()->overlay_revision_presented() == 5u);
  assert(log->presents.load() == 2 && "one re-present of the last frame");
  assert(xenon::core::SessionExecutionTestAccess::overlay_refreshes(harness.session) == 1u);
  // Not a game frame: the present results and last presented generation are
  // exactly what the game's own present left.
  assert(xenon::core::SessionExecutionTestAccess::present_results(harness.session) == game_frames);

  // No refresh while the revision is unchanged.
  std::this_thread::sleep_for(std::chrono::milliseconds(400));
  assert(log->presents.load() == 2);
  assert(xenon::core::SessionExecutionTestAccess::overlay_refreshes(harness.session) == 1u);

  // Clearing the overlay refreshes once more (revision 0 presented).
  harness.session.set_overlay(nullptr);
  for (int i = 0; i < 400 && log->presents.load() < 3; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  assert(log->presents.load() == 3 && harness.session.gpu()->overlay_revision_presented() == 0u);
  assert(xenon::core::SessionExecutionTestAccess::present_results(harness.session) == game_frames);
  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed);
}

// A front buffer published without a fetch constant has no known layout and
// is not presented (the old path presented a texture that was never valid).
void test_a_front_buffer_without_a_fetch_constant_is_not_presented() {
  GpuPumpHarness harness;
  auto failing = std::make_shared<PresentLog>();
  xenon::core::SessionExecutionTestAccess::set_backend(
      harness.session, std::make_unique<FailingPresentBackend>(failing));
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session));
  harness.session.kernel_process()->set_gpu_front_buffer(0x3000u, 64u, 64u, 256u, 6u);
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed);
  assert(failing->presents.load() == 0);
}

namespace {

// A present counter for the swap-in-the-ring test, readable from the
// interrupt callback (a host function standing in for the title's handler).
std::atomic<int> g_ring_swap_presents{0};
std::atomic<int> g_presents_seen_by_next_packet{-1};

class CountingPresentBackend final : public gpu::Backend {
 public:
  void begin_submission(memory::AddressSpace&, gpu::Edram&) override {}
  void consume(const gpu::ir::Command&) override {}
  void end_submission() override {}
  bool make_guest_memory_cpu_visible(std::uint32_t, std::uint32_t) override { return true; }
  bool make_edram_canonical() override { return true; }
  bool invalidate_edram_native_state() override { return true; }
  gpu::PresentStatus present(const gpu::PresentationFrame&) override {
    g_ring_swap_presents.fetch_add(1);
    return gpu::PresentStatus::Success;
  }
  bool resize_presentation(std::uint32_t, std::uint32_t) override { return true; }
  bool presentation_ready() const noexcept override { return true; }
};

ExecutionResult present_count_probe_entry(ExecutionContext& context) {
  if (context.state.gpr[3] == 1u) g_presents_seen_by_next_packet.store(g_ring_swap_presents.load());
  context.state.gpr[3] = 0;
  context.state.lr = 0u;
  return {FlowReason::Return, 0u, 0u};
}

}  // namespace

// Frame pacing (Ace Combat 6 in flight): a frame was presented at the next
// vblank, as a backend task queued behind every draw the frontend had
// decoded since - the next frame's - so frames the title paced at 33.3 ms
// reached the screen 17-44 ms apart. A flip is presented where the command
// processor executes it, once the work before it is done: the packet after
// the swap already finds the frame presented, and the vblank that follows
// does not present it again.
void test_a_swap_in_the_ring_is_presented_where_it_executes() {
  g_ring_swap_presents.store(0);
  g_presents_seen_by_next_packet.store(-1);
  constexpr GuestAddress kCallbackAddr = 0x5000u;
  GpuPumpHarness harness(kCallbackAddr, &present_count_probe_entry);
  xenon::core::SessionExecutionTestAccess::set_backend(
      harness.session, std::make_unique<CountingPresentBackend>());
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session));
  auto* memory = harness.session.memory();
  auto* kernel_process = harness.session.kernel_process();
  kernel_process->set_gpu_interrupt_callback(kCallbackAddr, 0u);

  // The flip of a tiled 64x64 k_8_8_8_8 front buffer at 0x3000 (VdSwap's
  // NOP record), then a PM4_INTERRUPT (CPU 2) right behind it.
  gpu::FrontBufferSwap swap{};
  swap.base_address = 0x3000u;
  swap.width = swap.height = 64u;
  swap.pitch = 256u;
  swap.format = 6u;
  swap.has_fetch_constant = true;
  swap.fetch_constant = {0x80000002u | 2u << 22, 0x3000u | 2u << 6 | 6u, 63u | 63u << 13,
                         0u, 0u, 0x200u};
  const auto packet = gpu::encode_front_buffer_swap(swap);
  std::vector<std::uint32_t> words(packet.begin(), packet.end());
  words.push_back(0xC0005400u);
  words.push_back(0x00000004u);
  constexpr std::uint32_t kRingBase = 0x2000u;
  constexpr std::uint32_t kRingCapacityDwords = 32u;
  assert(memory->fill_physical(kRingBase, kRingCapacityDwords * 4u, std::byte{0}));
  for (std::uint32_t i = 0; i < words.size(); ++i) {
    const std::array<std::byte, 4> bytes{
        static_cast<std::byte>(words[i] >> 24), static_cast<std::byte>(words[i] >> 16),
        static_cast<std::byte>(words[i] >> 8), static_cast<std::byte>(words[i])};
    assert(memory->write_physical(kRingBase + i * 4u, bytes));
  }
  kernel_process->configure_gpu_ring_buffer(kRingBase, kRingCapacityDwords);
  kernel_process->set_gpu_ring_buffer_write_index(static_cast<std::uint32_t>(words.size()));

  for (int i = 0; i < 400 && g_presents_seen_by_next_packet.load() < 0; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  assert(g_presents_seen_by_next_packet.load() == 1 &&
         "the flip is presented before the packet after it executes");
  // Several vblanks later the frame has still been presented once.
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed);
  assert(g_ring_swap_presents.load() == 1);
}

}  // namespace gpu_pump_tests

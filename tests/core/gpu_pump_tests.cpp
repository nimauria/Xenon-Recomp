// GPU pump thread: the single combined host thread that drains a guest's
// Xenos PM4 command ring buffer into GraphicsSystem/Backend and, at ~60Hz,
// presents the current front buffer and fires the guest's registered vsync
// interrupt callback (XenonSession::start_gpu_pump_thread()/
// run_gpu_pump_thread()/invoke_gpu_interrupt_callback()/
// stop_gpu_pump_thread()).
//
// Before this pass, nothing in the live XenonSession ever called into the
// (fully implemented, isolation-tested) Xenos frontend/backend at all - a
// real game would boot with a black screen and no video, not because the
// GPU frontend was broken, but because nothing ever drove it. These tests
// prove the missing wiring:
//
//   1. A session with graphics enabled starts the pump thread as part of the
//      real create_guest_process() production path, and shutdown() stops/
//      joins it cleanly with no hang - proving the lifecycle ordering
//      (start after init_gpu()+kernel_process_ exist; stop before
//      gpu_/graphics_system_/kernel_process_ are torn down) is correct.
//   2. Driving KernelProcess::configure_gpu_ring_buffer()/
//      set_gpu_ring_buffer_write_index() directly (simulating what the
//      guest's VdInitializeRingBuffer/VdSwap calls would do) is actually
//      observed and drained by the pump thread: gpu_ring_buffer().read_index
//      advances via GraphicsSystem::submit_ring()/execute_ir(), matching
//      what the pump thread committed.
//   3. Driving KernelProcess::set_gpu_front_buffer()/
//      set_gpu_interrupt_callback() causes the pump thread to (a) call
//      GraphicsSystem::present() against a NullBackend without crashing and
//      (b) actually invoke the registered guest interrupt callback with the
//      real VdSetGraphicsInterruptCallback ABI (r3 = 0 "normal interrupt",
//      r4 = the registered context) - via a synthetic "compiled" guest
//      function, mirroring tests/core/thread_creation_tests.cpp's
//      echo_increment_entry pattern rather than building/compiling a real
//      XEX (this test needs no recomp-driver/codegen pipeline).
//
// Every wait on the pump thread in these tests is bounded - an unbounded wait here
// would turn a real lifecycle/shutdown-ordering bug into a test hang instead
// of a failure, which is exactly the failure mode this pass is most at risk
// of (see the audio callback thread's own shutdown-ordering history).

#include "gpu_pump_test_support.hpp"

namespace gpu_pump_tests {

// A session with graphics enabled starts the GPU pump thread via the
// real create_guest_process() production path, and shutdown() stops/joins it
// cleanly with no hang.
void test_gpu_pump_thread_starts_and_stops_cleanly() {
  GpuPumpHarness harness;
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session) &&
         "create_guest_process() should succeed and start the GPU pump thread");
  assert(xenon::core::SessionExecutionTestAccess::gpu_pump_thread_alive(harness.session) &&
         "the GPU pump KernelThread should have been created");
  assert(xenon::core::SessionExecutionTestAccess::gpu_pump_running(harness.session) &&
         "the GPU pump loop should be marked running after a successful start");

  // Let it actually run for a little while before tearing down, so shutdown
  // has to interrupt a live loop, not just join a thread that never started.
  std::this_thread::sleep_for(std::chrono::milliseconds(50));

  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed &&
         "shutdown() must stop and join the GPU pump thread without hanging");
  assert(!harness.session.is_initialized() && "session should be cleanly shut down");
  assert(!xenon::core::SessionExecutionTestAccess::gpu_pump_thread_alive(harness.session) &&
         "shutdown() must release the GPU pump KernelThread");
}

// Driving the front-buffer/interrupt-callback state directly proves
// (a) GraphicsSystem::present() against a NullBackend is exercised every
// vsync without crashing, and (b) the guest interrupt callback actually runs
// with the real ABI (r3 = 0, r4 = context).
void test_gpu_pump_thread_presents_and_fires_interrupt_callback() {
  g_gpu_interrupt_ran.store(false);
  g_gpu_interrupt_r3.store(0xFFFFFFFFFFFFFFFFull);
  g_gpu_interrupt_r4.store(0);

  constexpr GuestAddress kCallbackAddr = 0x5000u;
  constexpr std::uint32_t kContext = 0xCAFEBABEu;
  GpuPumpHarness harness(kCallbackAddr, &gpu_interrupt_probe_entry);
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session));

  auto* kernel_process = harness.session.kernel_process();
  assert(kernel_process != nullptr);
  kernel_process->set_gpu_front_buffer(/*base_address=*/0x3000u, /*width=*/64u,
                                       /*height=*/64u, /*pitch=*/256u,
                                       /*format=*/0u);
  kernel_process->set_gpu_interrupt_callback(kCallbackAddr, kContext);

  bool fired = false;
  for (int i = 0; i < 400 && !fired; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    fired = g_gpu_interrupt_ran.load();
  }
  assert(fired &&
         "the GPU pump thread should fire the registered vsync interrupt "
         "callback within a bounded timeout once a front buffer and "
         "callback are both registered");
  assert(g_gpu_interrupt_r3.load() == 0u &&
         "r3 must be the real VdSetGraphicsInterruptCallback 'normal "
         "interrupt' flag (0), not an arbitrary value");
  assert(g_gpu_interrupt_r4.load() == kContext &&
         "r4 must be the guest-registered context, matching the real ABI");

  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed);
}

}  // namespace gpu_pump_tests

int main() {
  using namespace gpu_pump_tests;
  std::cout << "Testing GPU pump thread (ring drain + vsync present/interrupt)...\n";
  test_a_swap_in_the_ring_is_presented_where_it_executes();

  test_gpu_pump_thread_starts_and_stops_cleanly();
  test_gpu_pump_thread_drains_ring_buffer();
  test_gpu_pump_thread_presents_and_fires_interrupt_callback();
  test_interrupt_callback_follows_function_handoffs();
  test_pm4_interrupt_reaches_guest_callback_with_source_one();
  test_a_blocked_callback_is_reported_while_it_blocks();
  test_shutdown_ends_blocked_waits_in_callbacks_and_guest_threads();
  test_vsync_callback_wakes_a_waiting_guest_thread_each_frame();
  test_vsync_keeps_arriving_while_the_gpu_worker_is_busy();
  test_read_pointer_returns_once_a_streamed_drain_is_decoded();
  test_read_pointer_waits_for_a_draw_reading_command_memory();
  test_published_ring_work_wakes_the_worker();
  test_present_outcomes_are_counted_by_status();
  test_a_front_buffer_without_a_fetch_constant_is_not_presented();
  test_overlay_refresh_is_not_a_game_frame();
  test_vblank_interrupt_follows_the_scanout_it_ends();
  test_vblank_interrupt_waits_for_a_long_present();
  test_a_busy_worker_only_misses_flips_not_repeats();

  std::cout << "All GPU pump thread tests passed!\n";
  return 0;
}

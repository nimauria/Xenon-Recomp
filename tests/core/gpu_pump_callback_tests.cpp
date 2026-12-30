// GPU pump guest interrupt callbacks: PM4 interrupts, function handoffs,
// blocked callbacks, shutdown and guest waits.

#include "gpu_pump_test_support.hpp"

namespace gpu_pump_tests {

namespace {

std::atomic<int> g_handoff_stage_a{0};
std::atomic<int> g_handoff_stage_b{0};

// First function of a two-function callback: like real compiled code, it ends by
// branching into a second function (a tail call across a function boundary).
ExecutionResult handoff_stage_a_entry(ExecutionContext&) {
  g_handoff_stage_a.fetch_add(1);
  return {FlowReason::Branch, 0x5100u, 0u};
}

// The second function - in Ace Combat 6's vsync callback this is where the
// callback releases the spin lock it took in the first.
ExecutionResult handoff_stage_b_entry(ExecutionContext& context) {
  g_handoff_stage_b.fetch_add(1);
  context.state.gpr[3] = 0;
  context.state.lr = 0u;
  return {FlowReason::Return, 0u, 0u};
}

std::atomic<bool> g_saw_command_stream_interrupt{false};
std::atomic<std::uint64_t> g_command_stream_interrupt_r4{0};
std::atomic<std::uint32_t> g_command_stream_interrupt_cpu{0xFFu};

// Records whether the callback was ever entered with source 1 (a PM4_INTERRUPT), as
// opposed to source 0 (the vsync tick that keeps firing alongside it).
ExecutionResult interrupt_source_probe_entry(ExecutionContext& context) {
  if (context.state.gpr[3] == 1u) {
    g_command_stream_interrupt_r4.store(context.state.gpr[4]);
    // What the title's own handler reads: the KPCR's current-CPU byte (r13+0x10C).
    g_command_stream_interrupt_cpu.store(context.memory.read8(context.state.gpr[13] + 0x10Cu));
    g_saw_command_stream_interrupt.store(true);
  }
  context.state.gpr[3] = 0;
  context.state.lr = 0u;
  return {FlowReason::Return, 0u, 0u};
}

}  // namespace

// Regression (Ace Combat 6): PM4_INTERRUPT packets were dropped because nothing
// installed the command processor's interrupt callback, so the title's graphics
// interrupt handler - which acknowledges GPU->CPU handshakes - never ran for them.
void test_pm4_interrupt_reaches_guest_callback_with_source_one() {
  g_saw_command_stream_interrupt.store(false);
  constexpr GuestAddress kCallbackAddr = 0x5000u;
  constexpr std::uint32_t kContext = 0xFEEDF00Du;
  GpuPumpHarness harness(kCallbackAddr, &interrupt_source_probe_entry);
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session));
  auto* memory = harness.session.memory();
  auto* kernel_process = harness.session.kernel_process();

  constexpr std::uint32_t kRingBase = 0x2000u;
  constexpr std::uint32_t kRingCapacityDwords = 16u;
  assert(memory->fill_physical(kRingBase, kRingCapacityDwords * 4u, std::byte{0}));
  // Type-3 INTERRUPT (opcode 0x54), one payload dword: CPU mask 0b100 = CPU 2.
  const std::array<std::byte, 8> packet{std::byte{0xC0}, std::byte{0x00}, std::byte{0x54},
                                        std::byte{0x00}, std::byte{0x00}, std::byte{0x00},
                                        std::byte{0x00}, std::byte{0x04}};
  assert(memory->write_physical(kRingBase, packet));
  kernel_process->configure_gpu_ring_buffer(kRingBase, kRingCapacityDwords);
  kernel_process->set_gpu_interrupt_callback(kCallbackAddr, kContext);
  kernel_process->set_gpu_ring_buffer_write_index(2u);

  bool seen = false;
  for (int i = 0; i < 400 && !seen; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    seen = g_saw_command_stream_interrupt.load();
  }
  assert(seen && "a PM4_INTERRUPT must invoke the callback with source 1");
  assert(g_command_stream_interrupt_r4.load() == kContext);
  assert(g_command_stream_interrupt_cpu.load() == 2u &&
         "the handler must see the interrupt's target CPU in the KPCR (its ack clears that CPU's bit)");

  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed);
}

// Regression (Ace Combat 6 stalled at boot): a vsync callback that crosses a
// compiled-function boundary must run to completion. The pump used to execute only
// the callback's first function and count the handoff as success, so the tail of
// the callback - which released the spin lock the first part took - never ran and
// the next vsync deadlocked on its own lock.
void test_interrupt_callback_follows_function_handoffs() {
  g_handoff_stage_a.store(0);
  g_handoff_stage_b.store(0);

  constexpr GuestAddress kCallbackAddr = 0x5000u;
  GpuPumpHarness harness(kCallbackAddr, &handoff_stage_a_entry);
  harness.registry.entries.emplace(0x5100u, &handoff_stage_b_entry);
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session));

  auto* kernel_process = harness.session.kernel_process();
  assert(kernel_process != nullptr);
  kernel_process->set_gpu_front_buffer(0x3000u, 64u, 64u, 256u, 0u);
  kernel_process->set_gpu_interrupt_callback(kCallbackAddr, 0x1234u);

  bool finished = false;
  for (int i = 0; i < 400 && !finished; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    finished = g_handoff_stage_b.load() > 0;
  }
  assert(finished && "the second function of the callback must run");

  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed);
}

namespace {

std::atomic<int> g_blocking_calls{0};
std::atomic<bool> g_release_blocking{false};

// A vsync callback whose first call does not return until the test releases
// it, as a guest callback blocked in a wait or spinning on a lock would.
ExecutionResult blocking_callback_entry(ExecutionContext& context) {
  if (g_blocking_calls.fetch_add(1) == 0) {
    while (!g_release_blocking.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  context.state.gpr[3] = 0;
  context.state.lr = 0u;
  return {FlowReason::Return, 0u, 0u};
}

}  // namespace

// A pump stuck inside a guest callback is visible while it is stuck: the
// always-on watch names the callback and how long it has run, and the
// diagnostic events show the callback as still open. Once it returns, the
// watch counts it as longer than a frame.
void test_a_blocked_callback_is_reported_while_it_blocks() {
  namespace events = xenon::logging::events;
  g_blocking_calls.store(0);
  g_release_blocking.store(false);
  events::set_enabled(true);
  events::clear();

  constexpr GuestAddress kCallbackAddr = 0x5200u;
  GpuPumpHarness harness(kCallbackAddr, &blocking_callback_entry);
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session));
  auto* kernel_process = harness.session.kernel_process();
  kernel_process->set_gpu_front_buffer(0x3000u, 64u, 64u, 256u, 0u);
  kernel_process->set_gpu_interrupt_callback(kCallbackAddr, 0u);

  for (int i = 0; i < 400 && g_blocking_calls.load() == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  assert(g_blocking_calls.load() == 1);
  std::this_thread::sleep_for(std::chrono::milliseconds(60));

  using xenon::core::CallbackWatch;
  const auto stuck = xenon::core::SessionExecutionTestAccess::gpu_vsync_callback(harness.session);
  const auto now = CallbackWatch::now_ns();
  assert(stuck.in_callback && stuck.entry == kCallbackAddr);
  assert(std::string(stuck.kind) == "vsync interrupt");
  assert(now - stuck.since_ns >= 50'000'000);
  assert(CallbackWatch::describe("GPU pump", stuck, now)
             .find("inside vsync interrupt callback 0x00005200") != std::string::npos);
  const auto open = events::open_callbacks(events::snapshot());
  assert(open.size() == 1 && open[0].guest_address == kCallbackAddr);
  assert(std::string(open[0].source) == "vsync interrupt");

  g_release_blocking.store(true);
  for (int i = 0; i < 400 && g_blocking_calls.load() < 2; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed);
  events::set_enabled(false);

  const auto after = xenon::core::SessionExecutionTestAccess::gpu_vsync_callback(harness.session);
  assert(!after.in_callback && after.calls >= 2);
  assert(after.slow_calls >= 1 && after.longest_ns >= 50'000'000 &&
         after.longest_entry == kCallbackAddr);
  bool ended_slowly = false;
  for (const auto& event : events::snapshot()) {
    if (event.kind == events::EventKind::CallbackEnd && event.value >= 50u) ended_slowly = true;
  }
  assert(ended_slowly && "CallbackEnd carries the callback's duration in ms");
  assert(events::open_callbacks(events::snapshot()).empty());
  events::clear();
}

namespace {

std::shared_ptr<kernel::KernelEvent> g_never_signalled;
std::atomic<bool> g_callback_waiting{false};
std::atomic<kernel::WaitResult> g_callback_wait_result{kernel::WaitResult::Success};

// A vsync callback that blocks in a kernel wait nothing will ever satisfy, as
// a guest interrupt handler stuck on a lock or event would.
ExecutionResult wait_forever_callback_entry(ExecutionContext& context) {
  if (!g_callback_waiting.exchange(true)) {
    g_callback_wait_result = kernel::wait_for_single_object(
        g_never_signalled, std::chrono::milliseconds(-1), 0u);
  }
  context.state.gpr[3] = 0;
  context.state.lr = 0u;
  return {FlowReason::Return, 0u, 0u};
}

}  // namespace

// Shutdown must not hang on, or detach, a pump callback or a guest thread
// blocked in an unbounded kernel wait: terminating each thread ends its wait.
void test_shutdown_ends_blocked_waits_in_callbacks_and_guest_threads() {
  g_never_signalled = std::make_shared<kernel::KernelEvent>(true, false);
  g_callback_waiting.store(false);
  g_callback_wait_result.store(kernel::WaitResult::Success);

  constexpr GuestAddress kCallbackAddr = 0x5300u;
  GpuPumpHarness harness(kCallbackAddr, &wait_forever_callback_entry);
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session));
  auto* kernel_process = harness.session.kernel_process();
  kernel_process->set_gpu_front_buffer(0x3000u, 64u, 64u, 256u, 0u);
  kernel_process->set_gpu_interrupt_callback(kCallbackAddr, 0u);

  std::atomic<bool> worker_waiting{false};
  std::atomic<kernel::WaitResult> worker_result{kernel::WaitResult::Success};
  kernel::ThreadCreationParams params{};
  auto worker = kernel_process->thread_manager().create_thread(
      [&]() -> std::uint32_t {
        worker_waiting = true;
        worker_result = kernel::wait_for_single_object(g_never_signalled,
                                                       std::chrono::milliseconds(-1), 0u);
        return 0;
      },
      params);
  assert(worker && worker->start());

  for (int i = 0; i < 400 && !(g_callback_waiting.load() && worker_waiting.load()); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  assert(g_callback_waiting.load() && worker_waiting.load());
  std::this_thread::sleep_for(std::chrono::milliseconds(30));

  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed && "a blocked wait must not hang shutdown");
  assert(g_callback_wait_result.load() == kernel::WaitResult::Terminating);
  assert(worker_result.load() == kernel::WaitResult::Terminating);
  assert(worker->state() == kernel::ThreadState::Terminated);
  g_never_signalled.reset();
}

namespace {

std::shared_ptr<kernel::KernelEvent> g_frame_event;
std::atomic<int> g_frames_signalled{0};

// A vsync callback that signals an auto-reset event a guest thread waits on,
// the usual way a title paces its render thread to vertical blank.
ExecutionResult signal_frame_callback_entry(ExecutionContext& context) {
  if (g_frame_event) {
    // Counted before the signal: the woken thread may finish and the test
    // check the count before this callback runs another instruction.
    g_frames_signalled.fetch_add(1);
    g_frame_event->set();
  }
  context.state.gpr[3] = 0;
  context.state.lr = 0u;
  return {FlowReason::Return, 0u, 0u};
}

}  // namespace

// Ordering between a pump callback and a guest wait: every frame the
// callback signals wakes the waiting guest thread, and the pump keeps
// running while the guest thread waits.
void test_vsync_callback_wakes_a_waiting_guest_thread_each_frame() {
  g_frame_event = std::make_shared<kernel::KernelEvent>(false, false);
  g_frames_signalled.store(0);
  constexpr GuestAddress kCallbackAddr = 0x5400u;
  GpuPumpHarness harness(kCallbackAddr, &signal_frame_callback_entry);
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session));
  auto* kernel_process = harness.session.kernel_process();

  std::atomic<int> frames_seen{0};
  kernel::ThreadCreationParams params{};
  auto render = kernel_process->thread_manager().create_thread(
      [&]() -> std::uint32_t {
        while (frames_seen.load() < 10) {
          if (kernel::wait_for_single_object(g_frame_event, std::chrono::milliseconds(1000), 0u) !=
              kernel::WaitResult::Success) {
            return 1;  // a frame never arrived
          }
          frames_seen.fetch_add(1);
        }
        return 0;
      },
      params);
  assert(render && render->start());
  kernel_process->set_gpu_front_buffer(0x3000u, 64u, 64u, 256u, 0u);
  kernel_process->set_gpu_interrupt_callback(kCallbackAddr, 0u);

  assert(render->join(5000) && "ten vsync frames arrive within 5 s");
  assert(render->exit_code() == 0u && "no wait for a frame timed out");
  assert(frames_seen.load() == 10 && g_frames_signalled.load() >= 10);
  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed);
  g_frame_event.reset();
}

}  // namespace gpu_pump_tests

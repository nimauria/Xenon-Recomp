#include <iostream>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "xenon/core/session.hpp"
#include "xenon/logging/activity_trace.hpp"
#include "xenon/xam/content_graph.hpp"

#if defined(XENON_HAS_AUDIO)
#include "xenon/audio/system.hpp"
#endif

namespace xenon::core {

namespace {

// What a guest thread that did not stop at shutdown still runs against: its
// guest memory, kernel objects and code cache. They are kept for the rest of
// the process (never freed) instead of being destroyed under that thread.
struct AbandonedGuestState {
  std::vector<std::shared_ptr<void>> shared;
};
AbandonedGuestState& abandoned_guest_state() {
  static auto* state = new AbandonedGuestState();  // deliberately never destroyed
  return *state;
}

}  // namespace

void XenonSession::shutdown() {
  if (state() == SessionState::Uninitialized) {
    return;
  }

  set_state(SessionState::Stopping, "Shutting down session...");

  // Ask the guest execution thread to stop and wait for it. There is no
  // preemption for already-running native compiled code; a caller that needs
  // a hard timeout should terminate the hosting process instead of blocking
  // here indefinitely.
  const auto shutdown_step = [this](const char* step) {
    if (!config_.enable_logging) return;
    std::scoped_lock console_log_lock(console_log_mutex());
    std::cout << "[XenonSession] shutdown: " << step << std::endl;
  };
  shutdown_step("joining the main guest thread");
  stop_requested_.store(true);
  // Ends the kernel waits guest threads are blocked in, so they can stop.
  terminate_guest_threads(/*include_pumps=*/false);
  if (main_thread_) {
    static_cast<void>(main_thread_->join());
  }
  // The poll thread reads guest memory, so it must be gone before memory_ is.
  stop_memory_watch_poll();
  stop_guest_profile();
  time_stamp_clock_.stop();
  shutdown_step("stopping the GPU pump thread");

#if defined(XENON_HAS_AUDIO)
  // Stop the guest-callback pump and join the audio callback's own
  // KernelThread before unloading the title's compiled registry or
  // destroying kernel_process_/memory_ below - see Part 4.8's "no leaked
  // audio worker" requirement. Order matters: stop_guest_callback_pump()
  // must run before audio_thread_->join() (the pump loop only exits once it
  // observes callback_running_ false), and both must happen before
  // kernel_process_.reset() (which would otherwise try to join the same
  // thread again from ThreadManager::shutdown() while nothing is left
  // draining its work).
  stop_audio_stall_probe();
  if (audio_) {
    audio_->stop_guest_callback_pump();
  }
  if (audio_thread_) {
    // Ends a wait a guest audio callback may be blocked in.
    static_cast<void>(audio_thread_->terminate(0));
    static_cast<void>(audio_thread_->join());
    audio_thread_.reset();
  }
  if (memory_) {
    release_guest_thread_tls_context(*memory_, audio_thread_tls_);
  }
  audio_thread_tls_ = {};
  if (audio_) {
    audio_->shutdown();
    audio_.reset();
  }
  if (memory_ && audio_callback_stack_base_) {
    (void)memory_->release(audio_callback_stack_base_);
    audio_callback_stack_base_ = 0;
    audio_callback_stack_size_ = 0;
  }
#endif

  // Stop the GPU pump thread before unloading the compiled registry or
  // destroying kernel_process_/gpu_/graphics_system_/memory_ below - same
  // ordering rationale as the audio callback thread above: it must be
  // stopped and joined before kernel_process_.reset() (which would otherwise
  // try to join the same KernelThread again from ThreadManager::shutdown()
  // while nothing is left draining its work) and before gpu_.reset()/
  // graphics_system_.reset() (the pump thread is the only thread that ever
  // touches those objects after start-up, and it must not be mid-drain or
  // mid-present when they are destroyed - see the class-level doc comment on
  // start_gpu_pump_thread() for why this must be one thread, not two).
  stop_gpu_pump_thread();
  // Every thread that traced activity has stopped: write what each stream
  // still holds and the summary.
  if (logging::activity_trace_enabled()) logging::flush_activity_trace();
  if (memory_) {
    release_guest_thread_tls_context(*memory_, gpu_pump_thread_tls_);
    release_guest_thread_tls_context(*memory_, gpu_vsync_thread_tls_);
  }
  gpu_pump_thread_tls_ = {};
  gpu_vsync_thread_tls_ = {};
  if (memory_ && gpu_pump_callback_stack_base_) {
    (void)memory_->release(gpu_pump_callback_stack_base_);
    gpu_pump_callback_stack_base_ = 0;
    gpu_pump_callback_stack_size_ = 0;
  }
  if (memory_ && gpu_vsync_callback_stack_base_) {
    (void)memory_->release(gpu_vsync_callback_stack_base_);
    gpu_vsync_callback_stack_base_ = 0;
    gpu_vsync_callback_stack_size_ = 0;
  }

  // Every guest thread must be gone before the code it runs is unloaded.
  // Terminating ends any kernel wait one is blocked in; ThreadManager::
  // shutdown() then joins each with a bound.
  shutdown_step("terminating and joining guest threads");
  std::vector<std::uint32_t> still_running;
  if (kernel_process_) still_running = kernel_process_->thread_manager().shutdown();
  if (still_running.empty()) {
    shutdown_step("unloading the native extension");
    unload_native_extension();
  } else {
    // A thread outside every safepoint is still executing the module's code,
    // so unloading it would pull the code out from under that thread. Keep
    // the module mapped for the rest of the process and say which threads.
    if (config_.enable_logging) {
      std::scoped_lock console_log_lock(console_log_mutex());
      std::cout << "[XenonSession] shutdown: " << still_running.size()
                << " guest thread(s) did not stop; keeping the native extension loaded:";
      for (const auto id : still_running) std::cout << " t" << id;
      std::cout << std::endl;
    }
    detach_module_runtime_actions();
    native_extension_handle_ = nullptr;
  }

  if (!still_running.empty()) {
    // The threads that did not stop still execute guest code: every access
    // goes to memory_, and every kernel call to kernel_process_. Freeing
    // them (or clearing guest memory) would pull state out from under those
    // threads, so they are handed to the process-lifetime holder and this
    // session lets go of them without destroying them.
    static std::mutex abandon_mutex;
    std::scoped_lock abandon_lock(abandon_mutex);
    auto& abandoned = abandoned_guest_state();
    if (memory_) abandoned.shared.push_back(std::exchange(memory_, nullptr));
    if (kernel_memory_) abandoned.shared.push_back(std::exchange(kernel_memory_, nullptr));
    if (kernel_process_) abandoned.shared.push_back(std::exchange(kernel_process_, nullptr));
    if (code_cache_) abandoned.shared.push_back(std::shared_ptr<cpu::ExecutableCodeCache>(code_cache_.release()));
    if (dynamic_fallback_)
      abandoned.shared.push_back(
          std::shared_ptr<cpu::DynamicFallbackExecutor>(dynamic_fallback_.release()));
  }

  shutdown_step("releasing XAM, input and the GPU");
  // Shutdown in reverse order of initialization
  xam_.reset();

  input_bridge_.reset();
  keyboard_mouse_ = nullptr;
  if (input_) {
    input_->shutdown();
    input_.reset();
  }

  gpu_.reset();
  register_aperture_.reset();  // references graphics_system_'s register file
  // graphics_system_ holds a reference (not ownership) to memory_ and is only
  // ever touched by the GPU pump thread, already stopped/joined above -
  // reset it alongside gpu_ rather than leaving it dangling until the next
  // init_gpu() overwrites it or the session is destroyed.
  graphics_system_.reset();
  dynamic_fallback_.reset();
  code_cache_.reset();

  shutdown_step("releasing the guest process");
  // Tear down the guest process/thread model before the memory it lives in.
  // main_thread_ was already joined above; resetting kernel_process_ (and
  // with it its ThreadManager) is then safe/idempotent.
  main_thread_.reset();
  if (kernel_io_) kernel_io_->share_handle_table(nullptr);
  kernel_process_.reset();
  kernel_memory_.reset();
  if (memory_) {
    release_guest_thread_tls_context(*memory_, main_thread_tls_);
  }
  main_thread_tls_ = {};

  shutdown_step("releasing guest I/O and memory");
  io_bridge_.reset();
  kernel_io_.reset();
  filesystem_.reset();

  if (memory_) {
    memory_->reset();
    memory_.reset();
  }

  loaded_xex_.reset();
  import_thunks_.clear();
  effective_identity_.reset();
  content_graph_.reset();
  main_cpu_state_.reset();
  export_registry_.clear();

  // Every subsystem pointer above is now reset, so the session object is
  // back in the same state as right after construction (not merely
  // "stopped" - stop() leaves subsystems alive and also lands on Stopped,
  // so Stopped alone cannot mean "torn down"). Landing on Uninitialized
  // here is what makes is_initialized() correctly report false post-
  // shutdown, and lets initialize() be called again on the same object.
  set_state(SessionState::Uninitialized, "Session shut down");
}

}  // namespace xenon::core

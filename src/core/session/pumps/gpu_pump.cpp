// GPU pump lifecycle: creating, starting and stopping the worker and vsync
// threads. The threads' loops are in gpu_worker.cpp and gpu_vsync.cpp,
// presentation in gpu_present.cpp, frame diagnostics in
// gpu_frame_diagnostics.cpp.

#include <chrono>
#include <cstdlib>
#include <string>

#include "core/session/session_internal.hpp"
#include "xenon/gpu/perf_stats.hpp"
#include "xenon/logging/probe_log.hpp"

namespace xenon::core {

namespace {

// Creates a KernelThread with its own KPCR and static TLS on `stack`, named
// `name`, running `entry`. Returns false (with *error set) on failure, having
// released what it set up.
bool create_gpu_guest_thread(memory::AddressSpace& memory,
                             const std::optional<xbox::XexTls>& tls_info,
                             kernel::KernelProcess& process, memory::GuestAddress stack_base,
                             std::uint32_t stack_size, const char* name,
                             std::function<std::uint32_t()> entry,
                             GuestThreadTlsContext& tls,
                             std::shared_ptr<kernel::KernelThread>& thread, std::string* error) {
  if (!setup_guest_thread_tls_context(memory, tls_info, stack_base, stack_size, tls, error)) {
    return false;
  }
  kernel::ThreadCreationParams params{};
  params.stack_size = stack_size;
  params.name = name;
  thread = process.thread_manager().create_thread(std::move(entry), params);
  if (!thread) {
    if (error) *error = std::string("Failed to create ") + name + " KernelThread";
    release_guest_thread_tls_context(memory, tls);
    tls = {};
    return false;
  }
  write_guest_thread_id(memory, tls, thread->thread_id());
  thread->set_guest_kthread_address(tls.kthread_address);
  thread->set_guest_kpcr_address(tls.kpcr_address);
  return true;
}

}  // namespace

bool XenonSession::start_gpu_pump_thread() {
  if (!gpu_ || !graphics_system_ || !kernel_process_ || !memory_ || !loaded_xex_) {
    return false;
  }
  if (!gpu_pump_callback_stack_base_ || !gpu_pump_callback_stack_size_ ||
      !gpu_vsync_callback_stack_base_ || !gpu_vsync_callback_stack_size_) {
    set_error("GPU pump callback stacks were not allocated");
    return false;
  }

  // The GPU worker (ring, rendering, presentation, PM4 interrupts) and the
  // vsync thread each get their own KPCR + static-TLS block, independent of
  // main_thread_tls_/audio_thread_tls_ - real Xbox 360 interrupt dispatch
  // runs on its own kernel context, never the game's main thread's.
  std::string error;
  if (!create_gpu_guest_thread(*memory_, loaded_xex_->image.tls, *kernel_process_,
                               gpu_pump_callback_stack_base_, gpu_pump_callback_stack_size_,
                               "GpuPumpThread", [this] { return run_gpu_pump_thread(); },
                               gpu_pump_thread_tls_, gpu_pump_thread_, &error)) {
    set_error("Failed to set up the GPU pump thread: " + error);
    return false;
  }
  if (!create_gpu_guest_thread(*memory_, loaded_xex_->image.tls, *kernel_process_,
                               gpu_vsync_callback_stack_base_, gpu_vsync_callback_stack_size_,
                               "GpuVsyncThread", [this] { return run_gpu_vsync_thread(); },
                               gpu_vsync_thread_tls_, gpu_vsync_thread_, &error)) {
    set_error("Failed to set up the GPU vsync thread: " + error);
    gpu_pump_thread_.reset();
    release_guest_thread_tls_context(*memory_, gpu_pump_thread_tls_);
    gpu_pump_thread_tls_ = {};
    return false;
  }
  logging::append_probe_log("thread_identity_diag.log",
                            "gpu_pump_thread_ thread_id=%u gpu_vsync_thread_ thread_id=%u\n",
                            gpu_pump_thread_->thread_id(), gpu_vsync_thread_->thread_id());
  if (main_thread_) {
    logging::append_probe_log("thread_identity_diag.log", "main_thread_ thread_id=%u\n",
                              main_thread_->thread_id());
  }
#if defined(XENON_HAS_AUDIO)
  if (audio_thread_) {
    logging::append_probe_log("thread_identity_diag.log", "audio_thread_ thread_id=%u\n",
                              audio_thread_->thread_id());
  }
#endif

  // Mark the pump active before starting the threads, so there is no window
  // where a thread is running but gpu_pump_running_ has not been observed
  // true yet. Ring work published from now on wakes the worker.
  gpu_pump_running_.store(true);
  graphics_system_->command_processor().resume_waits();
  kernel_process_->set_gpu_work_notifier([this] { gpu_wake_.notify(kGpuWakeRingWork); });
  // GPU V3: graphics IR is played, and frames presented, on a backend thread
  // of its own while the pump decodes on (gpu::BackendExecutor).
  // XENON_GPU_BACKEND_THREAD=0 keeps both on the pump thread, for A/B
  // measurements against the single-threaded pipeline.
  last_presented_generation_ = 0;
  {
    const char* value = std::getenv("XENON_PRESENT_AT_SWAP");
    present_at_swap_ = !(value && value[0] == '0' && value[1] == '\0');
  }
  {
    const char* value = std::getenv("XENON_GPU_BACKEND_THREAD");
    if (!(value && value[0] == '0' && value[1] == '\0')) graphics_system_->start_backend_thread();
  }

  if (!gpu_pump_thread_->start() || !gpu_vsync_thread_->start()) {
    set_error("Failed to start the GPU pump threads");
    stop_gpu_pump_thread();
    release_guest_thread_tls_context(*memory_, gpu_pump_thread_tls_);
    release_guest_thread_tls_context(*memory_, gpu_vsync_thread_tls_);
    gpu_pump_thread_tls_ = {};
    gpu_vsync_thread_tls_ = {};
    return false;
  }
  return true;
}

void XenonSession::stop_gpu_pump_thread() noexcept {
  gpu_pump_running_.store(false);
  if (kernel_process_) kernel_process_->set_gpu_work_notifier({});
  gpu_wake_.notify(kGpuWakeStop);
  // No wait is polled, or reported satisfied, past this point.
  if (graphics_system_) graphics_system_->command_processor().cancel_waits();
  // Terminating ends a wait an interrupt callback may be blocked in; both are
  // terminated before either is joined, since one may be waiting for the
  // other's callback to release the interrupt lock.
  if (gpu_vsync_thread_) static_cast<void>(gpu_vsync_thread_->terminate(0));
  if (gpu_pump_thread_) static_cast<void>(gpu_pump_thread_->terminate(0));
  if (gpu_vsync_thread_) {
    static_cast<void>(gpu_vsync_thread_->join());
    gpu_vsync_thread_.reset();
  }
  if (gpu_pump_thread_) {
    static_cast<void>(gpu_pump_thread_->join());
    gpu_pump_thread_.reset();
  }
  // The pump no longer hands work over: play what it handed over (presents
  // included), then join the backend thread, before gpu_ can be destroyed.
  if (graphics_system_) graphics_system_->stop_backend_thread();
  // The last presented frame's timeline line, still waiting for a luminance.
  gpu::perf::flush_pending_frame_timeline(std::chrono::steady_clock::now(), true);
}

}  // namespace xenon::core

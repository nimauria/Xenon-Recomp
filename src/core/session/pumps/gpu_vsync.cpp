#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <mutex>
#include <thread>

#include "core/session/session_internal.hpp"
#include "xenon/gpu/display_vblank.hpp"
#include "xenon/logging/activity_trace.hpp"
#include "xenon/logging/probe_log.hpp"

namespace xenon::core {

std::uint32_t XenonSession::run_gpu_vsync_thread() {
  if (kernel_process_ && gpu_vsync_thread_) {
    kernel_process_->thread_manager().set_current_thread(gpu_vsync_thread_);
  }

  logging::set_activity_thread_label("gpu vsync");
  static const auto vblank_key = logging::intern_activity(
      {"gpu", "vblank interrupt", {"callback", "front_buffer", "latch_timeout", ""}, true});
  using Clock = std::chrono::steady_clock;
  constexpr auto kVsyncInterval = std::chrono::nanoseconds(16'666'667);  // ~60Hz
  // The display is re-resolved this often: the window may move to another
  // monitor, or the mode change.
  constexpr auto kDisplayReselect = std::chrono::seconds(2);
  // Consecutive unusable display vblanks (a failed wait, or one returning far
  // sooner than a refresh, as an output that is off does) before the timer
  // takes over until the next re-resolve.
  constexpr int kMaxUnusableDisplayVblanks = 3;
  // Longest a vblank interrupt waits for the worker to latch the scan-out.
  constexpr auto kScanoutLatchTimeout = std::chrono::milliseconds(8);
  // Longest it then waits for a present already under way (a hung backend
  // must not stop vblanks).
  constexpr auto kScanoutPresentTimeout = std::chrono::milliseconds(100);
  auto next_vsync = Clock::now() + kVsyncInterval;

  // Guest vblanks fall on host display refreshes where the refresh rate is a
  // whole multiple of 60 Hz (gpu/display_vblank.hpp): a frame the title holds
  // for N vblanks is then on screen for exactly N refreshes, where a free
  // 60 Hz timer drifting against the display made it alternate N-1 / N+1.
  gpu::HostDisplayVblank display;
  std::uint32_t refreshes_per_vblank = 0;  // 0: timer-paced
  int unusable_display_vblanks = 0;
  auto reselect_at = Clock::now();
  auto last_display_vblank = Clock::time_point{};
  std::uint64_t shown_at_previous_vblank = 0;  // front buffer generation

  while (gpu_pump_running_.load(std::memory_order_relaxed)) {
    if (Clock::now() >= reselect_at) {
      display.select(presentation_window_.load(std::memory_order_acquire));
      refreshes_per_vblank =
          display.available() ? gpu::host_refreshes_per_guest_vblank(display.refresh_hz()) : 0u;
      unusable_display_vblanks = 0;
      reselect_at = Clock::now() + kDisplayReselect;
    }
    bool display_locked = false;
    if (refreshes_per_vblank != 0u && unusable_display_vblanks < kMaxUnusableDisplayVblanks) {
      bool waited = true;
      const auto wait_started = Clock::now();
      for (std::uint32_t i = 0; waited && i < refreshes_per_vblank; ++i) waited = display.wait();
      const auto now = Clock::now();
      // A wait longer than the display's refreshes, or a vblank sooner than
      // them after the last one, is a display that does not wait at its
      // reported rate (display_wait_overran, display_wait_returned_early):
      // timer-paced vblanks keep the guest's 60 Hz instead.
      const bool too_long = gpu::display_wait_overran(
          display.refresh_hz(), refreshes_per_vblank,
          std::chrono::duration_cast<std::chrono::nanoseconds>(now - wait_started));
      const bool too_soon = gpu::display_wait_returned_early(
          display.refresh_hz(), refreshes_per_vblank,
          std::chrono::duration_cast<std::chrono::nanoseconds>(now - last_display_vblank));
      if (waited && !too_long && !too_soon) {
        display_locked = true;
        unusable_display_vblanks = 0;
        last_display_vblank = now;
        next_vsync = now + kVsyncInterval;
      } else {
        ++unusable_display_vblanks;
      }
    }
    if (!display_locked) {
      std::this_thread::sleep_until(next_vsync);
      // Catch up rather than deliver a burst of back-to-back vsyncs after a
      // callback that ran long.
      const auto now = Clock::now();
      do {
        next_vsync += kVsyncInterval;
      } while (next_vsync <= now);
    }
    if (!gpu_pump_running_.load(std::memory_order_relaxed)) break;
    if (!kernel_process_) continue;
    if (display_locked) gpu_vblanks_display_locked_.fetch_add(1u, std::memory_order_relaxed);

    // The worker presents the current front buffer at its next wake, before the
    // interrupt below lets the title render into it again. A worker still busy
    // past kScanoutLatchTimeout (a long drain or callback) does not hold back
    // the vblank interrupt further.
    const auto vblank = scanout_requested_.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    logging::ActivityScope vblank_activity(vblank_key);
    const auto flipped =
        kernel_process_->gpu_front_buffer().generation;  // the title's latest flip
    // Whether a flipped frame still has to reach the screen. When none does,
    // the screen already holds the front buffer and there is no scan-out to
    // wait for: waiting for the worker anyway held the interrupt up for as
    // long as the drain it was in, and counted that as a missed scan-out.
    const bool pending = flipped != last_presented_generation_.load(std::memory_order_acquire);
    gpu_wake_.notify(kGpuWakePresent);
    if (graphics_system_ && gpu_) {
      bool latched =
          pending && scanout_latched_.wait_until(vblank, Clock::now() + kScanoutLatchTimeout);
      if (!latched) {
        // No interrupt goes out while a present is still reading the front
        // buffer (the title would render into it: the tear the latch
        // prevents). A present already under way is let finish; otherwise
        // this vblank is closed - the worker will not present it late - after
        // any earlier present still in flight ends.
        auto claim = scanout_claim_.load(std::memory_order_acquire);
        std::uint64_t in_flight = 0;  // the vblank being presented, if any
        while (true) {
          if ((claim >> 1u) >= vblank) {
            if ((claim & 1u) == 0u) in_flight = claim >> 1u;
            break;
          }
          if (scanout_claim_.compare_exchange_weak(claim, (vblank << 1u) | 1u,
                                                   std::memory_order_acq_rel,
                                                   std::memory_order_acquire)) {
            if ((claim & 1u) == 0u && (claim >> 1u) != 0u) in_flight = claim >> 1u;
            break;
          }
        }
        const bool settled =
            in_flight == 0u ||
            scanout_latched_.wait_until(in_flight, Clock::now() + kScanoutPresentTimeout);
        latched = settled && (!pending || in_flight >= vblank);
        if (!latched) {
          scanout_latch_timeouts_.fetch_add(1u, std::memory_order_relaxed);
          vblank_activity.arguments[2] = 1u;
        }
      }
      if (latched && flipped != 0u) {
        const auto shown = last_presented_generation_.load(std::memory_order_acquire);
        (shown != shown_at_previous_vblank ? scanout_new_frame_vblanks_
                                           : scanout_repeated_vblanks_)
            .fetch_add(1u, std::memory_order_relaxed);
        shown_at_previous_vblank = shown;
      }
    }

    // The vblank advances the GPU progress counter EVENT_WRITE_SHD reports,
    // as on xenia and rexglue (MarkVblank), before the title's handler runs.
    if (graphics_system_) graphics_system_->command_processor().notify_vblank();

    const auto interrupt = kernel_process_->gpu_interrupt_callback();
    vblank_activity.arguments[0] = interrupt.callback_address;
    vblank_activity.arguments[1] = kernel_process_->gpu_front_buffer().base_address;
    {
      static std::atomic<int> _vsync_diag_count{0};
      const int _n = _vsync_diag_count.fetch_add(1) + 1;
      if (_n <= 5 || (_n % 300) == 0) {
        logging::append_probe_log("vsync_tick_diag.log", "vsync tick #%d: interrupt_callback_address=0x%08X front_buffer_base=0x%08X\n",
                     _n, interrupt.callback_address, kernel_process_->gpu_front_buffer().base_address);
      }
    }

    // Title-specific investigation probes sampled once per vsync.
    if (memory_) detail::sample_title_vsync_probes(*memory_, interrupt.context);

    detail::snapshot_thread_export_history(export_trace_);
    if (interrupt.callback_address != 0) {
      {
        static std::atomic<int> _vsync_cb_diag_count{0};
        const int _n = _vsync_cb_diag_count.fetch_add(1) + 1;
        if (_n <= 10) {
          logging::append_probe_log("vsync_cb_diag.log", "vsync callback dispatch #%d: BEFORE invoke_gpu_interrupt_callback(0x%08X)\n",
                       _n, interrupt.callback_address);
        }
      }
      const auto _vsync_cb_start = Clock::now();
      const bool _vsync_cb_ok = invoke_gpu_interrupt_callback(interrupt.callback_address, interrupt.context);
      vblank_activity.result = _vsync_cb_ok ? 1u : 0u;
      const auto _vsync_cb_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     Clock::now() - _vsync_cb_start)
                                     .count();
      {
        static std::atomic<int> _vsync_cb_after_diag_count{0};
        const int _n = _vsync_cb_after_diag_count.fetch_add(1) + 1;
        if (_n <= 10 || _vsync_cb_ms >= 20) {
          logging::append_probe_log("vsync_cb_diag.log", "vsync callback dispatch #%d: AFTER invoke_gpu_interrupt_callback ok=%d elapsed=%lldms\n",
                       _n, _vsync_cb_ok ? 1 : 0, (long long)_vsync_cb_ms);
        }
      }
      if (_vsync_cb_ok) {
        gpu_interrupts_delivered_.fetch_add(1u, std::memory_order_relaxed);
      } else if (gpu_interrupts_failed_.fetch_add(1u, std::memory_order_relaxed) == 0u &&
                 config_.enable_logging) {
        std::scoped_lock console_log_lock(console_log_mutex());
        std::cout << "[XenonSession] GPU vsync interrupt callback 0x" << std::hex
                  << interrupt.callback_address << std::dec
                  << " failed to run (first failure; later ones are only counted)" << std::endl;
      }
    }
  }
  return 0;
}

bool XenonSession::invoke_gpu_interrupt_callback(cpu::GuestAddress callback,
                                                 cpu::GuestAddress context,
                                                 std::uint32_t source,
                                                 std::uint32_t cpu) {
  if (!callback || !memory_ || !compiled_registry_binder_ || !kernel_process_) return false;
  // The calling thread's own guest context: the vsync thread's for a vsync,
  // the worker's for a PM4_INTERRUPT it decoded.
  const bool on_vsync_thread =
      gpu_vsync_thread_ && kernel::KernelThread::current() == gpu_vsync_thread_.get();
  const auto& thread = on_vsync_thread ? gpu_vsync_thread_ : gpu_pump_thread_;
  const auto& tls = on_vsync_thread ? gpu_vsync_thread_tls_ : gpu_pump_thread_tls_;
  const auto stack_base =
      on_vsync_thread ? gpu_vsync_callback_stack_base_ : gpu_pump_callback_stack_base_;
  const auto stack_size =
      on_vsync_thread ? gpu_vsync_callback_stack_size_ : gpu_pump_callback_stack_size_;
  auto& watch = on_vsync_thread ? gpu_vsync_callback_watch_ : gpu_callback_watch_;
  if (!stack_base || !stack_size) return false;

  cpu::CpuState state{};
  state.cia = callback;
  state.gpr[1] = static_cast<std::uint64_t>(stack_base) + stack_size - 64u;
  // Real VdSetGraphicsInterruptCallback ABI, verified against xenia-project/
  // xenia's xboxkrnl_video.cc (callback registration comment: "r3 = bool
  // 0/1 - 0 is normal interrupt, 1 is some acquire/lock") and
  // gpu::GraphicsSystem::MarkVblank(), which dispatches the real vsync case
  // with DispatchInterruptCallback(0, ...). r4 is the guest-supplied context
  // pointer from the registration call (VdSetGraphicsInterruptCallback's own
  // second argument).
  state.gpr[3] = source;
  state.gpr[4] = context;
  state.gpr[13] = tls.kpcr_address;

  // One graphics interrupt at a time (see gpu_interrupt_mutex_).
  std::scoped_lock interrupt_lock(gpu_interrupt_mutex_);
  // The title reads its current hardware-thread number from r13+0x10C (its interrupt
  // handler clears this CPU's bit in the GPU fence word). Xenia runs the callback with
  // the thread's active CPU set to the interrupt's target, defaulting to CPU 2.
  try {
    memory_->write8(tls.kpcr_address + GuestKpcrLayout::kCurrentCpuOffset,
                    static_cast<std::uint8_t>(cpu));
  } catch (const memory::MemoryFault&) {
    return false;
  }

  return run_guest_callback(state, callback, thread, watch,
                            source == 0u ? "vsync interrupt" : "graphics interrupt");
}

}  // namespace xenon::core

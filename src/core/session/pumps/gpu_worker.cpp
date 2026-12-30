#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <system_error>
#include <vector>

#include "core/session/session_internal.hpp"
#include "xenon/gpu/perf_stats.hpp"
#include "xenon/logging/activity_trace.hpp"
#include "xenon/logging/logger.hpp"
#include "xenon/logging/probe_log.hpp"

namespace xenon::core {

std::uint32_t XenonSession::run_gpu_pump_thread() {
  // Registers this host thread as gpu_pump_thread_ for anything that
  // resolves "current thread" via kernel::ThreadManager (thread_local) - the
  // same mechanism run_execution()/run_audio_callback_thread() use - so a
  // guest xboxkrnl export invoked from inside a PM4 interrupt callback sees
  // the pump thread's own identity.
  if (kernel_process_ && gpu_pump_thread_) {
    kernel_process_->thread_manager().set_current_thread(gpu_pump_thread_);
  }

  logging::set_activity_thread_label("gpu pump");
  static const auto ring_key = logging::intern_activity(
      {"gpu", "ring submit", {"read", "write", "capacity", ""}, true});
  static const auto present_key =
      logging::intern_activity({"gpu", "present", {"generation", "", "", ""}, false});
  using Clock = std::chrono::steady_clock;
  // The worker sleeps until the guest publishes ring work, the vsync thread
  // asks for a frame, or the session stops. Two cases still poll: a drain
  // parked on WAIT_REG_MEM waits for memory a guest CPU store may change,
  // which raises no notification; and a bounded idle fallback.
  constexpr auto kParkedWaitPoll = std::chrono::milliseconds(1);
  constexpr auto kIdleFallback = std::chrono::milliseconds(50);
  // The VdSwap count last added to the frame statistics.
  std::uint64_t counted_swap_generation = 0;

  // Live GPU capture (XENON_GPU_CAPTURE=1): whole frames of the running
  // title recorded as a portable capture in the probe directory
  // (gpu_capture_<n>.xgc; tools/gpu-replay replays and times it), when
  //   - a file named capture.signal appears in the probe directory (it is
  //     removed once seen), or
  //   - a second decodes at least XENON_GPU_CAPTURE_DRAWS draws (default
  //     30000, a heavy mission scene; 0 turns this off), at most
  //     XENON_GPU_CAPTURE_COUNT times (default 1).
  // Each covers XENON_GPU_CAPTURE_FRAMES frames (default 2). Checked once a
  // second; the outcome goes to the console and gpu_capture.log.
  struct LiveCapture {
    bool enabled{};
    bool manual{};  // XENON_GPU_CAPTURE=1: capture.signal and the draw threshold
    std::uint32_t frames{2};
    std::uint64_t draw_threshold{30000};
    std::uint64_t automatic_left{1};
    std::uint32_t written{};
    Clock::time_point next_check{};
    std::uint64_t draws_at_check{};
  } capture;
  {
    const auto number = [](const char* name, std::uint64_t fallback) {
      const char* value = std::getenv(name);
      if (!value || !*value) return fallback;
      char* end = nullptr;
      const auto parsed = std::strtoull(value, &end, 10);
      return end && *end == '\0' ? static_cast<std::uint64_t>(parsed) : fallback;
    };
    const char* enabled = std::getenv("XENON_GPU_CAPTURE");
    const bool manual = enabled && enabled[0] == '1' && enabled[1] == '\0';
    // XENON_ANOMALY_CAPTURE arms captures from the present path (dump_
    // presented_frame); the poll below only has to collect their results.
    capture.enabled = manual || anomaly_capture_gate_.enabled();
    capture.manual = manual;
    capture.frames = static_cast<std::uint32_t>(
        (std::min<std::uint64_t>)((std::max<std::uint64_t>)(number("XENON_GPU_CAPTURE_FRAMES", 2), 1), 600));
    capture.draw_threshold = number("XENON_GPU_CAPTURE_DRAWS", 30000);
    capture.automatic_left = manual ? number("XENON_GPU_CAPTURE_COUNT", 1) : 0;
  }
  const auto poll_live_capture = [&](Clock::time_point now) {
    if (auto result = graphics_system_->take_frame_capture_result()) {
      const auto line =
          result->ok
              ? "GPU capture written: " + result->path.string() + " (" +
                    std::to_string(result->drains) + " drains, " +
                    std::to_string(result->commands) + " commands, " +
                    std::to_string(result->draws) + " draws, " +
                    std::to_string(result->physical_bytes / (1024u * 1024u)) + " MiB of guest memory)"
              : "GPU capture failed: " + result->path.string() + ": " + result->error;
      logging::append_run_log("gpu_capture.log", "%s\n", line.c_str());
      // An anomaly capture's size comes off the run's byte budget, so the
      // next anomaly arms only while there is room (XENON_ANOMALY_CAPTURE_MAX_MB).
      if (result->ok && result->path.filename().string().rfind("gpu_capture_anomaly_", 0) == 0) {
        std::error_code size_error;
        const auto size = std::filesystem::file_size(result->path, size_error);
        if (!size_error) anomaly_capture_gate_.charge_bytes(size);
      }
      if (config_.enable_logging) {
        std::scoped_lock console_log_lock(console_log_mutex());
        std::cout << "[XenonSession] " << line << std::endl;
      }
    }
    if (now < capture.next_check) return;
    const bool first = capture.next_check == Clock::time_point{};
    capture.next_check = now + std::chrono::seconds(1);
    const auto draws = graphics_system_->command_processor().draw_count();
    const auto draws_this_second = draws - capture.draws_at_check;
    capture.draws_at_check = draws;
    if (first || !capture.manual || graphics_system_->frame_capture_armed()) return;
    const std::filesystem::path directory = logging::probe_log_directory();
    if (directory.empty()) return;
    std::error_code ignored;
    bool arm = false;
    if (std::filesystem::exists(directory / "capture.signal", ignored)) {
      std::filesystem::remove(directory / "capture.signal", ignored);
      arm = true;
    } else if (capture.draw_threshold && capture.automatic_left &&
               draws_this_second >= capture.draw_threshold) {
      --capture.automatic_left;
      arm = true;
    }
    if (arm)
      graphics_system_->arm_frame_capture(
          directory / ("gpu_capture_" + std::to_string(capture.written++) + ".xgc"),
          capture.frames);
  };

  Clock::time_point overlay_mismatch_since{};
  constexpr auto kOverlayPoll = std::chrono::milliseconds(10);
  while (gpu_pump_running_.load(std::memory_order_relaxed)) {
    // A faulted GPU consumes nothing more: its parked wait is not polled.
    const bool parked = graphics_system_ && !graphics_system_->gpu_faulted() &&
                        graphics_system_->command_processor().parked_on_wait();
    const auto reasons =
        gpu_wake_.wait_until(Clock::now() + (overlay_mismatch_since != Clock::time_point{}
                                                 ? kOverlayPoll
                                             : parked ? kParkedWaitPoll
                                                      : kIdleFallback));
    if (!gpu_pump_running_.load(std::memory_order_relaxed)) break;
    if (!graphics_system_ || !gpu_ || !kernel_process_) continue;
    // Host requests (screenshot, GPU capture) and the overlay: a changed
    // overlay normally rides the guest's next present; when the guest is not
    // presenting (paused, loading, hung) it is re-presented on its own.
    service_host_requests();
    if (gpu_->presentation_ready() && gpu_->overlay_revision() != gpu_->overlay_revision_presented()) {
      const auto now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                              Clock::now().time_since_epoch())
                              .count();
      if (overlay_mismatch_since == Clock::time_point{}) overlay_mismatch_since = Clock::now();
      const bool guest_idle =
          now_ns - last_game_present_ns_.load(std::memory_order_relaxed) >= 100'000'000;
      if (guest_idle && Clock::now() - overlay_mismatch_since >= std::chrono::milliseconds(10)) {
        present_overlay_refresh();
      }
    } else {
      overlay_mismatch_since = {};
    }

    // A vblank scans out what the front buffer holds now, before any ring
    // work the title queues after it: the vsync thread holds the interrupt
    // that releases the title to render into that buffer again until this
    // has been presented (scanout_latched_).
    //
    // The present is a backend operation behind the work decoded so far,
    // which drew what the front buffer holds: it waits for that work (a
    // pipelined drain may still be executing), and runs on this thread
    // without a hand-off when the backend is idle (measured: posting it woke
    // the backend thread at each vblank for no overlap).
    if ((reasons & kGpuWakePresent) != 0u) {
      const auto vblank = scanout_requested_.load(std::memory_order_acquire);
      const auto front_buffer = kernel_process_->gpu_front_buffer();
      // Presented already where the flip executed (present_at_swap_): what
      // the front buffer holds is on its way to the screen, so this vblank
      // latches at once - no backend round trip behind the next frame's work
      // before the title gets its interrupt.
      const bool already_presented =
          present_at_swap_ &&
          front_buffer.generation == last_presented_generation_.load(std::memory_order_acquire);
      if (already_presented) {
        auto claim = scanout_claim_.load(std::memory_order_acquire);
        bool claimed = true;
        do {
          if ((claim >> 1u) >= vblank) {
            claimed = false;
            break;
          }
        } while (!scanout_claim_.compare_exchange_weak(claim, vblank << 1u,
                                                        std::memory_order_acq_rel,
                                                        std::memory_order_acquire));
        if (claimed) scanout_latched_.publish(vblank);
      } else {
        graphics_system_->run_backend_task([this, vblank, front_buffer] {
          // Claim the vblank; one the vsync thread already gave up on (its
          // interrupt is out and the title may be rendering into the buffer)
          // is not presented.
          auto claim = scanout_claim_.load(std::memory_order_acquire);
          do {
            if ((claim >> 1u) >= vblank) return;
          } while (!scanout_claim_.compare_exchange_weak(claim, vblank << 1u,
                                                          std::memory_order_acq_rel,
                                                          std::memory_order_acquire));
          logging::ActivityScope present_activity(
              present_key, {last_presented_generation_.load(), 0, 0, 0});
          present_front_buffer(front_buffer);
          scanout_latched_.publish(vblank);
        });
      }
    }

    const auto _tick_phase_start = Clock::now();
    const auto ring = kernel_process_->gpu_ring_buffer();
    if (ring.configured() && ring.write_index != ring.read_index) {
      logging::ActivityScope ring_activity(
          ring_key, {ring.read_index, ring.write_index, ring.capacity_dwords, 0u});
      try {
        // Executes the drained work in order with its fences and interrupts.
        // The kernel's read index is where decoding goes on; the guest's copy
        // below is written back only once the commands before it, and the
        // ring words they used, are done with.
        const auto new_read_index = graphics_system_->submit_ring(
            *gpu_, ring.base_address, ring.capacity_dwords, ring.read_index,
            ring.write_index);
        kernel_process_->set_gpu_ring_buffer_read_index(new_read_index);
        ring_activity.result = new_read_index;
        // Real Xenos read-pointer write-back hardware semantics
        // (VdEnableRingBufferRPtrWriteBack): mirror the freshly-consumed
        // read index into guest memory so the guest can poll its own copy.
        // VdEnableRingBufferRPtrWriteBack hands the kernel a PHYSICAL address (as
        // does VdInitializeRingBuffer), so write it as physical memory: treating
        // it as a guest virtual address faulted on the free page every drain and
        // the title never saw the read pointer advance.
        //
        // The read pointer is the command processor's FETCH position, as on
        // the Xenos, whose read pointer advances as it fetches commands
        // ahead of the shader pipes finishing them: it is written as soon as
        // the drain is decoded, not behind its work. Decoding copies what
        // it needs out of the command words (register values, immediate
        // indices, shader microcode; indirect buffers are decoded inline),
        // so the guest may reuse them at once; the work's own guest-visible
        // effects (fences, interrupts, flips) stay ordered behind it. Data a
        // draw reads by address from command memory (Direct3D's
        // BeginVertices/DrawPrimitiveUP vertices, inline index buffers) is
        // read only when the draw executes, so a drain with such a draw
        // (CommandProcessor::drain_reads_command_memory()) writes its read
        // pointer behind its work, as all drains used to. Held behind the
        // work, the read pointer kept ring space from the guest until the
        // backend finished each drain: AC6's Direct3D spins for ring space
        // (0x821E6240), and in missions that spin was half of its main
        // thread's time.
        // XENON_GPU_RPTR_AFTER_WORK=1 (development A/B only) holds every
        // drain's read pointer behind its work.
        if (ring.rptr_writeback_address != 0 && memory_) {
          if (!memory_->physical_data(ring.rptr_writeback_address)) {
            if (config_.enable_logging) {
              std::scoped_lock console_log_lock(console_log_mutex());
              std::cout << "[XenonSession] GPU pump: read-pointer writeback to physical 0x"
                        << std::hex << ring.rptr_writeback_address << std::dec
                        << " has no RAM backing" << std::endl;
            }
          } else {
            static const bool after_work = [] {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
              const char* value = std::getenv("XENON_GPU_RPTR_AFTER_WORK");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
              return value && *value == '1';
            }();
            const std::array<std::byte, 4> big_endian{
                static_cast<std::byte>(new_read_index >> 24),
                static_cast<std::byte>(new_read_index >> 16),
                static_cast<std::byte>(new_read_index >> 8),
                static_cast<std::byte>(new_read_index)};
            const bool reads_command_memory =
                graphics_system_->command_processor().drain_reads_command_memory();
            if (after_work || reads_command_memory) {
              graphics_system_->write_guest_after_work(
                  ring.rptr_writeback_address,
                  std::vector<std::byte>(big_endian.begin(), big_endian.end()));
              gpu::perf::add(gpu::perf::Counter::ReadPointerHeld, 1u);
            } else if (graphics_system_->write_guest_ahead_of_work(
                           ring.rptr_writeback_address, big_endian)) {
              gpu::perf::add(gpu::perf::Counter::ReadPointerEarly, 1u);
            } else {
              gpu::perf::add(gpu::perf::Counter::ReadPointerHeld, 1u);
            }
          }
        }
      } catch (const std::exception& ex) {
        // Malformed/guest-corrupted ring content must not kill the pump
        // thread - drop this drain attempt (read_index stays where it was;
        // the next tick will retry from there) rather than crash or silently
        // pretend nothing happened.
        if (config_.enable_logging) {
          std::scoped_lock console_log_lock(console_log_mutex());
          std::cout << "[XenonSession] GPU pump: ring buffer decode failed: "
                    << ex.what() << std::endl;
        }
      }
    }

    // A GPU that has waited this long for state nothing sets is hung, as the
    // console's would be: say what it waits for while it still does.
    constexpr auto kHungWaitReport = std::chrono::seconds(5);
    if (const auto stall = graphics_system_->command_processor().take_overdue_wait(
            Clock::now(), kHungWaitReport)) {
      char entry[224];
      std::snprintf(entry, sizeof(entry),
                    "GPU wait unsatisfied for 5 s: %s 0x%08X wait_info=0x%X reference=0x%08X "
                    "mask=0x%08X last value=0x%08X; the command processor stays parked until it "
                    "holds",
                    stall->memory ? "memory" : "register", static_cast<unsigned>(stall->address),
                    static_cast<unsigned>(stall->wait_info),
                    static_cast<unsigned>(stall->reference), static_cast<unsigned>(stall->mask),
                    static_cast<unsigned>(stall->last_value));
      logging::Logger::instance().record(logging::Level::Error, "gpu", entry);
    }

    const auto _after_submit_ring = Clock::now();
    gpu::perf::add(gpu::perf::Counter::RingNs,
                   static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                  _after_submit_ring - _tick_phase_start)
                                                  .count()));

    // Graphics IR a failed drain left decoded is still played into the
    // backend (see GraphicsSystem::execute_ir()).
    try {
      graphics_system_->execute_ir(*gpu_);
    } catch (const std::exception& ex) {
      if (config_.enable_logging) {
        std::scoped_lock console_log_lock(console_log_mutex());
        std::cout << "[XenonSession] GPU pump: IR execution failed: " << ex.what()
                  << std::endl;
      }
    }

    {
      const auto _after_execute_ir = Clock::now();
      gpu::perf::add(gpu::perf::Counter::IrNs,
                     static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                    _after_execute_ir - _after_submit_ring)
                                                    .count()));
      const auto swap_generation = kernel_process_->gpu_front_buffer().generation;
      if (swap_generation > counted_swap_generation) {
        if (counted_swap_generation != 0)
          gpu::perf::add(gpu::perf::Counter::Swaps, swap_generation - counted_swap_generation);
        counted_swap_generation = swap_generation;
      }
      gpu::perf::flush_if_due(_after_execute_ir);
      if (capture.enabled) poll_live_capture(_after_execute_ir);
      const auto _submit_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   _after_submit_ring - _tick_phase_start)
                                   .count();
      const auto _ir_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                               _after_execute_ir - _after_submit_ring)
                               .count();
      if (_submit_ms >= 20 || _ir_ms >= 20) {
        static std::atomic<int> _tick_phase_diag_count{0};
        if (_tick_phase_diag_count.fetch_add(1) < 40) {
          logging::append_probe_log("tick_phase_diag.log", "slow tick phase: submit_ring=%lldms execute_ir=%lldms\n",
                       (long long)_submit_ms, (long long)_ir_ms);
        }
      }
    }
  }
  return 0;
}

}  // namespace xenon::core

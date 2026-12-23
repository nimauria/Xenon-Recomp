#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "core/session/session_internal.hpp"
#include "xenon/audio/system.hpp"
#include "xenon/core/frame_anomaly.hpp"
#include "xenon/core/frame_dump.hpp"
#include "xenon/gpu/display_vblank.hpp"
#include "xenon/gpu/perf_stats.hpp"
#include "xenon/gpu/post_history.hpp"
#include "xenon/gpu/resolve_history.hpp"
#include "xenon/gpu/resource_ir.hpp"
#include "xenon/logging/activity_trace.hpp"
#include "xenon/logging/logger.hpp"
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

// XENON_FRAME_DUMP=<directory>: every XENON_FRAME_DUMP_EVERY-th presented
// frame (default 10) is captured at 640x360 and written as
// frame_<steady ms>_<index>.bmp, on the probe logs' clock. Runs on the GPU pump
// thread right after the present, so it sees exactly what was shown.
void XenonSession::collect_scanout_samples(std::uint64_t timeline_frame) {
  while (auto sample = gpu_->take_scanout_sample()) {
    const auto stats =
        sample->image.valid
            ? frame_color_stats(sample->image.rgba8, sample->image.width, sample->image.height,
                                sample->image.row_pitch ? sample->image.row_pitch
                                                        : sample->image.width * 4u)
            : FrameColorStats{};
    gpu::perf::note_frame_luminance(sample->tag, stats.valid ? stats.luminance : -1.0);
    if (!stats.valid) continue;
    // Timeline frames and presented frames advance together.
    const std::uint64_t behind = timeline_frame - sample->tag;
    std::scoped_lock lock(last_presented_mutex_);
    last_presented_stats_ = stats;
    last_presented_stats_frame_ =
        last_presented_count_ > behind ? last_presented_count_ - behind : last_presented_count_;
  }
}

void XenonSession::dump_presented_frame(const gpu::PresentationFrame& frame,
                                        std::uint64_t timeline_frame) {
  static const std::filesystem::path directory = [] {
    const char* value = std::getenv("XENON_FRAME_DUMP");
    return value && *value ? std::filesystem::path(value) : std::filesystem::path{};
  }();
  // The frame timeline's luminance column (frame_timeline.log) reads the
  // presented frame back small, as the anomaly watch does; on with the
  // timeline unless XENON_FRAME_TIMELINE_LUMA=0.
  static const bool luma_off = [] {
    const char* value = std::getenv("XENON_FRAME_TIMELINE_LUMA");
    return value && value[0] == '0' && value[1] == '\0';
  }();
  const bool want_luma = gpu::perf::frame_timeline_enabled() && !luma_off;
  if ((directory.empty() && !anomaly_capture_gate_.enabled() && !want_luma) || !gpu_) return;
  static const std::uint64_t every = [] {
    const char* value = std::getenv("XENON_FRAME_DUMP_EVERY");
    const auto parsed = value ? std::strtoull(value, nullptr, 10) : 0ull;
    return parsed ? parsed : 10ull;
  }();
  const auto index = dumped_frame_candidates_++;
  // XENON_FRAME_ANOMALY=1 (with XENON_FRAME_DUMP): every presented frame is
  // also read back small and checked against the one before it; a frame that
  // turns black, white or green, or jumps in brightness, is saved full size
  // as anomaly_<ms>_<index>_<kind>.bmp with the two frames after it, and
  // listed in anomalies.log with its GPU timeline line. One readback per
  // frame: for diagnostic runs, not play.
  static const bool anomaly_watch = [] {
    const char* value = std::getenv("XENON_FRAME_ANOMALY");
    return value && *value && std::string_view(value) != "0";
  }() || anomaly_capture_gate_.enabled();
  // The anomaly checks themselves keep their own condition: a directory to
  // save into or captures to arm. The luminance read alone (timeline on) does
  // not turn them on.
  const bool anomaly_active =
      anomaly_watch && !(directory.empty() && !anomaly_capture_gate_.enabled());
  // The luminance column alone must not disturb what it measures: the frame is
  // sampled on the GPU and read when it is ready, a frame or more later. The
  // anomaly watch below has to judge this frame while it is still on screen
  // (to save it and arm a capture), so it waits.
  if (want_luma && !anomaly_watch) {
    collect_scanout_samples(timeline_frame);
    if (!gpu_->request_scanout_sample(frame, 64u, 36u, timeline_frame))
      gpu::perf::note_frame_luminance(timeline_frame, -1.0);
  }
  if (anomaly_watch) {
    gpu::PreparedPresentationFrame small{};
    const bool read_small = gpu_->capture_scanout(frame, 64u, 36u, small) && small.valid;
    const auto stats =
        read_small ? frame_color_stats(small.rgba8, small.width, small.height,
                                       small.row_pitch ? small.row_pitch : small.width * 4u)
                   : FrameColorStats{};
    if (want_luma)
      gpu::perf::note_frame_luminance(timeline_frame, stats.valid ? stats.luminance : -1.0);
    if (stats.valid) {
      std::scoped_lock lock(last_presented_mutex_);
      last_presented_stats_ = stats;
      last_presented_stats_frame_ = last_presented_count_;
    }
    if (stats.valid && anomaly_active) {
      auto kind = classify_frame_change(last_frame_stats_, stats);
      // A black picture that held for seconds (or faded in over several
      // frames, which the change check never flags) is reported by its run:
      // when it reaches the threshold, every further stretch, and its end.
      const auto dark = dark_run_.observe(stats);
      if (kind.empty() && dark.started) kind = "sustained black";
      if (kind.empty() && dark.continuing) kind = "still black";
      const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count();
      const auto save = [&](std::string_view label) {
        if (directory.empty()) return;
        // Images draw on the same byte budget as GPU captures.
        constexpr std::uint64_t kImageBytes = 640u * 360u * 4u + 54u;
        if (!anomaly_capture_gate_.try_charge_bytes(kImageBytes)) return;
        gpu::PreparedPresentationFrame image{};
        if (!gpu_->capture_scanout(frame, 640u, 360u, image)) return;
        std::string name(label);
        std::replace(name.begin(), name.end(), ' ', '_');
        std::error_code error;
        std::filesystem::create_directories(directory, error);
        static_cast<void>(write_frame_bmp(
            directory / ("anomaly_" + std::to_string(now_ms) + "_" + std::to_string(index) + "_" +
                         name + ".bmp"),
            image));
      };
      const auto log_line = [&](std::string_view what) {
        logging::append_run_log(
            "anomalies.log",
            "%lld ms frame %llu %s: luminance %.1f (was %.1f) rgb %.0f/%.0f/%.0f dark %.2f bright "
            "%.2f green %.2f | %s",
            static_cast<long long>(now_ms), static_cast<unsigned long long>(index),
            std::string(what).c_str(), stats.luminance, last_frame_stats_.luminance, stats.mean_r,
            stats.mean_g, stats.mean_b, stats.dark_fraction, stats.bright_fraction,
            stats.green_fraction, gpu::perf::last_frame_timeline_line().c_str());
      };
      // The settings of the last frames' passes, when the picture suddenly
      // changes brightness or turns white (post_history.log); a limited
      // number of times a run.
      if (constexpr int kPostHistoryReports = 40;
          wants_post_history(kind, last_frame_stats_, stats) &&
          post_history_reports_ < kPostHistoryReports) {
        ++post_history_reports_;
        logging::append_run_log("post_history.log", "--- %lld ms frame %llu: luminance %.1f (was %.1f)\n",
                                static_cast<long long>(now_ms),
                                static_cast<unsigned long long>(index), stats.luminance,
                                last_frame_stats_.luminance);
        for (const auto& line : gpu::post_pass_history().report())
          logging::append_run_log("post_history.log", "%s\n", line.c_str());
        // XENON_RESOLVE_SNAPSHOTS=1: the images the last frames' resolves
        // wrote, in a folder named by this frame.
        if (const std::filesystem::path probes = logging::probe_log_directory(); !probes.empty())
          gpu::resolve_history().request_dump(probes / ("resolves_" + std::to_string(now_ms) + "_" +
                                                        std::to_string(index)));
      }
      if (dark.ended_length != 0u) {
        logging::append_run_log("anomalies.log", "%lld ms frame %llu: black run ended after %u frames\n",
                                static_cast<long long>(now_ms),
                                static_cast<unsigned long long>(index), dark.ended_length);
      }
      if (!kind.empty()) {
        log_line(kind);
        save(kind == "brightness jump" ? std::string_view("jump") : kind);
        anomaly_followups_ = 2;
        // XENON_ANOMALY_CAPTURE: record the frames that follow as a portable
        // GPU capture (the same facility as XENON_GPU_CAPTURE), once per
        // cooldown and at most a few times a run.
        if (anomaly_capture_gate_.enabled() && graphics_system_ &&
            !graphics_system_->frame_capture_armed()) {
          const std::filesystem::path probe_directory = logging::probe_log_directory();
          if (!probe_directory.empty() &&
              anomaly_capture_gate_.should_arm(static_cast<std::uint64_t>(now_ms))) {
            const auto path = probe_directory / ("gpu_capture_anomaly_" + std::to_string(now_ms) +
                                                 "_" + std::to_string(index) + ".xgc");
            graphics_system_->arm_frame_capture(path, anomaly_capture_gate_.options().frames);
            logging::append_run_log("anomalies.log", "%lld ms frame %llu: GPU capture armed -> %s\n",
                                    static_cast<long long>(now_ms),
                                    static_cast<unsigned long long>(index), path.string().c_str());
          }
        }
      } else if (anomaly_followups_ > 0) {
        --anomaly_followups_;
        log_line("  after");
        save("after");
      }
      last_frame_stats_ = stats;
    }
  }
  if (directory.empty() || index % every != 0u) return;
  // With the front-buffer hash probes on, the guest bytes behind the dumped
  // frame are hashed the same way full-frame resolves are
  // (frontbuffer_diag.log), so a stale dump can be told apart: a hash no
  // resolve produced means the scan-out read something other than guest memory.
  if (logging::frontbuffer_hash_probes_enabled() && memory_) {
    constexpr std::uint32_t kHashedBytes = 1280u * 720u * 4u;
    std::vector<std::byte> bytes(kHashedBytes);
    std::uint64_t hash = 0;
    if (memory_->copy_physical_range(frame.texture.base_address, bytes)) {
      hash = 1469598103934665603ull;
      for (std::size_t i = 0; i + 8u <= bytes.size(); i += 8u) {
        std::uint64_t word{};
        std::memcpy(&word, bytes.data() + i, 8u);
        hash = (hash ^ word) * 1099511628211ull;
      }
    }
    const auto now_us = std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now().time_since_epoch())
                            .count();
    logging::append_probe_log("frontbuffer_diag.log",
                              "t=%lld.%03lld present frame_index=%llu base=0x%08X hash=%016llX\n",
                              static_cast<long long>(now_us / 1000),
                              static_cast<long long>(now_us % 1000),
                              static_cast<unsigned long long>(index),
                              static_cast<unsigned>(frame.texture.base_address),
                              static_cast<unsigned long long>(hash));
  }
  gpu::PreparedPresentationFrame image{};
  if (!gpu_->capture_scanout(frame, 640u, 360u, image)) return;
  const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch())
                          .count();
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  static_cast<void>(write_frame_bmp(
      directory / ("frame_" + std::to_string(now_ms) + "_" + std::to_string(index) + ".bmp"),
      image));
}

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

// av_sync.log (XENON_AV_SYNC_LOG=1, or whenever the frame timeline is on): one
// line per presented frame of how far the audio moved against the host clock
// and the picture - what the title submitted, what the host mixer consumed and
// what reached the device - so a cutscene whose sound drifts from its picture
// (or stops under it) shows when it began. Generic: it reads the audio
// system's own counters, whatever is playing.
void XenonSession::log_av_sync(std::chrono::steady_clock::time_point when,
                               std::uint64_t presented_frames) {
  static const bool requested = [] {
    const char* value = std::getenv("XENON_AV_SYNC_LOG");
    return value && *value && std::string_view(value) != "0";
  }();
  if (!audio_ || !(requested || gpu::perf::frame_timeline_enabled())) return;
  static const bool limit_set = [] {
    logging::set_probe_log_limit(
        "av_sync.log",
        logging::byte_limit_from_megabytes_text(std::getenv("XENON_AV_SYNC_LOG_MB"), 128));
    return true;
  }();
  static_cast<void>(limit_set);
  AvSyncSample sample{};
  sample.host_ms = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(when.time_since_epoch()).count());
  sample.presented_frames = presented_frames;
  for (const auto& client : audio_->render_client_stats()) {
    sample.callbacks_issued += client.callbacks_issued;
    sample.frames_submitted += client.frames_submitted;
    sample.frames_consumed += client.frames_consumed;
  }
  sample.device_frames = audio_->output_levels().frames;
  sample.underruns = audio_->underrun_count();
  std::scoped_lock lock(av_sync_mutex_);
  const auto step = av_sync_.observe(sample);
  if (!step.valid) return;
  const auto line = AvSyncTracker::format(step, presented_frames);
  logging::append_run_log("av_sync.log", "%s", line.c_str());
}

void XenonSession::present_front_buffer(
    const kernel::KernelProcess::GpuFrontBufferState& front_buffer) {
  using Clock = std::chrono::steady_clock;
  auto& last_presented_generation = last_presented_generation_;
  {
    // What is scanned out is the front buffer as VdSwap's texture fetch
    // constant describes it; a front buffer published without one has no
    // known layout and is not presented.
    const auto texture = front_buffer.has_fetch_constant
                             ? gpu::decode_texture_fetch_constant(front_buffer.fetch_constant)
                             : std::nullopt;
    // A frame is presented once, when the title swaps it in: reading back,
    // detiling and uploading the scan-out costs tens of milliseconds, and
    // repeating it every vsync for an unchanged frame starved ring work. A
    // present that did not succeed is retried at the next vsync.
    if (front_buffer.base_address != 0 && !texture &&
        front_buffer.generation != last_presented_generation) {
      // Nothing reaches the screen while this lasts.
      char entry[128];
      std::snprintf(entry, sizeof(entry),
                    "front buffer at 0x%08X has a fetch constant that does not decode to a "
                    "texture; the frame cannot be presented",
                    static_cast<unsigned>(front_buffer.base_address));
      logging::Logger::instance().record(logging::Level::Error, "gpu", entry);
    }
    if (front_buffer.base_address != 0 && texture &&
        front_buffer.generation != last_presented_generation) {
      gpu::PresentationFrame frame{};
      frame.texture = *texture;
      frame.visible_width = front_buffer.width ? front_buffer.width : texture->width;
      frame.visible_height = front_buffer.height ? front_buffer.height : texture->height;
      const auto _present_start = Clock::now();
      const auto status = graphics_system_->present(*gpu_, frame);
      const auto _present_end = Clock::now();
      gpu::perf::add(gpu::perf::Counter::PresentNs,
                     static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                    _present_end - _present_start)
                                                    .count()));
      if (status == gpu::PresentStatus::Success || status == gpu::PresentStatus::Suboptimal) {
        const auto timeline_frame = gpu::perf::note_presented_frame(_present_end);
        if (const auto previous = last_presented_generation.load(std::memory_order_acquire);
            previous != 0u && front_buffer.generation > previous + 1u) {
          scanout_frames_skipped_.fetch_add(front_buffer.generation - previous - 1u,
                                            std::memory_order_relaxed);
        }
        {
          std::scoped_lock lock(last_presented_mutex_);
          last_presented_frame_ = frame;
          have_last_presented_frame_ = true;
          ++last_presented_count_;
        }
        log_av_sync(_present_end, last_presented_count_);
        last_game_present_ns_.store(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                        _present_end.time_since_epoch())
                                        .count(),
                                    std::memory_order_relaxed);
        note_presented_frame_for_hitches(_present_end);
        last_presented_generation = front_buffer.generation;
        dump_presented_frame(frame, timeline_frame);
      }
      note_timed_event("present", "present front buffer",
                       static_cast<std::uint64_t>(
                           std::chrono::duration_cast<std::chrono::nanoseconds>(
                               _present_end - _present_start)
                               .count()),
                       0u, "");
      gpu_presents_.fetch_add(1u, std::memory_order_relaxed);
      const auto status_index = static_cast<std::size_t>(status);
      if (status_index < gpu_present_results_.size())
        gpu_present_results_[status_index].fetch_add(1u, std::memory_order_relaxed);
      if (status == gpu::PresentStatus::Error || status == gpu::PresentStatus::Unsupported ||
          status == gpu::PresentStatus::SurfaceLost) {
        auto message = gpu_->last_error();
        logging::Logger::instance().record(
            logging::Level::Error, "gpu",
            std::string("present failed (") +
                (status == gpu::PresentStatus::Error         ? "error"
                 : status == gpu::PresentStatus::Unsupported ? "unsupported"
                                                             : "surface lost") +
                "): " + message);
        std::scoped_lock lock(gpu_present_error_mutex_);
        gpu_present_error_ = std::move(message);
      }
      const auto _present_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    Clock::now() - _present_start)
                                    .count();
      if (_present_ms >= 20) {
        static std::atomic<int> _present_diag_count{0};
        if (_present_diag_count.fetch_add(1) < 40) {
          logging::append_probe_log("tick_phase_diag.log", "slow present: %lldms\n",
                                    (long long)_present_ms);
        }
      }
    }
  }
}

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

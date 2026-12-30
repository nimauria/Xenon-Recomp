#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <string_view>

#include "core/session/session_internal.hpp"
#include "xenon/audio/system.hpp"
#include "xenon/gpu/perf_stats.hpp"
#include "xenon/gpu/resource_ir.hpp"
#include "xenon/logging/logger.hpp"
#include "xenon/logging/probe_log.hpp"

namespace xenon::core {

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

}  // namespace xenon::core

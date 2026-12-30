#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "core/session/session_internal.hpp"
#include "xenon/core/frame_anomaly.hpp"
#include "xenon/core/frame_dump.hpp"
#include "xenon/gpu/perf_stats.hpp"
#include "xenon/gpu/post_history.hpp"
#include "xenon/gpu/resolve_history.hpp"
#include "xenon/logging/logger.hpp"
#include "xenon/logging/probe_log.hpp"

namespace xenon::core {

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

// XENON_FRAME_DUMP=<directory>: every XENON_FRAME_DUMP_EVERY-th presented
// frame (default 10) is captured at 640x360 and written as
// frame_<steady ms>_<index>.bmp, on the probe logs' clock. Runs on the GPU pump
// thread right after the present, so it sees exactly what was shown.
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

}  // namespace xenon::core

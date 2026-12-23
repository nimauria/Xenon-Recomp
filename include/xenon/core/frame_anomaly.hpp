#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>

namespace xenon::core {

// Colour statistics of one presented frame (a small RGBA8 capture), and
// whether it differs from the frame before it the way a rendering fault does:
// a frame gone wholly black, white or green, or a sudden jump in brightness.
// A scene cut can trip the jump too; the anomaly log keeps the frames after
// it so a one-frame flash (which snaps back) can be told from a cut (which
// stays).
struct FrameColorStats {
  double mean_r{};
  double mean_g{};
  double mean_b{};
  double luminance{};         // 0..255
  double dark_fraction{};     // luminance under 16
  double bright_fraction{};   // luminance over 235
  double green_fraction{};    // green above both red and blue by 40
  bool valid{};
};

[[nodiscard]] FrameColorStats frame_color_stats(std::span<const std::byte> rgba8,
                                                std::uint32_t width, std::uint32_t height,
                                                std::uint32_t row_pitch);

// "black", "white", "green" or "brightness jump" for an anomalous change from
// `previous` to `current`; empty for an ordinary frame (or without a valid
// previous frame).
[[nodiscard]] std::string_view classify_frame_change(const FrameColorStats& previous,
                                                     const FrameColorStats& current);

// Whether to write out the record of the last frames' post-processing passes:
// a sudden change (`kind` from classify_frame_change), or the picture going
// white (luminance 200 or more, from below it) by smaller steps. Not for runs
// of black frames. AC6's frame of coloured blocks is bright but not white, and
// shows up as the jump to the dark frames after it.
[[nodiscard]] bool wants_post_history(std::string_view kind, const FrameColorStats& previous,
                                      const FrameColorStats& current);

// Sustained dark frames. classify_frame_change() only flags a frame that turns
// black out of a bright one, so a fade that dims over several frames, or a
// picture that stays black for seconds after the flag, says nothing more. This
// follows runs of dark frames (dark_fraction over 0.97): it reports the frame
// at which a run reaches `threshold` frames, again every `repeat` frames while
// the run lasts (so a multi-second black picture yields several records), and
// the run's length when a lit frame ends it. Frames without valid stats are
// ignored. Not thread-safe (one presenting thread).
class DarkRunDetector {
 public:
  struct Event {
    bool started{};              // the run just reached `threshold` frames
    bool continuing{};           // a further `repeat` frames of the same run
    std::uint32_t length{};      // the run's length so far
    std::uint32_t ended_length{};  // nonzero: a run of this many frames just ended
    [[nodiscard]] bool any() const noexcept { return started || continuing || ended_length != 0u; }
  };
  explicit DarkRunDetector(std::uint32_t threshold = 90, std::uint32_t repeat = 120) noexcept
      : threshold_(threshold ? threshold : 1u), repeat_(repeat ? repeat : 1u) {}
  [[nodiscard]] static bool is_dark(const FrameColorStats& stats) noexcept {
    return stats.valid && stats.dark_fraction > 0.97;
  }
  Event observe(const FrameColorStats& stats) noexcept;
  [[nodiscard]] std::uint32_t run_length() const noexcept { return run_; }

 private:
  std::uint32_t threshold_;
  std::uint32_t repeat_;
  std::uint32_t run_{};
};

// Decides when a detected anomaly arms the GPU frame capture (XENON_ANOMALY_
// CAPTURE=1): at most `max_count` captures in a run, not within `cooldown_ms`
// of the previous one, and only while the run's byte budget lasts, so a run of
// black frames records a handful of captures across the title's bad stretch
// rather than one of its first frame or a disk full of them. Saved images and
// finished captures charge their size with try_charge_bytes(). Thread-safe;
// the clock is the caller's (milliseconds, any monotonic origin).
class AnomalyCaptureGate {
 public:
  struct Options {
    bool enabled{};
    std::uint32_t max_count{12};
    std::uint64_t cooldown_ms{2'000};
    std::uint64_t max_bytes{std::uint64_t{4} << 30};  // images and captures together
    std::uint32_t frames{2};                          // frames each capture records
  };
  // XENON_ANOMALY_CAPTURE=1 (on), XENON_ANOMALY_CAPTURE_COUNT (default 12),
  // XENON_ANOMALY_CAPTURE_COOLDOWN_MS (default 2000),
  // XENON_ANOMALY_CAPTURE_MAX_MB (default 4096),
  // XENON_ANOMALY_CAPTURE_FRAMES (default 2, 1 to 600): the frames after an
  // anomaly that each capture records. A fault that shows a few frames after
  // the one that flagged it needs a longer capture.
  [[nodiscard]] static Options options_from_environment();

  // Two constructors rather than `Options options = {}`: GCC cannot use a
  // nested class's member initialisers in a default argument of its enclosing
  // class.
  AnomalyCaptureGate() : AnomalyCaptureGate(Options{}) {}
  explicit AnomalyCaptureGate(Options options) : options_(options) {}
  [[nodiscard]] bool enabled() const noexcept { return options_.enabled; }
  [[nodiscard]] const Options& options() const noexcept { return options_; }
  // An anomaly was seen at `now_ms`: true when a capture should be armed for
  // it (and counted against the limits, including the byte budget).
  [[nodiscard]] bool should_arm(std::uint64_t now_ms);
  [[nodiscard]] std::uint32_t armed_count() const;
  // Charges `bytes` against the budget: false (and nothing charged) when it
  // would exceed max_bytes. Independent of `enabled`: saved images use it too.
  [[nodiscard]] bool try_charge_bytes(std::uint64_t bytes);
  // Charges without refusing (a finished capture's size is known only after
  // it was written); later images and captures see the reduced budget.
  void charge_bytes(std::uint64_t bytes);
  [[nodiscard]] std::uint64_t charged_bytes() const;

 private:
  const Options options_;
  mutable std::mutex mutex_;
  std::uint32_t armed_{};
  bool have_last_{};
  std::uint64_t last_ms_{};
  std::uint64_t charged_{};
};

// Audio against picture while a title plays video: one sample per presented
// frame of the host clock, the frames presented and the audio the title and
// the host device have moved, so a lagging or racing soundtrack shows as
// drift in av_sync.log. Audio is counted in render frames of
// kAvSyncRenderFrameSamples samples at kAvSyncSampleRate.
inline constexpr std::uint32_t kAvSyncSampleRate = 48000;
inline constexpr std::uint32_t kAvSyncRenderFrameSamples = 256;

struct AvSyncSample {
  std::uint64_t host_ms{};           // monotonic host time
  std::uint64_t presented_frames{};  // frames presented so far
  std::uint64_t callbacks_issued{};  // audio render callbacks the title was given
  std::uint64_t frames_submitted{};  // render frames the title submitted
  std::uint64_t frames_consumed{};   // render frames the host mixer consumed
  std::uint64_t device_frames{};     // stereo sample frames delivered to the device
  std::uint32_t underruns{};
};

class AvSyncTracker {
 public:
  struct Step {
    bool valid{};                    // false for the first sample
    std::uint64_t host_ms{};         // since the first sample
    std::uint64_t interval_ms{};     // since the previous sample
    std::uint64_t video_frames{};    // presented in the interval
    std::uint64_t callbacks{};       // audio callbacks in the interval
    double submitted_ms{};           // audio the title submitted in the interval
    double consumed_ms{};            // ... the mixer consumed
    double device_ms{};              // ... the device played
    // Cumulative since the first sample: audio the device played minus host
    // time (negative: the soundtrack falls behind the picture), and audio the
    // title submitted minus host time (the title's own audio clock).
    double device_drift_ms{};
    double submit_drift_ms{};
    std::uint32_t underruns{};       // in the interval
    // The picture advanced over at least 100 ms while no audio was submitted,
    // consumed or played: the soundtrack stopped under a moving picture.
    bool audio_stalled{};
  };
  Step observe(const AvSyncSample& sample) noexcept;

  // One av_sync.log line (newline-terminated) for `step`.
  [[nodiscard]] static std::string format(const Step& step, std::uint64_t presented_frames);

 private:
  bool have_first_{};
  AvSyncSample first_{};
  AvSyncSample previous_{};
  std::uint64_t last_audio_progress_ms_{};
};

}  // namespace xenon::core

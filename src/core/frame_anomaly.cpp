#include "xenon/core/frame_anomaly.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace xenon::core {

FrameColorStats frame_color_stats(std::span<const std::byte> rgba8, std::uint32_t width,
                                  std::uint32_t height, std::uint32_t row_pitch) {
  FrameColorStats stats{};
  if (width == 0u || height == 0u || row_pitch < width * 4u ||
      rgba8.size() < static_cast<std::size_t>(row_pitch) * (height - 1u) + width * 4u)
    return stats;
  double r = 0, g = 0, b = 0, lum = 0;
  std::uint64_t dark = 0, bright = 0, green = 0;
  for (std::uint32_t y = 0; y < height; ++y) {
    const auto* row = rgba8.data() + static_cast<std::size_t>(y) * row_pitch;
    for (std::uint32_t x = 0; x < width; ++x) {
      const int pr = std::to_integer<int>(row[x * 4u + 0u]);
      const int pg = std::to_integer<int>(row[x * 4u + 1u]);
      const int pb = std::to_integer<int>(row[x * 4u + 2u]);
      const double l = 0.299 * pr + 0.587 * pg + 0.114 * pb;
      r += pr;
      g += pg;
      b += pb;
      lum += l;
      dark += l < 16.0;
      bright += l > 235.0;
      green += pg > pr + 40 && pg > pb + 40;
    }
  }
  const double count = static_cast<double>(width) * height;
  stats.mean_r = r / count;
  stats.mean_g = g / count;
  stats.mean_b = b / count;
  stats.luminance = lum / count;
  stats.dark_fraction = static_cast<double>(dark) / count;
  stats.bright_fraction = static_cast<double>(bright) / count;
  stats.green_fraction = static_cast<double>(green) / count;
  stats.valid = true;
  return stats;
}

bool wants_post_history(std::string_view kind, const FrameColorStats& previous,
                        const FrameColorStats& current) {
  if (kind == "white" || kind == "brightness jump") return true;
  constexpr double kWhite = 200.0;
  return previous.valid && current.valid && previous.luminance < kWhite &&
         current.luminance >= kWhite;
}

std::string_view classify_frame_change(const FrameColorStats& previous,
                                       const FrameColorStats& current) {
  if (!previous.valid || !current.valid) return {};
  if (current.dark_fraction > 0.97 && previous.dark_fraction < 0.5) return "black";
  if (current.bright_fraction > 0.85 && previous.bright_fraction < 0.5) return "white";
  if (current.green_fraction > 0.6 && previous.green_fraction < 0.3) return "green";
  if (std::fabs(current.luminance - previous.luminance) > 60.0) return "brightness jump";
  return {};
}

DarkRunDetector::Event DarkRunDetector::observe(const FrameColorStats& stats) noexcept {
  Event event{};
  if (!stats.valid) return event;
  if (is_dark(stats)) {
    ++run_;
    event.length = run_;
    if (run_ == threshold_)
      event.started = true;
    else if (run_ > threshold_ && (run_ - threshold_) % repeat_ == 0u)
      event.continuing = true;
    return event;
  }
  if (run_ >= threshold_) {
    event.ended_length = run_;
    event.length = run_;
  }
  run_ = 0;
  return event;
}

AvSyncTracker::Step AvSyncTracker::observe(const AvSyncSample& sample) noexcept {
  Step step{};
  if (!have_first_) {
    have_first_ = true;
    first_ = previous_ = sample;
    last_audio_progress_ms_ = sample.host_ms;
    return step;
  }
  const auto delta = [](std::uint64_t now, std::uint64_t before) {
    return now >= before ? now - before : std::uint64_t{0};
  };
  const double render_ms =
      1000.0 * kAvSyncRenderFrameSamples / static_cast<double>(kAvSyncSampleRate);
  const double device_ms_per_frame = 1000.0 / static_cast<double>(kAvSyncSampleRate);
  step.valid = true;
  step.host_ms = delta(sample.host_ms, first_.host_ms);
  step.interval_ms = delta(sample.host_ms, previous_.host_ms);
  step.video_frames = delta(sample.presented_frames, previous_.presented_frames);
  step.callbacks = delta(sample.callbacks_issued, previous_.callbacks_issued);
  step.submitted_ms = static_cast<double>(delta(sample.frames_submitted, previous_.frames_submitted)) * render_ms;
  step.consumed_ms = static_cast<double>(delta(sample.frames_consumed, previous_.frames_consumed)) * render_ms;
  step.device_ms = static_cast<double>(delta(sample.device_frames, previous_.device_frames)) * device_ms_per_frame;
  step.device_drift_ms = static_cast<double>(delta(sample.device_frames, first_.device_frames)) *
                             device_ms_per_frame -
                         static_cast<double>(step.host_ms);
  step.submit_drift_ms = static_cast<double>(delta(sample.frames_submitted, first_.frames_submitted)) *
                             render_ms -
                         static_cast<double>(step.host_ms);
  step.underruns = sample.underruns >= previous_.underruns ? sample.underruns - previous_.underruns : 0u;
  if (sample.frames_submitted != previous_.frames_submitted ||
      sample.frames_consumed != previous_.frames_consumed ||
      sample.device_frames != previous_.device_frames)
    last_audio_progress_ms_ = sample.host_ms;
  step.audio_stalled = delta(sample.host_ms, last_audio_progress_ms_) >= 100u;
  previous_ = sample;
  return step;
}

std::string AvSyncTracker::format(const Step& step, std::uint64_t presented_frames) {
  char line[384];
  std::snprintf(line, sizeof(line),
                "t=%llu ms frame %llu +%llu ms: video %llu fr | audio callbacks %llu submitted "
                "%.1f ms consumed %.1f ms device %.1f ms | drift device %+.1f ms submit %+.1f ms | "
                "underruns %u%s\n",
                static_cast<unsigned long long>(step.host_ms),
                static_cast<unsigned long long>(presented_frames),
                static_cast<unsigned long long>(step.interval_ms),
                static_cast<unsigned long long>(step.video_frames),
                static_cast<unsigned long long>(step.callbacks), step.submitted_ms, step.consumed_ms,
                step.device_ms, step.device_drift_ms, step.submit_drift_ms, step.underruns,
                step.audio_stalled ? " | AUDIO STALLED" : "");
  return line;
}

bool AnomalyCaptureGate::try_charge_bytes(std::uint64_t bytes) {
  std::scoped_lock lock(mutex_);
  if (bytes > options_.max_bytes || charged_ > options_.max_bytes - bytes) return false;
  charged_ += bytes;
  return true;
}

void AnomalyCaptureGate::charge_bytes(std::uint64_t bytes) {
  std::scoped_lock lock(mutex_);
  charged_ = charged_ > ~std::uint64_t{0} - bytes ? ~std::uint64_t{0} : charged_ + bytes;
}

std::uint64_t AnomalyCaptureGate::charged_bytes() const {
  std::scoped_lock lock(mutex_);
  return charged_;
}

AnomalyCaptureGate::Options AnomalyCaptureGate::options_from_environment() {
  Options options{};
  const auto number = [](const char* name, std::uint64_t fallback) {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)  // read once at session start
#endif
    const char* value = std::getenv(name);
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
    if (!value || !*value) return fallback;
    char* end = nullptr;
    const auto parsed = std::strtoull(value, &end, 10);
    return end && *end == '\0' ? static_cast<std::uint64_t>(parsed) : fallback;
  };
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
  const char* on = std::getenv("XENON_ANOMALY_CAPTURE");
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
  options.enabled = on && *on && !(on[0] == '0' && on[1] == '\0');
  options.max_count = static_cast<std::uint32_t>((std::min<std::uint64_t>)(
      number("XENON_ANOMALY_CAPTURE_COUNT", options.max_count), 1000u));
  options.cooldown_ms = number("XENON_ANOMALY_CAPTURE_COOLDOWN_MS", options.cooldown_ms);
  const auto megabytes = number("XENON_ANOMALY_CAPTURE_MAX_MB", options.max_bytes >> 20);
  options.max_bytes = (std::min<std::uint64_t>)(megabytes, std::uint64_t{1} << 24) << 20;
  options.frames = static_cast<std::uint32_t>(std::clamp<std::uint64_t>(
      number("XENON_ANOMALY_CAPTURE_FRAMES", options.frames), 1u, 600u));
  return options;
}

bool AnomalyCaptureGate::should_arm(std::uint64_t now_ms) {
  if (!options_.enabled) return false;
  std::scoped_lock lock(mutex_);
  if (armed_ >= options_.max_count) return false;
  if (charged_ >= options_.max_bytes) return false;
  if (have_last_ && now_ms < last_ms_ + options_.cooldown_ms) return false;
  ++armed_;
  have_last_ = true;
  last_ms_ = now_ms;
  return true;
}

std::uint32_t AnomalyCaptureGate::armed_count() const {
  std::scoped_lock lock(mutex_);
  return armed_;
}

}  // namespace xenon::core

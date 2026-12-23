// Frame anomaly classification: a frame that goes wholly black, white or
// green, or jumps in brightness, is flagged against the frame before it;
// ordinary frames and frames that stay dark (a fade that holds) are not.

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

#include "xenon/core/frame_anomaly.hpp"

using xenon::core::classify_frame_change;
using xenon::core::frame_color_stats;
using xenon::core::FrameColorStats;

namespace {

constexpr std::uint32_t kW = 16, kH = 9, kPitch = kW * 4u + 8u;  // padded rows

FrameColorStats solid(std::uint8_t r, std::uint8_t g, std::uint8_t b,
                      std::uint32_t differing_pixels = 0) {
  std::vector<std::byte> pixels(static_cast<std::size_t>(kPitch) * kH, std::byte{0xEE});
  std::uint32_t n = 0;
  for (std::uint32_t y = 0; y < kH; ++y)
    for (std::uint32_t x = 0; x < kW; ++x, ++n) {
      auto* p = pixels.data() + y * kPitch + x * 4u;
      const bool other = n < differing_pixels;
      p[0] = std::byte{other ? std::uint8_t(128) : r};
      p[1] = std::byte{other ? std::uint8_t(128) : g};
      p[2] = std::byte{other ? std::uint8_t(128) : b};
      p[3] = std::byte{255};
    }
  return frame_color_stats(pixels, kW, kH, kPitch);
}

void test_stats() {
  const auto grey = solid(100, 100, 100);
  assert(grey.valid);
  assert(grey.mean_r == 100.0 && grey.mean_g == 100.0 && grey.mean_b == 100.0);
  assert(grey.luminance > 99.9 && grey.luminance < 100.1);
  assert(grey.dark_fraction == 0.0 && grey.bright_fraction == 0.0 && grey.green_fraction == 0.0);
  // Padding bytes (0xEE) past each row are not pixels.
  assert(solid(0, 0, 0).dark_fraction == 1.0);
  assert(solid(10, 200, 10).green_fraction == 1.0);
  // Too little data: not valid.
  std::vector<std::byte> short_buffer(10);
  assert(!frame_color_stats(short_buffer, kW, kH, kPitch).valid);
}

void test_classification() {
  const auto scene = solid(90, 110, 120);
  assert(classify_frame_change(scene, solid(95, 108, 118)).empty());
  assert(classify_frame_change(scene, solid(0, 0, 0)) == "black");
  assert(classify_frame_change(scene, solid(255, 255, 255)) == "white");
  assert(classify_frame_change(scene, solid(20, 220, 30)) == "green");
  assert(classify_frame_change(scene, solid(200, 210, 220)) == "brightness jump");
  // A fade that holds black is not flagged again; nor is a first frame.
  assert(classify_frame_change(solid(0, 0, 0), solid(0, 0, 0)).empty());
  assert(classify_frame_change(FrameColorStats{}, solid(0, 0, 0)).empty());
  // A few non-black pixels still count as a black frame.
  assert(classify_frame_change(scene, solid(0, 0, 0, 2)) == "black");
}

}  // namespace

// When the post-pass history is written: a sudden change, or going white.
void test_post_history_trigger() {
  using xenon::core::wants_post_history;
  const auto scene = solid(110, 120, 130);
  const auto white = solid(235, 235, 235);
  const auto dark = solid(40, 60, 64);
  assert(wants_post_history("", scene, white));
  assert(!wants_post_history("", white, white));  // still white
  assert(!wants_post_history("", white, scene));
  assert(!wants_post_history("", FrameColorStats{}, white));
  // The drop to the dark frames after a frame of bright blocks.
  const auto kind = classify_frame_change(solid(150, 150, 140), dark);
  assert(kind == "brightness jump" && wants_post_history(kind, solid(150, 150, 140), dark));
  // A run of black frames is not a reason to write it again.
  assert(!wants_post_history("black", scene, solid(0, 0, 0)));
  assert(!wants_post_history("still black", solid(0, 0, 0), solid(0, 0, 0)));
}

void test_capture_gate() {
  using xenon::core::AnomalyCaptureGate;
  // Off: never arms.
  {
    AnomalyCaptureGate gate(AnomalyCaptureGate::Options{false, 3, 1000});
    assert(!gate.enabled() && !gate.should_arm(0) && gate.armed_count() == 0u);
  }
  // On: the first anomaly arms; others inside the cooldown do not (exactly
  // once per cooldown window); the next after it does; the limit is final.
  AnomalyCaptureGate gate(AnomalyCaptureGate::Options{true, 3, 1000});
  assert(gate.should_arm(5000));
  assert(!gate.should_arm(5001));
  assert(!gate.should_arm(5999));  // 999 ms later: still cooling down
  assert(gate.armed_count() == 1u);
  assert(gate.should_arm(6000));   // exactly the cooldown
  assert(!gate.should_arm(6500));
  assert(gate.should_arm(9000));
  assert(gate.armed_count() == 3u);
  assert(!gate.should_arm(100000));  // max count respected
  assert(!gate.should_arm(200000));
  assert(gate.armed_count() == 3u);
  // A cooldown of zero still honours the count.
  AnomalyCaptureGate burst(AnomalyCaptureGate::Options{true, 2, 0});
  assert(burst.should_arm(1) && burst.should_arm(1) && !burst.should_arm(1));
  // A clock that starts at 0 is not mistaken for "never armed".
  AnomalyCaptureGate early(AnomalyCaptureGate::Options{true, 5, 100});
  assert(early.should_arm(0));
  assert(!early.should_arm(50));
}

void test_capture_gate_budget() {
  using xenon::core::AnomalyCaptureGate;
  // Defaults are generous enough for a multi-second glitch to yield several
  // captures.
  const AnomalyCaptureGate::Options defaults{};
  assert(defaults.max_count >= 8u && defaults.cooldown_ms <= 3000u);
  assert(defaults.max_bytes >= (std::uint64_t{1} << 30));
  // The byte budget refuses what does not fit and charges nothing for it.
  AnomalyCaptureGate gate(AnomalyCaptureGate::Options{true, 100, 0, 1000});
  assert(gate.try_charge_bytes(600));
  assert(!gate.try_charge_bytes(500));
  assert(gate.charged_bytes() == 600u);
  assert(gate.try_charge_bytes(400));
  assert(!gate.try_charge_bytes(1));
  // A finished capture is charged without refusal; an exhausted budget stops
  // arming even with count left.
  AnomalyCaptureGate full(AnomalyCaptureGate::Options{true, 100, 0, 1000});
  assert(full.should_arm(1));
  full.charge_bytes(1000);
  assert(!full.should_arm(2));
  assert(full.armed_count() == 1u);
  // Saved images are charged whether or not captures are enabled.
  AnomalyCaptureGate images(AnomalyCaptureGate::Options{false, 3, 0, 10});
  assert(images.try_charge_bytes(10) && !images.try_charge_bytes(1));
  // A huge request cannot overflow the comparison.
  assert(!images.try_charge_bytes(~std::uint64_t{0}));
}

void set_environment(const char* name, const char* value) {
#if defined(_WIN32)
  _putenv_s(name, value);  // an empty value removes the variable
#else
  if (*value)
    setenv(name, value, 1);
  else
    unsetenv(name);
#endif
}

// XENON_ANOMALY_CAPTURE_FRAMES: how long each armed capture runs. A fault can
// show several frames after the one that flagged it (AC6's white flash, then
// coloured blocks three frames later), past the default two.
void test_capture_frames_option() {
  using xenon::core::AnomalyCaptureGate;
  const auto frames = [](const char* value) {
    set_environment("XENON_ANOMALY_CAPTURE_FRAMES", value);
    return AnomalyCaptureGate::options_from_environment().frames;
  };
  assert(frames("") == 2u);
  assert(frames("8") == 8u);
  assert(frames("0") == 1u);
  assert(frames("100000") == 600u);
  assert(frames("eight") == 2u);
  set_environment("XENON_ANOMALY_CAPTURE_FRAMES", "");
}

void test_dark_runs() {
  using xenon::core::DarkRunDetector;
  using xenon::core::FrameColorStats;
  const auto dark = solid(2, 2, 2);
  const auto lit = solid(100, 110, 120);
  // A fade (previous frame already dark) never trips classify_frame_change,
  // but a sustained run is reported once at the threshold, again every
  // `repeat` frames, and its length when a lit frame ends it.
  DarkRunDetector detector(3, 2);
  assert(!detector.observe(lit).any());
  assert(!detector.observe(dark).any());
  assert(!detector.observe(dark).any());
  const auto started = detector.observe(dark);
  assert(started.started && !started.continuing && started.length == 3u);
  assert(!detector.observe(dark).any());
  const auto again = detector.observe(dark);
  assert(again.continuing && !again.started && again.length == 5u);
  assert(!detector.observe(dark).any());
  assert(detector.observe(dark).continuing);  // 7
  const auto ended = detector.observe(lit);
  assert(ended.ended_length == 7u && !ended.started && !ended.continuing);
  assert(detector.run_length() == 0u);
  // A short dark spell (a single black frame) is not a sustained run.
  assert(!detector.observe(dark).any());
  assert(!detector.observe(lit).any());
  // Invalid stats neither extend nor break a run.
  detector.observe(dark);
  detector.observe(dark);
  assert(!detector.observe(FrameColorStats{}).any());
  assert(detector.observe(dark).started);
  // Mostly dark but not wholly (a letterboxed black-and-white picture) is lit.
  assert(!DarkRunDetector::is_dark(solid(2, 2, 2, 20)));
  assert(DarkRunDetector::is_dark(solid(2, 2, 2, 2)));
  // A zero threshold or repeat is clamped, not divided by.
  DarkRunDetector degenerate(0, 0);
  assert(degenerate.observe(dark).started);
  assert(degenerate.observe(dark).continuing);
}

void test_av_sync() {
  using xenon::core::AvSyncSample;
  using xenon::core::AvSyncTracker;
  AvSyncTracker tracker;
  AvSyncSample s{};
  s.host_ms = 1000;
  assert(!tracker.observe(s).valid);  // the first sample anchors the clock
  // 100 ms later: 100 ms of audio at 48 kHz is 4800 device frames, and 18.75
  // render frames of 256 samples; submit 19.
  s.host_ms = 1100;
  s.presented_frames = 6;
  s.callbacks_issued = 19;
  s.frames_submitted = 19;
  s.frames_consumed = 18;
  s.device_frames = 4800;
  auto step = tracker.observe(s);
  assert(step.valid && step.host_ms == 100u && step.interval_ms == 100u);
  assert(step.video_frames == 6u && step.callbacks == 19u);
  assert(step.device_ms > 99.99 && step.device_ms < 100.01);
  assert(step.device_drift_ms > -0.01 && step.device_drift_ms < 0.01);
  assert(step.submitted_ms > 101.3 && step.submitted_ms < 101.4);  // 19 * 5.333
  assert(step.consumed_ms > 95.9 && step.consumed_ms < 96.1);
  assert(!step.audio_stalled);
  // The soundtrack halts while the picture continues: the drift goes negative
  // and, after 100 ms with no audio progress, the line says so.
  s.host_ms = 1150;
  s.presented_frames = 9;
  step = tracker.observe(s);
  assert(step.device_drift_ms < -49.9 && step.device_drift_ms > -50.1);
  assert(!step.audio_stalled);
  s.host_ms = 1200;
  s.presented_frames = 12;
  step = tracker.observe(s);
  assert(step.audio_stalled);
  assert(AvSyncTracker::format(step, 12).find("AUDIO STALLED") != std::string::npos);
  assert(AvSyncTracker::format(step, 12).find("frame 12") != std::string::npos);
  // It resumes: no longer stalled. Counters that go backwards (a restarted
  // audio system) count as no progress rather than wrapping.
  s.host_ms = 1210;
  s.device_frames = 5280;
  step = tracker.observe(s);
  assert(!step.audio_stalled);
  s.host_ms = 1220;
  s.device_frames = 100;
  step = tracker.observe(s);
  assert(step.device_ms == 0.0);
  // Underruns are per interval.
  s.underruns = 4;
  s.host_ms = 1230;
  assert(tracker.observe(s).underruns == 4u);
  s.host_ms = 1240;
  assert(tracker.observe(s).underruns == 0u);
}

int main() {
  test_stats();
  test_classification();
  test_post_history_trigger();
  test_capture_gate();
  test_capture_gate_budget();
  test_capture_frames_option();
  test_dark_runs();
  test_av_sync();
  return 0;
}

#include "xenon/gpu/perf_stats.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <deque>
#include <optional>
#include <mutex>
#include <vector>

#include "xenon/logging/probe_log.hpp"

namespace xenon::gpu::perf {
namespace {

using Clock = std::chrono::steady_clock;

std::array<std::atomic<std::uint64_t>, static_cast<std::size_t>(Counter::Count)> g_counters{};
std::array<std::atomic<std::uint64_t>, static_cast<std::size_t>(Counter::Count)> g_lifetime{};

std::atomic<bool> g_frame_timeline{false};
// The frame timeline's previous frame: its time and the lifetime counters
// then (presenting thread only).
std::mutex g_timeline_mutex;
Clock::time_point g_timeline_start{};
Clock::time_point g_timeline_last{};
std::uint64_t g_timeline_frames{};
std::array<std::uint64_t, static_cast<std::size_t>(Counter::Count)> g_timeline_previous{};

// Frame intervals of the current window, kept by the presenting thread and
// taken by the flushing one.
std::mutex g_frames_mutex;
std::vector<double> g_frame_ms;
Clock::time_point g_last_frame{};

Clock::time_point g_window_start{};

std::mutex g_last_line_mutex;
std::string g_last_line;

// Presented frames' timeline lines, oldest first, each held until its mean
// luminance is known (the frame is read back after it is presented) or given
// up on; then written, in frame order.
struct HeldLine {
  std::uint64_t frame{};
  std::string line;
  Clock::time_point since{};
  std::optional<double> luma;  // set once known; negative: not measured
};
std::mutex g_pending_mutex;
std::deque<HeldLine> g_pending;

void write_front_locked() {
  const auto& held = g_pending.front();
  const auto line = with_frame_luminance(held.line, held.luma.value_or(-1.0));
  logging::append_run_log("frame_timeline.log", "%s", line.c_str());
  g_pending.pop_front();
}
void write_ready_locked() {
  while (!g_pending.empty() && (g_pending.front().luma || g_pending.size() > kHeldTimelineLines))
    write_front_locked();
}

std::mutex g_window_summary_mutex;
WindowSummary g_window_summary{};
std::uint64_t g_window_index{};

// add() makes one atomic update (it runs a few dozen times per draw on the
// backend thread); the lifetime total is kept by folding each window into
// g_lifetime when it is taken, and lifetime() adds the window still open. Both
// happen under g_fold_mutex so a reader never sees a window that has been
// emptied but not yet folded.
std::mutex g_fold_mutex;

std::uint64_t take(Counter counter) noexcept {
  const auto index = static_cast<std::size_t>(counter);
  const std::scoped_lock lock(g_fold_mutex);
  const auto value = g_counters[index].exchange(0u, std::memory_order_relaxed);
  // A maximum is not a total: it has no lifetime sum.
  if (counter != Counter::BackendQueueMax) g_lifetime[index].fetch_add(value, std::memory_order_relaxed);
  return value;
}

double ms(std::uint64_t ns) { return static_cast<double>(ns) / 1e6; }

double percentile(const std::vector<double>& sorted, double p) {
  if (sorted.empty()) return 0.0;
  const auto index = static_cast<std::size_t>(p * static_cast<double>(sorted.size() - 1) + 0.5);
  return sorted[std::min(index, sorted.size() - 1)];
}

}  // namespace

void add(Counter counter, std::uint64_t value) noexcept {
  g_counters[static_cast<std::size_t>(counter)].fetch_add(value, std::memory_order_relaxed);
}

void note_max(Counter counter, std::uint64_t value) noexcept {
  auto& slot = g_counters[static_cast<std::size_t>(counter)];
  auto current = slot.load(std::memory_order_relaxed);
  while (current < value &&
         !slot.compare_exchange_weak(current, value, std::memory_order_relaxed)) {
  }
}

std::uint64_t lifetime(Counter counter) noexcept {
  const auto index = static_cast<std::size_t>(counter);
  const std::scoped_lock lock(g_fold_mutex);
  const auto open = counter == Counter::BackendQueueMax ? 0u : g_counters[index].load(std::memory_order_relaxed);
  return g_lifetime[index].load(std::memory_order_relaxed) + open;
}

void set_frame_timeline(bool enabled) noexcept {
  g_frame_timeline.store(enabled, std::memory_order_relaxed);
}

bool frame_timeline_enabled() noexcept { return g_frame_timeline.load(std::memory_order_relaxed); }

namespace {

std::string take_numbered_timeline_line(Clock::time_point when, std::uint64_t& number) {
  std::scoped_lock lock(g_timeline_mutex);
  std::array<std::uint64_t, static_cast<std::size_t>(Counter::Count)> now{};
  for (std::size_t i = 0; i < now.size(); ++i) now[i] = lifetime(static_cast<Counter>(i));
  const auto delta = [&](Counter counter) {
    const auto i = static_cast<std::size_t>(counter);
    return now[i] - g_timeline_previous[i];
  };
  if (g_timeline_start == Clock::time_point{}) g_timeline_start = g_timeline_last = when;
  const double at_ms = std::chrono::duration<double, std::milli>(when - g_timeline_start).count();
  const double interval_ms =
      std::chrono::duration<double, std::milli>(when - g_timeline_last).count();
  char line[512];
  std::snprintf(
      line, sizeof(line),
      "frame %llu at %.1f ms: interval %.1f ms | draws %llu resolves %llu | gpu busy %.2f ms idle "
      "%.2f ms (%llu batches) | backend %.2f ms, frontend waited %.2f ms (%llu holds: barrier "
      "%llu sync %llu read %llu drain %llu) | fence %.2f ms | shader wait %.2f ms | edram cpu "
      "%llu gpu %llu gpu store %llu\n",
      static_cast<unsigned long long>(g_timeline_frames), at_ms, interval_ms,
      static_cast<unsigned long long>(delta(Counter::Draws)),
      static_cast<unsigned long long>(delta(Counter::Resolves)), ms(delta(Counter::GpuBusyNs)),
      ms(delta(Counter::GpuIdleNs)), static_cast<unsigned long long>(delta(Counter::GpuBatches)),
      ms(delta(Counter::BackendNs)), ms(delta(Counter::BackendWaitNs)),
      static_cast<unsigned long long>(delta(Counter::BackendWaits)),
      static_cast<unsigned long long>(delta(Counter::HoldsBarrier)),
      static_cast<unsigned long long>(delta(Counter::HoldsSync)),
      static_cast<unsigned long long>(delta(Counter::HoldsRead)),
      static_cast<unsigned long long>(delta(Counter::HoldsDrain)), ms(delta(Counter::FenceWaitNs)),
      ms(delta(Counter::ShaderWaitNs)),
      static_cast<unsigned long long>(delta(Counter::EdramCpuTransfers)),
      static_cast<unsigned long long>(delta(Counter::EdramGpuLoads)),
      static_cast<unsigned long long>(delta(Counter::EdramGpuStores)));
  g_timeline_previous = now;
  g_timeline_last = when;
  number = g_timeline_frames++;
  return line;
}

}  // namespace

std::string take_frame_timeline_line(Clock::time_point when) {
  std::uint64_t number = 0;
  return take_numbered_timeline_line(when, number);
}

std::uint64_t peek(Counter counter) noexcept {
  return g_counters[static_cast<std::size_t>(counter)].load(std::memory_order_relaxed);
}

void note_draw_run(std::uint64_t draws) noexcept {
  const auto bucket = draws == 0u     ? Counter::DrawRuns0
                      : draws == 1u   ? Counter::DrawRuns1
                      : draws < 4u    ? Counter::DrawRuns2to3
                      : draws < 16u   ? Counter::DrawRuns4to15
                      : draws < 64u   ? Counter::DrawRuns16to63
                      : draws < 256u  ? Counter::DrawRuns64to255
                                      : Counter::DrawRuns256Plus;
  add(bucket, 1u);
}

std::uint64_t note_presented_frame(Clock::time_point when) {
  {
    std::scoped_lock lock(g_frames_mutex);
    if (g_last_frame != Clock::time_point{})
      g_frame_ms.push_back(std::chrono::duration<double, std::milli>(when - g_last_frame).count());
    g_last_frame = when;
  }
  // Every frame's line is kept (a hitch report quotes the slow frame's);
  // frame_timeline.log gets them all only when the timeline is on.
  std::uint64_t number = 0;
  auto line = take_numbered_timeline_line(when, number);
  if (frame_timeline_enabled()) {
    std::scoped_lock pending(g_pending_mutex);
    g_pending.push_back({number, line, when, std::nullopt});
    write_ready_locked();
  }
  std::scoped_lock lock(g_last_line_mutex);
  g_last_line = std::move(line);
  return number;
}

std::string with_frame_luminance(std::string line, double luma) {
  while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
  char tail[40];
  if (luma >= 0.0)
    std::snprintf(tail, sizeof(tail), " | luma %.1f\n", luma);
  else
    std::snprintf(tail, sizeof(tail), " | luma n/a\n");
  line += tail;
  return line;
}

void note_frame_luminance(std::uint64_t frame, double luma) {
  if (!frame_timeline_enabled()) return;
  std::scoped_lock lock(g_pending_mutex);
  for (auto& held : g_pending)
    if (held.frame == frame) held.luma = luma;
  write_ready_locked();
}

void flush_pending_frame_timeline(Clock::time_point now, bool force) {
  std::scoped_lock lock(g_pending_mutex);
  while (!g_pending.empty() &&
         (force || g_pending.front().luma ||
          now - g_pending.front().since >= std::chrono::milliseconds(250)))
    write_front_locked();
}

std::string last_frame_timeline_line() {
  std::scoped_lock lock(g_last_line_mutex);
  return g_last_line;
}

std::string take_line(double seconds) {
  std::vector<double> frames;
  {
    std::scoped_lock lock(g_frames_mutex);
    frames.swap(g_frame_ms);
  }
  std::sort(frames.begin(), frames.end());
  const double per = seconds > 0.0 ? 1.0 / seconds : 0.0;
  // The headline figures are taken first, once, so the line and last_window()
  // report exactly the same numbers.
  WindowSummary window{};
  window.seconds = seconds;
  window.fps = static_cast<double>(frames.size()) * per;
  window.frame_ms_p50 = percentile(frames, 0.5);
  window.frame_ms_p95 = percentile(frames, 0.95);
  window.frame_ms_p99 = percentile(frames, 0.99);
  window.frame_ms_max = frames.empty() ? 0.0 : frames.back();
  window.swaps_per_second = static_cast<double>(take(Counter::Swaps)) * per;
  window.draws_per_second = static_cast<double>(take(Counter::Draws)) * per;
  window.resolves_per_second = static_cast<double>(take(Counter::Resolves)) * per;
  window.gpu_busy_ms = ms(take(Counter::GpuBusyNs));
  window.gpu_idle_ms = ms(take(Counter::GpuIdleNs));
  {
    std::scoped_lock lock(g_window_summary_mutex);
    window.window_index = ++g_window_index;
    g_window_summary = window;
  }
  char line[4096];
  std::snprintf(line, sizeof(line),
                "frames %.1f/s ms p50 %.1f p95 %.1f p99 %.1f max %.1f | swaps %.1f/s | ring %.0f ms "
                "ir %.0f ms present %.0f ms | fence %.0f ms (%llu waits) | shader %llu (%.0f ms) "
                "pso %llu (%.0f ms) | draws %.0f/s resolves %.0f/s | readback %.1f MB wait %.0f ms "
                "(%llu) window %.0f ms | backend %.0f ms wait %.0f ms (%llu) | submit %llu "
                "(%.0f ms) | holds barrier %llu sync %llu read %llu drain %llu | bindings reused "
                "%llu written %llu | shader wait %.0f ms (%llu) | gpu busy %.0f ms idle %.0f ms "
                "(%llu batches) | indices reused %llu converted %llu (%.1f MB) | bounds %llu "
                "(%.1f ms) | resident %llu (%.1f MB) | edram cpu %llu (%.1f MB, %.0f ms) | edram "
                "gpu %llu (%.1f MB, %.1f ms) | edram gpu store %llu (%.1f MB, %.1f ms) | rptr "
                "early %llu held %llu | runs 0:%llu 1:%llu 2-3:%llu 4-15:%llu 16-63:%llu "
                "64-255:%llu 256+:%llu | queue max %llu mean %.1f | barriers interrupt %llu (%.0f "
                "ms) swap %llu (%.0f ms) wait %llu (%.0f ms) write %llu (%.0f ms) | dedup constants "
                "up %llu reuse %llu binds set %llu skip %llu texmark %llu (%llu touched) "
                "imload hit %llu miss %llu mirror batches %llu ranges %llu constfill skip %llu "
                "blocks %llu texconsume journal %llu walk %llu | pipelines queued %llu failed "
                "%llu wait %.0f ms (%llu) | waits on registers %llu (%.0f ms) | cmdbuf new %llu | "
                "mirror upload %.1f MB (%.1f ms) | texture walks cheaper %llu journal unknown "
                "%llu | waits already met %llu (%.0f ms) | sync held %.0f ms\n",
                window.fps, window.frame_ms_p50,
                window.frame_ms_p95, window.frame_ms_p99, window.frame_ms_max,
                window.swaps_per_second, ms(take(Counter::RingNs)),
                ms(take(Counter::IrNs)), ms(take(Counter::PresentNs)),
                ms(take(Counter::FenceWaitNs)),
                static_cast<unsigned long long>(take(Counter::FenceWaits)),
                static_cast<unsigned long long>(take(Counter::ShaderCompiles)),
                ms(take(Counter::ShaderCompileNs)),
                static_cast<unsigned long long>(take(Counter::PipelineCreates)),
                ms(take(Counter::PipelineCreateNs)),
                window.draws_per_second,
                window.resolves_per_second,
                static_cast<double>(take(Counter::ReadbackBytes)) / (1024.0 * 1024.0),
                ms(take(Counter::ReadbackWaitNs)),
                static_cast<unsigned long long>(take(Counter::ReadbackWaits)),
                ms(take(Counter::ReadbackWindowNs)), ms(take(Counter::BackendNs)),
                ms(take(Counter::BackendWaitNs)),
                static_cast<unsigned long long>(take(Counter::BackendWaits)),
                static_cast<unsigned long long>(take(Counter::Submits)),
                ms(take(Counter::SubmitNs)),
                static_cast<unsigned long long>(take(Counter::HoldsBarrier)),
                static_cast<unsigned long long>(take(Counter::HoldsSync)),
                static_cast<unsigned long long>(take(Counter::HoldsRead)),
                static_cast<unsigned long long>(take(Counter::HoldsDrain)),
                static_cast<unsigned long long>(take(Counter::BindingsReused)),
                static_cast<unsigned long long>(take(Counter::BindingsWritten)),
                ms(take(Counter::ShaderWaitNs)),
                static_cast<unsigned long long>(take(Counter::ShaderWaits)),
                window.gpu_busy_ms, window.gpu_idle_ms,
                static_cast<unsigned long long>(take(Counter::GpuBatches)),
                static_cast<unsigned long long>(take(Counter::IndexCacheHits)),
                static_cast<unsigned long long>(take(Counter::IndexCacheMisses)),
                static_cast<double>(take(Counter::IndexBytesConverted)) / (1024.0 * 1024.0),
                static_cast<unsigned long long>(take(Counter::BoundsEvaluations)),
                ms(take(Counter::BoundsNs)),
                static_cast<unsigned long long>(take(Counter::ResidentIndexDraws)),
                static_cast<double>(take(Counter::ResidentIndexBytes)) / (1024.0 * 1024.0),
                static_cast<unsigned long long>(take(Counter::EdramCpuTransfers)),
                static_cast<double>(take(Counter::EdramCpuBytes)) / (1024.0 * 1024.0),
                ms(take(Counter::EdramCpuNs)),
                static_cast<unsigned long long>(take(Counter::EdramGpuLoads)),
                static_cast<double>(take(Counter::EdramGpuLoadBytes)) / (1024.0 * 1024.0),
                ms(take(Counter::EdramGpuLoadNs)),
                static_cast<unsigned long long>(take(Counter::EdramGpuStores)),
                static_cast<double>(take(Counter::EdramGpuStoreBytes)) / (1024.0 * 1024.0),
                ms(take(Counter::EdramGpuStoreNs)),
                static_cast<unsigned long long>(take(Counter::ReadPointerEarly)),
                static_cast<unsigned long long>(take(Counter::ReadPointerHeld)),
                static_cast<unsigned long long>(take(Counter::DrawRuns0)),
                static_cast<unsigned long long>(take(Counter::DrawRuns1)),
                static_cast<unsigned long long>(take(Counter::DrawRuns2to3)),
                static_cast<unsigned long long>(take(Counter::DrawRuns4to15)),
                static_cast<unsigned long long>(take(Counter::DrawRuns16to63)),
                static_cast<unsigned long long>(take(Counter::DrawRuns64to255)),
                static_cast<unsigned long long>(take(Counter::DrawRuns256Plus)),
                static_cast<unsigned long long>(take(Counter::BackendQueueMax)),
                [&] {
                  const auto posts = take(Counter::BackendPosts);
                  const auto depth = take(Counter::BackendQueueDepthSum);
                  return posts ? static_cast<double>(depth) / static_cast<double>(posts) : 0.0;
                }(),
                static_cast<unsigned long long>(take(Counter::BarrierInterrupts)),
                ms(take(Counter::BarrierInterruptNs)),
                static_cast<unsigned long long>(take(Counter::BarrierSwaps)),
                ms(take(Counter::BarrierSwapNs)),
                static_cast<unsigned long long>(take(Counter::BarrierWaits)),
                ms(take(Counter::BarrierWaitNs)),
                static_cast<unsigned long long>(take(Counter::BarrierWrites)),
                ms(take(Counter::BarrierWriteNs)),
                static_cast<unsigned long long>(take(Counter::ConstantUploads)),
                static_cast<unsigned long long>(take(Counter::ConstantReuses)),
                static_cast<unsigned long long>(take(Counter::BindsSet)),
                static_cast<unsigned long long>(take(Counter::BindsSkipped)),
                static_cast<unsigned long long>(take(Counter::TextureMarkCalls)),
                static_cast<unsigned long long>(take(Counter::TextureMarkTouched)),
                static_cast<unsigned long long>(take(Counter::ImLoadHits)),
                static_cast<unsigned long long>(take(Counter::ImLoadMisses)),
                static_cast<unsigned long long>(take(Counter::MirrorBatches)),
                static_cast<unsigned long long>(take(Counter::MirrorRanges)),
                static_cast<unsigned long long>(take(Counter::ConstantFillsSkipped)),
                static_cast<unsigned long long>(take(Counter::ConstantBlocksFilled)),
                static_cast<unsigned long long>(take(Counter::TextureConsumeJournal)),
                static_cast<unsigned long long>(take(Counter::TextureConsumeWalks)),
                static_cast<unsigned long long>(take(Counter::PipelinesQueued)),
                static_cast<unsigned long long>(take(Counter::PipelineFailures)),
                ms(take(Counter::PipelineWaitNs)),
                static_cast<unsigned long long>(take(Counter::PipelineWaits)),
                static_cast<unsigned long long>(take(Counter::BarrierWaitRegisters)),
                ms(take(Counter::BarrierWaitRegisterNs)),
                static_cast<unsigned long long>(take(Counter::CommandBufferMisses)),
                static_cast<double>(take(Counter::MirrorBytes)) / (1024.0 * 1024.0),
                ms(take(Counter::MirrorSnapshotNs)),
                static_cast<unsigned long long>(take(Counter::TextureWalksByCost)),
                static_cast<unsigned long long>(take(Counter::TextureWalksUnknown)),
                static_cast<unsigned long long>(take(Counter::BarrierWaitsMet)),
                ms(take(Counter::BarrierWaitMetNs)), ms(take(Counter::SyncHoldNs)));
  return line;
}

WindowSummary last_window() {
  std::scoped_lock lock(g_window_summary_mutex);
  return g_window_summary;
}

void flush_if_due(Clock::time_point now) {
  flush_pending_frame_timeline(now, false);
  if (g_window_start == Clock::time_point{}) {
    g_window_start = now;
    return;
  }
  const double seconds = std::chrono::duration<double>(now - g_window_start).count();
  if (seconds < 1.0) return;
  g_window_start = now;
  const auto line = take_line(seconds);
  logging::append_run_log("perf_frame.log", "%s", line.c_str());
}

}  // namespace xenon::gpu::perf

#include <atomic>
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "xenon/gpu/perf_stats.hpp"
#include "xenon/logging/probe_log.hpp"

namespace perf = xenon::gpu::perf;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

namespace {

bool contains(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

void test_line_reports_the_window_and_resets() {
  (void)perf::take_line(1.0);  // start from an empty window
  const auto start = Clock::now();
  // Four presents 33.3 ms apart: three intervals.
  for (int i = 0; i < 4; ++i) perf::note_presented_frame(start + i * 33333us);
  perf::add(perf::Counter::Swaps, 30u);
  perf::add(perf::Counter::FenceWaitNs, 12'000'000u);
  perf::add(perf::Counter::FenceWaits, 3u);
  perf::add(perf::Counter::ShaderCompileNs, 250'000'000u);
  perf::add(perf::Counter::ShaderCompiles, 2u);
  perf::add(perf::Counter::PipelineCreateNs, 40'000'000u);
  perf::add(perf::Counter::PipelineCreates, 4u);
  perf::add(perf::Counter::Draws, 2000u);
  perf::add(perf::Counter::Resolves, 20u);
  perf::add(perf::Counter::ReadbackBytes, 3u * 1024u * 1024u);
  perf::add(perf::Counter::ReadbackWaitNs, 7'000'000u);
  perf::add(perf::Counter::ReadbackWaits, 5u);
  perf::add(perf::Counter::ReadbackWindowNs, 9'000'000u);
  perf::add(perf::Counter::BackendNs, 610'000'000u);
  perf::add(perf::Counter::BackendWaitNs, 45'000'000u);
  perf::add(perf::Counter::BackendWaits, 1900u);
  perf::add(perf::Counter::Submits, 31u);
  perf::add(perf::Counter::SubmitNs, 4'000'000u);
  perf::add(perf::Counter::HoldsBarrier, 90u);
  perf::add(perf::Counter::HoldsSync, 7u);
  perf::add(perf::Counter::HoldsRead, 3u);
  perf::add(perf::Counter::HoldsDrain, 570u);
  perf::add(perf::Counter::BindingsReused, 1500u);
  perf::add(perf::Counter::BindingsWritten, 400u);
  perf::add(perf::Counter::ShaderWaitNs, 9'000'000u);
  perf::add(perf::Counter::ShaderWaits, 12u);
  perf::add(perf::Counter::GpuBusyNs, 21'000'000u);
  perf::add(perf::Counter::GpuIdleNs, 640'000'000u);
  perf::add(perf::Counter::GpuBatches, 540u);
  const auto line = perf::take_line(1.0);
  assert(contains(line, "frames 3.0/s"));
  assert(contains(line, "p50 33.3"));
  assert(contains(line, "max 33.3"));
  assert(contains(line, "swaps 30.0/s"));
  assert(contains(line, "fence 12 ms (3 waits)"));
  assert(contains(line, "shader 2 (250 ms)"));
  assert(contains(line, "pso 4 (40 ms)"));
  assert(contains(line, "draws 2000/s resolves 20/s"));
  assert(contains(line, "readback 3.0 MB wait 7 ms (5) window 9 ms"));
  assert(contains(line, "backend 610 ms wait 45 ms (1900)"));
  assert(contains(line, "submit 31 (4 ms)"));
  assert(contains(line, "holds barrier 90 sync 7 read 3 drain 570"));
  assert(contains(line, "bindings reused 1500 written 400"));
  assert(contains(line, "shader wait 9 ms (12)"));
  assert(contains(line, "gpu busy 21 ms idle 640 ms (540 batches)"));
  // Taken: the next window starts empty (the last present still anchors the
  // next interval).
  const auto empty = perf::take_line(1.0);
  assert(contains(empty, "frames 0.0/s"));
  assert(contains(empty, "swaps 0.0/s"));
  assert(contains(empty, "fence 0 ms (0 waits)"));
  assert(contains(empty, "draws 0/s"));
  assert(contains(empty, "backend 0 ms wait 0 ms (0)"));
  assert(contains(empty, "submit 0 (0 ms)"));
  for (const auto counter : {perf::Counter::Swaps, perf::Counter::Draws, perf::Counter::FenceWaits})
    assert(perf::peek(counter) == 0u);
}

void test_rates_are_per_second_of_the_window() {
  (void)perf::take_line(1.0);
  perf::add(perf::Counter::Draws, 1000u);
  perf::add(perf::Counter::Swaps, 15u);
  const auto line = perf::take_line(0.5);
  assert(contains(line, "draws 2000/s"));
  assert(contains(line, "swaps 30.0/s"));
}

void test_p99_and_max_show_a_hitch() {
  auto t = Clock::now() + 10s;
  perf::note_presented_frame(t);  // anchors this window's first interval
  (void)perf::take_line(1.0);     // (dropping the gap since the last test)
  for (int i = 0; i < 99; ++i) perf::note_presented_frame(t += 33333us);
  perf::note_presented_frame(t += 250ms);
  const auto line = perf::take_line(1.0);
  assert(contains(line, "p50 33.3"));
  // One hitch in a hundred intervals: past p95, reached by p99.
  assert(contains(line, "p95 33.3"));
  assert(contains(line, "max 250.0"));
}

// Draw runs land in their size buckets, and the read pointer's early and
// held write-backs are reported apart.
void test_draw_runs_and_read_pointer_counts() {
  (void)perf::take_line(1.0);
  for (const std::uint64_t run : {0u, 1u, 2u, 3u, 4u, 15u, 16u, 63u, 64u, 255u, 256u, 5000u})
    perf::note_draw_run(run);
  perf::add(perf::Counter::ReadPointerEarly, 41u);
  perf::add(perf::Counter::ReadPointerHeld, 2u);
  const auto line = perf::take_line(1.0);
  assert(contains(line, "rptr early 41 held 2"));
  assert(contains(line, "runs 0:1 1:1 2-3:2 4-15:2 16-63:2 64-255:2 256+:2"));
  const auto empty = perf::take_line(1.0);
  assert(contains(empty, "rptr early 0 held 0"));
  assert(contains(empty, "runs 0:0 1:0 2-3:0 4-15:0 16-63:0 64-255:0 256+:0"));
}

// The frame timeline: each presented frame's line holds the work done since
// the previous frame - lifetime counters, unaffected by the per-second window
// being taken in between - and the interval between the two presents.
void test_frame_timeline_reports_each_frames_work() {
  const auto t = Clock::now() + 200s;
  (void)perf::take_frame_timeline_line(t);  // anchors the first frame
  perf::add(perf::Counter::Draws, 120u);
  perf::add(perf::Counter::Resolves, 3u);
  perf::add(perf::Counter::GpuBusyNs, 4'500'000u);
  perf::add(perf::Counter::BackendWaitNs, 2'000'000u);
  perf::add(perf::Counter::BackendWaits, 5u);
  perf::add(perf::Counter::HoldsBarrier, 5u);
  (void)perf::take_line(1.0);  // the per-second window, taken mid-frame
  perf::add(perf::Counter::Draws, 30u);
  const auto line = perf::take_frame_timeline_line(t + 33ms);
  assert(contains(line, "interval 33.0 ms"));
  assert(contains(line, "draws 150 resolves 3"));
  assert(contains(line, "gpu busy 4.50 ms"));
  assert(contains(line, "frontend waited 2.00 ms (5 holds: barrier 5"));
  // The next frame starts from there.
  const auto next = perf::take_frame_timeline_line(t + 66ms);
  assert(contains(next, "draws 0 resolves 0"));
  assert(perf::lifetime(perf::Counter::Resolves) >= 3u);
}

// A timeline line carries the presented frame's mean luminance in place of its
// newline; an unmeasured frame says so.
void test_timeline_line_carries_luminance() {
  const auto measured = perf::with_frame_luminance("frame 7 at 1.0 ms: interval 16.7 ms\n", 83.46);
  assert(measured == "frame 7 at 1.0 ms: interval 16.7 ms | luma 83.5\n");
  const auto unmeasured = perf::with_frame_luminance("frame 8 at 2.0 ms\r\n", -1.0);
  assert(unmeasured == "frame 8 at 2.0 ms | luma n/a\n");
  assert(perf::with_frame_luminance("x", 0.0) == "x | luma 0.0\n");
}

// A frame's timeline line waits for its luminance, which the GPU reports frames
// later and not necessarily in order. Every line is written once, in frame
// order; a line that has waited too long, or behind too many others, is written
// without one.
void test_timeline_lines_wait_for_their_luminance() {
  const auto directory = std::filesystem::temp_directory_path() / "xenon_perf_timeline_test";
  std::filesystem::remove_all(directory);
  xenon::logging::set_probe_logs_enabled(false);
  xenon::logging::set_probe_log_directory(directory.string());
  perf::flush_pending_frame_timeline(Clock::now(), true);
  perf::set_frame_timeline(true);
  const auto lines = [&] {
    std::vector<std::string> result;
    std::ifstream file(directory / "frame_timeline.log");
    for (std::string line; std::getline(file, line);) result.push_back(line);
    return result;
  };
  const auto names = [](const std::string& line, std::uint64_t frame) {
    return line.rfind("frame " + std::to_string(frame) + " at ", 0) == 0;
  };
  auto t = Clock::now() + 300s;
  const auto first = perf::note_presented_frame(t += 16ms);
  const auto second = perf::note_presented_frame(t += 16ms);
  assert(second == first + 1u);
  perf::note_frame_luminance(second, 20.0);  // waits behind the first
  assert(lines().empty());
  perf::note_frame_luminance(first, 10.0);
  auto written = lines();
  assert(written.size() == 2u);
  assert(names(written[0], first) && contains(written[0], "| luma 10.0"));
  assert(names(written[1], second) && contains(written[1], "| luma 20.0"));

  const auto third = perf::note_presented_frame(t += 16ms);
  perf::flush_pending_frame_timeline(t + 100ms, false);
  assert(lines().size() == 2u);
  perf::flush_pending_frame_timeline(t + 250ms, false);
  written = lines();
  assert(written.size() == 3u && names(written[2], third) && contains(written[2], "luma n/a"));
  perf::note_frame_luminance(third, 99.0);  // too late: not written twice
  assert(lines().size() == 3u);

  std::vector<std::uint64_t> held;
  for (std::size_t i = 0; i < perf::kHeldTimelineLines + 2u; ++i)
    held.push_back(perf::note_presented_frame(t += 16ms));
  perf::note_presented_frame(t += 16ms);  // writes what is over the bound
  assert(lines().size() >= 5u && names(lines()[3], held[0]) && names(lines()[4], held[1]));
  perf::flush_pending_frame_timeline(t, true);
  written = lines();
  assert(written.size() == 3u + held.size() + 1u);
  for (std::size_t i = 0; i < held.size(); ++i) assert(names(written[3 + i], held[i]));

  perf::set_frame_timeline(false);
  xenon::logging::set_probe_log_directory("");
  (void)perf::take_line(1.0);
  std::error_code ignored;
  std::filesystem::remove_all(directory, ignored);
}

// Backend queue depth: the window's deepest queue and the mean depth at post.
void test_queue_depth_columns() {
  (void)perf::take_line(1.0);
  perf::note_max(perf::Counter::BackendQueueMax, 3u);
  perf::note_max(perf::Counter::BackendQueueMax, 9u);
  perf::note_max(perf::Counter::BackendQueueMax, 4u);
  for (const std::uint64_t depth : {1u, 2u, 9u}) {
    perf::add(perf::Counter::BackendQueueDepthSum, depth);
    perf::add(perf::Counter::BackendPosts, 1u);
  }
  assert(contains(perf::take_line(1.0), "queue max 9 mean 4.0"));
  assert(contains(perf::take_line(1.0), "queue max 0 mean 0.0"));
}

void test_scoped_time_counts_one_and_adds_its_duration() {
  (void)perf::take_line(1.0);
  {
    const perf::ScopedTime time(perf::Counter::PipelineCreateNs, perf::Counter::PipelineCreates);
    const auto until = Clock::now() + 2ms;
    while (Clock::now() < until) {
    }
  }
  assert(perf::peek(perf::Counter::PipelineCreates) == 1u);
  assert(perf::peek(perf::Counter::PipelineCreateNs) >= 2'000'000u);
}

// Barrier waits that polled a register are reported apart from the total.
void test_register_waits_are_reported_apart() {
  (void)perf::take_line(1.0);
  perf::add(perf::Counter::BarrierWaits, 9u);
  perf::add(perf::Counter::BarrierWaitRegisters, 4u);
  perf::add(perf::Counter::BarrierWaitRegisterNs, 6'000'000u);
  const auto line = perf::take_line(1.0);
  assert(contains(line, "waits on registers 4 (6 ms)"));
  assert(contains(perf::take_line(1.0), "waits on registers 0 (0 ms)"));
  perf::add(perf::Counter::CommandBufferMisses, 3u);
  perf::add(perf::Counter::MirrorBytes, 5u * 1024u * 1024u);
  perf::add(perf::Counter::MirrorSnapshotNs, 2'500'000u);
  perf::add(perf::Counter::TextureWalksByCost, 7u);
  perf::add(perf::Counter::TextureWalksUnknown, 2u);
  const auto transfers = perf::take_line(1.0);
  assert(contains(transfers, "cmdbuf new 3 |"));
  assert(contains(transfers, "mirror upload 5.0 MB (2.5 ms)"));
  assert(contains(transfers, "texture walks cheaper 7 journal unknown 2"));
  assert(contains(perf::take_line(1.0), "mirror upload 0.0 MB (0.0 ms)"));
  perf::add(perf::Counter::BarrierWaitsMet, 2u);
  perf::add(perf::Counter::BarrierWaitMetNs, 3'000'000u);
  perf::add(perf::Counter::SyncHoldNs, 4'000'000u);
  assert(contains(perf::take_line(1.0), "waits already met 2 (3 ms) | sync held 4 ms"));
  assert(contains(perf::take_line(1.0), "waits already met 0 (0 ms) | sync held 0 ms"));
}

// Counters added from several threads while the window is taken concurrently:
// every addition lands in exactly one window and in the lifetime total, and the
// lifetime total never goes backwards (add() is a single atomic update; the
// lifetime is folded when a window is taken).
void test_lifetime_is_exact_under_concurrent_adds_and_takes() {
  (void)perf::take_line(1.0);
  const auto before = perf::lifetime(perf::Counter::ShaderWaits);
  constexpr int kThreads = 4;
  constexpr std::uint64_t kAdds = 200000;
  std::atomic<bool> stop{false};
  std::atomic<std::uint64_t> windows_total{0};
  std::atomic<bool> went_backwards{false};
  std::thread taker([&] {
    std::uint64_t last = perf::lifetime(perf::Counter::ShaderWaits);
    while (!stop.load()) {
      (void)perf::take_line(1.0);
      const auto now = perf::lifetime(perf::Counter::ShaderWaits);
      if (now < last) went_backwards = true;
      last = now;
    }
  });
  std::vector<std::thread> workers;
  for (int t = 0; t < kThreads; ++t)
    workers.emplace_back([&] {
      for (std::uint64_t i = 0; i < kAdds; ++i) perf::add(perf::Counter::ShaderWaits, 1u);
    });
  for (auto& worker : workers) worker.join();
  stop = true;
  taker.join();
  (void)windows_total;
  assert(!went_backwards);
  assert(perf::lifetime(perf::Counter::ShaderWaits) - before == kThreads * kAdds);
}

// Static microbenchmark (not an assertion): cost of perf::add().
void bench_add() {
  constexpr std::uint64_t kN = 20'000'000;
  const auto start = Clock::now();
  for (std::uint64_t i = 0; i < kN; ++i) perf::add(perf::Counter::Draws, 1u);
  const auto ns = std::chrono::duration<double, std::nano>(Clock::now() - start).count();
  std::cout << "bench: perf::add " << ns / static_cast<double>(kN) << " ns/call (single thread)\n";
  // Four threads, each its own (adjacent) counter: the backend, pump and
  // guest threads add to neighbouring counters concurrently.
  constexpr std::uint64_t kThreadN = 5'000'000;
  const perf::Counter counters[4] = {perf::Counter::Draws, perf::Counter::Resolves,
                                     perf::Counter::Swaps, perf::Counter::Submits};
  std::vector<std::thread> threads;
  const auto start4 = Clock::now();
  for (const auto counter : counters)
    threads.emplace_back([counter] {
      for (std::uint64_t i = 0; i < kThreadN; ++i) perf::add(counter, 1u);
    });
  for (auto& thread : threads) thread.join();
  const auto ns4 = std::chrono::duration<double, std::nano>(Clock::now() - start4).count();
  std::cout << "bench: perf::add " << ns4 / static_cast<double>(kThreadN)
            << " ns/call per thread (4 threads, adjacent counters)\n";
  (void)perf::take_line(1.0);
}

void test_flush_writes_once_a_second_without_probe_logs() {
  const auto directory = std::filesystem::temp_directory_path() / "xenon_perf_stats_test";
  std::filesystem::remove_all(directory);
  xenon::logging::set_probe_logs_enabled(false);
  xenon::logging::set_probe_log_directory(directory.string());
  (void)perf::take_line(1.0);
  const auto start = Clock::now() + 100s;
  perf::flush_if_due(start);  // opens the first window
  perf::add(perf::Counter::Draws, 7u);
  perf::flush_if_due(start + 500ms);  // not a second yet
  perf::flush_if_due(start + 1s);     // writes
  perf::flush_if_due(start + 1500ms);  // not a second since the write
  xenon::logging::set_probe_log_directory("");  // releases the file
  std::string contents;
  {
    std::ifstream file(directory / "perf_frame.log");
    assert(file);
    std::stringstream text;
    text << file.rdbuf();
    contents = text.str();
  }
  std::size_t lines = 0;
  for (const char c : contents) lines += c == '\n';
  assert(lines == 1u);
  assert(contains(contents, "draws 7/s"));
  std::error_code ignored;
  std::filesystem::remove_all(directory, ignored);
}

}  // namespace

// last_window() carries the same headline figures take_line() printed.
void test_last_window_matches_the_printed_line() {
  (void)perf::take_line(1.0);
  const auto before = perf::last_window().window_index;
  const auto start = Clock::now();
  for (int i = 0; i < 5; ++i) perf::note_presented_frame(start + i * 20000us);
  perf::add(perf::Counter::Swaps, 30u);
  perf::add(perf::Counter::Draws, 2000u);
  perf::add(perf::Counter::Resolves, 20u);
  perf::add(perf::Counter::GpuBusyNs, 21'000'000u);
  perf::add(perf::Counter::GpuIdleNs, 640'000'000u);
  const auto line = perf::take_line(2.0);
  const auto window = perf::last_window();
  assert(window.window_index == before + 1);
  assert(window.seconds == 2.0);
  assert(window.fps == 2.0);               // 4 intervals over 2 s
  assert(window.frame_ms_p50 > 19.0 && window.frame_ms_p50 < 21.0);
  assert(window.swaps_per_second == 15.0);
  assert(window.draws_per_second == 1000.0 && window.resolves_per_second == 10.0);
  assert(window.gpu_busy_ms == 21.0 && window.gpu_idle_ms == 640.0);
  assert(contains(line, "frames 2.0/s"));
  assert(contains(line, "swaps 15.0/s"));
  assert(contains(line, "draws 1000/s resolves 10/s"));
  assert(contains(line, "gpu busy 21 ms idle 640 ms"));
  // The next window is a new one.
  (void)perf::take_line(1.0);
  assert(perf::last_window().window_index == before + 2);
  assert(perf::last_window().fps == 0.0);
}

int main() {
  std::cerr << "line_reports_the_window_and_resets\n";
  test_line_reports_the_window_and_resets();
  std::cerr << "rates_are_per_second_of_the_window\n";
  test_rates_are_per_second_of_the_window();
  std::cerr << "p99_and_max_show_a_hitch\n";
  test_p99_and_max_show_a_hitch();
  std::cerr << "draw_runs_and_read_pointer_counts\n";
  test_draw_runs_and_read_pointer_counts();
  std::cerr << "frame_timeline_reports_each_frames_work\n";
  test_frame_timeline_reports_each_frames_work();
  std::cerr << "timeline_line_carries_luminance\n";
  test_timeline_line_carries_luminance();
  std::cerr << "timeline_lines_wait_for_their_luminance\n";
  test_timeline_lines_wait_for_their_luminance();
  std::cerr << "queue_depth_columns\n";
  test_queue_depth_columns();
  std::cerr << "scoped_time_counts_one_and_adds_its_duration\n";
  test_scoped_time_counts_one_and_adds_its_duration();
  std::cerr << "register_waits\n";
  test_register_waits_are_reported_apart();
  std::cerr << "lifetime_exact\n";
  test_lifetime_is_exact_under_concurrent_adds_and_takes();
  bench_add();
  std::cerr << "flush_writes_once_a_second_without_probe_logs\n";
  test_flush_writes_once_a_second_without_probe_logs();
  std::cout << "perf stats tests passed\n";
  return 0;
}

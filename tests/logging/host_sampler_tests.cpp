// HostSampler: a busy thread is sampled as running, a blocked one as waiting,
// and each sampled thread keeps its name; addresses resolve to a symbol or a
// module offset, never a bare number for code in this executable.

#include "xenon/logging/host_sampler.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <pthread.h>
#endif

namespace {

std::atomic<bool> g_stop{false};
std::atomic<std::uint64_t> g_sink{0};

#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
void sampler_test_busy_loop() {
  std::uint64_t value = 1;
  while (!g_stop.load(std::memory_order_relaxed)) {
    for (int i = 0; i < 1000; ++i) value = value * 6364136223846793005ull + 1442695040888963407ull;
    g_sink.store(value, std::memory_order_relaxed);
  }
}

const xenon::logging::HostThreadProfile* find(
    const std::vector<xenon::logging::HostThreadProfile>& profiles, const std::string& name) {
  for (const auto& profile : profiles)
    if (profile.name == name) return &profile;
  return nullptr;
}

// The caller histogram with synthetic stacks: no sampling, exact numbers.
void caller_histogram_tests() {
  using xenon::logging::CallerHistogram;
  using xenon::logging::HostSampler;
  // Addresses: 0x100 the hot spin (a guest function), 0x200/0x201 call sites
  // in one host helper, 0x300 a guest caller A, 0x400 a guest caller B.
  CallerHistogram histogram;
  const std::uintptr_t via_helper_a[] = {0x100, 0x200, 0x300};
  const std::uintptr_t via_helper_b[] = {0x100, 0x201, 0x300};   // same helper, other call site
  const std::uintptr_t direct_b[] = {0x100, 0x400};
  const std::uintptr_t leaf_only[] = {0x100};
  const std::uintptr_t other_pc[] = {0x999, 0x300};
  for (int i = 0; i < 5; ++i) histogram.add(via_helper_a, 3);
  for (int i = 0; i < 3; ++i) histogram.add(via_helper_b, 3);
  for (int i = 0; i < 2; ++i) histogram.add(direct_b, 2);
  histogram.add(leaf_only, 1);
  histogram.add(other_pc, 2);
  assert(histogram.total(0x100) == 11u);
  assert(histogram.total(0x999) == 1u);
  assert(histogram.total(0x12345) == 0u);

  const auto name_of = [](std::uintptr_t address) -> std::string {
    if (address == 0x200 || address == 0x201) return "helper";
    if (address == 0x300) return "guest A";
    if (address == 0x400) return "guest B";
    return "other";
  };
  const auto guest_name_of = [](std::uintptr_t address) -> std::optional<std::string> {
    if (address == 0x100) return "guest SPIN";
    if (address == 0x300) return "guest A";
    if (address == 0x400) return "guest B";
    return std::nullopt;
  };
  const auto result = histogram.resolve(0x100, name_of, guest_name_of);
  assert(result.total == 11u);
  // Immediate parents: the helper (two call sites, one name) took 8 of 11, B 2,
  // and the leaf-only sample has no parent.
  assert(result.parents.size() == 3u);
  assert(result.parents[0].symbol == "helper" && result.parents[0].count == 8u);
  assert(result.parents[1].symbol == "guest B" && result.parents[1].count == 2u);
  assert(result.parents[2].symbol == "(none)" && result.parents[2].count == 1u);
  // Guest callers: walking past the non-guest helper reaches A for 8 samples.
  assert(result.guest_callers.size() == 3u);
  assert(result.guest_callers[0].symbol == "guest A" && result.guest_callers[0].count == 8u);
  assert(result.guest_callers[1].symbol == "guest B" && result.guest_callers[1].count == 2u);
  assert(result.guest_callers[2].symbol == "(none)" && result.guest_callers[2].count == 1u);
  // Without a guest symbolizer every guest caller is "(none)".
  const auto unnamed = histogram.resolve(0x100, name_of, {});
  assert(unnamed.guest_callers.size() == 1u && unnamed.guest_callers[0].symbol == "(none)");

  // Bounded: past the per-PC chain limit the samples still count in the total
  // but are listed as not recorded.
  CallerHistogram flood;
  for (std::uintptr_t i = 1; i <= CallerHistogram::kMaxChainsPerPc + 50u; ++i) {
    const std::uintptr_t stack[] = {0x100, 0x10000 + i};
    flood.add(stack, 2);
  }
  const auto bounded = flood.resolve(0x100, name_of, guest_name_of);
  assert(bounded.total == CallerHistogram::kMaxChainsPerPc + 50u);
  assert(bounded.parents.back().symbol == "(not recorded)" ||
         bounded.parents.front().symbol == "(not recorded)" ||
         [&] {
           for (const auto& entry : bounded.parents)
             if (entry.symbol == "(not recorded)") return entry.count == 50u;
           return false;
         }());

  // The code symbolizer decides what is guest code.
  xenon::logging::set_code_symbolizer([](std::uintptr_t address) -> std::optional<std::string> {
    if (address == 0x500) return "guest 82000000";
    return std::nullopt;
  });
  assert(HostSampler::symbolize_guest(0x500) == std::optional<std::string>("guest 82000000"));
  assert(!HostSampler::symbolize_guest(0x501));
  xenon::logging::set_code_symbolizer({});
  assert(!HostSampler::symbolize_guest(0x500));

  // Regression: module code that belongs to no guest function is named, but is
  // not a guest caller. The 23 Nov AC6 profile listed it as the caller of the
  // main thread's hot guest function, hiding the guest function above it.
  const CallerHistogram::Result through_helper = [] {
    const auto names = [](std::uintptr_t address) -> std::optional<std::string> {
      if (address == 0x100) return "guest 82000100";
      if (address == 0x200) return "game module code outside any guest function";
      if (address == 0x300) return "guest 82000300";
      return std::nullopt;
    };
    const auto guests = [names](std::uintptr_t address) -> std::optional<std::string> {
      if (address == 0x200) return std::nullopt;
      return names(address);
    };
    xenon::logging::set_code_symbolizer(names, guests);
    CallerHistogram histogram;
    const std::uintptr_t stack[] = {0x100, 0x200, 0x300};
    histogram.add(stack, 3);
    return histogram.resolve(
        0x100, [](std::uintptr_t address) { return HostSampler::symbolize(address); },
        [](std::uintptr_t address) { return HostSampler::symbolize_guest(address); });
  }();
  xenon::logging::set_code_symbolizer({});
  assert(through_helper.parents.size() == 1 &&
         through_helper.parents[0].symbol == "game module code outside any guest function");
  assert(through_helper.guest_callers.size() == 1 &&
         through_helper.guest_callers[0].symbol == "guest 82000300");
}

}  // namespace

int main() {
  using xenon::logging::HostSampler;
  caller_histogram_tests();
  if (!HostSampler::supported()) {
    std::puts("host sampler unsupported on this host: skipped");
    return 0;
  }

  // The environment switch.
  assert(!xenon::logging::host_sampler_options_from_environment() ||
         std::getenv("XENON_HOST_PROFILE") != nullptr);

  std::mutex mutex;
  std::condition_variable wake;
  bool released = false;
  std::thread busy([] {
    xenon::logging::set_current_thread_name("sampler-busy");
    sampler_test_busy_loop();
  });
  std::thread blocked([&] {
    xenon::logging::set_current_thread_name("sampler-blocked");
    std::unique_lock lock(mutex);
    wake.wait(lock, [&] { return released; });
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(50));

  HostSampler sampler;
  xenon::logging::HostSamplerOptions options{};
  options.interval = std::chrono::microseconds(1000);
  options.min_thread_samples = 1;
  assert(sampler.start(options));
  assert(!sampler.start(options));  // already running
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  // A report while sampling continues (the periodic snapshot a killed run
  // keeps) already names the busy thread, and sampling goes on after it.
  {
    const auto partial = sampler.report();
    assert(partial.find("\"sampler-busy\"") != std::string::npos);
    const auto before = sampler.samples();
    assert(sampler.running());
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    assert(sampler.samples() > before + 20u);
  }
  sampler.stop();
  assert(!sampler.running());
  assert(sampler.samples() > 50u);

  g_stop = true;
  {
    std::scoped_lock lock(mutex);
    released = true;
  }
  wake.notify_all();
  busy.join();
  blocked.join();

  const auto profiles = sampler.profiles();
  const auto* busy_profile = find(profiles, "sampler-busy");
  const auto* blocked_profile = find(profiles, "sampler-blocked");
  assert(busy_profile && blocked_profile);
  assert(busy_profile->samples > 50u && blocked_profile->samples > 50u);
  const double busy_running =
      double(busy_profile->running_samples) / double(busy_profile->samples);
  const double blocked_running =
      double(blocked_profile->running_samples) / double(blocked_profile->samples);
  std::printf("busy ran in %.0f%% of samples, blocked in %.0f%%\n", busy_running * 100.0,
              blocked_running * 100.0);
  assert(busy_running > 0.3);
  assert(blocked_running < 0.2);
  assert(busy_profile->cpu_ns > 100'000'000u);  // at least 0.1 s of the 0.6 s
  assert(!busy_profile->functions.empty());
  // The busy thread's heaviest function is its loop, by name where symbols
  // exist, and in this executable either way.
  const auto top = busy_profile->functions.front().symbol;
  std::printf("busy thread's top function: %s\n", top.c_str());
  assert(top.rfind("0x", 0) != 0);

  const auto self = HostSampler::symbolize(reinterpret_cast<std::uintptr_t>(&sampler_test_busy_loop));
  std::printf("symbolized: %s\n", self.c_str());
  assert(!self.empty() && self.rfind("0x", 0) != 0);

  // The hottest function carries its caller histogram (Windows x64 walks
  // the stack, so the parent is a real frame; elsewhere only the PC is kept
  // and the caller reads "(none)"), and the report lists it.
  const auto& top_entry = busy_profile->functions.front();
  assert(!top_entry.callers.empty() && !top_entry.guest_callers.empty());
  std::uint64_t caller_samples = 0;
  for (const auto& caller : top_entry.callers) caller_samples += caller.count;
  assert(caller_samples == top_entry.self);

  const auto report = sampler.report();
  assert(report.find("called from:") != std::string::npos);
  assert(report.find("guest caller:") != std::string::npos);
  assert(report.find("\"sampler-busy\"") != std::string::npos);
  assert(report.find("host profile: interval 1000 us") == 0);
  std::puts("host sampler tests passed");
  return 0;
}

#include <algorithm>
#include <array>
#include <cassert>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <thread>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "xenon/audio/system.hpp"
#include "xenon/logging/logger.hpp"
#include "xenon/memory/types.hpp"

using namespace xenon;
using namespace xenon::audio;

namespace {

class FakeBackend final : public AudioBackend {
 public:
  bool open(const AudioBackendConfig& config, HostRenderCallback callback,
            std::string*) override {
    config_ = config;
    callback_ = std::move(callback);
    open_ = true;
    return true;
  }
  void close() noexcept override { open_ = false; }
  bool is_open() const noexcept override { return open_; }
  void pump(std::span<float> samples) { callback_(samples); }
  AudioBackendConfig config_{};
  HostRenderCallback callback_{};
  bool open_{};
};

void write_be_float(memory::AddressSpace& memory, cpu::GuestAddress address,
                    float value) {
  memory.write32_be(address, std::bit_cast<std::uint32_t>(value));
}

}  // namespace

int main() {
  memory::AddressSpace memory(memory::GuestTranslationMode::Compact);
  assert(memory.initialize());
  auto backend = std::make_unique<FakeBackend>();
  auto* fake = backend.get();
  AudioSystem audio(memory, std::move(backend));
  std::string error;
  assert(audio.initialize(&error));
  assert(fake->is_open());
  assert(fake->config_.sample_rate == 48000);
  assert(fake->config_.channels == 2);

  // Render callbacks are credit/semaphore driven, not periodic polling. A
  // callback that submits nothing can consume at most the bounded initial
  // credits and must not be called forever every few milliseconds.
  std::atomic<std::uint32_t> callback_count{0};
  audio.set_guest_callback_invoker(
      [&](cpu::GuestAddress callback, cpu::GuestAddress argument) {
        assert(callback == 0x1000u);
        assert(argument != 0);
        callback_count.fetch_add(1);
        return true;
      });
  const auto credit_client = audio.register_render_client(0x1000u, 0xCAFEBABEu);
  assert(credit_client);
  for (int i = 0; i < 100 && callback_count.load() < kMaxQueuedRenderFrames; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  assert(callback_count.load() == kMaxQueuedRenderFrames);
  const auto saturated_callbacks = callback_count.load();
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
  assert(callback_count.load() == saturated_callbacks);
  // The client's counters say why its callbacks stopped: every callback
  // returned and none submitted a frame, so no credit came back.
  {
    std::vector<AudioSystem::RenderClientStats> stats;
    for (int i = 0; i < 500; ++i) {
      stats = audio.render_client_stats();
      if (stats.size() == 1 && stats[0].callbacks_returned == kMaxQueuedRenderFrames) break;
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    assert(stats.size() == 1 && stats[0].handle == *credit_client);
    assert(stats[0].callbacks_issued == kMaxQueuedRenderFrames);
    assert(stats[0].callbacks_returned == kMaxQueuedRenderFrames);
    assert(stats[0].callbacks_failed == 0 && stats[0].frames_submitted == 0);
    assert(stats[0].callback_credits == 0 && stats[0].callbacks_in_flight == 0);
    assert(AudioSystem::describe(stats[0]).find(
               "the guest's callbacks returned without submitting a frame") != std::string::npos);
  }
  assert(audio.unregister_render_client(*credit_client));
  assert(audio.render_client_stats().empty());

  // Unregistering from another thread must not free the wrapped callback
  // argument while a guest callback is still using it. This regresses the
  // callback/unregister lifetime race.
  std::atomic_bool callback_entered{false};
  std::atomic_bool allow_callback_return{false};
  std::atomic_bool unregister_finished{false};
  audio.set_guest_callback_invoker(
      [&](cpu::GuestAddress callback, cpu::GuestAddress argument) {
        assert(callback == 0x2000u);
        assert(memory.read32_be(argument) == 0x13572468u);
        callback_entered.store(true);
        while (!allow_callback_return.load()) {
          std::this_thread::yield();
        }
        // The wrapper must remain valid through the last instruction of the
        // callback even after unregister has begun on another thread.
        assert(memory.read32_be(argument) == 0x13572468u);
        return true;
      });
  const auto lifetime_client =
      audio.register_render_client(0x2000u, 0x13572468u);
  assert(lifetime_client);
  for (int i = 0; i < 100 && !callback_entered.load(); ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  assert(callback_entered.load());
  std::thread unregister_thread([&] {
    assert(audio.unregister_render_client(*lifetime_client));
    unregister_finished.store(true);
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  assert(!unregister_finished.load());
  allow_callback_return.store(true);
  unregister_thread.join();
  assert(unregister_finished.load());

  cpu::GuestAddress frame_address{};
  constexpr std::size_t kInputFloats = kXboxRenderChannels * kRenderFrameSamples;
  assert(memory.allocate(static_cast<std::uint32_t>(kInputFloats * sizeof(float)),
                         16, memory::kReadWrite, false, frame_address));
  for (std::size_t i = 0; i < kRenderFrameSamples; ++i) {
    write_be_float(memory, frame_address + static_cast<std::uint32_t>((0 * kRenderFrameSamples + i) * 4), 1.0f);
    write_be_float(memory, frame_address + static_cast<std::uint32_t>((1 * kRenderFrameSamples + i) * 4), 0.5f);
    write_be_float(memory, frame_address + static_cast<std::uint32_t>((2 * kRenderFrameSamples + i) * 4), 0.25f);
    write_be_float(memory, frame_address + static_cast<std::uint32_t>((3 * kRenderFrameSamples + i) * 4), 1.0f); // LFE ignored
    write_be_float(memory, frame_address + static_cast<std::uint32_t>((4 * kRenderFrameSamples + i) * 4), 0.25f);
    write_be_float(memory, frame_address + static_cast<std::uint32_t>((5 * kRenderFrameSamples + i) * 4), 0.0f);
  }

  const auto client = audio.register_render_client(0, 0);
  assert(client);
  assert(audio.submit_render_frame(*client, frame_address));
  {
    const auto stats = audio.render_client_stats();
    assert(stats.size() == 1 && stats[0].frames_submitted == 1 && stats[0].queued_frames == 1);
  }

  // A suspended client's submission is rejected and counted as such; an
  // unknown handle is counted separately.
  assert(audio.suspend_render_clients(true));
  assert(!audio.submit_render_frame(*client, frame_address));
  {
    const auto stats = audio.render_client_stats();
    assert(stats[0].rejected_suspended == 1 && stats[0].frames_submitted == 1);
    assert(AudioSystem::describe(stats[0]).ends_with("suspended"));
  }
  assert(audio.suspend_render_clients(false));
  const auto unregistered_before = audio.rejected_unregistered_submissions();
  assert(!audio.submit_render_frame(0x41550007u, frame_address));
  assert(audio.rejected_unregistered_submissions() == unregistered_before + 1);

  // Consume one Xbox render frame in two host callbacks to regress the partial
  // frame offset path. The render clock must advance through every callback.
  std::array<float, 128 * 2> first{};
  fake->pump(first);
  assert(audio.render_driver_tic() == 128);
  assert(first[0] > first[1]);
  // The guest's 5.1 frame folds to stereo as Lo/Ro: FR passes at unity with
  // the center at -3 dB (0.5 + 0.25 * 0.7071); the old 0.4-scaled fold gave
  // 0.25 and left AC6's music 8 dB low. L overlaps to 1.35 and is clamped.
  assert(std::abs(first[1] - (0.5f + 0.25f * 0.70710678f)) < 1e-5f);
  assert(first[0] == 1.0f);
  std::array<float, 128 * 2> second{};
  fake->pump(second);
  assert(audio.render_driver_tic() == 256);
  assert(second[0] > second[1]);
  assert(audio.render_client_stats()[0].frames_consumed == 1 &&
         "a frame counts as consumed once all of its samples were mixed");

  // With an active client but no queued frame, silence is consumed and still
  // advances XAudioGetRenderDriverTic while incrementing the underrun counter.
  // The underrun is audible, so it is also written to the run's audio.log.
  const auto underruns = audio.underrun_count();
  const auto audio_log_directory =
      std::filesystem::temp_directory_path() / "xenon_audio_underrun_log";
  std::filesystem::remove_all(audio_log_directory);
  assert(xenon::logging::Logger::instance().set_error_directory(audio_log_directory.string()));
  std::array<float, 64 * 2> silence{};
  fake->pump(silence);
  assert(audio.render_driver_tic() == 320);
  assert(audio.underrun_count() == underruns + 1);
  // The device callback only counts; nothing was logged from it.
  assert(!std::filesystem::exists(audio_log_directory / "audio.log"));
  // The count is reported from another thread (callback_pump) through this.
  assert(audio.report_underruns() == 1u);
  assert(audio.report_underruns() == 0u);
  {
    std::ifstream audio_log(audio_log_directory / "audio.log");
    std::string line;
    assert(std::getline(audio_log, line));
    assert(line.find(" warning: underrun: a render client was active") != std::string::npos);
    assert(!std::getline(audio_log, line));
  }
  xenon::logging::Logger::instance().set_error_directory("");
  std::filesystem::remove_all(audio_log_directory);

  // Generic voices are additive with the render-driver path rather than being
  // disabled whenever a render client exists.
  const auto voice = audio.mixer().create_voice(AudioFormat{48000, 1});
  VoiceBuffer voice_buffer{};
  voice_buffer.samples.assign(64, 0.25f);
  voice_buffer.channels = 1;
  assert(audio.mixer().submit(voice, std::move(voice_buffer)));
  assert(audio.mixer().start(voice));
  std::array<float, 64 * 2> mixed{};
  fake->pump(mixed);
  assert(mixed[0] > 0.0f && mixed[1] > 0.0f);

  assert(audio.unregister_render_client(*client));

  // Steady state: the host consumes each frame while the callback that made
  // it is still running, so the credit and its notify arrive when the pump is
  // not waiting. The pump must issue the next callback at once. It used to
  // wait out a 2 ms timeout after every batch, which held a title needing one
  // callback per 5.33 ms frame to about 105 a second.
  {
    constexpr std::uint32_t kCallbacks = 4000;
    // A shared CI runner can deschedule this process for longer than the whole
    // budget while other test programs run, so one slow pass proves nothing.
    // The old per-batch wait cost at least 1 s on every pass, so the pump
    // keeps its promise only if some pass finishes within budget.
    constexpr int kAttempts = 5;
    std::chrono::steady_clock::duration best = std::chrono::seconds(10);
    for (int attempt = 0; attempt < kAttempts && best >= std::chrono::milliseconds(400);
         ++attempt) {
      std::atomic<std::uint32_t> steady_count{0};
      std::optional<RenderClientHandle> steady_client;
      std::atomic<bool> steady_ready{false};
      audio.set_guest_callback_invoker([&](cpu::GuestAddress, cpu::GuestAddress) {
        while (!steady_ready.load()) std::this_thread::yield();
        if (steady_count.load() < kCallbacks) {
          assert(audio.submit_render_frame(*steady_client, frame_address));
          std::array<float, kRenderFrameSamples * 2> host{};
          fake->pump(host);
          steady_count.fetch_add(1);
        }
        return true;
      });
      const auto start = std::chrono::steady_clock::now();
      steady_client = audio.register_render_client(0x3000u, 0x1u);
      assert(steady_client);
      steady_ready.store(true);
      while (steady_count.load() < kCallbacks &&
             std::chrono::steady_clock::now() - start < std::chrono::seconds(10)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      const auto elapsed = std::chrono::steady_clock::now() - start;
      assert(steady_count.load() == kCallbacks);
      assert(audio.unregister_render_client(*steady_client));
      best = std::min<std::chrono::steady_clock::duration>(best, elapsed);
    }
    // 500 batches of 8: at least 1 s with the old per-batch wait.
    assert(best < std::chrono::milliseconds(400) &&
           "callbacks with credits available must not wait for the pump timeout");
  }
  audio.shutdown();
  assert(memory.release(frame_address));
  std::cout << "Audio system tests passed\n";
  return 0;
}

// GPU pump ring buffer: draining published work, waking the worker, and the
// read pointer the guest sees.

#include "gpu_pump_test_support.hpp"

namespace gpu_pump_tests {

// Driving the ring-buffer state directly (simulating what the other
// workstream's VdInitializeRingBuffer/guest PM4 writes would do) is actually
// observed and drained by the pump thread.
void test_gpu_pump_thread_drains_ring_buffer() {
  GpuPumpHarness harness;
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session));

  auto* memory = harness.session.memory();
  assert(memory != nullptr);

  // A ring of 16 all-zero dwords: each zero dword decodes as a Xenos Type-0
  // packet (top 2 bits 00) writing register 0 with a zero payload dword -
  // completely harmless (no draws, no resource state that matters) but a
  // real, successfully-decoded PM4 stream, not garbage the decoder rejects.
  constexpr std::uint32_t kRingBase = 0x2000u;
  constexpr std::uint32_t kRingCapacityDwords = 16u;
  assert(memory->fill_physical(kRingBase, kRingCapacityDwords * 4u, std::byte{0}));

  auto* kernel_process = harness.session.kernel_process();
  assert(kernel_process != nullptr);
  kernel_process->configure_gpu_ring_buffer(kRingBase, kRingCapacityDwords);
  // VdEnableRingBufferRPtrWriteBack supplies a PHYSICAL address; the pump must
  // publish the read pointer there (regression: it used to treat it as a virtual
  // address, fault on a free page each drain, and never update the guest's copy).
  constexpr std::uint32_t kWritebackPhysical = 0x2400u;
  assert(memory->fill_physical(kWritebackPhysical, 4u, std::byte{0xEE}));
  kernel_process->set_gpu_ring_buffer_rptr_writeback(kWritebackPhysical);
  constexpr std::uint32_t kWriteIndex = 8u;  // 8 dwords available to drain.
  kernel_process->set_gpu_ring_buffer_write_index(kWriteIndex);

  bool drained = false;
  for (int i = 0; i < 400 && !drained; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    drained = kernel_process->gpu_ring_buffer().read_index == kWriteIndex;
  }
  assert(drained &&
         "the GPU pump thread should advance read_index to match write_index "
         "within a bounded timeout");

  std::array<std::byte, 4> written{};
  bool published = false;
  for (int i = 0; i < 200 && !published; ++i) {
    assert(memory->copy_physical_range(kWritebackPhysical, written));
    published = written[3] == static_cast<std::byte>(kWriteIndex) &&
                written[0] == std::byte{0} && written[1] == std::byte{0} &&
                written[2] == std::byte{0};
    if (!published) std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  assert(published && "the read pointer must be written, big-endian, to the physical writeback");

  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed);
}

namespace {

// The ring read pointer is the command processor's fetch position, as on the
// Xenos: once a drain is decoded the guest may reuse its ring words while its
// draws still execute on the backend thread (AC6's Direct3D spun for ring
// space while the read pointer waited for the backend). A drain with a draw
// that reads its data out of command memory - here a DMA index buffer in the
// ring's free space, as Direct3D's DrawIndexedPrimitiveUP can place it -
// holds the read pointer behind the draw, which has not read it yet.
void run_read_pointer_case(bool index_buffer_in_ring) {
  GpuPumpHarness harness;
  auto backend = std::make_unique<BlockingDrawBackend>();
  auto* blocking = backend.get();
  xenon::core::SessionExecutionTestAccess::set_backend(harness.session, std::move(backend));
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session));
  auto* memory = harness.session.memory();
  auto* kernel_process = harness.session.kernel_process();

  constexpr std::uint32_t kRingBase = 0x2000u;
  constexpr std::uint32_t kRingDwords = 64u;
  constexpr std::uint32_t kIndicesAt = kRingBase + 48u * 4u;  // free ring space
  std::vector<std::uint32_t> words;
  // Nine auto-indexed DRAW_INDX_2 draws: past GraphicsSystem::kStreamAfterDraws
  // the drain streams to the backend thread and decoding goes on.
  for (int i = 0; i < 9; ++i) {
    words.push_back(0xC0003600u);
    words.push_back(0x00030084u);
  }
  if (index_buffer_in_ring) {
    // DRAW_INDX: viz token, initiator (3 16-bit DMA indices, triangle list),
    // VGT_DMA_BASE, VGT_DMA_SIZE (3 words, no swap).
    words.insert(words.end(), {0xC0032200u, 0u, 0x00030004u, kIndicesAt, 3u});
  }
  const auto write_word = [&](std::uint32_t address, std::uint32_t word) {
    const std::array<std::byte, 4> bytes{
        static_cast<std::byte>(word >> 24), static_cast<std::byte>(word >> 16),
        static_cast<std::byte>(word >> 8), static_cast<std::byte>(word)};
    assert(memory->write_physical(address, bytes));
  };
  for (std::uint32_t i = 0; i < words.size(); ++i) write_word(kRingBase + i * 4u, words[i]);
  write_word(kIndicesAt, 0x00000001u);
  write_word(kIndicesAt + 4u, 0x00020000u);
  kernel_process->configure_gpu_ring_buffer(kRingBase, kRingDwords);
  constexpr std::uint32_t kWritebackPhysical = 0x2400u;
  assert(memory->fill_physical(kWritebackPhysical, 4u, std::byte{0}));
  kernel_process->set_gpu_ring_buffer_rptr_writeback(kWritebackPhysical);
  const auto guest_read_pointer = [&] {
    std::array<std::byte, 4> bytes{};
    assert(memory->copy_physical_range(kWritebackPhysical, bytes));
    return std::to_integer<std::uint32_t>(bytes[0]) << 24 |
           std::to_integer<std::uint32_t>(bytes[1]) << 16 |
           std::to_integer<std::uint32_t>(bytes[2]) << 8 | std::to_integer<std::uint32_t>(bytes[3]);
  };
  const auto end = static_cast<std::uint32_t>(words.size());
  kernel_process->set_gpu_ring_buffer_write_index(end);

  for (int i = 0; i < 400 && blocking->draws_entered.load() == 0; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  assert(blocking->draws_entered.load() == 1 && "the backend thread reached the first draw");
  // Decoding finishes while the backend is stuck in the first draw.
  for (int i = 0; i < 400 && kernel_process->gpu_ring_buffer().read_index != end; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  assert(kernel_process->gpu_ring_buffer().read_index == end && "the drain was decoded");

  if (!index_buffer_in_ring) {
    for (int i = 0; i < 400 && guest_read_pointer() != end; ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    assert(guest_read_pointer() == end &&
           "the guest's read pointer reaches the decoded commands while their draws execute");
    assert(blocking->draws_entered.load() == 1 && "the first draw is still executing");
    // The guest reuses the ring words; the decoded draws do not change.
    assert(memory->fill_physical(kRingBase, end * 4u, std::byte{0xEE}));
  } else {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    assert(guest_read_pointer() == 0u &&
           "a drain whose draw reads command memory keeps its read pointer behind the draw");
  }

  blocking->release.store(true);
  for (int i = 0; i < 400 && guest_read_pointer() != end; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  assert(guest_read_pointer() == end);
  // Every decoded draw executes (the early read pointer does not wait for them).
  const int draws = index_buffer_in_ring ? 10 : 9;
  for (int i = 0; i < 400 && blocking->draws_entered.load() != draws; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  assert(blocking->draws_entered.load() == draws);
  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed);
}

}  // namespace

void test_read_pointer_returns_once_a_streamed_drain_is_decoded() {
  run_read_pointer_case(/*index_buffer_in_ring=*/false);
}

void test_read_pointer_waits_for_a_draw_reading_command_memory() {
  run_read_pointer_case(/*index_buffer_in_ring=*/true);
}

// The worker drains ring work when it is published, not on a polling tick:
// with no vsync callback and nothing else to do, a write-pointer move is
// drained promptly and counted as a ring-work wake.
void test_published_ring_work_wakes_the_worker() {
  GpuPumpHarness harness;
  assert(xenon::core::SessionExecutionTestAccess::create_guest_process(harness.session));
  auto* memory = harness.session.memory();
  auto* kernel_process = harness.session.kernel_process();
  constexpr std::uint32_t kRingBase = 0x2000u;
  assert(memory->fill_physical(kRingBase, 64u * 4u, std::byte{0}));
  kernel_process->configure_gpu_ring_buffer(kRingBase, 64u);
  for (std::uint32_t write = 4u; write <= 32u; write += 4u) {
    kernel_process->set_gpu_ring_buffer_write_index(write);
    bool drained = false;
    for (int i = 0; i < 2000 && !drained; ++i) {
      std::this_thread::sleep_for(std::chrono::microseconds(100));
      drained = kernel_process->gpu_ring_buffer().read_index == write;
    }
    assert(drained && "published ring work is drained within 200 ms");
  }
  const bool shutdown_completed = run_with_timeout(
      [&] { harness.session.shutdown(); }, std::chrono::milliseconds(5000));
  assert(shutdown_completed);
}

}  // namespace gpu_pump_tests

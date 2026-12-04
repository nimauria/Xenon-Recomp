#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <atomic>
#include <chrono>
#include <future>
#include <thread>
#include <vector>

#include "xenon/audio/xma.hpp"
#include "xenon/memory/types.hpp"

using namespace xenon;
using namespace xenon::audio;

namespace {

constexpr std::size_t kPacketBits = kXmaPacketBytes * 8u;

// A packet header: frame count, first-frame offset (bits after the 32-bit
// header; 0x7FFF = no frame starts here), metadata 0, skip count.
void write_packet_header(std::vector<std::byte>& stream, std::size_t packet,
                         std::uint16_t first_frame_raw, std::uint8_t skip = 0) {
  auto* p = stream.data() + packet * kXmaPacketBytes;
  p[0] = std::byte((1u << 2u) | ((first_frame_raw >> 13u) & 0x3u));
  p[1] = std::byte((first_frame_raw >> 5u) & 0xFFu);
  p[2] = std::byte((first_frame_raw & 0x1Fu) << 3u);
  p[3] = std::byte{skip};
}

void write_bits(std::vector<std::byte>& stream, std::size_t bit, unsigned count,
                std::uint32_t value) {
  for (unsigned i = 0; i < count; ++i) {
    const auto set = (value >> (count - 1u - i)) & 1u;
    const auto at = bit + i;
    const auto mask = std::byte(1u << (7u - (at & 7u)));
    stream[at >> 3u] = set ? (stream[at >> 3u] | mask) : (stream[at >> 3u] & ~mask);
  }
}

// Regression (AC6 audio dropouts, XMA parser error 1 / decode error 8 in
// pairs on the streaming contexts): after an input-buffer swap the context
// read offset is bit 32, which is the tail of a frame begun in the previous
// buffer, not a frame. Decoding must resume at the packet's first frame.
void test_frame_start_skips_a_continuation() {
  std::vector<std::byte> stream(3u * kXmaPacketBytes);
  // Packet 0: 100 bits of continuation, then a 300-bit frame at bit 132.
  write_packet_header(stream, 0, 100);
  write_bits(stream, 32, 15, 0x0003);  // what the tail looks like as a "length"
  write_bits(stream, 132, 15, 300);
  write_bits(stream, 432, 15, 200);  // the next frame in the same packet
  // Packet 1 is continuation only; packet 2's first frame is at bit 32 + 40.
  write_packet_header(stream, 1, 0x7FFF);
  write_packet_header(stream, 2, 40);
  write_bits(stream, 2u * kPacketBits + 72u, 15, 100);

  assert(xma_frame_start_bit(stream, 32) == 132u);
  assert(xma_frame_start_bit(stream, 132) == 132u);
  assert(xma_frame_start_bit(stream, 432) == 432u);  // a later frame in the same packet
  assert(xma_frame_start_bit(stream, kPacketBits) == 2u * kPacketBits + 72u);
  assert(xma_frame_start_bit(stream, kPacketBits + 32u) == 2u * kPacketBits + 72u);
  assert(xma_frame_start_bit(stream, 3u * kPacketBits) == 3u * kPacketBits);

  assert(gather_xma_frame(stream, 32).status == XmaFrameGather::Invalid);
  const auto frame = gather_xma_frame(stream, 132);
  assert(frame.status == XmaFrameGather::Complete && frame.frame_bits == 300u);
  assert(frame.final_packet == 0u && frame.final_source_bit == 432u);
}

// A frame that runs off the end of the current buffer waits for the other
// buffer instead of failing; with the continuation present it is gathered
// across the packet header, following the skip count.
void test_frame_across_buffers() {
  std::vector<std::byte> one(kXmaPacketBytes);
  write_packet_header(one, 0, static_cast<std::uint16_t>(kPacketBits - 32u - 200u));
  const auto start = kPacketBits - 200u;
  write_bits(one, start, 15, 1000);
  write_bits(one, start + 15u, 32, 0x1ABCDEF5u);
  assert(gather_xma_frame(one, start).status == XmaFrameGather::NeedsMoreInput);

  // Continuation in packet 2 (skip 1 jumps over another stream's packet 1).
  std::vector<std::byte> three(3u * kXmaPacketBytes);
  std::copy(one.begin(), one.end(), three.begin());
  write_packet_header(three, 0, static_cast<std::uint16_t>(kPacketBits - 32u - 200u), 1);
  write_packet_header(three, 1, 0);
  write_packet_header(three, 2, 800);
  write_bits(three, kPacketBits + 32u, 32, 0xFFFFFFFFu);  // must not be copied
  write_bits(three, 2u * kPacketBits + 32u, 8, 0xA5);
  const auto frame = gather_xma_frame(three, start);
  assert(frame.status == XmaFrameGather::Complete && frame.frame_bits == 1000u);
  assert(frame.final_packet == 2u && frame.final_source_bit == 2u * kPacketBits + 32u + 800u);
  // Bit 200 of the frame is the first continuation bit: 0xA5 from packet 2.
  std::uint32_t continuation = 0;
  for (unsigned i = 0; i < 8; ++i) {
    const auto at = 200u + i;
    continuation = (continuation << 1u) |
                   ((std::to_integer<unsigned>(frame.packed_bits[at >> 3u]) >> (7u - (at & 7u))) & 1u);
  }
  assert(continuation == 0xA5u);
}

// The 15-bit frame length itself can straddle two packets; it is read across
// the next packet's header, not through it.
void test_frame_length_across_packets() {
  std::vector<std::byte> stream(2u * kXmaPacketBytes);
  write_packet_header(stream, 0, static_cast<std::uint16_t>(kPacketBits - 32u - 6u));
  write_packet_header(stream, 1, 100);
  const std::uint32_t length = 500;  // 15 bits: first 6 in packet 0, last 9 in packet 1
  write_bits(stream, kPacketBits - 6u, 6, length >> 9u);
  write_bits(stream, kPacketBits + 32u, 9, length & 0x1FFu);
  const auto frame = gather_xma_frame(stream, kPacketBits - 6u);
  assert(frame.status == XmaFrameGather::Complete && frame.frame_bits == length);
  assert(frame.final_packet == 1u && frame.final_source_bit == kPacketBits + 32u + 494u);
}

// Regression (AC6 menu music cut out for good at one point, with one XMA
// parser error): a frame's "another frame follows" bit can be set ahead of
// the padding that ends a packet (length 0x7FFF, or 0). Resuming there must
// go on to the stream's next packet, not try to decode the padding.
void test_padding_ends_the_packet() {
  std::vector<std::byte> stream(4u * kXmaPacketBytes);
  write_packet_header(stream, 0, 100, 1);  // this stream's next packet is 2
  write_bits(stream, 132, 15, 300);
  write_bits(stream, 132 + 299, 1, 1);     // "another frame follows"...
  write_bits(stream, 432, 15, 0x7FFF);     // ...but the packet is padding
  write_packet_header(stream, 1, 10);      // another stream's packet
  write_packet_header(stream, 2, 60);
  write_bits(stream, 2u * kPacketBits + 92u, 15, 400);

  const auto frame = gather_xma_frame(stream, 132);
  assert(frame.status == XmaFrameGather::Complete && frame.follows_in_packet);
  assert(frame.final_source_bit == 432u);
  assert(gather_xma_frame(stream, 432).status == XmaFrameGather::Invalid);
  assert(xma_frame_start_bit(stream, 432) == 2u * kPacketBits + 92u);

  // A zero length is padding as well.
  write_bits(stream, 432, 15, 0);
  assert(xma_frame_start_bit(stream, 432) == 2u * kPacketBits + 92u);
  // A real frame there is still a frame.
  write_bits(stream, 432, 15, 120);
  assert(xma_frame_start_bit(stream, 432) == 432u);
}

}  // namespace

// Regression (AC6 cutscene audio sounded robotic): a frame the decoder
// rejects must neither stop the context with error 8 nor drop out of the
// stream's timeline - one stream of a multi-stream voice falling a frame
// behind the others combs against them. It plays as a frame of silence and
// decoding goes on with the next frame.
void test_rejected_frame_plays_as_silence() {
  memory::AddressSpace memory(memory::GuestTranslationMode::Compact);
  assert(memory.initialize());
  XmaDecoder decoder(memory);
  std::string error;
  assert(decoder.initialize(&error));
  const auto context = decoder.allocate_context();
  assert(context != 0);
  cpu::GuestAddress input{}, output{};
  assert(memory.allocate(kXmaPacketBytes, 2048, memory::kReadWrite, false, input));
  assert(memory.allocate(31u * kXmaOutputBlockBytes, 256, memory::kReadWrite, false, output));
  memory.fill_bytes(output, 31u * kXmaOutputBlockBytes, 0xA5u);

  // Three 64-bit frames: a length and then all ones, which no frame of real
  // XMA can hold. The last bit of each says whether another frame follows.
  std::vector<std::byte> packet(kXmaPacketBytes);
  write_packet_header(packet, 0, 0);
  constexpr unsigned kFrames = 3;
  for (unsigned frame = 0; frame < kFrames; ++frame) {
    const auto at = 32u + frame * 64u;
    write_bits(packet, at, 15, 64);
    write_bits(packet, at + 15u, 32, 0xFFFFFFFFu);
    write_bits(packet, at + 47u, 16, 0xFFFFu);
    write_bits(packet, at + 63u, 1, frame + 1u < kFrames ? 1u : 0u);
  }
  memory.write_bytes(input, packet);

  XmaContextInit init{};
  init.input_buffer_0 = input;
  init.input_buffer_0_packet_count = 1;
  init.input_buffer_read_offset = 32;
  init.output_buffer = output;
  init.output_buffer_block_count = 31;
  init.subframe_decode_count = 4;
  init.channel_count = 0;
  init.sample_rate = 3;
  assert(decoder.initialize_context(context, init));
  std::atomic<unsigned> completions{0};
  decoder.set_completion_sink([&](cpu::GuestAddress, bool) {
    completions.fetch_add(1, std::memory_order_release);
  });
  XmaContextData state{};
  assert(decoder.read_context(context, state));
  state.input_buffer_0_valid = true;
  state.output_buffer_valid = true;
  assert(decoder.write_context(context, state, false));
  const auto hw_index =
      (memory.get_physical_address(context) - decoder.context_array_physical()) /
      kXmaContextBytes;
  memory.write32_le(kXmaMmioBase + 0x1940u + (hw_index >> 5u) * 4u, 1u << (hw_index & 31u));
  for (int i = 0; i < 2000 && completions.load(std::memory_order_acquire) == 0; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  assert(completions.load(std::memory_order_acquire) >= 1);
  assert(decoder.block_while_in_use(context));

  const auto stats = decoder.stats();
  assert(stats.decode_errors[8] == kFrames);
  assert(stats.frames_decoded == 0u);
  assert(decoder.read_context(context, state));
  assert(!state.error_set && state.error_status == 0u);
  assert(!state.parser_error_set);
  // Every frame was consumed: the buffer ran out, not the decoder.
  assert(!state.input_buffer_0_valid);
  // The frames that reached the output are silence.
  assert(state.output_buffer_write_offset > 0u);
  std::vector<std::byte> written(state.output_buffer_write_offset * kXmaOutputBlockBytes);
  memory.read_bytes(output, written);
  assert(std::all_of(written.begin(), written.end(),
                     [](std::byte b) { return b == std::byte{}; }));

  assert(decoder.release_context(context));
  decoder.shutdown();
  assert(memory.release(output));
  assert(memory.release(input));
}

// Writes `count` bits at a position in the packets' frame data (the stream
// with the 32-bit packet headers left out), as an encoder lays frames out.
void write_stream_bits(std::vector<std::byte>& packets, std::size_t stream_bit, unsigned count,
                       std::uint32_t value) {
  constexpr std::size_t kDataBits = kPacketBits - 32u;
  for (unsigned i = 0; i < count; ++i) {
    const auto bit = stream_bit + i;
    const auto physical = (bit / kDataBits) * kPacketBits + 32u + bit % kDataBits;
    write_bits(packets, physical, 1, (value >> (count - 1u - i)) & 1u);
  }
}

// Regression (AC6 briefing voice at double speed and choppy, "Garuda team"
// heard as "green", music skipping): the last frame to start in packet 0 runs
// on into packet 1, and five more frames start in packet 1 after the run-on.
// The engine went from that frame to "the packet after the one it ended in",
// packet 2, and dropped packet 1's frames - half of every voice line, whose
// frames run on across each packet. All 22 frames must be decoded.
void test_frames_after_a_run_on_are_decoded() {
  memory::AddressSpace memory(memory::GuestTranslationMode::Compact);
  assert(memory.initialize());
  XmaDecoder decoder(memory);
  std::string error;
  assert(decoder.initialize(&error));
  const auto context = decoder.allocate_context();
  assert(context != 0);
  cpu::GuestAddress input{}, output{};
  assert(memory.allocate(2u * kXmaPacketBytes, 2048, memory::kReadWrite, false, input));
  assert(memory.allocate(31u * kXmaOutputBlockBytes, 256, memory::kReadWrite, false, output));

  // 1000-bit frames from the start of packet 0's data: 17 start in packet 0
  // (16 * 1000 = 16000 of its 16352 data bits), the 17th running 648 bits
  // into packet 1; five more follow in packet 1.
  constexpr unsigned kFrameBits = 1000, kPacket0Frames = 17, kFrames = 22;
  std::vector<std::byte> packets(2u * kXmaPacketBytes);
  write_packet_header(packets, 0, 0);
  write_packet_header(packets, 1, kPacket0Frames * kFrameBits - (kPacketBits - 32u));
  for (unsigned frame = 0; frame < kFrames; ++frame) {
    const std::size_t at = std::size_t(frame) * kFrameBits;
    write_stream_bits(packets, at, 15, kFrameBits);
    for (unsigned bit = 15; bit + 32u <= kFrameBits - 1u; bit += 32u)
      write_stream_bits(packets, at + bit, 32, 0xFFFFFFFFu);
    write_stream_bits(packets, at + kFrameBits - 33u, 32, 0xFFFFFFFFu);
    // "Another frame follows in this packet": not for the last to start in a
    // packet.
    const bool last_in_packet = frame + 1u == kPacket0Frames || frame + 1u == kFrames;
    write_stream_bits(packets, at + kFrameBits - 1u, 1, last_in_packet ? 0u : 1u);
  }
  memory.write_bytes(input, packets);

  XmaContextInit init{};
  init.input_buffer_0 = input;
  init.input_buffer_0_packet_count = 2;
  init.input_buffer_read_offset = 32;
  init.output_buffer = output;
  init.output_buffer_block_count = 31;
  init.subframe_decode_count = 4;
  init.channel_count = 0;
  init.sample_rate = 3;
  assert(decoder.initialize_context(context, init));
  XmaContextData state{};
  assert(decoder.read_context(context, state));
  state.input_buffer_0_valid = true;
  state.output_buffer_valid = true;
  assert(decoder.write_context(context, state, false));

  // Play it through: kick, let the engine fill the ring, read it all, again.
  for (int round = 0; round < 64; ++round) {
    assert(decoder.enable_context(context));
    assert(decoder.block_while_in_use(context));
    assert(decoder.read_context(context, state));
    if (!state.input_buffer_0_valid && !state.input_buffer_1_valid) break;
    state.output_buffer_read_offset = state.output_buffer_write_offset;
    state.output_buffer_valid = true;
    assert(decoder.write_context(context, state, true));
  }
  assert(!state.input_buffer_0_valid);
  // Every frame reached the decoder (these all-ones frames are rejected and
  // play as silence, so each counts once as decode error 8).
  assert(decoder.stats().decode_errors[8] == kFrames);

  assert(decoder.release_context(context));
  decoder.shutdown();
  assert(memory.release(output));
  assert(memory.release(input));
}

// A context with one input packet of `frames` frames (rejected by the
// decoder, which plays them as silence: the frame contents do not matter
// here), ready to kick.
struct LockFixture {
  memory::AddressSpace memory{memory::GuestTranslationMode::Compact};
  XmaDecoder decoder{memory};
  cpu::GuestAddress context{};
  cpu::GuestAddress input{}, output{};
  std::uint32_t hw_index{};

  explicit LockFixture(unsigned frames) {
    assert(memory.initialize());
    std::string error;
    assert(decoder.initialize(&error));
    context = decoder.allocate_context();
    assert(context != 0);
    assert(memory.allocate(kXmaPacketBytes, 2048, memory::kReadWrite, false, input));
    assert(memory.allocate(31u * kXmaOutputBlockBytes, 256, memory::kReadWrite, false, output));
    std::vector<std::byte> packet(kXmaPacketBytes);
    write_packet_header(packet, 0, 0);
    for (unsigned frame = 0; frame < frames; ++frame) {
      const auto at = 32u + frame * 64u;
      write_bits(packet, at, 15, 64);
      write_bits(packet, at + 15u, 32, 0xFFFFFFFFu);
      write_bits(packet, at + 47u, 16, 0xFFFFu);
      write_bits(packet, at + 63u, 1, frame + 1u < frames ? 1u : 0u);
    }
    memory.write_bytes(input, packet);
    XmaContextInit init{};
    init.input_buffer_0 = input;
    init.input_buffer_0_packet_count = 1;
    init.input_buffer_read_offset = 32;
    init.output_buffer = output;
    init.output_buffer_block_count = 31;
    init.subframe_decode_count = 4;
    init.channel_count = 0;
    init.sample_rate = 3;
    assert(decoder.initialize_context(context, init));
    XmaContextData state{};
    assert(decoder.read_context(context, state));
    state.input_buffer_0_valid = true;
    state.output_buffer_valid = true;
    assert(decoder.write_context(context, state, false));
    hw_index = (memory.get_physical_address(context) - decoder.context_array_physical()) /
               kXmaContextBytes;
  }
  ~LockFixture() {
    decoder.set_pass_observer({});
    (void)decoder.release_context(context);
    decoder.shutdown();
    (void)memory.release(output);
    (void)memory.release(input);
  }
  void write_group(std::uint32_t base) {
    memory.write32_le(kXmaMmioBase + base + (hw_index >> 5u) * 4u, 1u << (hw_index & 31u));
  }
  void kick() { write_group(0x1940u); }
  void lock() { write_group(0x1A40u); }
};

// Holds the first decode pass in flight until released.
struct PassGate {
  std::atomic<bool> started{false};
  std::atomic<bool> released{false};
  std::atomic<unsigned> passes{0};
  void attach(XmaDecoder& decoder) {
    decoder.set_pass_observer([this](cpu::GuestAddress) {
      if (passes.fetch_add(1) != 0) return;
      started = true;
      for (int i = 0; i < 5000 && !released; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    });
  }
  void wait_started() {
    for (int i = 0; i < 5000 && !started; ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    assert(started);
  }
};

// Regression (AC6 briefing voice and hangar music choppy and skipping): a
// Lock register write returned at once while a decode pass was running, so
// the title edited the context under it - and the pass, ending, published
// its read offset, buffer and valid flags over the edit. Locking waits for
// the pass, as the hardware's context lock does; the title's edit stands.
void test_lock_waits_for_the_pass_in_flight() {
  LockFixture fixture(3);
  PassGate gate;
  gate.attach(fixture.decoder);
  fixture.kick();
  gate.wait_started();

  constexpr std::uint32_t kTitleReadOffset = 32u + 128u;
  std::atomic<bool> edited{false};
  std::thread title([&] {
    fixture.lock();
    // The title's edit once the lock returns: a new read position and the
    // buffer made valid again.
    XmaContextData state{};
    assert(fixture.decoder.read_context(fixture.context, state));
    state.input_buffer_read_offset = kTitleReadOffset;
    state.input_buffer_0_valid = true;
    assert(fixture.decoder.write_context(fixture.context, state, true));
    edited = true;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  // The pass is still held, so the lock has not returned.
  assert(!edited);
  gate.released = true;
  title.join();
  assert(edited);
  assert(fixture.decoder.block_while_in_use(fixture.context));
  XmaContextData state{};
  assert(fixture.decoder.read_context(fixture.context, state));
  assert(state.input_buffer_read_offset == kTitleReadOffset);
  assert(state.input_buffer_0_valid);
}

// Regression: a kick during a decode pass set the context enabled, and the
// pass, ending with nothing more to do, cleared it again - the kick was
// lost and the stream waited for the next one. A kick waits for the pass
// and then runs another.
void test_kick_during_a_pass_is_not_lost() {
  LockFixture fixture(1);
  PassGate gate;
  gate.attach(fixture.decoder);
  fixture.kick();
  gate.wait_started();
  std::atomic<bool> kicked{false};
  std::thread title([&] {
    fixture.kick();
    kicked = true;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  assert(!kicked);
  gate.released = true;
  title.join();
  // The first pass consumed the only frame and finished; the kick runs a
  // second one.
  for (int i = 0; i < 2000 && gate.passes.load() < 2u; ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  assert(gate.passes.load() >= 2u);
}

// A kick wakes the worker even when it lands while the worker is going to
// sleep. The worker sleeps until a kick, so a lost wake-up would leave the
// kicked context undecoded for good: every kick must get its decode.
void test_kicks_always_wake_the_engine() {
  LockFixture fixture(1);
  for (int round = 0; round < 200; ++round) {
    XmaContextData state{};
    assert(fixture.decoder.read_context(fixture.context, state));
    state.input_buffer_0_valid = true;
    state.input_buffer_read_offset = 32;
    state.output_buffer_valid = true;
    state.output_buffer_read_offset = state.output_buffer_write_offset;
    assert(fixture.decoder.write_context(fixture.context, state, true));
    auto kick = std::async(std::launch::async, [&] {
      fixture.kick();
      assert(fixture.decoder.block_while_in_use(fixture.context));
    });
    // A lost wake-up never decodes (nothing else kicks this context); a
    // decode that is merely late was delayed by the machine. Tell the two
    // apart: report a late decode with its time, fail only one that never
    // comes.
    const auto kicked_at = std::chrono::steady_clock::now();
    if (kick.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
      const bool decoded = kick.wait_for(std::chrono::seconds(120)) == std::future_status::ready;
      std::cerr << "kick round " << round << ": decode took "
                << std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - kicked_at)
                       .count()
                << " ms" << (decoded ? "" : " and never came (lost wake-up)") << std::endl;
      assert(decoded);
    }
    assert(fixture.decoder.read_context(fixture.context, state));
    assert(!state.input_buffer_0_valid);
    // Vary where the next kick lands against the worker going to sleep.
    std::this_thread::sleep_for(std::chrono::microseconds(50 + (round % 13) * 41));
  }
}

// Plays a one-packet stream of six 64-bit frames (rejected by the decoder and
// played as silence, so every frame it consumes counts once as decode error 8)
// to the end of the buffer under the given loop points.
struct LoopRun {
  std::uint64_t frames{};
  unsigned loop_count{};
  bool finished{};
};

constexpr unsigned kLoopFrames = 6;
constexpr std::uint32_t loop_frame_bit(unsigned frame) { return 32u + frame * 64u; }

LoopRun play_loop(std::uint32_t loop_start, std::uint32_t loop_end, std::uint8_t loop_count) {
  LockFixture fixture(kLoopFrames);
  XmaContextData state{};
  assert(fixture.decoder.read_context(fixture.context, state));
  state.loop_start = loop_start;
  state.loop_end = loop_end;
  state.loop_count = loop_count;
  assert(fixture.decoder.write_context(fixture.context, state, false));
  for (int round = 0; round < 64; ++round) {
    assert(fixture.decoder.enable_context(fixture.context));
    assert(fixture.decoder.block_while_in_use(fixture.context));
    assert(fixture.decoder.read_context(fixture.context, state));
    if (!state.input_buffer_0_valid) break;
    state.output_buffer_read_offset = state.output_buffer_write_offset;
    state.output_buffer_valid = true;
    assert(fixture.decoder.write_context(fixture.context, state, true));
  }
  assert(!state.error_set && !state.parser_error_set);
  return {fixture.decoder.stats().decode_errors[8], state.loop_count,
          !state.input_buffer_0_valid};
}

void expect_loop(const char* name, const LoopRun& run, std::uint64_t frames, unsigned loop_count) {
  if (run.finished && run.frames == frames && run.loop_count == loop_count) return;
  std::cerr << "loop case '" << name << "': frames " << run.frames << " (expected " << frames
            << "), loop count left " << run.loop_count << " (expected " << loop_count << "), "
            << (run.finished ? "finished" : "did not finish") << std::endl;
  assert(false);
}

// Loop start before loop end: frames 0-3, back to 1, 1-5.
void test_loop_with_start_before_end() {
  expect_loop("start < end", play_loop(loop_frame_bit(1), loop_frame_bit(3), 1), 9u, 0u);
}

// Equal loop points, and the all-zero loop registers of an unlooped stream, do
// not loop. (The references disagree about these, so the behaviour is held.)
void test_equal_and_zero_loop_points_do_not_loop() {
  expect_loop("start == end", play_loop(loop_frame_bit(2), loop_frame_bit(2), 1), kLoopFrames, 1u);
  expect_loop("start == end == 0", play_loop(0u, 0u, 1), kLoopFrames, 1u);
}

// Regression (music loop points in streamed buffers): a loop start after the
// loop end is a jump forward, taken when the loop end frame is played. It was
// treated as no loop. Frames 0 and 1, forward to 3, 3-5; frames after the
// target are past the loop end bit but do not jump again.
void test_loop_with_start_after_end() {
  expect_loop("start > end", play_loop(loop_frame_bit(3), loop_frame_bit(1), 2), 5u, 1u);
  expect_loop("start > end, infinite", play_loop(loop_frame_bit(3), loop_frame_bit(1), 255), 5u,
              255u);
  expect_loop("start > end, count 0", play_loop(loop_frame_bit(3), loop_frame_bit(1), 0),
              kLoopFrames, 0u);
}

int main() {
  test_loop_with_start_before_end();
  test_equal_and_zero_loop_points_do_not_loop();
  test_loop_with_start_after_end();
  test_lock_waits_for_the_pass_in_flight();
  test_kick_during_a_pass_is_not_lost();
  test_kicks_always_wake_the_engine();
  test_rejected_frame_plays_as_silence();
  test_frames_after_a_run_on_are_decoded();
  test_padding_ends_the_packet();
  test_frame_start_skips_a_continuation();
  test_frame_across_buffers();
  test_frame_length_across_packets();

  {
    std::array<std::byte, kXmaPacketBytes> packet{};
    // frame count 3, 15-bit first-frame offset value 0x123 -> +32 bits,
    // metadata 5, skip count 2.
    const std::uint16_t raw_offset = 0x0123;
    packet[0] = std::byte((3u << 2u) | ((raw_offset >> 13u) & 0x3u));
    packet[1] = std::byte((raw_offset >> 5u) & 0xFFu);
    packet[2] = std::byte(((raw_offset & 0x1Fu) << 3u) | 5u);
    packet[3] = std::byte{2};
    const auto header = parse_xma_packet_header(packet);
    assert(header.frame_count == 3);
    assert(header.first_frame_offset_bits == raw_offset + 32u);
    assert(header.metadata == 5);
    assert(header.skip_count == 2);
  }

  {
    XmaContextData input{};
    input.input_buffer_0_packet_count = 123;
    input.loop_count = 7;
    input.input_buffer_0_valid = true;
    input.output_buffer_block_count = 31;
    input.output_buffer_write_offset = 4;
    input.input_buffer_1_packet_count = 42;
    input.loop_subframe_end = 3;
    input.reserved_dword_1_a = 5;
    input.loop_subframe_skip = 4;
    input.subframe_decode_count = 2;
    input.output_buffer_padding = 3;
    input.sample_rate = 3;
    input.is_stereo = true;
    input.output_buffer_valid = true;
    input.input_buffer_read_offset = 0x12345;
    input.error_status = 7;
    input.error_set = true;
    input.loop_start = 0x23456;
    input.parser_error_status = 9;
    input.parser_error_set = true;
    input.loop_end = 0x34567;
    input.packet_metadata = 17;
    input.input_buffer_0_ptr = 0x00123000;
    input.output_buffer_ptr = 0x00456000;
    input.output_buffer_read_offset = 2;
    std::array<std::byte, kXmaContextBytes> bytes{};
    input.encode(bytes);
    const auto output = XmaContextData::decode(bytes);
    assert(output.input_buffer_0_packet_count == input.input_buffer_0_packet_count);
    assert(output.loop_count == input.loop_count);
    assert(output.input_buffer_0_valid);
    assert(output.output_buffer_block_count == 31);
    assert(output.output_buffer_write_offset == 4);
    assert(output.input_buffer_1_packet_count == 42);
    assert(output.loop_subframe_end == 3);
    assert(output.reserved_dword_1_a == 5);
    assert(output.loop_subframe_skip == 4);
    assert(output.subframe_decode_count == 2);
    assert(output.output_buffer_padding == 3);
    assert(output.sample_rate == 3 && output.is_stereo);
    assert(output.input_buffer_read_offset == 0x12345);
    assert(output.error_status == 7 && output.error_set);
    assert(output.loop_start == 0x23456 && output.loop_end == 0x34567);
    assert(output.parser_error_status == 9 && output.parser_error_set);
    assert(output.packet_metadata == 17);
    assert(output.output_buffer_read_offset == 2);

    // Hardware word 1 regression: loop-end is bits 12-13, bits 14-16 are
    // reserved, skip is bits 17-19, SDC bits 20-23, padding bits 24-26.
    const auto word1 = (std::uint32_t(std::to_integer<std::uint8_t>(bytes[4])) << 24u) |
                       (std::uint32_t(std::to_integer<std::uint8_t>(bytes[5])) << 16u) |
                       (std::uint32_t(std::to_integer<std::uint8_t>(bytes[6])) << 8u) |
                       std::uint32_t(std::to_integer<std::uint8_t>(bytes[7]));
    assert(((word1 >> 12u) & 0x3u) == 3u);
    assert(((word1 >> 14u) & 0x7u) == 5u);
    assert(((word1 >> 17u) & 0x7u) == 4u);
    assert(((word1 >> 20u) & 0xFu) == 2u);
    assert(((word1 >> 24u) & 0x7u) == 3u);
  }

  memory::AddressSpace memory(memory::GuestTranslationMode::Compact);
  assert(memory.initialize());
  XmaDecoder decoder(memory);
  std::string error;
  assert(decoder.initialize(&error));
  const auto context = decoder.allocate_context();
  assert(context != 0);
  assert(decoder.owns_context(context));
  assert(memory.get_physical_address(context) == decoder.context_array_physical());

  cpu::GuestAddress output_buffer{};
  assert(memory.allocate(31u * kXmaOutputBlockBytes, 256, memory::kReadWrite,
                         false, output_buffer));
  XmaContextInit init{};
  init.output_buffer = output_buffer;
  init.output_buffer_block_count = 31;
  init.subframe_decode_count = 4;
  init.channel_count = 1;
  init.sample_rate = 3;
  assert(decoder.initialize_context(context, init));
  XmaContextData initialized_state{};
  assert(decoder.read_context(context, initialized_state));
  assert(initialized_state.is_stereo);

  // XDK/XMA uses channel mode 0 for mono; this must not be rejected as a
  // zero-channel format.
  init.channel_count = 0;
  assert(decoder.initialize_context(context, init));
  assert(decoder.read_context(context, initialized_state));
  assert(!initialized_state.is_stereo);
  init.channel_count = 1;
  assert(decoder.initialize_context(context, init));

  // Regression: decoder/DMA-visible context writes must invalidate an active
  // Memory V2 reservation rather than mutating the backing RAM directly.
  std::uint32_t reserved_value{};
  const auto token = memory.reserve32(context, reserved_value);
  assert(token != 0);
  XmaContextData state{};
  assert(decoder.read_context(context, state));
  state.output_buffer_valid = true;
  assert(decoder.write_context(context, state, true));
  assert(!memory.store_conditional32(context, token, 0xAABBCCDDu));

  assert(decoder.decoded_samples(context) == 0);

  // The XMA hardware aperture must expose the physical context-array address
  // and rotating current-context register through Memory V2 MMIO. The APU
  // register file is little-endian: titles read it with lwbrx (read32_le),
  // and a plain big-endian load sees the bytes reversed.
  const auto array_physical = decoder.context_array_physical();
  assert(memory.read32_le(kXmaMmioBase + 0x1800u) == array_physical);
  assert(memory.read32_be(kXmaMmioBase + 0x1800u) ==
         ((array_physical >> 24u) | ((array_physical >> 8u) & 0xFF00u) |
          ((array_physical << 8u) & 0xFF0000u) | (array_physical << 24u)));
  assert(memory.read8(kXmaMmioBase + 0x1800u) == (array_physical & 0xFFu));
  assert(memory.read16_le(kXmaMmioBase + 0x1802u) == (array_physical >> 16u));
  const auto current0 = memory.read32_le(kXmaMmioBase + 0x1818u);
  const auto current1 = memory.read32_le(kXmaMmioBase + 0x1818u);
  assert(current0 < kXmaContextCount);
  assert(current1 == (current0 + 1u) % kXmaContextCount);

  // Completion is observable even for a no-input terminal context. The
  // interrupt flag is propagated to the platform-facing completion sink
  // without inventing a game-specific interrupt transport.
  std::atomic<unsigned> completions{0};
  std::atomic<bool> interrupt_requested{false};
  decoder.set_completion_sink([&](cpu::GuestAddress completed, bool interrupt) {
    assert(completed == context);
    interrupt_requested.store(interrupt, std::memory_order_release);
    completions.fetch_add(1, std::memory_order_release);
  });
  assert(decoder.read_context(context, state));
  state.output_buffer_valid = true;
  state.interrupt_when_done = true;
  state.stop_when_done = true;
  state.input_buffer_0_valid = false;
  state.input_buffer_1_valid = false;
  assert(decoder.write_context(context, state, false));

  // Regression (AC6 silence): the title's statically linked XMA code derives
  // the hardware index from the context's physical address and the array
  // register it read with lwbrx, then kicks with stwbrx. With big-endian
  // registers that index was ~62000 and the kick landed outside the kick
  // group, so nothing ever decoded. The same arithmetic must kick context 0.
  const auto hw_index =
      (memory.get_physical_address(context) - memory.read32_le(kXmaMmioBase + 0x1800u)) /
      kXmaContextBytes;
  assert(hw_index == 0u);
  memory.write32_le(kXmaMmioBase + 0x1940u + (hw_index >> 5u) * 4u, 1u << (hw_index & 31u));
  for (int i = 0; i < 200 && completions.load(std::memory_order_acquire) == 0; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  assert(completions.load(std::memory_order_acquire) == 1);
  assert(interrupt_requested.load(std::memory_order_acquire));
  assert(decoder.block_while_in_use(context));

  // Hardware clear resets validity and ring progress through the same Memory
  // V2 external-write path.
  assert(decoder.read_context(context, state));
  state.input_buffer_0_valid = true;
  state.input_buffer_1_valid = true;
  state.output_buffer_valid = true;
  state.output_buffer_read_offset = 3;
  state.output_buffer_write_offset = 4;
  assert(decoder.write_context(context, state, false));
  memory.write32_le(kXmaMmioBase + 0x1A80u, 1u);
  assert(decoder.read_context(context, state));
  assert(!state.input_buffer_0_valid && !state.input_buffer_1_valid);
  assert(!state.output_buffer_valid);
  assert(state.input_buffer_read_offset == 32u);
  assert(state.output_buffer_read_offset == 0u);
  assert(state.output_buffer_write_offset == 0u);

  assert(decoder.release_context(context));
  assert(!decoder.owns_context(context));
  decoder.shutdown();
  assert(memory.release(output_buffer));

  std::cout << "Audio XMA tests passed\n";
  return 0;
}

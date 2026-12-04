#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "lzx_cabinet_vectors.hpp"
#include "xenon/xbox/xex_lzx.hpp"

namespace {

std::vector<std::byte> make_pattern(std::size_t size, std::uint32_t seed) {
  std::vector<std::byte> data(size);
  std::uint32_t state = seed;
  for (auto& b : data) {
    state = state * 1664525u + 1013904223u;  // classic LCG, deterministic.
    b = static_cast<std::byte>((state >> 24) & 0xFFu);
  }
  return data;
}

void test_internal_self_test() {
  std::string error;
  const bool ok = xenon::xbox::lzx::debug_self_test(&error);
  assert(ok && error.empty());
}

void test_uncompressed_round_trip_small() {
  const auto input = make_pattern(100, 1u);
  const auto compressed = xenon::xbox::lzx::encode_uncompressed(input, 17);

  std::vector<std::byte> output(input.size());
  const auto result = xenon::xbox::lzx::decode(compressed, 17, {}, output);
  assert(result.ok);
  assert(output == input);
}

void test_uncompressed_round_trip_empty() {
  std::vector<std::byte> input;
  const auto compressed = xenon::xbox::lzx::encode_uncompressed(input, 15);
  std::vector<std::byte> output;
  const auto result = xenon::xbox::lzx::decode(compressed, 15, {}, output);
  assert(result.ok);
}

void test_uncompressed_round_trip_odd_size() {
  // Odd size exercises the trailing pad-byte-to-even-alignment path.
  const auto input = make_pattern(4097, 7u);
  const auto compressed = xenon::xbox::lzx::encode_uncompressed(input, 15);
  std::vector<std::byte> output(input.size());
  const auto result = xenon::xbox::lzx::decode(compressed, 15, {}, output);
  assert(result.ok);
  assert(output == input);
}

void test_uncompressed_round_trip_multi_chunk() {
  // Larger than one 32 KiB LZX chunk and not a clean multiple of it, so this
  // exercises multi-block chaining plus the periodic chunk-boundary
  // realignment logic.
  const auto input = make_pattern(0x8000u * 3u + 1234u, 42u);
  const auto compressed = xenon::xbox::lzx::encode_uncompressed(input, 18);
  std::vector<std::byte> output(input.size());
  const auto result = xenon::xbox::lzx::decode(compressed, 18, {}, output);
  assert(result.ok);
  assert(output == input);
}

void test_decode_rejects_invalid_window_bits() {
  std::vector<std::byte> compressed = {std::byte{0}, std::byte{0}};
  std::vector<std::byte> output(4);
  auto result = xenon::xbox::lzx::decode(compressed, 14, {}, output);
  assert(!result.ok);
  result = xenon::xbox::lzx::decode(compressed, 22, {}, output);
  assert(!result.ok);
}

void test_decode_rejects_truncated_stream() {
  std::vector<std::byte> output(1000);
  // Only 4 bytes of input for 1000 bytes of expected output: must fail
  // cleanly, never read past the buffer, never return ok with garbage.
  std::vector<std::byte> compressed = {std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF}};
  const auto result = xenon::xbox::lzx::decode(compressed, 15, {}, output);
  assert(!result.ok);
  assert(!result.error.empty());
}

// Packs `value` (n bits, n <= 16) MSB-first into `bits`/`bit_count`, matching
// LZX's 16-bit-little-endian-word, MSB-first bit order, flushing whole words
// out to `out` as they fill.
void put_bits(std::vector<std::byte>& out, std::uint32_t& bit_buffer, int& bit_count,
             std::uint32_t value, int n) {
  bit_buffer = (bit_buffer << n) | (value & ((n < 32 ? (1u << n) : 0u) - 1u));
  bit_count += n;
  while (bit_count >= 16) {
    const auto word = (bit_buffer >> (bit_count - 16)) & 0xFFFFu;
    out.push_back(static_cast<std::byte>(word & 0xFFu));
    out.push_back(static_cast<std::byte>((word >> 8) & 0xFFu));
    bit_count -= 16;
  }
}

void test_decode_rejects_oversized_block_size() {
  // Uncompressed block (type=3) header claiming a block_size far larger than
  // the output buffer must be rejected rather than overrunning it.
  std::vector<std::byte> compressed;
  std::uint32_t bit_buffer = 0;
  int bit_count = 0;
  put_bits(compressed, bit_buffer, bit_count, 0u, 1);                 // no CALL translation
  put_bits(compressed, bit_buffer, bit_count, 3u, 3);                 // block type = uncompressed
  put_bits(compressed, bit_buffer, bit_count, 0xFFu, 8);              // size high byte
  put_bits(compressed, bit_buffer, bit_count, 0xFFFFu, 16);           // size low 16 bits
  if (bit_count > 0) put_bits(compressed, bit_buffer, bit_count, 0u, 16 - bit_count);

  std::vector<std::byte> output(16);  // Far smaller than the claimed 0xFFFFFF block size.
  const auto result = xenon::xbox::lzx::decode(compressed, 15, {}, output);
  assert(!result.ok);
}

// The data behind the cabinet vectors (see lzx_cabinet_vectors.hpp).
struct Generator {
  std::uint32_t state;
  std::uint32_t operator()() {
    state = state * 1664525u + 1013904223u;
    return state >> 24;
  }
};

std::vector<std::byte> cabinet_mixed(std::size_t size, std::uint32_t seed) {
  static constexpr const char* kWords[] = {"engage",    "bandit", "altitude", "missile",
                                           "formation", "tower",  "sortie",   "wingman"};
  Generator random{seed};
  std::vector<std::byte> out;
  std::uint32_t record = 0;
  const auto put = [&](std::uint32_t value) { out.push_back(static_cast<std::byte>(value & 0xFFu)); };
  const auto text = [&](const char* s) {
    while (*s != 0) put(static_cast<unsigned char>(*s++));
  };
  while (out.size() < size) {
    const auto kind = random() % 4u;
    if (kind == 0u) {
      for (int i = 0; i < 6; ++i) {
        text(kWords[random() % 8u]);
        put(' ');
      }
    } else if (kind == 1u) {
      for (int i = 0; i < 12; ++i, ++record) {
        put(0x82u);
        put(0x09u);
        put(record >> 6);
        put(record * 4u);
      }
    } else if (kind == 2u) {
      const auto first = random() % 200u;
      put(0xE8u);
      put(first);
      put(random() % 2u);
      put(0u);
      put(0u);
      text("call");
    } else {
      const auto value = random();
      for (auto count = 8u + random() % 64u; count > 0u; --count) put(value);
    }
  }
  out.resize(size);
  return out;
}

std::vector<std::byte> cabinet_noise(std::size_t size, std::uint32_t seed) {
  Generator random{seed};
  std::vector<std::byte> out(size);
  for (auto& b : out) b = static_cast<std::byte>(random());
  return out;
}

// Streams from Microsoft's own compressor: two frames of Huffman blocks with
// matches, repeated-length tree runs and CALL translation; and a raw block.
void test_decodes_microsoft_cabinet_streams() {
  const auto check = [](std::span<const std::uint8_t> packed, std::uint32_t window_bits,
                        const std::vector<std::byte>& expected) {
    std::vector<std::byte> output(expected.size());
    const auto result = xenon::xbox::lzx::decode(std::as_bytes(packed), window_bits, {}, output);
    assert(result.ok);
    assert(output == expected);
  };
  check(xenon::test::lzx::kCabinetMixed, 17u, cabinet_mixed(40000, 17u));
  check(xenon::test::lzx::kCabinetNoise, 15u, cabinet_noise(1500, 99u));
}

// A raw block whose header ends exactly on a word boundary is followed by a
// whole word of padding. A two-literal verbatim block leaves the stream there.
void test_raw_block_header_on_a_word_boundary() {
  std::vector<std::byte> stream;
  std::uint32_t buffer = 0;
  int count = 0;
  std::size_t bits = 0;
  const auto put = [&](std::uint32_t value, int n) {
    put_bits(stream, buffer, count, value, n);
    bits += static_cast<std::size_t>(n);
  };
  put(0u, 1);  // no CALL translation
  put(1u, 3);  // verbatim
  put(0u, 8);
  put(2u, 16);
  // Window 15: 256 literals (all length 8), 240 match symbols, 249 lengths.
  const auto tree = [&](int used, int total) {
    for (int symbol = 0; symbol < 20; ++symbol) put(symbol == 0 || symbol == 9 ? 1u : 0u, 4);
    for (int i = 0; i < total; ++i) put(i < used ? 1u : 0u, 1);
  };
  tree(256, 256);
  tree(0, 240);
  tree(0, 249);
  put('h', 8);
  put('i', 8);
  put(3u, 3);  // uncompressed
  put(0u, 8);
  put(2u, 16);
  assert(bits % 16u == 0u);
  put(0u, 16);  // the padding word
  for (const std::uint8_t r : {1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}) stream.push_back(static_cast<std::byte>(r));
  stream.push_back(std::byte{'o'});
  stream.push_back(std::byte{'k'});

  std::vector<std::byte> output(4);
  const auto result = xenon::xbox::lzx::decode(stream, 15u, {}, output);
  assert(result.ok);
  assert(output == (std::vector<std::byte>{std::byte{'h'}, std::byte{'i'}, std::byte{'o'}, std::byte{'k'}}));
}

// LZXDELTA: in front of the reference data the window reads as zero.
void test_delta_match_before_the_reference_reads_zero() {
  std::vector<std::byte> stream;
  std::uint32_t buffer = 0;
  int count = 0;
  const auto put = [&](std::uint32_t value, int n) { put_bits(stream, buffer, count, value, n); };
  put(0u, 1);
  put(1u, 3);  // verbatim
  put(0u, 8);
  put(2u, 16);
  // Only main symbol 288 (position slot 4, length 2) has a code: length 1 is
  // delta symbol 16 from 0. Pretree: symbols 0 and 16, one bit each.
  const auto tree = [&](int only, int total) {
    for (int symbol = 0; symbol < 20; ++symbol) put(symbol == 0 || symbol == 16 ? 1u : 0u, 4);
    for (int i = 0; i < total; ++i) put(i == only ? 1u : 0u, 1);
  };
  tree(-1, 256);
  tree(288 - 256, 240);
  tree(-1, 249);
  put(0u, 1);  // the match symbol
  put(1u, 1);  // slot 4 footer: distance 4 + 1 - 2 = 3
  put(0u, 16);  // flush

  const std::vector<std::byte> reference{std::byte{0x77}};
  std::vector<std::byte> output(2, std::byte{0xFF});
  const auto result = xenon::xbox::lzx::decode(stream, 15u, reference, output);
  assert(result.ok);
  assert(output == (std::vector<std::byte>{std::byte{0}, std::byte{0}}));
  // Without reference data the same match has nothing to read.
  assert(!xenon::xbox::lzx::decode(stream, 15u, {}, output).ok);
}

void test_decode_rejects_invalid_block_type() {
  std::vector<std::byte> compressed;
  std::uint32_t bit_buffer = 0;
  int bit_count = 0;
  put_bits(compressed, bit_buffer, bit_count, 0u, 1);   // no CALL translation
  put_bits(compressed, bit_buffer, bit_count, 0u, 3);   // block type 0 is not defined.
  put_bits(compressed, bit_buffer, bit_count, 0u, 8);
  put_bits(compressed, bit_buffer, bit_count, 16u, 16);
  if (bit_count > 0) put_bits(compressed, bit_buffer, bit_count, 0u, 16 - bit_count);

  std::vector<std::byte> output(16);
  const auto result = xenon::xbox::lzx::decode(compressed, 15, {}, output);
  assert(!result.ok);
}

void test_decode_handles_zero_length_output() {
  std::vector<std::byte> compressed = {std::byte{0}, std::byte{0}};
  std::vector<std::byte> output;  // zero-size output: decode() must return ok
                                  // immediately without touching the stream.
  const auto result = xenon::xbox::lzx::decode(compressed, 15, {}, output);
  assert(result.ok);
}

void test_reference_buffer_extends_history() {
  // Build an uncompressed-block stream whose *content* is itself only valid
  // once concatenated after a reference buffer: encode_uncompressed() never
  // emits matches, so this specifically exercises that decode() accepts (and
  // ignores, for uncompressed blocks) a non-empty reference buffer without
  // corrupting output - the real match-into-reference path is exercised by
  // the loader-level XEXP tests in xex_loader_tests.cpp against a
  // Huffman-coded fixture is out of scope here (decode-only, no production
  // encoder), but this proves the reference-buffer plumbing itself is inert
  // when no match ever needs it.
  const auto reference = make_pattern(256, 99u);
  const auto input = make_pattern(300, 5u);
  const auto compressed = xenon::xbox::lzx::encode_uncompressed(input, 15);
  std::vector<std::byte> output(input.size());
  const auto result = xenon::xbox::lzx::decode(compressed, 15, reference, output);
  assert(result.ok);
  assert(output == input);
}

void test_huffman_literal_block_round_trip_verbatim() {
  const auto input = make_pattern(4000, 3u);
  const auto compressed = xenon::xbox::lzx::encode_literal_huffman_block(input, 17u, /*aligned=*/false);
  std::vector<std::byte> output(input.size());
  const auto result = xenon::xbox::lzx::decode(compressed, 17u, {}, output);
  assert(result.ok);
  assert(output == input);
}

void test_huffman_literal_block_round_trip_aligned() {
  const auto input = make_pattern(4000, 4u);
  const auto compressed = xenon::xbox::lzx::encode_literal_huffman_block(input, 17u, /*aligned=*/true);
  std::vector<std::byte> output(input.size());
  const auto result = xenon::xbox::lzx::decode(compressed, 17u, {}, output);
  assert(result.ok);
  assert(output == input);
}

void test_huffman_literal_block_round_trip_multi_chunk() {
  // Mirrors the loader-level retail-shaped-pipeline fixture: split a large
  // body into independently-encoded <=0x8000-byte Huffman blocks alternating
  // VERBATIM/ALIGNED, concatenated into one bitstream and decoded in one
  // decode() call (exercising the chunk-realignment interaction between
  // blocks, not just a single self-contained block).
  const auto input = make_pattern(0x8000u * 4u, 11u);
  std::vector<std::byte> compressed;
  constexpr std::size_t kChunk = 0x8000u;
  bool aligned = false;
  for (std::size_t offset = 0; offset < input.size(); offset += kChunk) {
    const auto len = std::min(kChunk, input.size() - offset);
    const auto block = xenon::xbox::lzx::encode_literal_huffman_block(
        std::span<const std::byte>(input).subspan(offset, len), 17u, aligned, /*first_block=*/offset == 0u);
    compressed.insert(compressed.end(), block.begin(), block.end());
    aligned = !aligned;
  }
  std::vector<std::byte> output(input.size());
  const auto result = xenon::xbox::lzx::decode(compressed, 17u, {}, output);
  assert(result.ok);
  assert(output == input);
}

}  // namespace

int main() {
  test_internal_self_test();
  test_uncompressed_round_trip_small();
  test_uncompressed_round_trip_empty();
  test_uncompressed_round_trip_odd_size();
  test_uncompressed_round_trip_multi_chunk();
  test_decode_rejects_invalid_window_bits();
  test_decode_rejects_truncated_stream();
  test_decode_rejects_oversized_block_size();
  test_decode_rejects_invalid_block_type();
  test_decodes_microsoft_cabinet_streams();
  test_raw_block_header_on_a_word_boundary();
  test_delta_match_before_the_reference_reads_zero();
  test_decode_handles_zero_length_output();
  test_reference_buffer_extends_history();
  test_huffman_literal_block_round_trip_verbatim();
  test_huffman_literal_block_round_trip_aligned();
  test_huffman_literal_block_round_trip_multi_chunk();
  return 0;
}

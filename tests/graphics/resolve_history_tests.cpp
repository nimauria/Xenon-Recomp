// The resolve snapshots: the ring drops what it overwrites and what has aged
// out, and a snapshot decodes to the pixels the guest would read.

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

#include "xenon/gpu/resolve_history.hpp"
#include "xenon/gpu/texture.hpp"

using xenon::gpu::encode_resolve_image;
using xenon::gpu::Endian128;
using xenon::gpu::ResolveHistory;
using xenon::gpu::ResolveSnapshot;

namespace {

ResolveSnapshot sized(std::uint32_t bytes) {
  ResolveSnapshot snapshot;
  snapshot.range_size = bytes;
  return snapshot;
}

void test_ring_drops_what_it_overwrites() {
  ResolveHistory history(4096);
  assert(history.add(sized(1000)) == 0u);
  assert(history.add(sized(1000)) == 1024u);
  assert(history.add(sized(1000)) == 2048u);
  assert(history.add(sized(1000)) == 3072u);
  assert(history.snapshots().size() == 4u);
  // Wraps onto the first two.
  assert(history.add(sized(1500)) == 0u);
  const auto kept = history.snapshots();
  assert(kept.size() == 3u && kept.front().ring_offset == 2048u && kept.back().sequence == 4u);
  // Larger than the whole ring: not kept, nothing lost.
  assert(!history.add(sized(8192)));
  assert(history.snapshots().size() == 3u);
}

void test_old_frames_age_out() {
  ResolveHistory history(1u << 20);
  for (std::uint64_t frame = 0; frame < ResolveHistory::kFrames + 3; ++frame) {
    assert(history.add(sized(64)));
    history.end_frame();
  }
  const auto kept = history.snapshots();
  assert(kept.size() == ResolveHistory::kFrames - 1u);
  assert(kept.back().frame == ResolveHistory::kFrames + 2u);
}

void test_dump_requests() {
  ResolveHistory history(4096);
  history.request_dump("dump");
  assert(!history.take_dump_request());  // disabled
  history.set_enabled(true);
  for (std::uint32_t i = 0; i < ResolveHistory::kDumps; ++i) {
    history.request_dump("dump");
    assert(history.take_dump_request());
    assert(!history.take_dump_request());
  }
  history.request_dump("dump");
  assert(!history.take_dump_request());  // the run's limit
}

// A 4x2 rectangle of 8_8_8_8 at (2,1), 8-in-32 swapped, in a range that starts
// before the destination.
void test_decodes_tiled_swapped_pixels() {
  constexpr std::uint32_t kBase = 0x10000, kRange = 0xF000;
  std::vector<std::byte> range(0x3000);
  ResolveSnapshot snapshot;
  snapshot.range_address = kRange;
  snapshot.range_size = static_cast<std::uint32_t>(range.size());
  snapshot.destination_base = kBase;
  snapshot.pitch = 32;
  snapshot.format = 6;
  snapshot.endian = Endian128::Swap8In32;
  snapshot.left = 2;
  snapshot.top = 1;
  snapshot.right = 6;
  snapshot.bottom = 3;
  for (std::uint32_t y = 1; y < 3; ++y) {
    for (std::uint32_t x = 2; x < 6; ++x) {
      const auto offset =
          kBase - kRange + xenon::gpu::tiled_offset_2d(x, y, 32, 4);
      // Guest bytes A B G R; swapped back they read R G B A.
      range[offset] = std::byte{0xFF};
      range[offset + 1] = std::byte{7};
      range[offset + 2] = std::byte(y);
      range[offset + 3] = std::byte(x);
    }
  }
  const auto image = encode_resolve_image(snapshot, range);
  assert(image.bmp.size() == 54u + 4u * 2u * 4u);
  for (std::uint32_t y = 0; y < 2; ++y) {
    for (std::uint32_t x = 0; x < 4; ++x) {
      const auto* pixel = image.bmp.data() + 54 + (y * 4 + x) * 4;  // B G R A
      assert(pixel[0] == 7 && pixel[1] == y + 1 && pixel[2] == x + 2);
    }
  }
}

// A not-a-number texel is counted and drawn magenta.
void test_marks_values_that_are_not_finite() {
  std::vector<std::byte> range(4096);
  ResolveSnapshot snapshot;
  snapshot.range_size = 4096;
  snapshot.pitch = 32;
  snapshot.format = 36;
  snapshot.right = snapshot.bottom = 1;
  range[0] = range[1] = std::byte{0};
  range[2] = std::byte{0xC0};
  range[3] = std::byte{0x7F};
  const auto image = encode_resolve_image(snapshot, range);
  assert(image.not_finite == 3u);
  assert(image.bmp[54] == 255 && image.bmp[55] == 0 && image.bmp[56] == 255);
  snapshot.format = 1;
  assert(encode_resolve_image(snapshot, range).bmp.empty());
}

void test_writes_images_and_a_list() {
  const auto directory = std::filesystem::temp_directory_path() / "xenon_resolve_history_tests";
  std::filesystem::remove_all(directory);
  std::vector<std::byte> ring(8192, std::byte{0x40});
  ResolveSnapshot gpu;
  gpu.range_size = 4096;
  gpu.ring_offset = 4096;
  gpu.pitch = 32;
  gpu.format = 6;
  gpu.right = gpu.bottom = 2;
  ResolveSnapshot cpu = gpu;
  cpu.sequence = 1;
  cpu.host_bytes.assign(4096, std::byte{0x80});
  const std::array snapshots{gpu, cpu};
  assert(xenon::gpu::write_resolve_snapshots(directory, snapshots, ring) == 2u);
  assert(std::filesystem::file_size(directory / "000000_f0_00000000_2x2_fmt6.bmp") == 54u + 16u);
  assert(std::filesystem::exists(directory / "000001_f0_00000000_2x2_fmt6.bmp"));
  assert(std::filesystem::exists(directory / "resolves.log"));
  std::filesystem::remove_all(directory);
}

}  // namespace

int main() {
  test_ring_drops_what_it_overwrites();
  test_old_frames_age_out();
  test_dump_requests();
  test_decodes_tiled_swapped_pixels();
  test_marks_values_that_are_not_finite();
  test_writes_images_and_a_list();
  return 0;
}

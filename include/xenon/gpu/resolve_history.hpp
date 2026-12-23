#pragma once

// What the last few frames' resolves wrote, kept so that the images behind a
// bad frame can be looked at afterwards. At each resolve the backend queues a
// GPU-side copy of the destination into a ring (no wait, no guest memory
// write); nothing is read back until the frame-anomaly watch asks for a dump.
// Off unless XENON_RESOLVE_SNAPSHOTS=1.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "xenon/gpu/resource_ir.hpp"

namespace xenon::gpu {

struct ResolveSnapshot {
  std::uint64_t frame{};
  std::uint64_t sequence{};
  // The guest bytes copied, and the resolve's destination they belong to.
  std::uint32_t range_address{};
  std::uint32_t range_size{};
  std::uint32_t destination_base{};
  std::uint32_t pitch{};
  std::uint32_t format{};
  Endian128 endian{};
  bool array{};
  bool depth{};
  std::int32_t left{}, top{}, right{}, bottom{};
  // Where the GPU copy is in the ring, or the bytes themselves for a resolve
  // the CPU wrote.
  std::uint64_t ring_offset{};
  std::vector<std::byte> host_bytes;
};

class ResolveHistory {
 public:
  static constexpr std::uint64_t kFrames = 8;
  // Eight frames of a title that resolves about 20 MiB a frame.
  static constexpr std::uint64_t kRingBytes = 192ull * 1024u * 1024u;
  // Dumps written in one run.
  static constexpr std::uint32_t kDumps = 6;

  explicit ResolveHistory(std::uint64_t ring_bytes = kRingBytes) : ring_bytes_(ring_bytes) {}

  [[nodiscard]] bool enabled() const noexcept { return enabled_.load(std::memory_order_relaxed); }
  void set_enabled(bool enabled) noexcept { enabled_.store(enabled, std::memory_order_relaxed); }
  [[nodiscard]] std::uint64_t ring_bytes() const noexcept { return ring_bytes_; }

  // Records a resolve. Without host_bytes, returns the ring offset the GPU
  // copy goes to; snapshots it overwrites are dropped. Empty when the range
  // cannot fit.
  [[nodiscard]] std::optional<std::uint64_t> add(ResolveSnapshot snapshot);
  // The frame shown by a swap ends here; frames older than kFrames are dropped.
  void end_frame();
  // Oldest first.
  [[nodiscard]] std::vector<ResolveSnapshot> snapshots() const;
  void clear();

  // Any thread may ask; the backend writes the files at its next submission
  // end. Ignored while disabled or once kDumps have been asked for.
  void request_dump(std::filesystem::path directory);
  [[nodiscard]] std::optional<std::filesystem::path> take_dump_request();

 private:
  const std::uint64_t ring_bytes_;
  std::atomic<bool> enabled_{false};
  std::atomic<bool> requested_{false};
  mutable std::mutex mutex_;
  std::deque<ResolveSnapshot> snapshots_;
  std::filesystem::path directory_;
  std::uint64_t head_{};
  std::uint64_t frame_{};
  std::uint64_t sequence_{};
  std::uint32_t dumps_{};
};

[[nodiscard]] ResolveHistory& resolve_history();

// A resolve destination as a 32-bit BMP, untiled and endian-swapped as the
// guest reads it, from the bytes of [range_address, range_address + size).
// 8_8_8_8 is written as is; 16_16_FLOAT, 16_16_16_16_FLOAT and 32_FLOAT are
// scaled to the image's own finite range (range_low/high report it), with NaN
// and infinity magenta. Empty for other formats, arrays and empty rectangles.
struct ResolveImage {
  std::vector<std::uint8_t> bmp;
  float low{}, high{1.0f};
  std::size_t not_finite{};
};
[[nodiscard]] ResolveImage encode_resolve_image(const ResolveSnapshot& snapshot,
                                                std::span<const std::byte> range);

// Writes <sequence>_f<frame>_<address>_<w>x<h>_fmt<n>.bmp for every snapshot
// that has an image, and resolves.log listing all of them. `ring` is the
// GPU-copied bytes. Returns the images written.
std::size_t write_resolve_snapshots(const std::filesystem::path& directory,
                                    std::span<const ResolveSnapshot> snapshots,
                                    std::span<const std::byte> ring);

}  // namespace xenon::gpu

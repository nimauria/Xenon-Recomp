#include "xenon/gpu/resolve_history.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>

#include "xenon/gpu/texture.hpp"

namespace xenon::gpu {

std::optional<std::uint64_t> ResolveHistory::add(ResolveSnapshot snapshot) {
  std::scoped_lock lock(mutex_);
  snapshot.frame = frame_;
  snapshot.sequence = sequence_++;
  if (!snapshot.host_bytes.empty()) {
    snapshots_.push_back(std::move(snapshot));
    return std::uint64_t{};
  }
  const std::uint64_t size = snapshot.range_size;
  if (size == 0u || size > ring_bytes_) return std::nullopt;
  // Copy offsets stay 512-byte aligned.
  auto offset = (head_ + 511u) & ~std::uint64_t{511};
  if (offset + size > ring_bytes_) offset = 0;
  std::erase_if(snapshots_, [&](const ResolveSnapshot& kept) {
    return kept.host_bytes.empty() && kept.ring_offset < offset + size &&
           offset < kept.ring_offset + kept.range_size;
  });
  snapshot.ring_offset = offset;
  head_ = offset + size;
  snapshots_.push_back(std::move(snapshot));
  return offset;
}

void ResolveHistory::end_frame() {
  std::scoped_lock lock(mutex_);
  ++frame_;
  while (!snapshots_.empty() && snapshots_.front().frame + kFrames <= frame_) snapshots_.pop_front();
}

std::vector<ResolveSnapshot> ResolveHistory::snapshots() const {
  std::scoped_lock lock(mutex_);
  return {snapshots_.begin(), snapshots_.end()};
}

void ResolveHistory::clear() {
  std::scoped_lock lock(mutex_);
  snapshots_.clear();
  directory_.clear();
  head_ = frame_ = sequence_ = 0;
  dumps_ = 0;
  requested_.store(false);
}

void ResolveHistory::request_dump(std::filesystem::path directory) {
  if (!enabled() || directory.empty()) return;
  std::scoped_lock lock(mutex_);
  if (dumps_ >= kDumps || requested_.load()) return;
  ++dumps_;
  directory_ = std::move(directory);
  requested_.store(true);
}

std::optional<std::filesystem::path> ResolveHistory::take_dump_request() {
  if (!requested_.load(std::memory_order_acquire)) return std::nullopt;
  std::scoped_lock lock(mutex_);
  requested_.store(false);
  return directory_;
}

ResolveHistory& resolve_history() {
  static ResolveHistory history;
  static const bool from_environment = [] {
    const char* value = std::getenv("XENON_RESOLVE_SNAPSHOTS");
    if (value && *value == '1') history.set_enabled(true);
    return true;
  }();
  static_cast<void>(from_environment);
  return history;
}

namespace {

float half_to_float(std::uint16_t half) noexcept {
  const std::uint32_t sign = (half >> 15u) & 1u, exponent = (half >> 10u) & 31u,
                      mantissa = half & 1023u;
  float value;
  if (exponent == 0u) value = std::ldexp(static_cast<float>(mantissa), -24);
  else if (exponent == 31u) value = mantissa ? std::nanf("") : INFINITY;
  else value = std::ldexp(static_cast<float>(mantissa | 1024u), static_cast<int>(exponent) - 25);
  return sign ? -value : value;
}

}  // namespace

ResolveImage encode_resolve_image(const ResolveSnapshot& snapshot,
                                  std::span<const std::byte> range) {
  ResolveImage image;
  const auto format = snapshot.format;
  if (snapshot.array || (format != 6u && format != 31u && format != 32u && format != 36u))
    return image;
  if (snapshot.right <= snapshot.left || snapshot.bottom <= snapshot.top || snapshot.left < 0 ||
      snapshot.top < 0 || snapshot.pitch == 0u)
    return image;
  const auto width = static_cast<std::uint32_t>(snapshot.right - snapshot.left);
  const auto height = static_cast<std::uint32_t>(snapshot.bottom - snapshot.top);
  if (width > 8192u || height > 8192u) return image;
  const std::uint32_t bytes_per_pixel = format == 32u ? 8u : 4u;
  const auto pitch = (snapshot.pitch + 31u) & ~31u;

  // Each pixel's value as up to four floats, in the guest's component order.
  std::vector<std::array<float, 4>> pixels(std::size_t(width) * height,
                                           std::array<float, 4>{});
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const auto address =
          std::uint64_t(snapshot.destination_base) +
          tiled_offset_2d(static_cast<std::uint32_t>(snapshot.left) + x,
                          static_cast<std::uint32_t>(snapshot.top) + y, pitch, bytes_per_pixel);
      const auto block_address = address & ~std::uint64_t{15};
      if (block_address < snapshot.range_address ||
          block_address + 16u > std::uint64_t(snapshot.range_address) + range.size())
        continue;
      std::array<std::byte, 16> block{};
      std::memcpy(block.data(), range.data() + (block_address - snapshot.range_address), 16u);
      apply_endian128(block, snapshot.endian);
      const auto* p = block.data() + (address & 15u);
      const auto u8 = [&](std::size_t i) { return std::to_integer<std::uint8_t>(p[i]); };
      const auto u16 = [&](std::size_t i) {
        return static_cast<std::uint16_t>(u8(i) | (u8(i + 1) << 8u));
      };
      auto& out = pixels[std::size_t(y) * width + x];
      if (format == 6u) {
        for (std::size_t c = 0; c < 4; ++c) out[c] = u8(c) / 255.0f;
      } else if (format == 31u) {
        out = {half_to_float(u16(0)), half_to_float(u16(2)), 0.0f, 1.0f};
      } else if (format == 32u) {
        for (std::size_t c = 0; c < 4; ++c) out[c] = half_to_float(u16(c * 2));
      } else {
        const std::uint32_t word =
            u8(0) | (u8(1) << 8u) | (u8(2) << 16u) | (std::uint32_t(u8(3)) << 24u);
        const auto value = std::bit_cast<float>(word);
        out = {value, value, value, 1.0f};
      }
    }
  }

  if (format != 6u) {
    float low = INFINITY, high = -INFINITY;
    for (const auto& pixel : pixels) {
      for (std::size_t c = 0; c < 3; ++c) {
        if (std::isfinite(pixel[c])) {
          low = (std::min)(low, pixel[c]);
          high = (std::max)(high, pixel[c]);
        } else {
          ++image.not_finite;
        }
      }
    }
    image.low = std::isfinite(low) ? low : 0.0f;
    image.high = std::isfinite(high) ? high : 0.0f;
  }
  const float scale = image.high > image.low ? 255.0f / (image.high - image.low) : 0.0f;
  // A constant float image shows its value clamped to 0..1.
  const auto to_byte = [&](float value) {
    const float scaled = scale != 0.0f ? (value - image.low) * scale : value * 255.0f;
    return static_cast<std::uint8_t>(std::clamp(scaled, 0.0f, 255.0f) + 0.5f);
  };

  auto& bmp = image.bmp;
  const auto put16 = [&](std::uint32_t v) {
    bmp.push_back(static_cast<std::uint8_t>(v));
    bmp.push_back(static_cast<std::uint8_t>(v >> 8u));
  };
  const auto put32 = [&](std::uint32_t v) {
    put16(v);
    put16(v >> 16u);
  };
  const auto pixel_bytes = width * height * 4u;
  bmp.reserve(54u + std::size_t(pixel_bytes));
  bmp.push_back('B');
  bmp.push_back('M');
  put32(54u + pixel_bytes);
  put32(0u);
  put32(54u);
  put32(40u);
  put32(width);
  put32(static_cast<std::uint32_t>(-static_cast<std::int32_t>(height)));  // top-down
  put16(1u);
  put16(32u);
  put32(0u);
  put32(pixel_bytes);
  put32(2835u);
  put32(2835u);
  put32(0u);
  put32(0u);
  for (const auto& pixel : pixels) {
    if (std::isfinite(pixel[0]) && std::isfinite(pixel[1]) && std::isfinite(pixel[2])) {
      bmp.push_back(to_byte(pixel[2]));
      bmp.push_back(to_byte(pixel[1]));
      bmp.push_back(to_byte(pixel[0]));
    } else {
      bmp.push_back(255u);
      bmp.push_back(0u);
      bmp.push_back(255u);
    }
    bmp.push_back(255u);
  }
  return image;
}

std::size_t write_resolve_snapshots(const std::filesystem::path& directory,
                                    std::span<const ResolveSnapshot> snapshots,
                                    std::span<const std::byte> ring) {
  std::error_code error;
  std::filesystem::create_directories(directory, error);
  std::ofstream log(directory / "resolves.log", std::ios::trunc);
  std::size_t written{};
  for (const auto& snapshot : snapshots) {
    std::span<const std::byte> range = snapshot.host_bytes;
    if (snapshot.host_bytes.empty()) {
      if (snapshot.ring_offset + snapshot.range_size > ring.size()) continue;
      range = ring.subspan(static_cast<std::size_t>(snapshot.ring_offset), snapshot.range_size);
    }
    const auto image = encode_resolve_image(snapshot, range);
    char line[320];
    std::snprintf(line, sizeof(line),
                  "%06llu frame %llu dest %08X range %08X+%X pitch %u fmt %u %s%s"
                  "rect (%d,%d)-(%d,%d)",
                  static_cast<unsigned long long>(snapshot.sequence),
                  static_cast<unsigned long long>(snapshot.frame), snapshot.destination_base,
                  snapshot.range_address, snapshot.range_size, snapshot.pitch, snapshot.format,
                  snapshot.depth ? "depth " : "", snapshot.host_bytes.empty() ? "" : "cpu ",
                  snapshot.left, snapshot.top, snapshot.right, snapshot.bottom);
    log << line;
    if (!image.bmp.empty()) {
      if (snapshot.format != 6u)
        log << " values " << image.low << ".." << image.high << " not-finite " << image.not_finite;
      char name[128];
      std::snprintf(name, sizeof(name), "%06llu_f%llu_%08X_%dx%d_fmt%u.bmp",
                    static_cast<unsigned long long>(snapshot.sequence),
                    static_cast<unsigned long long>(snapshot.frame), snapshot.destination_base,
                    snapshot.right - snapshot.left, snapshot.bottom - snapshot.top,
                    snapshot.format);
      std::ofstream file(directory / name, std::ios::binary | std::ios::trunc);
      file.write(reinterpret_cast<const char*>(image.bmp.data()),
                 static_cast<std::streamsize>(image.bmp.size()));
      if (file) ++written;
    }
    log << '\n';
  }
  return written;
}

}  // namespace xenon::gpu

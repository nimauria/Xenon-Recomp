#pragma once

#include <cstdint>
#include <filesystem>
#include <vector>

#include "xenon/gpu/presentation.hpp"

namespace xenon::core {

// Writes a captured RGBA8 scan-out image as a top-down 32-bit BMP, the
// format every image viewer opens without a codec. False if `frame` is not a
// valid capture or the file cannot be written.
[[nodiscard]] bool write_frame_bmp(const std::filesystem::path& path,
                                   const gpu::PreparedPresentationFrame& frame);

// Encodes opaque RGBA8 rows as a PNG (stored deflate blocks: larger than a
// compressed PNG but needs no codec) and writes it. Used for screenshots.
[[nodiscard]] std::vector<std::uint8_t> encode_png_rgba8(const std::uint8_t* rgba,
                                                         std::uint32_t width,
                                                         std::uint32_t height,
                                                         std::uint32_t row_pitch);
[[nodiscard]] bool write_png_rgba8(const std::filesystem::path& path,
                                   const gpu::PreparedPresentationFrame& frame);

}  // namespace xenon::core

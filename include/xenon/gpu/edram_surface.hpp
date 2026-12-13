#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "xenon/gpu/edram.hpp"

namespace xenon::gpu {

enum class MsaaSamples : std::uint8_t { X1 = 0, X2 = 1, X4 = 2 };
enum class EdramMode : std::uint8_t {
  NoOperation = 0,
  ColorDepth = 4,
  DepthOnly = 5,
  Copy = 6,
};

enum class ColorRenderTargetFormat : std::uint8_t {
  R8G8B8A8 = 0,
  R8G8B8A8Gamma = 1,
  R10G10B10A2 = 2,
  R10G10B10A2Float = 3,
  R16G16Fixed = 4,
  R16G16B16A16Fixed = 5,
  R16G16Float = 6,
  R16G16B16A16Float = 7,
  R10G10B10A2As10 = 10,
  R10G10B10A2FloatAs16 = 12,
  R32Float = 14,
  R32G32Float = 15,
};

enum class DepthRenderTargetFormat : std::uint8_t { D24S8 = 0, D24FS8 = 1 };

struct EdramSurfaceLayout {
  std::uint32_t base_tile{};
  std::uint32_t pitch_pixels{};
  std::uint32_t height_pixels{};
  MsaaSamples msaa{MsaaSamples::X1};
  bool is_64bpp{};
  bool depth{};

  [[nodiscard]] std::uint32_t sample_width() const noexcept;
  [[nodiscard]] std::uint32_t sample_height() const noexcept;
  [[nodiscard]] std::uint32_t pitch_tiles() const noexcept;
  [[nodiscard]] std::uint32_t row_tiles() const noexcept;
  [[nodiscard]] std::uint32_t tile_rows() const noexcept;
  [[nodiscard]] std::uint32_t tile_count() const noexcept;
  // The most rows this pitch and sample count can hold in EDRAM. Tile
  // addresses wrap, so a taller surface would only alias its own rows.
  [[nodiscard]] std::uint32_t max_resident_height_pixels() const noexcept;
  [[nodiscard]] bool valid() const noexcept;
  // Stable native-resource identity. Height is deliberately excluded because
  // it is a drawable extent (often derived from the current scissor), not a
  // Xenos render-target identity field.
  [[nodiscard]] std::uint64_t identity_hash() const noexcept;
  [[nodiscard]] std::uint64_t hash() const noexcept;
};

struct EdramSampleAddress {
  std::uint32_t low{};
  std::uint32_t high{};
  bool has_high{};
};

struct EdramSurfaceRegion {
  std::int32_t left{};
  std::int32_t top{};
  std::int32_t right{};
  std::int32_t bottom{};
};

[[nodiscard]] std::vector<std::uint16_t> covered_edram_tiles(
    const EdramSurfaceLayout& layout, EdramSurfaceRegion region);

struct HostSampleMapping {
  std::uint32_t sample{};
  std::uint32_t sample_count{1};
};

// Maps the spatial Xenos sample order to the D3D10+/Vulkan standard sample
// order. Native 2x reverses the two indices; hosts without 2x attachments use
// the top-left and bottom-right samples (0 and 3) of a 4x attachment.
[[nodiscard]] std::optional<HostSampleMapping> map_guest_sample_to_host(
    MsaaSamples samples, std::uint32_t guest_sample,
    bool native_2x_supported = true) noexcept;

[[nodiscard]] bool color_render_target_is_64bpp(
    ColorRenderTargetFormat format) noexcept;
[[nodiscard]] ColorRenderTargetFormat storage_color_format(
    ColorRenderTargetFormat format) noexcept;

[[nodiscard]] float xenos_pwl_gamma_to_linear(float gamma) noexcept;
[[nodiscard]] float xenos_linear_to_pwl_gamma(float linear) noexcept;
[[nodiscard]] float float7e3_to_float32(std::uint32_t value) noexcept;
[[nodiscard]] std::uint32_t float32_to_7e3(float value) noexcept;

struct ColorSample {
  std::array<float, 4> components{};
};

enum class ColorHostStorage : std::uint8_t {
  Unsupported,
  R8G8B8A8Unorm,
  R16G16B16A16Unorm,
  R10G10B10A2Unorm,
  R16G16Float,
  R16G16B16A16Float,
  R32Float,
  R32G32Float,
};

[[nodiscard]] ColorHostStorage color_host_storage(
    ColorRenderTargetFormat format) noexcept;
[[nodiscard]] std::uint32_t color_host_bytes_per_pixel(
    ColorRenderTargetFormat format) noexcept;
[[nodiscard]] bool color_host_requires_conversion(
    ColorRenderTargetFormat format) noexcept;
// True when the host stores `format` as 16-bit floats: GPUs canonicalize a
// half NaN read or written through a float view (0xFF00 comes back 0x7FFF),
// yet any EDRAM word is a valid 16-bit float view's pixel (an 8_8_8_8 word
// with alpha 255 is a NaN high half). EDRAM transfers into or out of such an
// image go through an integer view of the same bits (R16G16_UINT,
// R16G16B16A16_UINT), so they keep every word.
[[nodiscard]] bool color_host_transfers_as_integer(
    ColorRenderTargetFormat format) noexcept;
[[nodiscard]] bool encode_host_color_sample(
    ColorRenderTargetFormat format, const ColorSample& sample,
    std::span<std::byte> destination) noexcept;
[[nodiscard]] bool decode_host_color_sample(
    ColorRenderTargetFormat format, std::span<const std::byte> source,
    ColorSample& sample) noexcept;
// Averages two native host-storage color readbacks in linear component space.
// Xenos Samples01 / Samples23 resolves average exactly two guest samples; the
// backends use this after explicitly reading those samples instead of asking a
// native full-MSAA resolve to average unrelated samples too.
[[nodiscard]] bool average_host_color_samples(
    ColorRenderTargetFormat format, std::uint32_t width,
    std::uint32_t height, std::span<const std::byte> source_a,
    std::uint32_t source_a_pitch, std::span<const std::byte> source_b,
    std::uint32_t source_b_pitch, std::vector<std::byte>& destination,
    std::uint32_t& destination_pitch) noexcept;
[[nodiscard]] bool edram_color_to_host(
    ColorRenderTargetFormat format, std::uint32_t width,
    std::uint32_t height, std::span<const std::byte> source,
    std::uint32_t source_pitch, std::span<std::byte> destination,
    std::uint32_t destination_pitch) noexcept;
[[nodiscard]] bool host_color_to_edram(
    ColorRenderTargetFormat format, std::uint32_t width,
    std::uint32_t height, std::span<const std::byte> source,
    std::uint32_t source_pitch, std::span<std::byte> destination,
    std::uint32_t destination_pitch) noexcept;

// Converts the exact Xenos EDRAM bit representation to/from linear float
// components. These are the common authority for resolves and native surface
// ownership; host formats are transport storage only.
[[nodiscard]] ColorSample unpack_color_sample(
    ColorRenderTargetFormat format,
    std::array<std::uint32_t, 2> packed) noexcept;
[[nodiscard]] std::array<std::uint32_t, 2> pack_color_sample(
    ColorRenderTargetFormat format, const ColorSample& sample) noexcept;
[[nodiscard]] std::optional<EdramSampleAddress> edram_sample_address(
    const EdramSurfaceLayout& layout, std::uint32_t x, std::uint32_t y,
    std::uint32_t sample = 0) noexcept;
[[nodiscard]] std::array<std::uint32_t, 2> read_edram_sample(
    const Edram& edram, const EdramSurfaceLayout& layout, std::uint32_t x,
    std::uint32_t y, std::uint32_t sample = 0) noexcept;
[[nodiscard]] bool write_edram_sample(
    Edram& edram, const EdramSurfaceLayout& layout, std::uint32_t x,
    std::uint32_t y, std::array<std::uint32_t, 2> value,
    std::uint32_t sample = 0) noexcept;

// Writes every guest sample in the clipped pixel rectangle. Resolve clears
// are regional Xenos EDRAM operations, not whole native-attachment clears.
[[nodiscard]] bool clear_edram_surface_region(
    Edram& edram, const EdramSurfaceLayout& layout, std::int32_t left,
    std::int32_t top, std::int32_t right, std::int32_t bottom,
    std::array<std::uint32_t, 2> value) noexcept;

// Copies one selected sample per pixel into a tightly packed host buffer.
// This raw path is the lossless basis for format conversion and guest-memory
// resolves; 64bpp samples contain two consecutive little-endian dwords.
// The pixel rectangles of `layout` holding exactly `tiles` (each tile is an
// 80x16-sample block): runs of tiles in a tile row merged, and identical runs
// in consecutive rows joined. Lets an ownership change move only the tiles
// that change hands. False when a tile lies outside the surface or a 64bpp
// pixel column arrives with only one of its two tiles - such a set does not
// map to whole pixels, and the caller must move the full surface.
// `height_pixels` rounded up to whole EDRAM tile rows (16 sample rows). A
// surface that reaches into a tile row owns that whole tile, so a native
// image sized this way holds every tile it owns whole, and handing the tiles
// to another view of them stays a GPU transfer (AC6's 640x360 scene ends half
// way down a tile row and its 1280x720 view took the tiles on the CPU).
[[nodiscard]] std::uint32_t whole_tile_height_pixels(const EdramSurfaceLayout& layout) noexcept;

// The most rows `layout` can have without running into another surface bound
// to the same draw. Surfaces of one draw never share EDRAM, so each ends where
// the next bound base tile begins, counting cyclically through EDRAM. Bases
// equal to layout's own are ignored; with none, this is the resident limit.
[[nodiscard]] std::uint32_t rows_before_next_surface(const EdramSurfaceLayout& layout,
                                                     std::span<const std::uint32_t> bound_bases);

[[nodiscard]] bool edram_tile_regions(const EdramSurfaceLayout& layout,
                                      std::span<const std::uint16_t> tiles,
                                      std::vector<EdramSurfaceRegion>& regions);

[[nodiscard]] bool resolve_edram_raw(
    const Edram& edram, const EdramSurfaceLayout& layout,
    std::uint32_t left, std::uint32_t top, std::uint32_t width,
    std::uint32_t height, std::uint32_t sample,
    std::span<std::byte> destination, std::uint32_t destination_pitch) noexcept;

// Inverse of resolve_edram_raw for one selected sample. Used when a native
// surface relinquishes tile ownership back to the canonical EDRAM byte store.
[[nodiscard]] bool store_edram_raw(
    Edram& edram, const EdramSurfaceLayout& layout,
    std::uint32_t left, std::uint32_t top, std::uint32_t width,
    std::uint32_t height, std::uint32_t sample,
    std::span<const std::byte> source, std::uint32_t source_pitch) noexcept;

// Moving EDRAM tiles directly from one native image to another, on the GPU,
// without passing through the canonical byte store: each destination sample
// takes the source sample that holds the same EDRAM word. The transfer shader
// (make_edram_color_transfer_shader) and edram_transfer_source() implement
// the same mapping from these constants.
struct EdramTransferConstants {
  // Per surface: base tile, pitch in tiles, guest sample count (log2), and
  // how guest samples sit in the host image: 0 one for one, 1 native 2x
  // (indices reversed), 2 2x held in a 4x image (host samples 0 and 3).
  std::array<std::uint32_t, 4> destination{};
  std::array<std::uint32_t, 4> source{};
  // Tile stride (2 for 64bpp), depth flags (bit 0 destination, bit 1
  // source: depth tiles swap their 40-sample halves), source image width and
  // height in pixels.
  std::array<std::uint32_t, 4> extent{};
};

// The depth transfer's constants (make_edram_depth_transfer_shader): the
// shared mapping, and in stencil[0] the stencil bit a StencilBit pass copies.
struct EdramDepthTransferConstants {
  EdramTransferConstants transfer{};
  std::array<std::uint32_t, 4> stencil{};
};
static_assert(sizeof(EdramDepthTransferConstants) == 64u);

[[nodiscard]] EdramTransferConstants make_edram_transfer_constants(
    const EdramSurfaceLayout& source, MsaaSamples source_host_samples,
    const EdramSurfaceLayout& destination,
    MsaaSamples destination_host_samples) noexcept;

// Whether `source` holds every word of `tiles` as whole samples a direct
// transfer can read: same bits per pixel, 64bpp tile pairs aligned alike,
// and each tile entirely inside the source image.
[[nodiscard]] bool edram_direct_transfer_supported(
    const EdramSurfaceLayout& source, const EdramSurfaceLayout& destination,
    std::span<const std::uint16_t> tiles) noexcept;

// One side of an EDRAM transfer: a color or depth view of the tiles and its
// guest format (a ColorRenderTargetFormat or DepthRenderTargetFormat).
struct EdramTransferEndpoint {
  bool depth{};
  std::uint8_t format{};
  // A D24S8 depth image's Unorm24DepthWrite (its device's depth encoding and
  // sampling) as an integer; a shader reading its depth decodes by it. Not part
  // of which view an endpoint is.
  std::uint8_t unorm24{};
  friend bool operator==(const EdramTransferEndpoint& a, const EdramTransferEndpoint& b) {
    return a.depth == b.depth && a.format == b.format;
  }
};

// Whether a transfer shader can move EDRAM words between two different views
// (another format, or color and depth) without the canonical byte store: on
// Xenos the tiles hold raw 32-bit words, and the destination reads the words
// the source wrote. The shader packs each source host sample into its EDRAM
// word and unpacks that word as the destination's format, as the canonical
// path's CPU conversion does. Both views must be 32 bits per sample, in a
// format whose host value carries every word bit for bit: R8G8B8A8,
// R10G10B10A2 (and its _AS_10 alias), R32_FLOAT, D24S8 and D24FS8. Other
// formats keep the canonical path: gamma, 7e3 float, fixed-point 16 and
// 64bpp are stored at another precision, and R16G16_FLOAT would lose NaN
// payloads (GPUs canonicalize half NaNs on conversion).
[[nodiscard]] bool edram_converting_transfer_supported(EdramTransferEndpoint source,
                                                       EdramTransferEndpoint destination) noexcept;

// Whether canonical EDRAM words load into a native image of `destination` on
// the GPU (make_edram_canonical_color_load_shader): the same formats as the
// converting transfer, since each word is unpacked into the destination's
// host value the same way - every bit kept. Other formats load through the
// CPU conversion.
[[nodiscard]] bool edram_canonical_load_supported(EdramTransferEndpoint destination) noexcept;

struct EdramTransferSample {
  std::uint32_t x{};
  std::uint32_t y{};
  std::uint32_t host_sample{};
};

// The source sample the destination host sample at (x, y) takes; nullopt for
// a host sample that holds no guest sample (2x in a 4x image) or one the
// source image does not cover. The CPU reference of the transfer shader.
[[nodiscard]] std::optional<EdramTransferSample> edram_transfer_source(
    const EdramTransferConstants& constants, std::uint32_t x, std::uint32_t y,
    std::uint32_t destination_host_sample) noexcept;

}  // namespace xenon::gpu

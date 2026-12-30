#pragma once

// A stand-in for someone's own game files: a disc image, a title update and
// add-ons that Xenon reads exactly as real ones.

#include <cassert>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "../support/test_gdfx.hpp"
#include "../support/test_identity_xex.hpp"
#include "../support/test_stfs.hpp"
#include "support/utf8_path.hpp"
#include "xenon/xbox/xex_loader.hpp"

namespace xenon::test::game {

using Bytes = std::vector<std::byte>;
namespace fs = std::filesystem;

inline constexpr std::uint32_t kTitleId = 0x4D530001u;
inline constexpr std::uint32_t kOtherTitleId = 0x4D539999u;
inline constexpr std::uint32_t kMediaId = 0x00112233u;

inline fs::path write(const fs::path& file, const Bytes& bytes) {
  fs::create_directories(file.parent_path());
  std::ofstream out(file, std::ios::binary);
  out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  assert(out);
  return file;
}

inline fs::path write_text(const fs::path& file, std::string_view text) {
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary) << text;
  return file;
}

inline std::string read_text(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return {(std::istreambuf_iterator<char>(in)), {}};
}

// default.xex of release `marker` of the game.
inline Bytes make_executable(std::byte marker, std::uint32_t title_id = kTitleId) {
  return identity::make_identity_xex(0u, {title_id, kMediaId, 1u, 0u}, marker);
}

inline Bytes make_update_patch(std::byte marker) {
  return identity::make_identity_xex(xbox::module_flags::kModulePatch | xbox::module_flags::kPatchFull,
                                     {kTitleId, kMediaId, 2u, 1u}, marker);
}

inline Bytes make_disc(const Bytes& executable) {
  constexpr std::size_t kSector = 2048;
  auto image = gdfx::make_test_gdfx(kTitleId, kMediaId);
  const auto sector = image.size() / kSector;
  image.insert(image.end(), executable.begin(), executable.end());
  image.resize((image.size() + kSector - 1) / kSector * kSector);
  gdfx::write_gdfx_entry(image, 40 * kSector, 0, 7, static_cast<std::uint32_t>(sector),
                         static_cast<std::uint32_t>(executable.size()), 0x20, "default.xex");
  return image;
}

inline Bytes make_add_on(std::string_view name, std::uint8_t id, std::uint32_t title_id = kTitleId) {
  auto package = make_test_stfs(title_id, kMediaId);
  for (std::size_t i = 0; i < 256; ++i) package[0x411 + i] = std::byte{0};
  stfs_detail::write_utf16be(package, 0x411, name, 256);
  package[0x32C] = static_cast<std::byte>(id);
  return package;
}

inline std::string hash_of(const Bytes& executable, const Bytes* patch = nullptr) {
  xbox::XexImage base, patched;
  std::string error;
  [[maybe_unused]] bool ok = xbox::parse_xex_image(executable, base, &error);
  assert(ok);
  if (patch) {
    ok = xbox::apply_title_update(base, *patch, patched, &error);
    assert(ok);
  }
  return xbox::format_effective_image_hash(
      xbox::compute_effective_identity(base, patch ? &patched : nullptr).effective_image_hash);
}

}  // namespace xenon::test::game

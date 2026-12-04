#include "xenon/filesystem/title_update_file.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <string_view>
#include <system_error>

#include "xenon/filesystem/read_only_content_device.hpp"
#include "xenon/filesystem/stfs_package_source.hpp"

namespace xenon::filesystem {
namespace {

// Far above any title update the console accepts.
constexpr std::uint64_t kMaxPatchBytes = 256ull * 1024ull * 1024ull;

bool read_magic(const std::filesystem::path& path, std::array<char, 4>& magic) {
  std::ifstream file(path, std::ios::binary);
  return static_cast<bool>(file.read(magic.data(), magic.size()));
}

bool is_package_magic(const std::array<char, 4>& magic) {
  const std::string_view text(magic.data(), magic.size());
  return text == "CON " || text == "LIVE" || text == "PIRS";
}

bool same_name(std::string_view left, std::string_view right) {
  return std::equal(left.begin(), left.end(), right.begin(), right.end(), [](char a, char b) {
    return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
  });
}

}  // namespace

bool is_xcontent_package_file(const std::filesystem::path& path) {
  std::array<char, 4> magic{};
  return read_magic(path, magic) && is_package_magic(magic);
}

bool read_title_update_payload(const std::filesystem::path& path, std::vector<std::byte>& out,
                               std::string& error) {
  out.clear();
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) {
    error = "title update is not a file: " + path.string();
    return false;
  }
  std::array<char, 4> magic{};
  if (!read_magic(path, magic)) {
    error = "unable to read title update: " + path.string();
    return false;
  }

  if (is_package_magic(magic)) {
    StfsPackageSource package{path};
    if (package.initialize() != FsError::None) {
      error = "title update package is damaged or not supported: " + path.string();
      return false;
    }
    if (package.info().metadata.content_type != XboxContentType::TitleUpdate) {
      error = "package is not a title update: " + path.string();
      return false;
    }
    std::vector<DirectoryEntry> entries;
    if (package.list("", entries) != FsError::None) {
      error = "unable to list title update package: " + path.string();
      return false;
    }
    const auto patch = std::find_if(entries.begin(), entries.end(), [](const DirectoryEntry& entry) {
      return !entry.info.is_directory && same_name(entry.name, "default.xexp");
    });
    if (patch == entries.end() || patch->info.size > kMaxPatchBytes) {
      error = "title update package holds no default.xexp: " + path.string();
      return false;
    }
    if (read_all(package, patch->name, out) != FsError::None) {
      error = "unable to read default.xexp from title update package: " + path.string();
      return false;
    }
    return true;
  }

  const std::string_view text(magic.data(), magic.size());
  if (text != "XEX2" && text != "XEX1") {
    error = "title update is neither a package nor a XEX patch: " + path.string();
    return false;
  }
  const auto size = std::filesystem::file_size(path, ec);
  if (ec || size > kMaxPatchBytes) {
    error = "title update file size is invalid: " + path.string();
    return false;
  }
  std::ifstream file(path, std::ios::binary);
  out.resize(static_cast<std::size_t>(size));
  if (!file.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(out.size()))) {
    error = "unable to read title update: " + path.string();
    out.clear();
    return false;
  }
  return true;
}

}  // namespace xenon::filesystem

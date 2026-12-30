// Unpacking a single-program package.

#include <algorithm>
#include <system_error>

#include "support/utf8_path.hpp"
#include "xenon_package/archive.hpp"
#include "xenon_player/player.hpp"

namespace xenon::player {
namespace {

namespace fs = std::filesystem;
using package::Manifest;
using tool_support::path_text;
using tool_support::text_path;

constexpr const char* kStaging = ".unpacking";

bool complete(const fs::path& folder, const Manifest& manifest) {
  std::error_code ec;
  return std::all_of(manifest.files.begin(), manifest.files.end(),
                     [&](const auto& file) { return fs::is_regular_file(folder / text_path(file), ec); });
}

}  // namespace

std::optional<fs::path> install_carried_package(const fs::path& program, const Report& report) {
  package::AppendedArchive carried;
  if (!package::find_appended_archive(program, carried)) return std::nullopt;
  const package::ArchiveReader archive(program, carried.start, carried.size);
  const auto manifest_text = archive.read_text(package::kManifestFile);
  const auto manifest = package::parse_manifest(manifest_text);
  const auto folder = program.parent_path() / text_path(package::safe_file_name(manifest.name));

  std::error_code ec;
  std::vector<std::string> old_files;
  if (fs::exists(folder, ec)) {
    if (!fs::is_directory(folder, ec)) throw std::runtime_error(path_text(folder) + " is in the way; rename or move it.");
    const auto installed_file = folder / package::kManifestFile;
    if (fs::is_regular_file(installed_file, ec)) {
      const auto installed = package::load_manifest(installed_file);
      if (installed.module_id != manifest.module_id || installed.name != manifest.name)
        throw std::runtime_error(path_text(folder) + " holds another package; rename or move it.");
      if (package::to_json(installed).dump() == package::to_json(manifest).dump() && complete(folder, installed))
        return folder;
      old_files = installed.files;
    } else if (!fs::is_empty(folder, ec) && !fs::is_directory(folder / kStaging, ec)) {
      throw std::runtime_error("The folder " + path_text(folder) +
                               " already exists and was not made by this program; rename or move it.");
    }
  }

  // Everything is unpacked and checked before anything installed changes.
  report("Unpacking " + manifest.name + " " + manifest.package_version + ".");
  const auto staging = folder / kStaging;
  fs::remove_all(staging);
  auto listed = manifest.files;
  std::sort(listed.begin(), listed.end());
  for (const auto& entry : archive.entries()) {
    if (!std::binary_search(listed.begin(), listed.end(), entry.name))
      throw std::runtime_error("The package holds a file it does not list; download it again.");
    const auto file = staging / text_path(entry.name);
    fs::create_directories(file.parent_path());
    archive.extract(entry.name, file);
  }
  if (!complete(staging, manifest)) throw std::runtime_error("The package is incomplete; download it again.");

  // The manifest is replaced last, so a power cut before that is seen as an
  // unfinished installation and repeated.
  for (const auto& file : manifest.files) {
    if (file == package::kManifestFile) continue;
    const auto target = folder / text_path(file);
    fs::create_directories(target.parent_path());
    fs::rename(staging / text_path(file), target);
  }
  for (const auto& file : old_files)
    if (!std::binary_search(listed.begin(), listed.end(), file)) fs::remove(folder / text_path(file), ec);
  fs::rename(staging / package::kManifestFile, folder / package::kManifestFile);
  fs::remove_all(staging, ec);
  return folder;
}

}  // namespace xenon::player

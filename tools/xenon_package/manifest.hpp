#pragma once

// xenon-package.json: what a packaged game holds and needs. The packager
// writes it and the player program reads it.

#include <cstdint>
#include <filesystem>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "xenon/core/json.hpp"

namespace xenon::package {

inline constexpr const char* kManifestFile = "xenon-package.json";

struct ManifestError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

struct Manifest {
  std::string name;             // "Ace Combat 6 at 120 fps"
  std::string package_version;  // "1.2.0"
  std::string repository;       // GitHub "owner/name", or empty
  std::string notes;            // the maker's own text for README.txt

  std::string game;  // the game's name
  std::uint32_t title_id{};
  // The effective-image hashes of the executables the module was compiled
  // from (xbox::format_effective_image_hash).
  std::vector<std::string> executables;
  bool needs_title_update{};

  std::string module_id;
  std::string module_name;
  std::string module_version;

  // Paths within the package, with '/'.
  std::string player;
  std::string runtime_host;
  std::string native_extension;

  // Launch configuration fields (docs/runtime/RUNTIME_HOST.md) and environment
  // variables the game starts with.
  core::JsonValue launch{core::JsonValue::make_object()};
  std::map<std::string, std::string> environment;

  // Every packed file, so an upgrade knows which ones are its own to replace.
  std::vector<std::string> files;
};

[[nodiscard]] core::JsonValue to_json(const Manifest& manifest);
// Checks everything the player relies on.
[[nodiscard]] Manifest parse_manifest(std::string_view text);
[[nodiscard]] Manifest load_manifest(const std::filesystem::path& file);

// Reads {"launch": {...}, "env": {...}} into the manifest. Fields the player
// decides itself, such as paths, are refused.
void apply_settings(Manifest& manifest, const core::JsonValue& settings);

// `name` as a file or folder name every system accepts, keeping what it can.
[[nodiscard]] std::string safe_file_name(std::string_view name);

[[nodiscard]] std::string title_id_text(std::uint32_t title_id);
[[nodiscard]] bool is_version(std::string_view text);  // 1.2.0, 1.2.0-beta.1

// How RecompLauncher sets the package up and starts it (its documented
// recomplauncher.json format, version 1).
[[nodiscard]] core::JsonValue recomplauncher_manifest(const Manifest& manifest);
[[nodiscard]] std::string readme_text(const Manifest& manifest);

}  // namespace xenon::package

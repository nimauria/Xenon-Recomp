#pragma once

// Builds a packaged game: Xenon's runtime, one prepared game module and the
// player program, as a zip or a single program. Never game files: whoever
// receives it adds their own disc image and add-ons (tools/xenon_player).

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "xenon_package/manifest.hpp"

namespace xenon::package {

struct BuildError : std::runtime_error {
  using std::runtime_error::runtime_error;
};
// A file that is, or carries, part of a game.
struct GameContentError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

enum class Format { Zip, Program };

struct BuildOptions {
  std::filesystem::path module_folder;     // the module package: xenon-module.json, xenon-analysis
  std::filesystem::path native_extension;  // what xenon-prepare built from it
  std::filesystem::path runtime_folder;    // holds xenon_runtime_host
  std::filesystem::path player;            // the player program
  std::filesystem::path licenses;          // license texts of everything in the runtime folder
  std::vector<std::filesystem::path> redistributables;
  std::filesystem::path output;
  Format format{Format::Zip};
  bool overwrite{false};

  std::string name;
  std::string game;  // the game's name; the module's registry entry or name when empty
  std::string package_version;
  std::string repository;
  std::string notes;
  std::optional<core::JsonValue> settings;
};

struct BuildResult {
  Manifest manifest;
  std::filesystem::path output;
  std::uint64_t size{};
};

[[nodiscard]] BuildResult build_package(const BuildOptions& options);

struct Verification {
  Manifest manifest;
  Format format{Format::Zip};
  std::uint64_t unpacked_size{};
};

// Checks a finished package: its manifest, that it holds exactly the files it
// lists, every file's CRC, and that none of them is game content.
[[nodiscard]] Verification verify_package(const std::filesystem::path& file);

// Whether a file is Xbox 360 game content, by what it contains and not by its
// name: a disc image, an executable or its update, or a package from a console.
[[nodiscard]] bool is_game_content(const std::filesystem::path& file);

}  // namespace xenon::package

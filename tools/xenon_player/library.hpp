#pragma once

// The player's own game files: finding them where they were dropped, moving
// them into a tidy folder each, and choosing what the packaged module runs.

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "xenon_package/manifest.hpp"

namespace xenon::player {

struct LibraryFolders {
  std::filesystem::path root;  // holds Game, DLC and Updates
  // Where files may have been dropped: the package's folder, and that of a
  // single-program package. Only what is recognised is moved.
  std::vector<std::filesystem::path> drops;
};

// What was moved, and what was left alone and why, one line each.
using Report = std::function<void(const std::string& line)>;

// Moves the package's game, its add-ons and title updates from the drop
// folders to Game, DLC/<add-on name> and Updates/<update name>. Files are
// recognised by their contents. Nothing is overwritten or deleted, and other
// games' files stay where they are.
void organise(const package::Manifest& manifest, const LibraryFolders& folders, const Report& report);

// Files named on the command line, used where they are.
struct GivenFiles {
  std::optional<std::filesystem::path> game;
  std::optional<std::filesystem::path> update;
  std::vector<std::pair<std::string, std::filesystem::path>> add_ons;  // argument id, file
};

struct Selection {
  std::filesystem::path game;
  std::optional<std::filesystem::path> update;
  std::vector<std::filesystem::path> add_ons;  // beyond what is in DLC
};

// A choice that cannot be made. `input` says which file is the matter:
// "game", "update" or an add-on's argument id.
struct SelectionError {
  std::string input;
  std::string message;
  bool missing{};  // nothing was found, rather than something unusable
};

// The disc copy, with the title update when the module was made for the
// updated game, whose code is exactly what the module was compiled from.
[[nodiscard]] bool select(const package::Manifest& manifest, const LibraryFolders& folders,
                          const GivenFiles& given, Selection& selection, SelectionError& error);

}  // namespace xenon::player

#pragma once

// Starting a packaged game: the steps of the player program, apart from how
// it talks to the person (main.cpp).

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "xenon_package/manifest.hpp"
#include "xenon_player/library.hpp"

namespace xenon::player {

struct Options {
  // Only check that everything is in place, reporting the way RecompLauncher
  // reads it ("progress 0.5 text", "wrong-input id reason").
  bool prepare{false};
  bool organise_only{false};
  bool help{false};
  std::optional<std::filesystem::path> data;  // saves, screenshots, logs
  std::vector<std::filesystem::path> drops;   // more folders to take files from
  GivenFiles given;
};

inline constexpr const char* kUsage =
    "options: --game=<disc image or folder>  play this copy where it is\n"
    "         --update=<file>                with this title update\n"
    "         --dlc<N>=<file>                and this add-on (--dlc1=, --dlc2=, ...)\n"
    "         --data=<folder>                keep saves, screenshots and logs here\n"
    "         --source-dir=<folder>          also take files from this folder\n"
    "         --organise                     sort the files into folders and stop\n"
    "         --prepare                      check that everything is ready and stop\n";

[[nodiscard]] bool parse_options(const std::vector<std::string>& arguments, Options& options, std::string& error);

enum class Outcome {
  Finished,    // played and closed, or ready
  NeedsFiles,  // a file is missing or not the right one
  Failed,
};

struct Result {
  Outcome outcome{Outcome::Finished};
  std::string message;     // for the person; empty when there is nothing to say
  std::string input;       // the file it is about, as in SelectionError
  std::filesystem::path log;
};

struct Session {
  package::Manifest manifest;
  std::filesystem::path root;  // the package's folder
  std::filesystem::path data;

  [[nodiscard]] LibraryFolders folders(const Options& options) const;
};

// The package this program belongs to. Data goes beside the game, or to the
// user's own data folder when the package's folder cannot be written.
[[nodiscard]] Session open_session(const std::filesystem::path& root, const Options& options);

// The launch configuration for xenon_runtime_host (docs/runtime/RUNTIME_HOST.md).
[[nodiscard]] core::JsonValue launch_configuration(const Session& session, const Selection& selection);

// Sorts the files, checks them and, unless only that was asked for, runs the
// game until it closes.
[[nodiscard]] Result run(const Session& session, const Options& options, const Report& report);

// A single-program package installs itself as an ordinary one beside itself,
// in a folder with the package's name, and returns that folder. A newer
// package replaces an older one's files and nothing else. Nothing when this
// program carries no package.
[[nodiscard]] std::optional<std::filesystem::path> install_carried_package(
    const std::filesystem::path& program, const Report& report);

// Runs a program with `arguments` and waits; its exit code. Throws when it
// cannot be started.
int run_program(const std::filesystem::path& program, const std::vector<std::string>& arguments,
                const std::filesystem::path& working_folder);

}  // namespace xenon::player

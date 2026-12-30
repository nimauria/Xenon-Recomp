#pragma once

// Finds what a game preparation builds with - Xenon's source tree, CMake,
// Ninja, the native C++ compiler - on the machine it runs on. Nothing here is
// recorded when Xenon is compiled: a checkout that was moved, or a tool copied
// to another PC, still finds its tools.
//
// Each is looked for in the same order: the environment variable that names
// it, the CMake build tree the tool was built in (its CMakeCache.txt), PATH,
// then the platform's installed toolchains.

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace xenon::recomp {

// The machine being searched. Tests substitute their own.
struct ToolchainHost {
  std::function<std::string(const char* name)> environment;
  std::filesystem::path executable_directory;
  // The Visual Studio installations with the C++ tools, newest first.
  std::function<std::vector<std::filesystem::path>()> visual_studio_roots;
};

[[nodiscard]] ToolchainHost this_toolchain_host();

// What a CMakeCache.txt records about the build tree it belongs to.
struct BuildTreeRecord {
  std::filesystem::path source_root;
  std::filesystem::path cmake;
  std::filesystem::path cxx_compiler;
  std::filesystem::path make_program;
};

// The build tree holding `directory`: the nearest CMakeCache.txt in it or in
// one of its four parents.
[[nodiscard]] std::optional<BuildTreeRecord> find_build_tree(const std::filesystem::path& directory);

[[nodiscard]] bool is_xenon_source_tree(const std::filesystem::path& directory);

// The first file called `name` (".exe" is added on Windows) in `path_list`,
// a PATH-style list.
[[nodiscard]] std::optional<std::filesystem::path> find_program(std::string_view name,
                                                                std::string_view path_list);

// $XENON_RECOMP_ROOT, the build tree's source, a source tree above the
// executable, or one installed at ../share/xenon/source.
[[nodiscard]] std::optional<std::filesystem::path> find_xenon_source(const ToolchainHost& host);
// $XENON_CMAKE_COMMAND, ...
[[nodiscard]] std::optional<std::filesystem::path> find_cmake(const ToolchainHost& host);
// $XENON_NINJA, ...
[[nodiscard]] std::optional<std::filesystem::path> find_ninja(const ToolchainHost& host);
// $XENON_NATIVE_COMPILER, the build tree's compiler, then cl.exe on Windows
// and $CXX, c++, clang++ or g++ elsewhere.
[[nodiscard]] std::optional<std::filesystem::path> find_native_compiler(const ToolchainHost& host);

using EnvironmentChanges = std::vector<std::pair<std::string, std::string>>;

// The variables a Visual Studio developer prompt sets that this process does
// not have. cl.exe and the linker find the standard library and Windows SDK
// only through them, and a program started from the desktop has none. Empty
// when the environment is already set up, off Windows, or without Visual
// Studio.
[[nodiscard]] EnvironmentChanges missing_developer_environment(const ToolchainHost& host);
void apply_environment(const EnvironmentChanges& changes);

// The variables in `after` (the text of cmd's `set`, one NAME=value a line)
// that `current` has no equal value for.
[[nodiscard]] EnvironmentChanges changed_environment(
    std::string_view after, const std::function<std::string(const char* name)>& current);

}  // namespace xenon::recomp

#pragma once

// The native programs and libraries a package needs.

#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace xenon::package {

struct BinaryError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// The DLLs a Windows program or library names in its import and delay-import
// tables, as written there.
[[nodiscard]] std::vector<std::string> imported_libraries(const std::filesystem::path& file);

// Everything that has to be beside `programs` for them to start on another
// PC: the libraries they import, directly or through each other, and the ones
// Xenon loads by name, taken from `runtime_folder` or, for the Visual C++
// runtime, from `redistributables`. Libraries that are part of Windows are
// left out; one that is neither is an error.
[[nodiscard]] std::vector<std::filesystem::path> companion_libraries(
    const std::vector<std::filesystem::path>& programs, const std::filesystem::path& runtime_folder,
    const std::vector<std::filesystem::path>& redistributables);

// Visual Studio's redistributable C++ runtime folders on this PC.
[[nodiscard]] std::vector<std::filesystem::path> installed_redistributables();

// The game versions a prepared module was compiled from, asked of the module
// itself (Xenon_SupportedExecutableRevisions).
[[nodiscard]] std::vector<std::string> supported_executables(const std::filesystem::path& module);

}  // namespace xenon::package

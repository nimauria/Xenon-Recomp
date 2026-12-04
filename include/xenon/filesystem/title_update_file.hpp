#pragma once

// A title update as people have it on disk.

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace xenon::filesystem {

// True when the file begins like an XContent package (CON, LIVE or PIRS).
[[nodiscard]] bool is_xcontent_package_file(const std::filesystem::path& path);

// The patch of the title update at `path`: either the package the console
// downloads (a title-update STFS package holding default.xexp at its root) or
// a XEX patch file itself. xbox::apply_title_update() takes the result.
[[nodiscard]] bool read_title_update_payload(const std::filesystem::path& path,
                                             std::vector<std::byte>& out, std::string& error);

}  // namespace xenon::filesystem

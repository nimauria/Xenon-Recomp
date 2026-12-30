#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "xenon/filesystem/types.hpp"

namespace xenon::filesystem {

// Produces a canonical guest path using '\\' separators. Dot components are
// removed and attempts to walk above the supplied root are rejected.
[[nodiscard]] FsError normalize_guest_path(std::string_view input,
                                           std::string& output,
                                           bool allow_relative = true);

[[nodiscard]] bool guest_path_equal(std::string_view lhs,
                                    std::string_view rhs) noexcept;
[[nodiscard]] bool guest_path_has_prefix(std::string_view path,
                                         std::string_view prefix) noexcept;
[[nodiscard]] bool guest_path_is_absolute(std::string_view path) noexcept;
[[nodiscard]] bool guest_wildcard_match(std::string_view pattern,
                                        std::string_view value) noexcept;
[[nodiscard]] std::string guest_path_key(std::string_view path);

// Guest file names are 8-bit strings and may hold any byte. These two
// functions map one name (not a whole path) to the host and back without
// depending on the PC's code page, and never throw on an unusual byte. On
// Windows a byte is its Windows-1252 character, or the control character of
// the same value where Windows-1252 has none; elsewhere bytes are kept as is.
[[nodiscard]] std::filesystem::path host_name_from_guest(std::string_view name);
// Empty when the host name has a character no guest name can express.
[[nodiscard]] std::optional<std::string> guest_name_from_host(
    const std::filesystem::path& name);

}  // namespace xenon::filesystem

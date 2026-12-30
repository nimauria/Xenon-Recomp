#pragma once

// Paths as UTF-8 text, whatever the process's code page.

#include <filesystem>
#include <string>
#include <string_view>

namespace xenon::tool_support {

inline std::string path_text(const std::filesystem::path& path) {
  const auto text = path.u8string();
  return {text.begin(), text.end()};
}

inline std::string generic_path_text(const std::filesystem::path& path) {
  const auto text = path.generic_u8string();
  return {text.begin(), text.end()};
}

inline std::filesystem::path text_path(std::string_view text) {
  return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

}  // namespace xenon::tool_support

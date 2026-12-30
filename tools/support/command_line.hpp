#pragma once

// Windows command lines, which are one string that each program splits again.

#include <string>
#include <vector>

namespace xenon::tool_support {

// `args` as one command line that the C runtime splits back into `args`.
inline std::string quote_windows_command_line(const std::vector<std::string>& args) {
  std::string line;
  for (const auto& arg : args) {
    if (!line.empty()) line += ' ';
    line += '"';
    std::size_t backslashes = 0;
    for (const char c : arg) {
      // Backslashes are literal except before a quote, where they pair up.
      if (c == '"') line.append(backslashes + 1, '\\');
      backslashes = c == '\\' ? backslashes + 1 : 0;
      line += c;
    }
    line.append(backslashes, '\\');
    line += '"';
  }
  return line;
}

}  // namespace xenon::tool_support

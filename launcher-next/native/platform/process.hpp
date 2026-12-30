#pragma once
#include <chrono>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
namespace xenon::launcher_next {
struct ProcessRequest {
  std::filesystem::path executable, working_directory;
  std::vector<std::string> arguments; // UTF-8, passed as an argument vector; no shell is involved
  std::vector<std::pair<std::string, std::string>> environment; // added to the inherited one
  std::function<void(std::string_view)> output;                 // stdout and stderr, in order
  std::function<bool()> cancelled;
  std::function<void()> request_stop; // cooperative stop, issued once before the tree is killed
  std::function<void()> poll;         // called on the calling thread while the child runs
  std::chrono::milliseconds stop_grace{0};
  std::chrono::milliseconds timeout{0}; // zero means no limit
};
struct ProcessOutcome {
  int exit_code = -1;
  bool cancelled = false;
  bool timed_out = false;
};
// Runs a child to completion and ends its whole process tree. Throws if it cannot be started.
ProcessOutcome run_process(const ProcessRequest &request);
// Replaces invalid UTF-8 with U+FFFD so tool output can always be serialised.
std::string utf8_text(std::string_view bytes);
// The command line for display and copying; execution never goes through it.
std::string display_command(const std::filesystem::path &executable,
                            const std::vector<std::string> &arguments);
} // namespace xenon::launcher_next

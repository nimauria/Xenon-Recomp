#pragma once
#include "state_file.hpp"
#include <filesystem>
#include <string>
#include <vector>
namespace xenon::launcher_next {
struct ToolInvocation {
  std::vector<std::string> arguments; // UTF-8 argument vector, without the executable
  std::filesystem::path output_folder; // first place the tool was asked to write, if any
  bool writes = false;                 // needs the user's confirmation
};
const Json &developer_tool(const std::string &id);
const Json &developer_tool_definitions_list();
// Turns form values into arguments exactly as contracts/developer-tools.json describes them.
ToolInvocation build_tool_arguments(const Json &definition, const Json &values);
std::string executable_name(const std::string &stem);
struct ToolLocation {
  std::filesystem::path path;
  std::string source; // "override", "saved", "runtime-host", "launcher" or empty when not found
  std::string problem;
};
struct ToolSearch {
  std::filesystem::path override_path, saved_path, tools_directory, runtime_host,
      launcher_directory, source_checkout;
};
// An explicit override or saved path that no longer exists is an error, never silently replaced.
ToolLocation find_prepare_tool(const ToolSearch &search);
std::filesystem::path find_native_tool(const ToolSearch &search, const std::string &stem);
std::filesystem::path find_python(const std::filesystem::path &configured);
} // namespace xenon::launcher_next

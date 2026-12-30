#include "developer_tools.hpp"
#include "catalogues.hpp"
#include <algorithm>
#include <cstdlib>
#include <regex>
namespace xenon::launcher_next {
namespace fs = std::filesystem;
namespace {
std::string label(const Json &argument) {
  return argument.value("flag", argument.at("id").get<std::string>());
}
bool present(const Json &values, const std::string &id) {
  if (!values.contains(id))
    return false;
  const auto &value = values.at(id);
  if (value.is_boolean())
    return value.get<bool>();
  if (value.is_array())
    return !value.empty();
  if (value.is_string())
    return !value.get<std::string>().empty();
  throw std::runtime_error("Invalid value for " + id);
}
std::string checked_text(const Json &argument, const Json &value) {
  const auto text = value.get<std::string>();
  const auto name = label(argument);
  const auto kind = argument.at("kind").get<std::string>();
  const auto type = kind == "positional" ? argument.value("value", "text") : kind;
  if (text.empty() || text.size() > 32768 || text.find('\0') != std::string::npos ||
      text.find_first_of("\r\n") != std::string::npos)
    throw std::runtime_error("Invalid value for " + name);
  if (kind == "positional" && text.front() == '-')
    throw std::runtime_error(name + " must not begin with '-'");
  if ((type == "file" || type == "folder" || type == "path") && !fs::u8path(text).is_absolute())
    throw std::runtime_error("Use an absolute path for " + name);
  if (type == "number" &&
      (text.size() > 12 || text.find_first_not_of("0123456789") != std::string::npos))
    throw std::runtime_error(name + " must be a whole number");
  if (type == "choice") {
    const auto &choices = argument.at("choices");
    if (std::find(choices.begin(), choices.end(), Json(text)) == choices.end())
      throw std::runtime_error("Choose a listed value for " + name);
  }
  if (argument.contains("pattern") &&
      !std::regex_match(text, std::regex(argument.at("pattern").get<std::string>())))
    throw std::runtime_error("The value for " + name + " has the wrong format");
  return text;
}
fs::path existing_file(const fs::path &directory, const std::string &stem) {
  if (directory.empty())
    return {};
  std::error_code error;
  const auto path = directory / fs::u8path(executable_name(stem));
  return fs::is_regular_file(path, error) ? path : fs::path{};
}
std::vector<fs::path> tool_directories(const ToolSearch &search) {
  std::vector<fs::path> result{search.tools_directory};
  if (!search.runtime_host.empty()) {
    // Development builds keep the runtime host one folder below the tools.
    result.push_back(search.runtime_host.parent_path());
    result.push_back(search.runtime_host.parent_path().parent_path());
  }
  result.push_back(search.launcher_directory);
  if (!search.source_checkout.empty()) {
    std::error_code error;
    std::vector<fs::path> builds;
    for (fs::directory_iterator it(search.source_checkout / "build", error), end;
         !error && it != end; it.increment(error))
      if (it->is_directory(error))
        builds.push_back(it->path());
    std::sort(builds.begin(), builds.end());
    // Release builds first.
    std::stable_partition(builds.begin(), builds.end(), [](const fs::path &path) {
      return path.filename().u8string().find(u8"release") != std::u8string::npos;
    });
    result.insert(result.end(), builds.begin(), builds.end());
  }
  return result;
}
std::string environment(const char *name) {
#ifdef _WIN32
  char *value = nullptr;
  std::size_t size = 0;
  if (_dupenv_s(&value, &size, name) != 0 || !value)
    return {};
  const std::string result = value;
  std::free(value);
  return result;
#else
  const auto *value = std::getenv(name);
  return value ? value : "";
#endif
}
} // namespace
std::string executable_name(const std::string &stem) {
#ifdef _WIN32
  return stem + ".exe";
#else
  return stem;
#endif
}
const Json &developer_tool_definitions_list() {
  return developer_tool_definitions().at("tools");
}
const Json &developer_tool(const std::string &id) {
  for (const auto &tool : developer_tool_definitions().at("tools"))
    if (tool.at("id") == id)
      return tool;
  throw std::runtime_error("Unknown developer tool");
}
ToolInvocation build_tool_arguments(const Json &definition, const Json &values) {
  if (!values.is_object())
    throw std::runtime_error("Tool values must be an object");
  const auto &arguments = definition.at("arguments");
  for (auto field = values.begin(); field != values.end(); ++field)
    if (std::none_of(arguments.begin(), arguments.end(),
                     [&](const Json &row) { return row.at("id") == field.key(); }))
      throw std::runtime_error("Unknown tool argument: " + field.key());
  ToolInvocation result;
  result.writes = definition.value("modifies", false);
  for (const auto &argument : arguments) {
    const auto id = argument.at("id").get<std::string>();
    const auto name = label(argument);
    const auto kind = argument.at("kind").get<std::string>();
    if (!present(values, id)) {
      bool required = argument.value("required", false);
      if (argument.contains("requiredUnless")) {
        required = true;
        for (const auto &other : argument.at("requiredUnless"))
          if (present(values, other.get<std::string>()))
            required = false;
      }
      if (required)
        throw std::runtime_error(name + " is required");
      continue;
    }
    for (const auto &other : argument.value("excludes", Json::array()))
      if (present(values, other.get<std::string>()))
        throw std::runtime_error(name + " cannot be combined with " + other.get<std::string>());
    if (kind == "flag") {
      if (!values.at(id).is_boolean())
        throw std::runtime_error("Invalid value for " + name);
      result.arguments.push_back(argument.at("flag"));
      continue;
    }
    const auto &value = values.at(id);
    const bool repeat = argument.value("repeat", false);
    const auto count = argument.value("count", 1);
    Json list = value.is_array() ? value : Json::array({value});
    if (list.size() > 64 || (!repeat && list.size() != static_cast<std::size_t>(count)))
      throw std::runtime_error(name + " takes " + std::to_string(count) + " value(s)");
    if (count > 1)
      result.arguments.push_back(argument.at("flag"));
    for (const auto &item : list) {
      const auto text = checked_text(argument, item);
      if (kind != "positional" && count == 1)
        result.arguments.push_back(argument.at("flag"));
      result.arguments.push_back(text);
      if (argument.value("writes", false)) {
        result.writes = true;
        if (result.output_folder.empty()) {
          const auto type = kind == "positional" ? argument.value("value", "") : kind;
          result.output_folder =
              type == "folder" ? fs::u8path(text) : fs::u8path(text).parent_path();
        }
      }
    }
  }
  return result;
}
ToolLocation find_prepare_tool(const ToolSearch &search) {
  std::error_code error;
  for (const auto &[path, source] : {std::pair{search.override_path, "override"},
                                     std::pair{search.saved_path, "saved"}})
    if (!path.empty()) {
      if (fs::is_regular_file(path, error))
        return {path, source, ""};
      return {{}, "", std::string("The ") + source + " xenon-prepare path no longer exists"};
    }
  for (const auto &[directory, source] :
       {std::pair{search.runtime_host.parent_path(), "runtime-host"},
        std::pair{search.runtime_host.parent_path().parent_path(), "runtime-host"},
        std::pair{search.launcher_directory, "launcher"},
        std::pair{search.tools_directory, "saved"}})
    if (const auto path = existing_file(directory, "xenon-prepare"); !path.empty())
      return {path, source, ""};
  return {{}, "", "xenon-prepare was not found beside the runtime host or the launcher. Choose it "
                  "under Developer tools."};
}
fs::path find_native_tool(const ToolSearch &search, const std::string &stem) {
  for (const auto &directory : tool_directories(search))
    if (const auto path = existing_file(directory, stem); !path.empty())
      return path;
  return {};
}
fs::path find_python(const fs::path &configured) {
  std::error_code error;
  if (!configured.empty())
    return fs::is_regular_file(configured, error) ? configured : fs::path{};
  const auto paths = environment("PATH");
#ifdef _WIN32
  constexpr char separator = ';';
  const std::vector<std::string> names{"py", "python", "python3"};
#else
  constexpr char separator = ':';
  const std::vector<std::string> names{"python3", "python"};
#endif
  for (const auto &name : names)
    for (std::size_t start = 0; start <= paths.size();) {
      auto end = paths.find(separator, start);
      if (end == std::string::npos)
        end = paths.size();
      const auto directory = paths.substr(start, end - start);
      start = end + 1;
      // The Windows Store aliases only print an installation hint.
      if (directory.empty() || directory.find("WindowsApps") != std::string::npos)
        continue;
      if (const auto path = existing_file(fs::path(directory), name); !path.empty())
        return path;
    }
  return {};
}
} // namespace xenon::launcher_next

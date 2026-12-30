#include "xenon/recomp/build_toolchain.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <system_error>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace xenon::recomp {
namespace {

namespace fs = std::filesystem;

#if defined(_WIN32)
constexpr char kPathSeparator = ';';
#else
constexpr char kPathSeparator = ':';
#endif

bool is_file(const fs::path& path) {
  std::error_code ec;
  return !path.empty() && fs::is_regular_file(path, ec);
}

std::string process_environment(const char* name) {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)  // read-only lookup on the preparing thread
#endif
  const char* value = std::getenv(name);
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
  return value ? std::string(value) : std::string();
}

fs::path executable_directory() {
#if defined(_WIN32)
  std::wstring path(32768, L'\0');
  const DWORD length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  path.resize(length);
  return fs::path(path).parent_path();
#elif defined(__APPLE__)
  std::string path(4096, '\0');
  auto size = static_cast<std::uint32_t>(path.size());
  if (_NSGetExecutablePath(path.data(), &size) != 0) return {};
  path.resize(path.find('\0'));
  std::error_code ec;
  return fs::weakly_canonical(path, ec).parent_path();
#else
  std::error_code ec;
  return fs::read_symlink("/proc/self/exe", ec).parent_path();
#endif
}

#if defined(_WIN32)
struct HandleCloser {
  void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using UniqueHandle = std::unique_ptr<void, HandleCloser>;

// What a program writes to its standard output. No shell and no console
// window: the launcher runs this without either.
std::string program_output(std::wstring command_line) {
  SECURITY_ATTRIBUTES inheritable{sizeof(inheritable), nullptr, TRUE};
  HANDLE read_end = nullptr;
  HANDLE write_end = nullptr;
  if (!CreatePipe(&read_end, &write_end, &inheritable, 0)) return {};
  const UniqueHandle reader(read_end);
  UniqueHandle writer(write_end);
  SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdOutput = write_end;
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(nullptr, command_line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                      nullptr, &startup, &process))
    return {};
  const UniqueHandle child(process.hProcess);
  const UniqueHandle thread(process.hThread);
  // The child holds the only writing end now, so its exit ends the reading.
  writer.reset();
  std::string bytes;
  char buffer[4096];
  DWORD count = 0;
  while (ReadFile(read_end, buffer, sizeof(buffer), &count, nullptr) && count != 0)
    bytes.append(buffer, count);
  WaitForSingleObject(process.hProcess, INFINITE);
  return bytes;
}

// The output of cmd.exe's own commands. /u makes it UTF-16, so every value
// survives whatever the console's code page is.
std::string cmd_output(const std::wstring& command) {
  // /s: cmd strips exactly the outer quotes, leaving `command` with its own.
  const auto bytes = program_output(L"cmd.exe /d /u /s /c \"" + command + L"\"");
  const auto* wide = reinterpret_cast<const wchar_t*>(bytes.data());
  const auto wide_length = static_cast<int>(bytes.size() / sizeof(wchar_t));
  if (wide_length == 0) return {};
  // The narrow environment functions use the process code page.
  std::string text(static_cast<std::size_t>(
                       WideCharToMultiByte(CP_ACP, 0, wide, wide_length, nullptr, 0, nullptr, nullptr)),
                   '\0');
  WideCharToMultiByte(CP_ACP, 0, wide, wide_length, text.data(), static_cast<int>(text.size()), nullptr,
                      nullptr);
  return text;
}
#endif

std::vector<fs::path> query_visual_studio() {
  std::vector<fs::path> roots;
#if defined(_WIN32)
  // vswhere's own location is fixed by Microsoft for every version since 2017.
  for (const char* variable : {"ProgramFiles(x86)", "ProgramFiles"}) {
    const auto program_files = process_environment(variable);
    if (program_files.empty()) continue;
    const auto vswhere = fs::path(program_files) / "Microsoft Visual Studio/Installer/vswhere.exe";
    if (!is_file(vswhere)) continue;
#if defined(_M_ARM64)
    const std::wstring component = L"Microsoft.VisualStudio.Component.VC.Tools.ARM64";
#else
    const std::wstring component = L"Microsoft.VisualStudio.Component.VC.Tools.x86.x64";
#endif
    const auto text = program_output(L"\"" + fs::path(vswhere).make_preferred().wstring() +
                                         L"\" -sort -prerelease -products * -requires " + component +
                                         L" -property installationPath -utf8");
    std::size_t begin = 0;
    while (begin < text.size()) {
      const auto end = std::min(text.find('\n', begin), text.size());
      auto line = text.substr(begin, end - begin);
      while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
      if (!line.empty()) roots.push_back(fs::path(std::u8string(line.begin(), line.end())));
      begin = end + 1;
    }
    if (!roots.empty()) break;
  }
#endif
  return roots;
}

// vswhere takes a noticeable moment, and the answer does not change.
std::vector<fs::path> installed_visual_studio() {
  static const auto roots = query_visual_studio();
  return roots;
}

// The directories below `parent`, newest version-like name first.
std::vector<fs::path> newest_first(const fs::path& parent) {
  std::vector<fs::path> directories;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(parent, ec))
    if (entry.is_directory(ec)) directories.push_back(entry.path());
  const auto numbers = [](const fs::path& path) {
    std::vector<unsigned long> parts;
    const auto name = path.filename().string();
    for (std::size_t i = 0; i < name.size();) {
      if (!std::isdigit(static_cast<unsigned char>(name[i]))) { ++i; continue; }
      std::size_t used = 0;
      parts.push_back(std::strtoul(name.c_str() + i, nullptr, 10));
      while (i + used < name.size() && std::isdigit(static_cast<unsigned char>(name[i + used]))) ++used;
      i += used;
    }
    return parts;
  };
  std::sort(directories.begin(), directories.end(),
            [&](const fs::path& a, const fs::path& b) { return numbers(a) > numbers(b); });
  return directories;
}

std::optional<fs::path> from_environment(const ToolchainHost& host, const char* name) {
  const auto value = host.environment(name);
  if (value.empty()) return std::nullopt;
  if (is_file(value)) return fs::path(value);
  return find_program(value, host.environment("PATH"));
}

// A CMake cache may hold a bare program name when one was configured with it.
std::optional<fs::path> recorded_program(const ToolchainHost& host, const fs::path& recorded) {
  if (recorded.empty()) return std::nullopt;
  if (recorded.is_absolute()) return is_file(recorded) ? std::optional(recorded) : std::nullopt;
  return find_program(recorded.string(), host.environment("PATH"));
}

}  // namespace

ToolchainHost this_toolchain_host() {
  return {process_environment, executable_directory(), installed_visual_studio};
}

std::optional<BuildTreeRecord> find_build_tree(const fs::path& directory) {
  auto candidate = directory;
  for (int level = 0; level < 5 && !candidate.empty(); ++level) {
    std::ifstream cache(candidate / "CMakeCache.txt", std::ios::binary);
    if (cache) {
      BuildTreeRecord record;
      std::string line;
      while (std::getline(cache, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto colon = line.find(':');
        const auto equals = line.find('=', colon == std::string::npos ? 0 : colon);
        if (colon == std::string::npos || equals == std::string::npos || line[0] == '#' || line[0] == '/')
          continue;
        const auto key = std::string_view(line).substr(0, colon);
        const auto value = fs::path(line.substr(equals + 1));
        if (key == "CMAKE_HOME_DIRECTORY") record.source_root = value;
        else if (key == "CMAKE_COMMAND") record.cmake = value;
        else if (key == "CMAKE_CXX_COMPILER") record.cxx_compiler = value;
        else if (key == "CMAKE_MAKE_PROGRAM") record.make_program = value;
      }
      return record;
    }
    if (candidate == candidate.parent_path()) break;
    candidate = candidate.parent_path();
  }
  return std::nullopt;
}

bool is_xenon_source_tree(const fs::path& directory) {
  return is_file(directory / "CMakeLists.txt") && is_file(directory / "tools/compilation_cache.py") &&
         is_file(directory / "include/xenon/recomp/driver.hpp") &&
         is_file(directory / "src/recomp/CMakeLists.txt");
}

std::optional<fs::path> find_program(std::string_view name, std::string_view path_list) {
  std::vector<std::string> names{std::string(name)};
#if defined(_WIN32)
  if (!fs::path(names[0]).has_extension()) names.insert(names.begin(), names[0] + ".exe");
#endif
  std::size_t begin = 0;
  while (begin <= path_list.size()) {
    const auto end = std::min(path_list.find(kPathSeparator, begin), path_list.size());
    auto directory = path_list.substr(begin, end - begin);
    if (directory.size() >= 2 && directory.front() == '"' && directory.back() == '"')
      directory = directory.substr(1, directory.size() - 2);
    if (!directory.empty())
      for (const auto& candidate : names)
        if (const auto path = fs::path(directory) / candidate; is_file(path)) return path;
    begin = end + 1;
  }
  return std::nullopt;
}

std::optional<fs::path> find_xenon_source(const ToolchainHost& host) {
  if (const auto value = host.environment("XENON_RECOMP_ROOT"); !value.empty())
    return is_xenon_source_tree(value) ? std::optional<fs::path>(value) : std::nullopt;
  if (const auto tree = find_build_tree(host.executable_directory);
      tree && is_xenon_source_tree(tree->source_root))
    return tree->source_root;
  auto candidate = host.executable_directory;
  while (!candidate.empty()) {
    if (is_xenon_source_tree(candidate)) return candidate;
    if (candidate == candidate.parent_path()) break;
    candidate = candidate.parent_path();
  }
  const auto installed = host.executable_directory.parent_path() / "share/xenon/source";
  if (is_xenon_source_tree(installed)) return installed;
  return std::nullopt;
}

std::optional<fs::path> find_cmake(const ToolchainHost& host) {
  if (auto path = from_environment(host, "XENON_CMAKE_COMMAND")) return path;
  if (const auto tree = find_build_tree(host.executable_directory))
    if (auto path = recorded_program(host, tree->cmake)) return path;
  if (auto path = find_program("cmake", host.environment("PATH"))) return path;
  for (const auto& root : host.visual_studio_roots())
    if (const auto path = root / "Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe";
        is_file(path))
      return path;
  return std::nullopt;
}

std::optional<fs::path> find_ninja(const ToolchainHost& host) {
  if (auto path = from_environment(host, "XENON_NINJA")) return path;
  if (const auto tree = find_build_tree(host.executable_directory)) {
    auto path = recorded_program(host, tree->make_program);
    // The tree may have been built with another generator (msbuild, make).
    if (path && path->stem().string().find("ninja") != std::string::npos) return path;
  }
  if (auto path = find_program("ninja", host.environment("PATH"))) return path;
  for (const auto& root : host.visual_studio_roots())
    if (const auto path = root / "Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe";
        is_file(path))
      return path;
  return std::nullopt;
}

std::optional<fs::path> find_native_compiler(const ToolchainHost& host) {
  if (auto path = from_environment(host, "XENON_NATIVE_COMPILER")) return path;
  if (const auto tree = find_build_tree(host.executable_directory))
    if (auto path = recorded_program(host, tree->cxx_compiler)) return path;
#if defined(_WIN32)
  if (auto path = find_program("cl", host.environment("PATH"))) return path;
#if defined(_M_ARM64)
  constexpr const char* kTools = "bin/Hostarm64/arm64/cl.exe";
#else
  constexpr const char* kTools = "bin/Hostx64/x64/cl.exe";
#endif
  for (const auto& root : host.visual_studio_roots())
    for (const auto& version : newest_first(root / "VC/Tools/MSVC"))
      if (const auto path = version / kTools; is_file(path)) return path;
#else
  if (auto path = from_environment(host, "CXX")) return path;
  for (const char* name : {"c++", "clang++", "g++"})
    if (auto path = find_program(name, host.environment("PATH"))) return path;
#endif
  return std::nullopt;
}

EnvironmentChanges changed_environment(
    std::string_view after, const std::function<std::string(const char* name)>& current) {
  EnvironmentChanges changes;
  std::size_t begin = 0;
  while (begin < after.size()) {
    const auto end = std::min(after.find('\n', begin), after.size());
    auto line = after.substr(begin, end - begin);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    begin = end + 1;
    // cmd lists its hidden per-drive directories as "=C:=C:\path".
    const auto equals = line.find('=');
    if (equals == std::string_view::npos || equals == 0) continue;
    const std::string name(line.substr(0, equals));
    if (name == "PROMPT") continue;
    if (std::string value(line.substr(equals + 1)); current(name.c_str()) != value)
      changes.emplace_back(name, std::move(value));
  }
  return changes;
}

EnvironmentChanges missing_developer_environment(const ToolchainHost& host) {
#if defined(_WIN32)
  if (!host.environment("INCLUDE").empty() && !host.environment("LIB").empty()) return {};
#if defined(_M_ARM64)
  constexpr const char* kScript = "VC/Auxiliary/Build/vcvarsarm64.bat";
#else
  constexpr const char* kScript = "VC/Auxiliary/Build/vcvars64.bat";
#endif
  for (const auto& root : host.visual_studio_roots()) {
    auto script = root / kScript;
    if (!is_file(script)) continue;
    auto changes = changed_environment(
        cmd_output(L"call \"" + script.make_preferred().wstring() + L"\" >nul 2>nul && set"),
        host.environment);
    const bool usable = std::any_of(changes.begin(), changes.end(),
                                    [](const auto& change) { return change.first == "INCLUDE"; });
    if (usable) return changes;
  }
#else
  static_cast<void>(host);
#endif
  return {};
}

void apply_environment(const EnvironmentChanges& changes) {
  for (const auto& [name, value] : changes) {
#if defined(_WIN32)
    _putenv_s(name.c_str(), value.c_str());
#else
    setenv(name.c_str(), value.c_str(), 1);
#endif
  }
}

}  // namespace xenon::recomp

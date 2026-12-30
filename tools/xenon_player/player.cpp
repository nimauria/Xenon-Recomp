#include "xenon_player/player.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>

#include "support/command_line.hpp"
#include "support/utf8_path.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace xenon::player {
namespace {

namespace fs = std::filesystem;
using core::JsonValue;
using tool_support::path_text;
using tool_support::text_path;

std::string environment(const char* name) {
#if defined(_WIN32)
  std::wstring wide_name(name, name + std::char_traits<char>::length(name));
  std::wstring value(32768, L'\0');
  value.resize(GetEnvironmentVariableW(wide_name.c_str(), value.data(), static_cast<DWORD>(value.size())));
  return path_text(fs::path(value));
#else
  const char* value = std::getenv(name);
  return value ? value : "";
#endif
}

void set_environment(const std::string& name, const std::string& value) {
#if defined(_WIN32)
  SetEnvironmentVariableW(text_path(name).c_str(), text_path(value).c_str());
#else
  ::setenv(name.c_str(), value.c_str(), 1);
#endif
}

bool can_write(const fs::path& folder) {
  std::error_code ec;
  fs::create_directories(folder, ec);
  const auto probe = folder / ".write-test";
  { std::ofstream out(probe, std::ios::trunc); if (!(out << "x")) return false; }
  fs::remove(probe, ec);
  return true;
}

fs::path user_data_folder(const package::Manifest& manifest) {
  const auto name = text_path(package::safe_file_name(manifest.name));
#if defined(_WIN32)
  if (const auto local = environment("LOCALAPPDATA"); !local.empty()) return text_path(local) / name;
#elif defined(__APPLE__)
  if (const auto home = environment("HOME"); !home.empty()) return text_path(home) / "Library/Application Support" / name;
#else
  if (const auto data = environment("XDG_DATA_HOME"); !data.empty()) return text_path(data) / name;
  if (const auto home = environment("HOME"); !home.empty()) return text_path(home) / ".local/share" / name;
#endif
  throw std::runtime_error("There is no folder to keep saved games in. Move the game to a folder you can write to.");
}

// Two copies of the game would write the same saves.
class RunningLock {
 public:
  explicit RunningLock(const fs::path& data) {
    const auto file = data / "Data/running.lock";
#if defined(_WIN32)
    handle_ = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    held_ = handle_ != INVALID_HANDLE_VALUE;
#else
    handle_ = ::open(file.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    held_ = handle_ >= 0 && ::flock(handle_, LOCK_EX | LOCK_NB) == 0;
#endif
  }
  ~RunningLock() {
#if defined(_WIN32)
    if (held_) CloseHandle(handle_);
#else
    if (handle_ >= 0) ::close(handle_);
#endif
  }
  RunningLock(const RunningLock&) = delete;
  RunningLock& operator=(const RunningLock&) = delete;
  [[nodiscard]] bool held() const { return held_; }

 private:
#if defined(_WIN32)
  HANDLE handle_{INVALID_HANDLE_VALUE};
#else
  int handle_{-1};
#endif
  bool held_{false};
};

JsonValue read_status(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  const std::string text((std::istreambuf_iterator<char>(in)), {});
  JsonValue status;
  if (!JsonValue::parse(text, status)) return JsonValue::make_object();
  return status;
}

}  // namespace

bool parse_options(const std::vector<std::string>& arguments, Options& options, std::string& error) {
  for (const auto& argument : arguments) {
    const auto equals = argument.find('=');
    const auto name = argument.substr(0, equals);
    const bool has_value = equals != std::string::npos;
    const auto value = has_value ? argument.substr(equals + 1) : std::string();
    const bool flag = name == "--prepare" || name == "--organise" || name == "--help";
    if (flag && !has_value) {
      options.prepare |= name == "--prepare";
      options.organise_only |= name == "--organise";
      options.help |= name == "--help";
      continue;
    }
    const bool add_on = name.starts_with("--dlc") && name.size() > 5 && name.size() < 9 &&
                        std::all_of(name.begin() + 5, name.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
    if (flag || (!add_on && name != "--game" && name != "--update" && name != "--data" && name != "--source-dir")) {
      error = "unknown argument: " + argument;
      return false;
    }
    if (value.empty()) {
      error = name + " needs a value, as in " + name + "=<path>";
      return false;
    }
    const auto path = fs::absolute(text_path(value));
    if (add_on) options.given.add_ons.emplace_back(name.substr(2), path);
    else if (name == "--game") options.given.game = path;
    else if (name == "--update") options.given.update = path;
    else if (name == "--data") options.data = path;
    else options.drops.push_back(path);
  }
  return true;
}

LibraryFolders Session::folders(const Options& options) const {
  LibraryFolders result{root, {root}};
  result.drops.insert(result.drops.end(), options.drops.begin(), options.drops.end());
  return result;
}

Session open_session(const fs::path& root, const Options& options) {
  Session session{package::load_manifest(root / package::kManifestFile), root, {}};
  if (options.data) {
    session.data = *options.data;
    if (!can_write(session.data)) throw std::runtime_error("The folder " + path_text(session.data) + " cannot be written.");
  } else {
    session.data = can_write(root) ? root : user_data_folder(session.manifest);
  }
  for (const char* folder : {"Saves", "Screenshots", "Data"}) fs::create_directories(session.data / folder);
  return session;
}

JsonValue launch_configuration(const Session& session, const Selection& selection) {
  const auto& manifest = session.manifest;
  auto root = JsonValue::make_object();
  // What the package's maker chose; everything below is decided here.
  for (const auto& [key, value] : *manifest.launch.as_object()) root.set(key, value);
  root.set("configVersion", 1)
      .set("sessionId", "packaged-game")
      .set("sessionDir", path_text(session.data / "Data"))
      .set("gameId", package::title_id_text(manifest.title_id))
      .set("title", manifest.game)
      .set("contentPath", path_text(selection.game))
      .set("moduleId", manifest.module_id)
      .set("moduleName", manifest.module_name)
      .set("moduleVersion", manifest.module_version)
      .set("modulePath", path_text(session.root / "module"))
      .set("nativeExtensionPath", path_text(session.root / text_path(manifest.native_extension)))
      .set("titleUpdatePath", selection.update ? path_text(*selection.update) : std::string())
      .set("savePath", path_text(session.data / "Saves"))
      .set("screenshotsPath", path_text(session.data / "Screenshots"))
      .set("headlessMode", false);
  std::error_code ec;
  const auto add_ons = session.root / "DLC";
  root.set("dlcRootPath", fs::is_directory(add_ons, ec) ? path_text(add_ons) : std::string());
  auto list = JsonValue::make_array();
  for (const auto& file : selection.add_ons)
    list.append(JsonValue(JsonValue::Object{{"type", "DLC"}, {"path", path_text(file)}}));
  root.set("dlc", list);
  return root;
}

Result run(const Session& session, const Options& options, const Report& report) {
  const auto& manifest = session.manifest;
  const RunningLock lock(session.data);
  if (!lock.held()) return {Outcome::Failed, manifest.name + " is already running.", {}, {}};

  const auto folders = session.folders(options);
  // A launcher that hands over the files keeps them in order itself.
  if (!options.given.game) {
    if (can_write(session.root))
      for (const char* folder : {"Game", "DLC"}) fs::create_directories(session.root / folder);
    organise(manifest, folders, report);
  }
  if (options.organise_only) return {};

  Selection selection;
  SelectionError problem;
  if (!select(manifest, folders, options.given, selection, problem))
    return {Outcome::NeedsFiles, problem.message, problem.input, {}};
  if (options.prepare) return {};

  const auto state = session.data / "Data";
  const auto configuration = state / "launch.json";
  {
    std::ofstream out(configuration, std::ios::binary | std::ios::trunc);
    out << launch_configuration(session, selection).dump(2) << "\n";
    out.close();
    if (out.fail()) return {Outcome::Failed, "The folder " + path_text(state) + " cannot be written.", {}, {}};
  }
  // The last run's status would be mistaken for this one's, and a leftover
  // stop request would end it at once.
  std::error_code ec;
  fs::remove(state / "status.json", ec);
  fs::remove(state / "stop.signal", ec);

  // What someone set for themselves counts over the package's choice.
  for (const auto& [name, value] : manifest.environment)
    if (environment(name.c_str()).empty()) set_environment(name, value);

  const auto host = session.root / text_path(manifest.runtime_host);
  const int code = run_program(host, {"--launch-config", path_text(configuration)}, host.parent_path());
  const auto status = read_status(state / "status.json");
  if (code == 0 && status.get_string("stateName") != "failed") return {};
  Result result{Outcome::Failed, {}, {}, state / "log.txt"};
  result.message = status.get_string("lastError");
  if (result.message.empty())
    result.message = manifest.game + " stopped unexpectedly (code " + std::to_string(code) + ").";
  return result;
}

int run_program(const fs::path& program, const std::vector<std::string>& arguments, const fs::path& working_folder) {
  std::vector<std::string> line{path_text(program)};
  line.insert(line.end(), arguments.begin(), arguments.end());
#if defined(_WIN32)
  auto command = text_path(tool_support::quote_windows_command_line(line)).wstring();
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  // What a launcher's pipe or a terminal should see comes from the child.
  startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
  startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
  const bool output = startup.hStdOutput && startup.hStdOutput != INVALID_HANDLE_VALUE;
  if (output) startup.dwFlags = STARTF_USESTDHANDLES;
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, output ? TRUE : FALSE, CREATE_NO_WINDOW, nullptr,
                      working_folder.c_str(), &startup, &process))
    throw std::runtime_error(path_text(program) + " cannot be started (Windows error " +
                             std::to_string(GetLastError()) + ").");
  CloseHandle(process.hThread);
  WaitForSingleObject(process.hProcess, INFINITE);
  DWORD code = 1;
  GetExitCodeProcess(process.hProcess, &code);
  CloseHandle(process.hProcess);
  return static_cast<int>(code);
#else
  std::vector<char*> argv;
  for (auto& argument : line) argv.push_back(argument.data());
  argv.push_back(nullptr);
  // Closed by a successful exec; otherwise carries the reason back.
  int failure[2];
  if (::pipe(failure) != 0) throw std::runtime_error(std::string("no pipe: ") + std::strerror(errno));
  ::fcntl(failure[1], F_SETFD, FD_CLOEXEC);
  const pid_t child = ::fork();
  if (child == 0) {
    ::close(failure[0]);
    if (::chdir(working_folder.c_str()) == 0) ::execv(program.c_str(), argv.data());
    const int reason = errno;
    [[maybe_unused]] const auto written = ::write(failure[1], &reason, sizeof(reason));
    ::_exit(127);
  }
  ::close(failure[1]);
  int reason = child < 0 ? errno : 0;
  if (child > 0 && ::read(failure[0], &reason, sizeof(reason)) != static_cast<ssize_t>(sizeof(reason))) reason = 0;
  ::close(failure[0]);
  int status = 0;
  if (child > 0) while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {}
  if (reason != 0) throw std::runtime_error(path_text(program) + " cannot be started: " + std::strerror(reason) + ".");
  return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
#endif
}

}  // namespace xenon::player

// xenon-player: the program a packaged game is started with. It finds the
// player's own disc image and add-ons, sorts them into folders and runs the
// game with Xenon's runtime (tools/xenon_package makes the packages).
//
// Exit codes: 0 played or ready, 1 failed, 2 a game file is missing or not
// the right one.

#include <cstdio>
#include <exception>
#include <filesystem>
#include <string>
#include <vector>

#include "support/utf8_path.hpp"
#include "xenon_player/player.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

namespace {

namespace fs = std::filesystem;
using namespace xenon::player;
using xenon::tool_support::path_text;
using xenon::tool_support::text_path;

fs::path this_program(const char* invoked) {
#if defined(_WIN32)
  static_cast<void>(invoked);
  std::wstring path(32768, L'\0');
  path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
  return path;
#elif defined(__APPLE__)
  std::string path(4096, '\0');
  auto size = static_cast<std::uint32_t>(path.size());
  if (_NSGetExecutablePath(path.data(), &size) != 0) return fs::absolute(invoked);
  return fs::weakly_canonical(path.c_str());
#else
  std::error_code ec;
  const auto path = fs::read_symlink("/proc/self/exe", ec);
  return ec ? fs::absolute(invoked) : path;
#endif
}

#if defined(_WIN32)
// A windowed program starts without a console. One started from a terminal
// writes to it all the same; a launcher's pipe is inherited and needs nothing.
bool attach_output() {
  const auto usable = [](DWORD which) {
    const auto handle = GetStdHandle(which);
    return handle && handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_UNKNOWN;
  };
  if (usable(STD_OUTPUT_HANDLE) || usable(STD_ERROR_HANDLE)) return true;
  if (!AttachConsole(ATTACH_PARENT_PROCESS)) return false;
  FILE* stream = nullptr;
  freopen_s(&stream, "CONOUT$", "w", stdout);
  freopen_s(&stream, "CONOUT$", "w", stderr);
  return true;
}
#endif

void say(FILE* stream, const std::string& line) {
  std::fprintf(stream, "%s\n", line.c_str());
  std::fflush(stream);
}

// Someone who double-clicked the program sees only this.
void show(const std::string& title, const std::string& text, bool error) {
#if defined(_WIN32)
  MessageBoxW(nullptr, text_path(text).c_str(), text_path(title).c_str(),
              MB_OK | MB_SETFOREGROUND | (error ? MB_ICONERROR : MB_ICONINFORMATION));
#else
  static_cast<void>(title);
  say(error ? stderr : stdout, text);
#endif
}

std::string how_to_add_files(const Session& session, const Result& result, const std::vector<std::string>& left) {
  auto text = result.message + "\n\n";
  if (result.input == "update")
    text += "Put the title update file in this folder and start the game again:\n";
  else
    text += "Put your Xbox 360 disc image (.iso) and any add-ons (DLC) in this folder and start the game again:\n";
  text += path_text(session.root);
  // Files that were there but not taken explain most surprises.
  if (!left.empty()) text += "\n";
  for (std::size_t i = 0; i < left.size() && i < 6; ++i) text += "\n" + left[i];
  return text;
}

}  // namespace

int main(int argc, char** argv) {
  std::string title = "Project Xenon";
  bool quiet = false;  // a launcher is reading; no message boxes
#if defined(_WIN32)
  attach_output();
#endif
  try {
    const std::vector<std::string> arguments(argv + 1, argv + argc);
    Options options;
    std::string error;
    if (!parse_options(arguments, options, error)) {
      say(stderr, error);
      say(stderr, kUsage);
      return 1;
    }
    if (options.help) {
      say(stdout, kUsage);
      return 0;
    }
    quiet = options.prepare || options.organise_only;

    std::vector<std::string> left;
    const auto report = [&](const std::string& line) {
      if (options.prepare) return;
      say(stdout, line);
      if (line.starts_with("Left ") || line.starts_with("Could not")) left.push_back(line);
    };

    const auto program = this_program(argv[0]);
    if (const auto installed = install_carried_package(program, report)) {
      const auto manifest = xenon::package::load_manifest(*installed / xenon::package::kManifestFile);
      auto forwarded = arguments;
      // Relative paths mean this program's folder to whoever wrote them, and
      // the disc image was put beside this program, not in the new folder.
      forwarded.push_back("--source-dir=" + path_text(program.parent_path()));
      return run_program(*installed / text_path(manifest.player), forwarded, fs::current_path());
    }

    const auto session = open_session(program.parent_path(), options);
    title = session.manifest.name;
    if (options.prepare) say(stdout, "progress 0.1 Checking your copy of " + session.manifest.game);
    const auto result = run(session, options, report);
    if (result.outcome == Outcome::Finished) {
      if (options.prepare) say(stdout, "progress 1 Ready to play");
      return 0;
    }
    if (options.prepare && !result.input.empty()) say(stdout, "wrong-input " + result.input + " " + result.message);
    say(stderr, result.message);
    if (!quiet) {
      if (result.outcome == Outcome::NeedsFiles) {
        show(title, how_to_add_files(session, result, left), false);
#if defined(_WIN32)
        ShellExecuteW(nullptr, L"open", session.root.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#endif
      } else {
        show(title, result.message + (result.log.empty() ? "" : "\n\nDetails are in " + path_text(result.log)), true);
      }
    }
    return result.outcome == Outcome::NeedsFiles ? 2 : 1;
  } catch (const std::exception& failure) {
    say(stderr, failure.what());
    if (!quiet) show(title, failure.what(), true);
    return 1;
  }
}

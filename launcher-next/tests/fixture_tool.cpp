// Launcher-only double for xenon-prepare and the developer tools. Runs no Xenon code.
// Behaviour is chosen by the first line of the input file it is given.
#include "core/state_file.hpp"
#include "platform/process.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#endif
using namespace xenon::launcher_next;
namespace fs = std::filesystem;
namespace {
std::string utf8(const fs::path &path) {
  const auto value = path.u8string();
  return {value.begin(), value.end()};
}
std::string first_line(const fs::path &path) {
  std::ifstream input(path, std::ios::binary);
  std::string line;
  std::getline(input, line);
  return line;
}
// Appends until the process is killed, so a test can see whether it survived.
[[noreturn]] void heartbeat(const fs::path &file) {
  for (;;) {
    std::ofstream(file, std::ios::app) << '.';
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
}
int run(const fs::path &program, const std::vector<std::string> &arguments) {
  const auto value = [&](const std::string &flag) -> std::string {
    for (std::size_t i = 0; i + 1 < arguments.size(); ++i)
      if (arguments[i] == flag)
        return arguments[i + 1];
    return {};
  };
  const auto has = [&](const std::string &flag) {
    for (const auto &argument : arguments)
      if (argument == flag)
        return true;
    return false;
  };
  if (!arguments.empty() && arguments[0] == "--child")
    heartbeat(fs::u8path(arguments.at(1)));
  if (arguments.size() > 0 && arguments[0] == "--echo") {
    for (std::size_t i = 1; i < arguments.size(); ++i)
      std::cout << '[' << arguments[i] << "]\n";
    return 0;
  }
  const auto content = value("--content");
  if (content.empty()) { // developer tool
    const auto scenario = first_line(fs::u8path(arguments.at(0)));
    for (const auto &argument : arguments)
      std::cout << '[' << argument << "]\n";
    std::cerr << "diagnostic line\n";
    std::cout.flush();
    if (scenario == "fail")
      return 3;
    if (scenario == "flood") {
      for (int i = 0; i < 4000; ++i)
        std::cout << std::string(99, 'x') << '\n';
      std::cout << "end of flood\n";
    }
    if (scenario == "sleep") {
      // A grandchild, which only a whole-tree cancel reaches.
      ProcessRequest child;
      child.executable = program;
      child.arguments = {"--child", arguments.at(0) + ".heartbeat"};
      run_process(child);
    }
    return 0;
  }
  const auto scenario = first_line(fs::u8path(content));
  const auto cache = fs::u8path(value("--cache-root"));
  const auto library = cache / (scenario + ".dll");
  if (has("--query")) {
    std::cout << "compiler chatter before the answer\n"
              << Json({{"ok", true},
                       {"needsPreparation", !fs::exists(library)},
                       {"status", "fixture"},
                       {"cacheKey", scenario + "-key"},
                       {"titleId", "4E4D07FE"},
                       {"nativeExtensionPath",
                        fs::exists(library) ? utf8(library) : std::string()}})
                     .dump()
              << std::endl;
    return 0;
  }
  const auto status = fs::u8path(value("--status-file"));
  const auto report = [&](int percent, const std::string &task, const std::string &error = "") {
    write_document(status, {{"phase", "fixture"},
                            {"percent", percent},
                            {"task", task},
                            {"error", error}});
  };
  report(40, "Analysing fixture");
  std::cout << "preparing " << scenario << std::endl;
  if (scenario == "content") {
    report(40, "Analysing fixture", "fixture disc is unreadable");
    return 2;
  }
  if (scenario == "toolchain") {
    std::cout << "CMake Error: No CMAKE_CXX_COMPILER could be found.\n";
    return 5;
  }
  if (scenario == "noresult")
    return 0;
  if (scenario == "slow" || scenario == "stubborn") {
    const auto stop = fs::u8path(value("--stop-signal"));
    for (int i = 0; i < 3000; ++i) {
      if (scenario == "slow" && fs::exists(stop))
        return 7;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return 5;
  }
  fs::create_directories(cache);
  std::ofstream(library, std::ios::binary) << "fixture library";
  report(100, "Done");
  return 0;
}
} // namespace
#ifdef _WIN32
int wmain(int argc, wchar_t **argv) {
  std::vector<std::string> arguments;
  for (int i = 1; i < argc; ++i)
    arguments.push_back(utf8(fs::path(argv[i])));
  const fs::path program = argv[0];
#else
int main(int argc, char **argv) {
  std::vector<std::string> arguments(argv + 1, argv + argc);
  const fs::path program = argv[0];
#endif
  try {
    return run(program, arguments);
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}

// xenon-prepare command-line options.

#include <charconv>
#include <system_error>

#include "prepare_internal.hpp"

namespace xenon::prepare_tool {

void print_usage() {
  std::cout <<
      "usage: xenon-prepare --content <path> --cache-root <dir>\n"
      "                     [--module <hint-package-dir>] [--module-id <id>]\n"
      "                     [--title-update <path>] [--config Release|Debug]\n"
      "                     [--status-file <path>] [--stop-signal <path>]\n"
      "                     [--observations <adaptive-observations.jsonl>]\n"
      "                     [--knowledge <knowledge.jsonl>]\n"
      "                     [--recomp-root <path>] [--cmake <path>]\n"
      "                     [--compiler auto|clang|msvc|<path>] [--jobs auto|N]\n"
      "                     [--force] [--query]\n"
      "  --jobs sets how many compiler processes build the native module;\n"
      "  'auto' (default) is min(8, logical CPUs - 1).\n"
      "  --compiler auto|clang|msvc|<path> picks the native module's compiler\n"
      "  (default XENON_GAME_COMPILER, else auto: clang-cl when it is installed\n"
      "  and the native compiler is MSVC's, since clang-cl optimizes every generated\n"
      "  function; msvc is the native compiler).\n"
      "  Xenon's source, CMake, Ninja, the native compiler and Visual Studio's\n"
      "  developer environment are found on this PC. To choose them, set\n"
      "  XENON_RECOMP_ROOT, XENON_CMAKE_COMMAND, XENON_NINJA or\n"
      "  XENON_NATIVE_COMPILER.\n";
}

bool parse_args(int argc, char** argv, Options& options, std::string& error) {
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    const auto next = [&]() -> std::string {
      return (i + 1 < argc) ? std::string(argv[++i]) : std::string();
    };
    if (arg == "--content") options.content = next();
    else if (arg == "--title-update") options.title_update = next();
    else if (arg == "--module") options.module_dir = next();
    else if (arg == "--module-id") options.module_id = next();
    else if (arg == "--cache-root") options.cache_root = next();
    else if (arg == "--status-file") options.status_file = next();
    else if (arg == "--stop-signal") options.stop_signal = next();
    else if (arg == "--recomp-root") options.recomp_root = next();
    else if (arg == "--observations") options.observations = next();
    else if (arg == "--knowledge") options.knowledge = next();
    else if (arg == "--config") options.config = next();
    else if (arg == "--jobs") {
      const auto value = next();
      if (value == "auto") {
        options.jobs.reset();
      } else {
        std::size_t parsed = 0;
        const auto* const end = value.data() + value.size();
        const auto [stop, ec] = std::from_chars(value.data(), end, parsed);
        if (value.empty() || ec != std::errc{} || stop != end || parsed == 0) {
          error = "--jobs must be 'auto' or a positive integer, got '" + value + "'";
          return false;
        }
        options.jobs = parsed;
      }
    }
    else if (arg == "--compiler") options.compiler_request = next();
    else if (arg == "--cmake") options.cmake = next();
    else if (arg == "--force") options.force = true;
    else if (arg == "--query") options.query = true;
    else if (arg == "--help" || arg == "-h") { print_usage(); std::exit(0); }
    else { error = "unknown argument: " + arg; return false; }
  }
  if (options.content.empty() || options.cache_root.empty()) {
    error = "--content and --cache-root are required";
    return false;
  }
  if (options.compiler_request.empty()) {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)  // read once while parsing arguments
#endif
    if (const char* from_env = std::getenv("XENON_GAME_COMPILER")) options.compiler_request = from_env;
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
  }
  return true;
}

bool locate_toolchain(Options& options, std::string& error) {
  namespace recomp = xenon::recomp;
  const auto host = recomp::this_toolchain_host();
  if (options.recomp_root.empty()) {
    const auto source = recomp::find_xenon_source(host);
    if (!source) {
      error = "Xenon's source tree was not found; the game module is compiled against it. "
              "Pass --recomp-root or set XENON_RECOMP_ROOT to the Xenon folder.";
      return false;
    }
    options.recomp_root = *source;
  } else if (!recomp::is_xenon_source_tree(options.recomp_root)) {
    error = "--recomp-root is not a Xenon source tree: " + options.recomp_root.string();
    return false;
  }

  // First, so that the compiler search sees its PATH and the cache key covers
  // the environment the module is really built in.
  recomp::apply_environment(recomp::missing_developer_environment(host));

  if (options.cmake.empty()) {
    const auto cmake = recomp::find_cmake(host);
    if (!cmake) {
      error = "CMake was not found. Install it, or pass --cmake with its path.";
      return false;
    }
    options.cmake = *cmake;
  } else if (std::error_code ec; !std::filesystem::is_regular_file(options.cmake, ec)) {
    error = "--cmake does not name a file: " + options.cmake.string();
    return false;
  }
  if (const auto ninja = recomp::find_ninja(host)) options.ninja = *ninja;

  if (const auto native = recomp::find_native_compiler(host)) options.native_compiler = *native;
  const auto choice = recomp::select_game_compiler(options.compiler_request, options.native_compiler,
                                                   recomp::default_clang_cl_candidates(), error);
  if (!choice) return false;
  if (choice->compiler.empty()) {
#if defined(_WIN32)
    error = "no C++ compiler was found. Install Visual Studio or its Build Tools with "
            "\"Desktop development with C++\", or pass --compiler with a compiler's path.";
#else
    error = "no C++ compiler was found. Install GCC or Clang, or pass --compiler with a "
            "compiler's path.";
#endif
    return false;
  }
  options.game_compiler = choice->compiler;
  options.game_compiler_reason = choice->reason;
  return true;
}

}  // namespace xenon::prepare_tool

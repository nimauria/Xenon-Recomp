// xenon-package: makes a finished game module into something to hand out - a
// zip or a single program holding Xenon's runtime, the prepared module and a
// player that sorts out the recipient's own disc image and add-ons.
//
// Exit codes: 0 done, 1 usage, 2 an input is missing or unusable, 3 an input
// is game content, 4 the package could not be written.

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <string>

#include "support/utf8_path.hpp"
#include "xenon/recomp/build_toolchain.hpp"
#include "xenon_package/archive.hpp"
#include "xenon_package/binaries.hpp"
#include "xenon_package/builder.hpp"

namespace {

namespace fs = std::filesystem;
using namespace xenon::package;
using xenon::core::JsonValue;
using xenon::tool_support::path_text;
using xenon::tool_support::text_path;

constexpr const char* kUsage =
    "usage: xenon-package --module <folder> --native-extension <library>\n"
    "                     --name <name> --package-version <1.2.0> --output <file>\n"
    "                     [--format zip|exe] [--game <name>] [--repo owner/name]\n"
    "                     [--settings <json>] [--notes <text file>]\n"
    "                     [--runtime-dir <folder>] [--player <file>]\n"
    "                     [--licenses <folder>] [--overwrite] [--json]\n"
    "       xenon-package --verify <package> [--json]\n"
    "\n"
    "Packs a prepared game module with Xenon's runtime for other people to play.\n"
    "The package never holds game files: whoever gets it puts their own disc\n"
    "image and add-ons in its folder and starts it.\n"
    "\n"
    "  --module            the module package folder (xenon-module.json)\n"
    "  --native-extension  the library xenon-prepare built for it\n"
    "  --settings          {\"launch\": {...}, \"env\": {...}}: launch configuration\n"
    "                      fields and environment variables the game starts with\n"
    "  --repo              the GitHub repository it is released in, for launchers\n"
    "                      that look there for updates\n";

struct Arguments {
  std::map<std::string, std::string> values;
  bool overwrite{false};
  bool json{false};
  bool help{false};
};

bool parse(int argc, char** argv, Arguments& arguments, std::string& error) {
  static const std::map<std::string, bool> kOptions{
      {"--module", true},      {"--native-extension", true}, {"--name", true},     {"--package-version", true},
      {"--output", true},      {"--format", true},           {"--game", true},     {"--repo", true},
      {"--settings", true},    {"--notes", true},            {"--player", true},   {"--runtime-dir", true},
      {"--licenses", true},    {"--verify", true},           {"--overwrite", false}, {"--json", false},
      {"--help", false},       {"-h", false}};
  for (int i = 1; i < argc; ++i) {
    const std::string name = argv[i];
    const auto option = kOptions.find(name);
    if (option == kOptions.end()) {
      error = "unknown argument: " + name;
      return false;
    }
    if (!option->second) {
      arguments.overwrite |= name == "--overwrite";
      arguments.json |= name == "--json";
      arguments.help |= name == "--help" || name == "-h";
      continue;
    }
    if (i + 1 == argc) {
      error = name + " needs a value";
      return false;
    }
    if (!arguments.values.emplace(name, argv[++i]).second) {
      error = name + " was given twice";
      return false;
    }
  }
  return true;
}

std::string read_text(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) throw BuildError("cannot read " + path_text(file));
  return {(std::istreambuf_iterator<char>(in)), {}};
}

JsonValue describe(const Manifest& manifest) {
  auto root = JsonValue::make_object();
  root.set("ok", true).set("name", manifest.name).set("packageVersion", manifest.package_version);
  root.set("game", manifest.game).set("titleId", title_id_text(manifest.title_id));
  root.set("needsTitleUpdate", manifest.needs_title_update).set("files", static_cast<std::uint64_t>(manifest.files.size()));
  return root;
}

// The first of these folders that exists; the first when none does, so that
// the error names the usual place.
fs::path first_folder(std::initializer_list<fs::path> folders) {
  std::error_code ec;
  for (const auto& folder : folders)
    if (fs::is_directory(folder, ec)) return folder;
  return *folders.begin();
}

int run(const Arguments& arguments) {
  const auto value = [&](const char* name) {
    const auto found = arguments.values.find(name);
    return found == arguments.values.end() ? std::string() : found->second;
  };
  if (const auto package = value("--verify"); !package.empty()) {
    const auto verified = verify_package(text_path(package));
    if (arguments.json) {
      auto root = describe(verified.manifest);
      root.set("format", verified.format == Format::Program ? "exe" : "zip").set("unpackedSize", verified.unpacked_size);
      std::cout << root.dump() << "\n";
    } else {
      std::cout << package << ": " << verified.manifest.name << " " << verified.manifest.package_version << ", "
                << verified.manifest.files.size() << " files, no damage and no game content\n";
    }
    return 0;
  }

  BuildOptions options;
  options.module_folder = text_path(value("--module"));
  options.native_extension = text_path(value("--native-extension"));
  options.name = value("--name");
  options.game = value("--game");
  options.package_version = value("--package-version");
  options.repository = value("--repo");
  options.output = text_path(value("--output"));
  options.overwrite = arguments.overwrite;
  const auto format = value("--format");
  const bool named_program = path_text(options.output.extension()) == ".exe";
  options.format = format == "exe" || (format.empty() && named_program) ? Format::Program : Format::Zip;

#if defined(_WIN32)
  const std::string extension = ".exe";
#else
  const std::string extension;
#endif
  const auto here = xenon::recomp::this_toolchain_host().executable_directory;
  std::error_code ec;
  if (const auto folder = value("--runtime-dir"); !folder.empty()) {
    options.runtime_folder = text_path(folder);
  } else {
    // Beside this tool in an installation, in runtime_host/ of a build tree.
    options.runtime_folder = here;
    if (!fs::is_regular_file(here / ("xenon_runtime_host" + extension), ec)) options.runtime_folder = here / "runtime_host";
  }
  options.player = value("--player").empty() ? here / ("xenon-player" + extension) : text_path(value("--player"));
  options.licenses = value("--licenses").empty()
                         ? first_folder({here / "package-licenses", here.parent_path() / "share/licenses/Xenon"})
                         : text_path(value("--licenses"));
  options.redistributables = installed_redistributables();
  if (const auto file = value("--notes"); !file.empty()) options.notes = read_text(text_path(file));
  if (const auto file = value("--settings"); !file.empty()) {
    JsonValue settings;
    std::string error;
    if (!JsonValue::parse(read_text(text_path(file)), settings, &error))
      throw BuildError(file + " is not valid JSON: " + error);
    options.settings = std::move(settings);
  }

  const auto result = build_package(options);
  if (arguments.json) {
    auto root = describe(result.manifest);
    root.set("output", path_text(result.output)).set("size", result.size);
    std::cout << root.dump() << "\n";
  } else {
    std::cout << "xenon-package: wrote " << path_text(result.output) << " (" << result.size / (1024 * 1024)
              << " MB, " << result.manifest.files.size() << " files). It holds no game files.\n";
  }
  return 0;
}

int fail(const Arguments& arguments, int code, const std::string& message) {
  if (arguments.json) {
    auto root = JsonValue::make_object();
    root.set("ok", false).set("error", message);
    std::cout << root.dump() << "\n";
  }
  std::cerr << "xenon-package: " << message << "\n";
  return code;
}

}  // namespace

int main(int argc, char** argv) {
  Arguments arguments;
  std::string error;
  if (!parse(argc, argv, arguments, error)) {
    const int code = fail(arguments, 1, error);
    std::cerr << kUsage;
    return code;
  }
  if (arguments.help) {
    std::cout << kUsage;
    return 0;
  }
  if (!arguments.values.contains("--verify"))
    for (const char* required : {"--module", "--native-extension", "--name", "--package-version", "--output"})
      if (!arguments.values.contains(required)) return fail(arguments, 1, std::string(required) + " is required");
  if (const auto format = arguments.values.find("--format");
      format != arguments.values.end() && format->second != "zip" && format->second != "exe")
    return fail(arguments, 1, "--format is zip or exe");
  try {
    return run(arguments);
  } catch (const GameContentError& failure) {
    return fail(arguments, 3, failure.what());
  } catch (const BuildError& failure) {
    return fail(arguments, 2, failure.what());
  } catch (const BinaryError& failure) {
    return fail(arguments, 2, failure.what());
  } catch (const ManifestError& failure) {
    return fail(arguments, 2, failure.what());
  } catch (const ArchiveError& failure) {
    return fail(arguments, arguments.values.contains("--verify") ? 2 : 4, failure.what());
  } catch (const std::exception& failure) {
    return fail(arguments, 4, failure.what());
  }
}

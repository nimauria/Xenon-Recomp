#include "xenon_package/builder.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <iterator>
#include <system_error>

#include "support/utf8_path.hpp"
#include "xenon_package/archive.hpp"
#include "xenon_package/binaries.hpp"

namespace xenon::package {
namespace {

namespace fs = std::filesystem;
using core::JsonValue;
using tool_support::generic_path_text;
using tool_support::path_text;

#if defined(_WIN32)
constexpr const char* kProgramExtension = ".exe";
constexpr const char* kLibraryExtension = ".dll";
#elif defined(__APPLE__)
constexpr const char* kProgramExtension = "";
constexpr const char* kLibraryExtension = ".dylib";
#else
constexpr const char* kProgramExtension = "";
constexpr const char* kLibraryExtension = ".so";
#endif

// Where a disc's file system descriptor sits: 32 sectors into the game
// partition, whose start depends on the kind of disc image.
constexpr std::array<std::uint64_t, 5> kDiscDescriptors{
    0x10000ull, 0x0000FB20ull + 0x10000ull, 0x00020600ull + 0x10000ull, 0x02080000ull + 0x10000ull,
    0x0FD90000ull + 0x10000ull};
constexpr std::string_view kDiscMark = "MICROSOFT*XBOX*MEDIA";

bool is_content_header(std::string_view start) {
  for (const std::string_view mark : {"XEX1", "XEX2", "XEX0", "LIVE", "PIRS", "CON "})
    if (start.starts_with(mark)) return true;
  return false;
}

struct Item {
  std::string name;
  fs::path source;
};

std::string read_file(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) throw BuildError(path_text(file) + " is missing");
  return {(std::istreambuf_iterator<char>(in)), {}};
}

JsonValue read_json(const fs::path& file) {
  JsonValue value;
  std::string error;
  if (!JsonValue::parse(read_file(file), value, &error))
    throw BuildError(path_text(file) + " is not valid JSON: " + error);
  return value;
}

void add_folder(std::vector<Item>& items, const fs::path& folder, const std::string& prefix) {
  std::vector<Item> found;
  for (const auto& entry : fs::recursive_directory_iterator(folder)) {
    if (entry.is_symlink()) throw BuildError(path_text(entry.path()) + " is a link; packages hold plain files");
    if (entry.is_regular_file())
      found.push_back({prefix + generic_path_text(entry.path().lexically_relative(folder)), entry.path()});
  }
  // Directory order differs between file systems; the package should not.
  std::sort(found.begin(), found.end(), [](const Item& a, const Item& b) { return a.name < b.name; });
  items.insert(items.end(), found.begin(), found.end());
}

std::string lower(std::string text) {
  for (auto& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

// xenon-module.json, the analysis data and the module's own documents. A
// module's working folder may also hold game files and builds, so nothing
// else in it is taken.
void add_module(std::vector<Item>& items, const fs::path& folder) {
  items.push_back({"module/xenon-module.json", folder / "xenon-module.json"});
  if (fs::is_directory(folder / "xenon-analysis")) add_folder(items, folder / "xenon-analysis", "module/xenon-analysis/");
  std::vector<Item> documents;
  for (const auto& entry : fs::directory_iterator(folder)) {
    const auto name = path_text(entry.path().filename());
    const auto folded = lower(name);
    if (entry.is_regular_file() &&
        (folded.starts_with("license") || folded.starts_with("notice") || folded.starts_with("credits")))
      documents.push_back({"licenses/module/" + name, entry.path()});
  }
  std::sort(documents.begin(), documents.end(), [](const Item& a, const Item& b) { return a.name < b.name; });
  items.insert(items.end(), documents.begin(), documents.end());
}

std::uint32_t module_title_id(const JsonValue& module) {
  std::vector<std::string> ids;
  if (const auto* game_ids = module.find("gameIds"); game_ids && game_ids->as_array())
    for (const auto& id : *game_ids->as_array()) ids.push_back(id.as_string());
  for (const auto& id : ids)
    if (id.size() == 8 && std::all_of(id.begin(), id.end(), [](unsigned char c) { return std::isxdigit(c) != 0; }))
      return static_cast<std::uint32_t>(std::stoul(id, nullptr, 16));
  throw BuildError("xenon-module.json has no Xbox 360 title ID in \"gameIds\"");
}

// The module's analysis names the executable each revision came from, among
// them whether it is the disc's own or one with a title update applied.
void read_revision(Manifest& manifest, const fs::path& module_folder) {
  for (const auto& revision : manifest.executables) {
    const auto file = module_folder / "xenon-analysis/revisions" / revision / "analysis.json";
    std::error_code ec;
    if (!fs::is_regular_file(file, ec)) continue;
    const auto identity = read_json(file).get("identity");
    manifest.needs_title_update = identity.get_bool("titleUpdateApplied");
  }
}

std::string game_name(const BuildOptions& options, const JsonValue& module) {
  if (!options.game.empty()) return options.game;
  // The registry entry beside a published module names the game.
  std::error_code ec;
  if (const auto entry = options.module_folder / "entry.json"; fs::is_regular_file(entry, ec))
    if (const auto title = read_json(entry).get("game").get_string("title"); !title.empty()) return title;
  return module.get_string("name");
}

// A file written beside the output and renamed over it at the end, so a
// failed build leaves nothing that looks finished.
struct PartialFile {
  fs::path path;
  explicit PartialFile(const fs::path& output) : path(output) {
    path += ".partial";
    fs::remove(path);
  }
  ~PartialFile() {
    std::error_code ec;
    fs::remove(path, ec);
  }
};

}  // namespace

bool is_game_content(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) throw BuildError("cannot read " + path_text(file));
  std::array<char, 4> start{};
  in.read(start.data(), start.size());
  if (is_content_header({start.data(), static_cast<std::size_t>(in.gcount())})) return true;
  for (const auto position : kDiscDescriptors) {
    std::array<char, kDiscMark.size()> mark{};
    in.clear();
    in.seekg(static_cast<std::streamoff>(position));
    if (in.read(mark.data(), mark.size()) && std::string_view(mark.data(), mark.size()) == kDiscMark) return true;
  }
  return false;
}

BuildResult build_package(const BuildOptions& options) {
  std::error_code ec;
  if (!is_version(options.package_version))
    throw BuildError("the version has to look like 1.2.0, not \"" + options.package_version + "\"");
  if (options.name.empty()) throw BuildError("the package needs a name");
  if (!options.repository.empty()) {
    const auto slash = options.repository.find('/');
    const auto valid = [](std::string_view part) {
      return !part.empty() && std::all_of(part.begin(), part.end(), [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '-' || c == '_' || c == '.';
      });
    };
    if (slash == std::string::npos || !valid(options.repository.substr(0, slash)) ||
        !valid(options.repository.substr(slash + 1)))
      throw BuildError("the repository has to look like owner/name");
  }
#if !defined(_WIN32)
  if (options.format == Format::Program) throw BuildError("single-program packages are for Windows; use a zip here");
#endif
  if (!options.overwrite && fs::exists(options.output, ec))
    throw BuildError(path_text(options.output) + " already exists");
  if (!fs::is_regular_file(options.module_folder / "xenon-module.json", ec))
    throw BuildError(path_text(options.module_folder) + " is not a module folder: it has no xenon-module.json");

  const auto module = read_json(options.module_folder / "xenon-module.json");
  const auto host = options.runtime_folder / (std::string("xenon_runtime_host") + kProgramExtension);
  for (const auto& [file, what] : std::initializer_list<std::pair<fs::path, const char*>>{
           {host, "the runtime host"}, {options.player, "the player program"},
           {options.native_extension, "the prepared game module"}})
    if (!fs::is_regular_file(file, ec)) throw BuildError(std::string(what) + " was not found at " + path_text(file));
  if (!fs::is_directory(options.licenses, ec))
    throw BuildError("the license texts were not found at " + path_text(options.licenses) +
                     "; a package has to include them");

  Manifest manifest;
  manifest.name = options.name;
  manifest.package_version = options.package_version;
  manifest.repository = options.repository;
  manifest.notes = options.notes;
  manifest.game = game_name(options, module);
  manifest.title_id = module_title_id(module);
  manifest.module_id = module.get_string("id");
  manifest.module_name = module.get_string("name");
  manifest.module_version = module.get_string("version");
  if (manifest.module_id.empty()) throw BuildError("xenon-module.json has no \"id\"");
  manifest.player = safe_file_name(options.name) + kProgramExtension;
  manifest.runtime_host = "runtime/" + path_text(host.filename());
  manifest.native_extension = std::string("module/xenon_game_module") + kLibraryExtension;
  if (options.settings) apply_settings(manifest, *options.settings);

  // Before the module is loaded to ask it anything.
  const auto refuse_content = [](const fs::path& file) {
    if (is_game_content(file))
      throw GameContentError(path_text(file) + " is Xbox 360 game content, which a package never includes");
  };
  refuse_content(options.native_extension);
  manifest.executables = supported_executables(options.native_extension);
  read_revision(manifest, options.module_folder);

  std::vector<Item> items{{manifest.player, options.player},
                          {manifest.runtime_host, host},
                          {manifest.native_extension, options.native_extension}};
  for (const auto& library :
       companion_libraries({host, options.native_extension}, options.runtime_folder, options.redistributables))
    items.push_back({"runtime/" + path_text(library.filename()), library});
  if (fs::is_directory(options.runtime_folder / "strings", ec))
    add_folder(items, options.runtime_folder / "strings", "runtime/strings/");
  add_module(items, options.module_folder);
  add_folder(items, options.licenses, "licenses/");
  for (const auto& item : items) {
    if (!is_safe_entry_name(item.name)) throw BuildError("not a usable file name: " + item.name);
    refuse_content(item.source);
    manifest.files.push_back(item.name);
  }
  for (const char* name : {"README.txt", "recomplauncher.json", kManifestFile}) manifest.files.emplace_back(name);
  // The player reads what was written here; it has to accept it.
  const auto manifest_text = to_json(manifest).dump(2) + "\n";
  static_cast<void>(parse_manifest(manifest_text));

  if (options.output.has_parent_path()) fs::create_directories(options.output.parent_path());
  PartialFile partial(options.output);
  if (options.format == Format::Program) fs::copy_file(options.player, partial.path);
  {
    ArchiveWriter archive(partial.path);
    for (const auto& item : items) archive.add_file(item.name, item.source);
    archive.add_text("README.txt", readme_text(manifest));
    archive.add_text("recomplauncher.json", recomplauncher_manifest(manifest).dump(2) + "\n");
    archive.add_text(kManifestFile, manifest_text);
    archive.finish();
    if (options.format == Format::Program) append_trailer(partial.path, {archive.start(), archive.size()});
  }
  static_cast<void>(verify_package(partial.path));
  fs::rename(partial.path, options.output);
  return {std::move(manifest), options.output, fs::file_size(options.output)};
}

Verification verify_package(const fs::path& file) {
  Verification result;
  AppendedArchive appended{0, 0};
  if (find_appended_archive(file, appended)) result.format = Format::Program;
  else appended.size = fs::file_size(file);
  const ArchiveReader archive(file, appended.start, appended.size);
  result.manifest = parse_manifest(archive.read_text(kManifestFile));

  auto listed = result.manifest.files;
  std::vector<std::string> present;
  for (const auto& entry : archive.entries()) {
    present.push_back(entry.name);
    result.unpacked_size += entry.size;
  }
  std::sort(listed.begin(), listed.end());
  std::sort(present.begin(), present.end());
  if (listed != present) throw BuildError("the package does not hold exactly the files it lists");
  // Reading an entry whole checks its CRC, and what it starts with and holds
  // where a disc image would hold its descriptor.
  const auto scratch = fs::temp_directory_path() / ("xenon-package-verify-" + path_text(file.filename()));
  struct Cleanup {
    const fs::path& path;
    ~Cleanup() {
      std::error_code ec;
      fs::remove(path, ec);
    }
  } cleanup{scratch};
  for (const auto& entry : archive.entries()) {
    archive.extract(entry.name, scratch);
    if (is_game_content(scratch)) throw GameContentError("the package contains game content: " + entry.name);
  }
  return result;
}

}  // namespace xenon::package

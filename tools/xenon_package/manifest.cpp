#include "xenon_package/manifest.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <fstream>
#include <iterator>

#include "support/utf8_path.hpp"
#include "xenon_package/archive.hpp"

namespace xenon::package {
namespace {

using core::JsonValue;

constexpr int kManifestVersion = 1;
constexpr std::size_t kMaximumAddOns = 24;

// The launch fields the player sets from the package and the player's files.
constexpr std::array<std::string_view, 21> kPlayerFields{
    "configVersion", "sessionId", "sessionDir", "gameId", "title", "contentPath", "moduleId",
    "moduleName", "modulePath", "moduleVersion", "nativeExtensionPath", "titleUpdatePath",
    "dlcRootPath", "dlc", "savePath", "screenshotsPath", "adaptiveObservationPath",
    "inputProfileStorePath", "inputScript", "profileXuid", "headlessMode"};

bool matches(std::string_view text, bool (*accepted)(unsigned char)) {
  return !text.empty() && std::all_of(text.begin(), text.end(), [&](char c) {
    return accepted(static_cast<unsigned char>(c));
  });
}

std::string upper(std::string text) {
  for (auto& c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return text;
}

bool is_revision(const std::string& text) {
  return text.size() == 40 && matches(text, [](unsigned char c) {
    return std::isdigit(c) || (c >= 'a' && c <= 'f');
  });
}

bool is_environment_name(const std::string& name) {
  if (std::isdigit(static_cast<unsigned char>(name.empty() ? '0' : name[0]))) return false;
  return matches(name, [](unsigned char c) { return std::isalnum(c) != 0 || c == '_'; });
}

// A package may tune the game, not what the player's PC loads or runs.
bool is_system_variable(const std::string& name) {
  static constexpr std::array<std::string_view, 12> kNames{
      "PATH", "PATHEXT", "COMSPEC", "SYSTEMROOT", "WINDIR", "TEMP", "TMP", "HOME", "USERPROFILE",
      "APPDATA", "LOCALAPPDATA", "PROGRAMDATA"};
  const auto folded = upper(name);
  return std::find(kNames.begin(), kNames.end(), folded) != kNames.end() || folded.starts_with("LD_") ||
         folded.starts_with("DYLD_") || folded.starts_with("RECOMPLAUNCHER");
}

JsonValue text_array(const std::vector<std::string>& items) {
  auto array = JsonValue::make_array();
  for (const auto& item : items) array.append(item);
  return array;
}

std::vector<std::string> read_text_array(const JsonValue& object, std::string_view key) {
  std::vector<std::string> items;
  if (const auto* value = object.find(key))
    if (const auto* array = value->as_array())
      for (const auto& item : *array) items.push_back(item.as_string());
  return items;
}

}  // namespace

std::string title_id_text(std::uint32_t title_id) {
  char text[9];
  std::snprintf(text, sizeof(text), "%08X", title_id);
  return text;
}

bool is_version(std::string_view text) {
  std::size_t parts = 0;
  std::size_t i = 0;
  while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) {
    while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) ++i;
    ++parts;
    if (i == text.size() || text[i] != '.') break;
    if (++i == text.size()) return false;
  }
  if (parts != 3) return false;
  if (i == text.size()) return true;
  return text[i] == '-' && text.size() <= 64 && matches(text.substr(i + 1), [](unsigned char c) {
    return std::isalnum(c) != 0 || c == '.' || c == '-';
  });
}

std::string safe_file_name(std::string_view name) {
  std::string safe;
  bool space = false;
  for (const char c : name) {
    const auto byte = static_cast<unsigned char>(c);
    const bool replaced = byte <= 0x20 || byte == 0x7F || std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos;
    if (replaced) {
      // "Mission: One" reads better as "Mission One" than with dashes.
      space = !safe.empty();
      continue;
    }
    if (space) safe += ' ';
    space = false;
    safe += c;
  }
  // Leave room for the files inside; never cut a UTF-8 character in half.
  constexpr std::size_t kLongest = 80;
  if (safe.size() > kLongest) {
    auto end = kLongest;
    while (end > 0 && (static_cast<unsigned char>(safe[end]) & 0xC0u) == 0x80u) --end;
    safe.resize(end);
  }
  while (!safe.empty() && (safe.back() == '.' || safe.back() == ' ')) safe.pop_back();
  if (safe.empty()) return "Untitled";
  // Windows reserves these with any extension.
  static constexpr std::array<std::string_view, 6> kReserved{"CON", "PRN", "AUX", "NUL", "COM", "LPT"};
  const auto stem = upper(safe.substr(0, safe.find('.')));
  for (const auto reserved : kReserved) {
    const bool numbered = reserved == "COM" || reserved == "LPT";
    if (stem == reserved || (numbered && stem.size() == 4 && stem.starts_with(reserved) &&
                             std::isdigit(static_cast<unsigned char>(stem[3]))))
      return "_" + safe;
  }
  return safe;
}

JsonValue to_json(const Manifest& manifest) {
  auto module = JsonValue::make_object();
  module.set("id", manifest.module_id).set("name", manifest.module_name).set("version", manifest.module_version);
  auto game = JsonValue::make_object();
  game.set("name", manifest.game)
      .set("titleId", title_id_text(manifest.title_id))
      .set("executables", text_array(manifest.executables))
      .set("needsTitleUpdate", manifest.needs_title_update);
  auto programs = JsonValue::make_object();
  programs.set("player", manifest.player)
      .set("runtimeHost", manifest.runtime_host)
      .set("nativeExtension", manifest.native_extension);
  auto environment = JsonValue::make_object();
  for (const auto& [name, value] : manifest.environment) environment.set(name, value);

  auto root = JsonValue::make_object();
  root.set("schema", "xenon.package")
      .set("version", kManifestVersion)
      .set("name", manifest.name)
      .set("packageVersion", manifest.package_version)
      .set("repository", manifest.repository)
      .set("notes", manifest.notes)
      .set("game", game)
      .set("module", module)
      .set("programs", programs)
      .set("launch", manifest.launch)
      .set("env", environment)
      .set("files", text_array(manifest.files));
  return root;
}

void apply_settings(Manifest& manifest, const JsonValue& settings) {
  if (!settings.is_object()) throw ManifestError("the settings are not a JSON object");
  for (const auto& [key, value] : *settings.as_object()) {
    if (key != "launch" && key != "env") throw ManifestError("unknown settings field \"" + key + "\"");
    if (!value.is_object()) throw ManifestError("the settings field \"" + key + "\" is not an object");
  }
  if (const auto* launch = settings.find("launch"))
    for (const auto& [key, value] : *launch->as_object()) {
      if (std::find(kPlayerFields.begin(), kPlayerFields.end(), key) != kPlayerFields.end())
        throw ManifestError("\"" + key + "\" is decided on the player's PC and cannot be packaged");
      manifest.launch.set(key, value);
    }
  if (const auto* environment = settings.find("env"))
    for (const auto& [name, value] : *environment->as_object()) {
      if (!is_environment_name(name) || is_system_variable(name))
        throw ManifestError("\"" + name + "\" is not a variable a package can set");
      if (!value.is_string()) throw ManifestError("the variable \"" + name + "\" is not text");
      manifest.environment[name] = value.as_string();
    }
}

Manifest parse_manifest(std::string_view text) {
  JsonValue root;
  std::string error;
  if (!JsonValue::parse(text, root, &error)) throw ManifestError("not valid JSON: " + error);
  if (root.get_string("schema") != "xenon.package") throw ManifestError("not a Xenon package");
  if (root.get("version").as_int64() != kManifestVersion)
    throw ManifestError("made by a newer version of Xenon than this program understands");

  Manifest manifest;
  manifest.name = root.get_string("name");
  manifest.package_version = root.get_string("packageVersion");
  manifest.repository = root.get_string("repository");
  manifest.notes = root.get_string("notes");
  const auto game = root.get("game");
  manifest.game = game.get_string("name");
  const auto title_id = game.get_string("titleId");
  if (title_id.size() != 8 || !matches(title_id, [](unsigned char c) { return std::isxdigit(c) != 0; }))
    throw ManifestError("the game's title ID is missing");
  manifest.title_id = static_cast<std::uint32_t>(std::stoul(title_id, nullptr, 16));
  manifest.executables = read_text_array(game, "executables");
  if (manifest.executables.empty() ||
      !std::all_of(manifest.executables.begin(), manifest.executables.end(), is_revision))
    throw ManifestError("the supported game versions are missing");
  manifest.needs_title_update = game.get_bool("needsTitleUpdate");
  const auto module = root.get("module");
  manifest.module_id = module.get_string("id");
  manifest.module_name = module.get_string("name");
  manifest.module_version = module.get_string("version");
  const auto programs = root.get("programs");
  manifest.player = programs.get_string("player");
  manifest.runtime_host = programs.get_string("runtimeHost");
  manifest.native_extension = programs.get_string("nativeExtension");
  manifest.files = read_text_array(root, "files");

  if (manifest.name.empty() || manifest.module_id.empty()) throw ManifestError("the package has no name");
  if (!is_version(manifest.package_version)) throw ManifestError("the package has no valid version");
  if (!std::all_of(manifest.files.begin(), manifest.files.end(), [](const auto& file) { return is_safe_entry_name(file); }))
    throw ManifestError("the package lists an unsafe file name");
  for (const auto* program : {&manifest.player, &manifest.runtime_host, &manifest.native_extension})
    if (std::find(manifest.files.begin(), manifest.files.end(), *program) == manifest.files.end())
      throw ManifestError("the package is missing one of its programs");
  auto settings = JsonValue::make_object();
  settings.set("launch", root.get("launch", JsonValue::make_object()));
  settings.set("env", root.get("env", JsonValue::make_object()));
  apply_settings(manifest, settings);
  return manifest;
}

Manifest load_manifest(const std::filesystem::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) throw ManifestError(tool_support::path_text(file) + " is missing");
  const std::string text((std::istreambuf_iterator<char>(in)), {});
  return parse_manifest(text);
}

JsonValue recomplauncher_manifest(const Manifest& manifest) {
  const auto formats = [](std::vector<std::string> extensions, bool folder) {
    auto file = JsonValue::make_object();
    file.set("type", "file");
    if (!extensions.empty()) file.set("extensions", text_array(extensions));
    auto array = JsonValue::make_array();
    array.append(file);
    if (folder) array.append(JsonValue(JsonValue::Object{{"type", "folder"}}));
    return array;
  };
  auto check = JsonValue::make_object();
  check.set("ids", text_array({title_id_text(manifest.title_id)}));

  auto inputs = JsonValue::make_array();
  std::vector<std::string> args{"--data={data}", "--game={input:game}"};
  auto game = JsonValue::make_object();
  game.set("id", "game")
      .set("role", "game")
      .set("label", manifest.game + " for Xbox 360: your disc image (.iso) or extracted disc folder")
      .set("formats", formats({"iso", "xgd"}, true))
      .set("check", check);
  inputs.append(game);

  // An update the module was not compiled for could only stop the game.
  if (manifest.needs_title_update) {
    auto update = JsonValue::make_object();
    update.set("id", "update")
        .set("role", "update")
        .set("label", manifest.game + " title update")
        .set("help", "The update file from your Xbox 360. This version of the game needs it.")
        .set("formats", formats({}, false));
    inputs.append(update);
    args.push_back("--update={input:update}");
  }
  for (std::size_t i = 1; i <= kMaximumAddOns; ++i) {
    const auto id = "dlc" + std::to_string(i);
    auto add_on = JsonValue::make_object();
    add_on.set("id", id)
        .set("role", "dlc")
        .set("label", "Add-on " + std::to_string(i))
        .set("optional", true)
        .set("formats", formats({}, false))
        .set("check", check);
    inputs.append(add_on);
    args.push_back("--" + id + "={input:" + id + "}");
  }

  auto start = JsonValue::make_object();
  start.set("program", text_array({manifest.player})).set("args", text_array(args)).set("opens", "game");
  auto prepare_args = args;
  prepare_args.insert(prepare_args.begin(), "--prepare");
  auto prepare = JsonValue::make_object();
  prepare.set("program", text_array({manifest.player}))
      .set("args", text_array(prepare_args))
      .set("label", "Checking your game");

  const auto place = [](const char* path) {
    auto array = JsonValue::make_array();
    array.append(JsonValue(JsonValue::Object{{"path", path}}));
    return array;
  };
  auto folders = JsonValue::make_object();
  folders.set("saves", place("{data}/Saves")).set("screenshots", place("{data}/Screenshots")).set("logs", place("{data}/Data"));
  const auto action = [](const char* id, const char* label) {
    return JsonValue(JsonValue::Object{{"id", id}, {"label", label}, {"open", id}});
  };
  auto actions = JsonValue::make_array();
  actions.append(action("saves", "Open Saves Folder"));
  actions.append(action("screenshots", "Open Screenshots Folder"));
  auto windows = JsonValue::make_object();
  windows.set("version", "10").set("graphics", JsonValue(JsonValue::Object{{"d3d12", "12_0"}}));

  auto root = JsonValue::make_object();
  root.set("$schema", "https://recomplauncher.com/schema/recomplauncher.json").set("format", 1).set("name", manifest.name);
  if (!manifest.repository.empty()) root.set("repo", manifest.repository);
  root.set("inputs", inputs)
      .set("start", start)
      .set("prepare", prepare)
      .set("saves", text_array({"{data}/Saves"}))
      .set("folders", folders)
      .set("actions", actions);
  if (manifest.player.ends_with(".exe"))
    root.set("system", JsonValue(JsonValue::Object{{"windows", windows}}));
  root.set("exit_codes", JsonValue(JsonValue::Object{{"0", "ok"}}));
  return root;
}

std::string readme_text(const Manifest& manifest) {
  std::string text = manifest.name + " " + manifest.package_version + "\n\n";
  if (!manifest.notes.empty()) text += manifest.notes + "\n\n";
  text += "This package does not contain the game. You need your own copy of\n" + manifest.game +
          " for Xbox 360.\n\n"
          "To play:\n"
          "1. Put your disc image (.iso) in this folder. An extracted disc folder works too.\n";
  text += manifest.needs_title_update
              ? "2. Put the game's title update in this folder as well. This version needs it.\n"
              : "";
  text += std::string(manifest.needs_title_update ? "3" : "2") +
          ". Put any add-on (DLC) files you have in this folder.\n" +
          (manifest.needs_title_update ? "4" : "3") + ". Start \"" + manifest.player +
          "\".\n\n"
          "The first start moves your files into order:\n"
          "  Game         your disc image\n"
          "  DLC          one folder for each add-on, under its own name\n"
          "  Updates      the title update\n"
          "  Saves        your saved games\n"
          "  Screenshots  your screenshots\n"
          "  Data         settings and logs\n\n"
          "To add more add-ons later, put them in this folder and start the game again.\n\n"
          "Runs on Project Xenon, https://github.com/nimauria/Xenon-Recomp\n"
          "The licenses of everything included are in the licenses folder.\n";
  return text;
}

}  // namespace xenon::package

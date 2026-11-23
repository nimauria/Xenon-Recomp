#include "launch_config.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>

#include "xenon/core/json.hpp"
#include "xenon/input/keyboard_mouse_driver.hpp"

namespace xenon::runtime_host {

namespace {

// Controller button names the chord accepts (case-insensitive). The Guide
// button is reserved for the menu itself and cannot be part of a chord.
std::optional<std::uint16_t> chord_button_from_name(std::string_view name) {
  std::string lower(name);
  std::transform(lower.begin(), lower.end(), lower.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  using namespace xenon::input;
  struct Entry { const char* name; std::uint16_t bit; };
  static constexpr Entry kButtons[] = {
      {"a", A}, {"b", B}, {"x", X}, {"y", Y}, {"back", Back}, {"start", Start},
      {"lb", LeftShoulder}, {"leftshoulder", LeftShoulder}, {"rb", RightShoulder},
      {"rightshoulder", RightShoulder}, {"ls", LeftThumb}, {"leftthumb", LeftThumb},
      {"rs", RightThumb}, {"rightthumb", RightThumb}, {"dpadup", DpadUp}, {"dpaddown", DpadDown},
      {"dpadleft", DpadLeft}, {"dpadright", DpadRight}};
  for (const auto& entry : kButtons) {
    if (lower == entry.name) return entry.bit;
  }
  return std::nullopt;
}

}  // namespace

bool LaunchConfig::load_from_file(const std::string& path, LaunchConfig& out,
                                  std::string& error) {
  std::ifstream file(path, std::ios::binary);
  if (!file.is_open()) {
    error = "Could not open launch configuration file: " + path;
    return false;
  }
  std::ostringstream buffer;
  buffer << file.rdbuf();

  xenon::core::JsonValue root;
  if (!xenon::core::JsonValue::parse(buffer.str(), root, &error)) {
    error = "Launch configuration is not valid JSON: " + error;
    return false;
  }
  if (!root.is_object()) {
    error = "Launch configuration must be a JSON object";
    return false;
  }

  // Absent configVersion means a pre-versioning launcher build; treat that as
  // version 1 rather than rejecting it, since version 1 is also the current
  // schema. Validate before touching any other field so an incompatible
  // schema is rejected up front instead of failing confusingly partway
  // through parsing a field that changed meaning between versions.
  out.config_version = static_cast<int>(root.get_number("configVersion", 1));
  if (out.config_version < 1) {
    error = "Launch configuration has an invalid configVersion (" +
            std::to_string(out.config_version) + "); expected >= 1";
    return false;
  }
  if (out.config_version > LaunchConfig::kCurrentVersion) {
    error = "Launch configuration version " + std::to_string(out.config_version) +
            " is newer than this xenon_runtime_host build supports (max " +
            std::to_string(LaunchConfig::kCurrentVersion) +
            "). Rebuild/reinstall a matching runtime host.";
    return false;
  }

  out.session_id = root.get_string("sessionId");
  out.session_dir = root.get_string("sessionDir");
  if (out.session_dir.empty()) {
    error = "Launch configuration is missing required field 'sessionDir'";
    return false;
  }

  out.game_id = root.get_string("gameId");
  out.title = root.get_string("title");
  out.content_path = root.get_string("contentPath");
  if (out.content_path.empty()) {
    error = "Launch configuration is missing required field 'contentPath'";
    return false;
  }

  out.module_id = root.get_string("moduleId");
  out.module_name = root.get_string("moduleName");
  out.module_path = root.get_string("modulePath");
  out.module_version = root.get_string("moduleVersion");
  if (const auto* settings = root.find("moduleSettings")) {
    out.module_settings_json = settings->dump();
  }
  if (const auto* requirements = root.find("runtimeApiRequirements")) {
    out.runtime_api_requirements_json = requirements->dump();
  }
  out.native_extension_path = root.get_string("nativeExtensionPath");
  out.adaptive_observation_path = root.get_string("adaptiveObservationPath");

  out.profile_id = root.get_string("profileId");
  out.profile_name = root.get_string("profileName");
  out.region = root.get_string("region");
  // profileXuid is a decimal string, not a JSON number: a 64-bit XUID does
  // not fit exactly in JsonValue's double-based number representation (see
  // RuntimeBridge::launch()'s matching encoding).
  out.profile_xuid = 0;
  if (const auto xuid_text = root.get_string("profileXuid"); !xuid_text.empty()) {
    try {
      out.profile_xuid = std::stoull(xuid_text);
    } catch (const std::exception&) {
      error = "Launch configuration field 'profileXuid' is not a valid unsigned 64-bit integer: " +
              xuid_text;
      return false;
    }
  }

  out.renderer = root.get_string("renderer", "Automatic");
  out.shader_cache = root.get_bool("shaderCache", true);
  out.shader_cache_mode = root.get_string("shaderCacheMode", "Persistent");
  if (const auto resolution = root.get_string("displayResolution"); !resolution.empty()) {
    const auto separator = resolution.find_first_of("xX");
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    if (separator != std::string::npos) {
      const auto parse = [](std::string_view text, std::uint32_t& value) {
        if (text.empty() || text.size() > 5) return false;
        value = 0;
        for (const char c : text) {
          if (c < '0' || c > '9') return false;
          value = value * 10u + static_cast<std::uint32_t>(c - '0');
        }
        return true;
      };
      const std::string_view text{resolution};
      if (!parse(text.substr(0, separator), width) ||
          !parse(text.substr(separator + 1), height)) {
        width = height = 0;
      }
    }
    if (width < 320u || height < 240u || width > 16384u || height > 16384u) {
      error = "Launch configuration field 'displayResolution' must be WIDTHxHEIGHT between "
              "320x240 and 16384x16384: " + resolution;
      return false;
    }
    out.display_width = width;
    out.display_height = height;
  }

  out.input_backend = root.get_string("inputBackend", "Automatic");
  out.input_preferred_device = root.get_string("inputPreferredDevice", "Automatic");
  out.input_deadzone = root.get_number("inputDeadzone", 0.10);
  out.input_rumble = root.get_bool("inputRumble", true);
  out.input_background = root.get_bool("inputBackground", false);
  out.input_module_api_version = static_cast<int>(root.get_number("inputModuleApiVersion", 0));
  out.input_profile_store_path = root.get_string("inputProfileStorePath");
  out.input_script_path = root.get_string("inputScript");
  out.input_user_sources.clear();
  if (const auto* routes = root.find("inputUserSources")) {
    if (const auto* route_array = routes->as_array()) {
      for (const auto& route : *route_array) {
        InputUserSources parsed_route{};
        parsed_route.user_index = static_cast<std::uint32_t>(route.get_number("userIndex", 0));
        if (const auto* sources = route.find("sources")) {
          if (const auto* source_array = sources->as_array()) {
            for (const auto& source : *source_array) {
              if (source.is_string()) parsed_route.sources.push_back(source.as_string());
            }
          }
        }
        if (parsed_route.user_index < 4) out.input_user_sources.push_back(std::move(parsed_route));
      }
    }
  }

  out.audio_master_volume = root.get_number("audioMasterVolume", 1.0);
  out.audio_mute_unfocused = root.get_bool("audioMuteUnfocused", false);
  out.audio_latency_profile = root.get_string("audioLatencyProfile");
  out.log_verbose = root.get_bool("logVerbose", false);
  out.diagnostic_events = root.get_bool("diagnosticEvents", false);
  out.probe_logs = root.get_bool("probeLogs", false);

  out.memory_watch_targets.clear();
  if (const auto* watch = root.find("memoryWatch")) {
    const auto* watch_array = watch->as_array();
    if (!watch_array) {
      error = "Launch configuration field 'memoryWatch' must be an array of guest addresses";
      return false;
    }
    for (const auto& entry : *watch_array) {
      if (entry.is_string()) {
        const auto target = xenon::core::parse_watch_target(entry.as_string());
        if (!target) {
          error = "Launch configuration 'memoryWatch' entry is not a valid address or "
                  "pointer chain: " +
                  entry.as_string();
          return false;
        }
        out.memory_watch_targets.push_back(*target);
      } else if (entry.type() == xenon::core::JsonValue::Type::Number) {
        const double number = entry.as_number();
        if (number < 0.0 || number > 4294967295.0) {
          error = "Launch configuration 'memoryWatch' entry is outside the 32-bit guest space";
          return false;
        }
        out.memory_watch_targets.push_back(static_cast<std::uint32_t>(number));
      } else {
        error = "Launch configuration 'memoryWatch' entries must be numbers or strings";
        return false;
      }
    }
  }
  out.memory_watch_history =
      static_cast<std::uint32_t>(root.get_number("memoryWatchHistory", 4096));
  out.memory_watch_poll_ms = static_cast<std::uint32_t>(root.get_number("memoryWatchPollMs", 1));
  const double probe_frames = root.get_number("temporalProbeFrames", 0);
  if (probe_frames < 0 || probe_frames > 1000000 || probe_frames != static_cast<double>(static_cast<std::uint32_t>(probe_frames))) {
    error = "Launch configuration 'temporalProbeFrames' must be a whole number of frames from 0 to 1000000";
    return false;
  }
  out.temporal_probe_frames = static_cast<std::uint32_t>(probe_frames);

  out.title_update_path = root.get_string("titleUpdatePath");
  out.dlc_root_path = root.get_string("dlcRootPath");

  out.dlc.clear();
  // find() (not get(), which returns a JsonValue by value) so dlc_field
  // points into `root` itself - a pointer taken from get()'s temporary
  // return value would dangle past the end of this if-statement's
  // initializer, before the loop body below ever runs.
  if (const auto* dlc_field = root.find("dlc")) {
    if (const auto* dlc_array = dlc_field->as_array()) {
      for (const auto& entry : *dlc_array) {
        DlcEntry dlc_entry;
        dlc_entry.type = entry.get_string("type");
        dlc_entry.path = entry.get_string("path");
        out.dlc.push_back(std::move(dlc_entry));
      }
    }
  }

  out.save_path = root.get_string("savePath");
  out.screenshots_path = root.get_string("screenshotsPath");
  out.offline = root.get_bool("offline", true);
  out.headless_mode = root.get_bool("headlessMode", false);

  // "runtimeMenu": the Xenon Guide overlay (see RuntimeMenuSettings).
  if (const auto* menu = root.find("runtimeMenu")) {
    if (!menu->is_object()) {
      error = "Launch configuration field 'runtimeMenu' must be an object";
      return false;
    }
    auto& settings = out.runtime_menu;
    settings.enabled = menu->get_bool("enabled", true);
    settings.guide_button = menu->get_bool("guideButton", true);
    settings.guide_passthrough = menu->get_bool("guidePassthrough", false);
    settings.confirm_quit = menu->get_bool("confirmQuit", true);
    settings.language = menu->get_string("language", "auto");
    settings.keyboard_hotkey = menu->get_string("keyboardHotkey", "F10");
    settings.hotkey_code = 0;
    if (!settings.keyboard_hotkey.empty()) {
      const auto key = xenon::input::key_from_name(settings.keyboard_hotkey);
      if (!key) {
        error = "Launch configuration field 'runtimeMenu.keyboardHotkey' names an unknown key: " +
                settings.keyboard_hotkey;
        return false;
      }
      settings.hotkey_code = *key;
    }
    const auto hold = menu->get_number("chordHoldMs", 1500.0);
    if (hold < 200.0 || hold > 10000.0) {
      error = "Launch configuration field 'runtimeMenu.chordHoldMs' must be between 200 and 10000";
      return false;
    }
    settings.chord_hold_ms = static_cast<std::uint32_t>(hold);
    settings.controller_chord.clear();
    settings.chord_mask = 0;
    if (const auto* chord = menu->find("controllerChord")) {
      const auto* names = chord->as_array();
      if (!names) {
        error = "Launch configuration field 'runtimeMenu.controllerChord' must be an array";
        return false;
      }
      for (const auto& name_value : *names) {
        const auto name = name_value.as_string();
        const auto bit = chord_button_from_name(name);
        if (!bit) {
          error = "Launch configuration field 'runtimeMenu.controllerChord' names an unknown "
                  "button: " + name;
          return false;
        }
        settings.controller_chord.push_back(name);
        settings.chord_mask = static_cast<std::uint16_t>(settings.chord_mask | *bit);
      }
    } else {
      settings.controller_chord = {"Back", "Start"};
      settings.chord_mask = static_cast<std::uint16_t>(xenon::input::Back | xenon::input::Start);
    }
  }

  return true;
}

}  // namespace xenon::runtime_host

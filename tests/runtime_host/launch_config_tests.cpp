// Unit tests for xenon::runtime_host::LaunchConfig::load_from_file - the
// input side of the launcher/runtime-host IPC contract documented in
// docs/runtime/RUNTIME_HOST.md. RuntimeBridge (launcher side) is exercised
// separately in launcher/tests/runtime/runtime_bridge_tests.cpp; this file
// only covers config parsing/validation in isolation, without any Qt or
// process-spawning dependency.

#include "launch_config.hpp"
#include "xenon/input/types.hpp"
#include "host_setup.hpp"
#include "xenon/logging/logger.hpp"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace {

using xenon::runtime_host::LaunchConfig;

class TempFile {
 public:
  explicit TempFile(std::string_view name) {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() /
            ("xenon_launch_config_test_" + std::to_string(stamp) + "_" + std::string(name));
  }
  ~TempFile() {
    std::error_code ec;
    std::filesystem::remove(path_, ec);
  }

  void write(std::string_view contents) const {
    std::ofstream file(path_, std::ios::binary | std::ios::trunc);
    file << contents;
  }

  [[nodiscard]] std::string string() const { return path_.string(); }

 private:
  std::filesystem::path path_{};
};

}  // namespace

int main() {
  std::cout << "Testing Xenon Runtime Host LaunchConfig...\n";

  // Test 1: a complete, valid config round-trips every field.
  {
    TempFile file("valid.json");
    file.write(R"json({
      "configVersion": 1,
      "sessionId": "session-123",
      "sessionDir": "C:/sessions/session-123",
      "gameId": "halo3",
      "title": "Halo 3",
      "contentPath": "C:/Games/Halo3",
      "moduleId": "org.example.halo3-module",
      "moduleName": "Halo 3 Module",
      "modulePath": "C:/Xenon/modules/halo3-module",
      "moduleVersion": "1.2.0",
      "moduleSettings": {"difficulty": "ace", "hud": true},
      "runtimeApiRequirements": {"input": {"version": 1, "required": true}},
      "nativeExtensionPath": "C:/Xenon/modules/halo3-module/native/halo3.dll",
      "profileId": "profile-1",
      "profileName": "Player One",
      "region": "Auto (Global)",
      "profileXuid": "16140901064495857665",
      "renderer": "Vulkan",
      "shaderCache": false,
      "shaderCacheMode": "MemoryOnly",
      "inputBackend": "XInput",
      "inputPreferredDevice": "xinput:controller-0",
      "inputDeadzone": 0.15,
      "inputRumble": false,
      "inputBackground": true,
      "inputModuleApiVersion": 1,
      "inputProfileStorePath": "C:/Xenon/profiles/input.conf",
      "inputUserSources": [
        {"userIndex": 0, "sources": ["xinput:controller-0", "sdl:hotas-1"]},
        {"userIndex": 1, "sources": ["xinput:controller-1"]}
      ],
      "audioMasterVolume": 0.75,
      "audioMuteUnfocused": true,
      "audioLatencyProfile": "Low",
      "logVerbose": true,
      "diagnosticEvents": true,
      "probeLogs": true,
      "titleUpdatePath": "C:/Games/Halo3/TU",
      "dlcRootPath": "C:/Games/Halo3/DLC",
      "dlc": [
        {"type": "DLC", "path": "C:/Games/Halo3/DLC/map1"},
        {"type": "TitleUpdate", "path": "C:/Games/Halo3/TU/tu1.xex"}
      ],
      "savePath": "C:/Xenon/saves/halo3",
      "screenshotsPath": "C:/Xenon/screenshots/halo3",
      "offline": false
    })json");

    LaunchConfig config{};
    std::string error;
    const bool ok = LaunchConfig::load_from_file(file.string(), config, error);
    assert(ok && "A well-formed config should parse successfully");
    assert(error.empty());
    assert(config.config_version == 1);
    assert(config.session_id == "session-123");
    assert(config.session_dir == "C:/sessions/session-123");
    assert(config.game_id == "halo3");
    assert(config.title == "Halo 3");
    assert(config.content_path == "C:/Games/Halo3");
    assert(config.module_id == "org.example.halo3-module");
    assert(config.native_extension_path ==
           "C:/Xenon/modules/halo3-module/native/halo3.dll");
    assert(config.profile_xuid == 16140901064495857665ULL);
    assert(config.renderer == "Vulkan");
    assert(config.shader_cache == false);
    assert(config.shader_cache_mode == "MemoryOnly");
    assert(config.module_settings_json.find("difficulty") != std::string::npos);
    assert(config.runtime_api_requirements_json.find("input") != std::string::npos);
    assert(config.input_backend == "XInput");
    assert(config.input_preferred_device == "xinput:controller-0");
    assert(config.input_deadzone == 0.15);
    assert(config.input_rumble == false);
    assert(config.input_background == true);
    assert(config.input_module_api_version == 1);
    assert(config.input_profile_store_path == "C:/Xenon/profiles/input.conf");
    assert(config.input_user_sources.size() == 2);
    assert(config.input_user_sources[0].user_index == 0);
    assert(config.input_user_sources[0].sources.size() == 2);
    assert(config.input_user_sources[0].sources[1] == "sdl:hotas-1");
    assert(config.audio_master_volume == 0.75);
    assert(config.audio_mute_unfocused == true);
    assert(config.audio_latency_profile == "Low");
    assert(config.log_verbose == true);
    assert(config.diagnostic_events == true);
    assert(config.probe_logs == true);
    assert(config.title_update_path == "C:/Games/Halo3/TU");
    assert(config.dlc_root_path == "C:/Games/Halo3/DLC");
    assert(config.dlc.size() == 2);
    assert(config.dlc[0].type == "DLC");
    assert(config.dlc[0].path == "C:/Games/Halo3/DLC/map1");
    assert(config.dlc[1].type == "TitleUpdate");
    assert(config.save_path == "C:/Xenon/saves/halo3");
    assert(config.screenshots_path == "C:/Xenon/screenshots/halo3");
    assert(config.offline == false);

    // Regression: savePath was parsed but never handed to the session, so
    // game saves went to a new temporary folder each run and were lost.
    const auto session_config = xenon::runtime_host::build_session_config(config);
    assert(session_config.save_root_path == std::filesystem::path("C:/Xenon/saves/halo3"));
  }
  std::cout << "  [PASS] Valid config round-trips every field\n";

  // Test 2: a missing file fails cleanly with a descriptive error.
  {
    LaunchConfig config{};
    std::string error;
    const bool ok = LaunchConfig::load_from_file(
        (std::filesystem::temp_directory_path() / "xenon_does_not_exist.json").string(),
        config, error);
    assert(!ok && "A missing file must not parse successfully");
    assert(!error.empty());
  }
  std::cout << "  [PASS] Missing file is rejected\n";

  // Test 3: malformed JSON fails cleanly.
  {
    TempFile file("malformed.json");
    file.write("{ this is not valid json");

    LaunchConfig config{};
    std::string error;
    const bool ok = LaunchConfig::load_from_file(file.string(), config, error);
    assert(!ok && "Malformed JSON must not parse successfully");
    assert(!error.empty());
  }
  std::cout << "  [PASS] Malformed JSON is rejected\n";

  // Test 4: a JSON value that is not an object (e.g. a bare array) fails.
  {
    TempFile file("not_object.json");
    file.write("[1, 2, 3]");

    LaunchConfig config{};
    std::string error;
    const bool ok = LaunchConfig::load_from_file(file.string(), config, error);
    assert(!ok && "A non-object top-level JSON value must not parse successfully");
    assert(!error.empty());
  }
  std::cout << "  [PASS] Non-object top-level JSON is rejected\n";

  // Test 5: missing the required "sessionDir" field fails.
  {
    TempFile file("missing_session_dir.json");
    file.write(R"json({"contentPath": "C:/Games/Halo3"})json");

    LaunchConfig config{};
    std::string error;
    const bool ok = LaunchConfig::load_from_file(file.string(), config, error);
    assert(!ok && "A config missing sessionDir must be rejected");
    assert(error.find("sessionDir") != std::string::npos);
  }
  std::cout << "  [PASS] Missing sessionDir is rejected with a specific error\n";

  // Test 6: missing the required "contentPath" field fails.
  {
    TempFile file("missing_content_path.json");
    file.write(R"json({"sessionDir": "C:/sessions/x"})json");

    LaunchConfig config{};
    std::string error;
    const bool ok = LaunchConfig::load_from_file(file.string(), config, error);
    assert(!ok && "A config missing contentPath must be rejected");
    assert(error.find("contentPath") != std::string::npos);
  }
  std::cout << "  [PASS] Missing contentPath is rejected with a specific error\n";

  // Test 7: an absent configVersion defaults to 1 (backward compatibility
  // with a launcher build that predates versioning) rather than being
  // rejected.
  {
    TempFile file("no_version.json");
    file.write(R"json({"sessionDir": "C:/sessions/x", "contentPath": "C:/Games/X"})json");

    LaunchConfig config{};
    std::string error;
    const bool ok = LaunchConfig::load_from_file(file.string(), config, error);
    assert(ok && "A config with no configVersion should default to version 1");
    assert(config.config_version == 1);
  }
  std::cout << "  [PASS] Missing configVersion defaults to version 1\n";

  // Test 8: a configVersion newer than this build supports is rejected
  // up front, before any other field is trusted.
  {
    TempFile file("future_version.json");
    file.write(R"json({
      "configVersion": 999,
      "sessionDir": "C:/sessions/x",
      "contentPath": "C:/Games/X"
    })json");

    LaunchConfig config{};
    std::string error;
    const bool ok = LaunchConfig::load_from_file(file.string(), config, error);
    assert(!ok && "A configVersion newer than kCurrentVersion must be rejected");
    assert(error.find("999") != std::string::npos);
  }
  std::cout << "  [PASS] A too-new configVersion is rejected\n";

  // Test 9: a configVersion of 0 (or negative) is rejected as invalid,
  // rather than silently accepted.
  {
    TempFile file("zero_version.json");
    file.write(R"json({
      "configVersion": 0,
      "sessionDir": "C:/sessions/x",
      "contentPath": "C:/Games/X"
    })json");

    LaunchConfig config{};
    std::string error;
    const bool ok = LaunchConfig::load_from_file(file.string(), config, error);
    assert(!ok && "A configVersion of 0 must be rejected");
  }
  std::cout << "  [PASS] A zero configVersion is rejected\n";

  // Test 10: renderer/inputBackend default to "Automatic" when omitted, and
  // offline defaults to true.
  {
    TempFile file("defaults.json");
    file.write(R"json({"sessionDir": "C:/sessions/x", "contentPath": "C:/Games/X"})json");

    LaunchConfig config{};
    std::string error;
    const bool ok = LaunchConfig::load_from_file(file.string(), config, error);
    assert(ok);
    assert(config.renderer == "Automatic");
    assert(config.shader_cache == true);
    assert(config.shader_cache_mode == "Persistent");
    assert(config.input_backend == "Automatic");
    assert(config.input_preferred_device == "Automatic");
    assert(config.input_deadzone == 0.10);
    assert(config.input_rumble == true);
    assert(config.input_background == false);
    assert(config.input_user_sources.empty());
    assert(config.audio_master_volume == 1.0);
    assert(config.audio_mute_unfocused == false);
    assert(config.audio_latency_profile.empty());
    assert(config.log_verbose == false);
    assert(config.diagnostic_events == false);
    assert(config.probe_logs == false);
    assert(config.offline == true);
    assert(config.dlc.empty());
  }
  std::cout << "  [PASS] Optional fields fall back to documented defaults\n";

  // Test 11 (Part 5.1 of the Gracemeria readiness pass): headlessMode
  // defaults to false (every ordinary launcher Play action is Normal Play -
  // see main.cpp's strict content/presentation/audio failure semantics,
  // which only relax when this is explicitly true).
  {
    TempFile file("no_headless.json");
    file.write(R"json({"sessionDir": "C:/sessions/x", "contentPath": "C:/Games/X"})json");

    LaunchConfig config{};
    std::string error;
    const bool ok = LaunchConfig::load_from_file(file.string(), config, error);
    assert(ok);
    assert(config.headless_mode == false &&
           "headlessMode must default to false - an ordinary launch is always Normal Play");
  }
  std::cout << "  [PASS] headlessMode defaults to false (Normal Play)\n";

  // Test 12: an explicit headlessMode=true round-trips.
  {
    TempFile file("headless.json");
    file.write(R"json({
      "sessionDir": "C:/sessions/x",
      "contentPath": "C:/Games/X",
      "headlessMode": true
    })json");

    LaunchConfig config{};
    std::string error;
    const bool ok = LaunchConfig::load_from_file(file.string(), config, error);
    assert(ok);
    assert(config.headless_mode == true);
  }
  std::cout << "  [PASS] Explicit headlessMode=true round-trips\n";

  // displayResolution sizes the host window; it defaults to 1280x720, the
  // Xbox 360's native HD output, and a
  // malformed or out-of-range value is a launch error, not a silent default.
  {
    TempFile file("display_default.json");
    file.write(R"json({"sessionDir": "C:/sessions/x", "contentPath": "C:/Games/X"})json");
    LaunchConfig config{};
    std::string error;
    assert(LaunchConfig::load_from_file(file.string(), config, error));
    assert(config.display_width == 1280u && config.display_height == 720u);
  }
  {
    TempFile file("display_1440p.json");
    file.write(R"json({"sessionDir": "C:/sessions/x", "contentPath": "C:/Games/X",
                       "displayResolution": "2560x1440"})json");
    LaunchConfig config{};
    std::string error;
    assert(LaunchConfig::load_from_file(file.string(), config, error));
    assert(config.display_width == 2560u && config.display_height == 1440u);
  }
  for (const char* bad : {"1920", "1920x", "x1080", "1920x1080p", "-1x720", "100x100",
                          "99999x1080"}) {
    TempFile file("display_bad.json");
    file.write(std::string(R"json({"sessionDir": "C:/sessions/x", "contentPath": "C:/Games/X",
                                   "displayResolution": ")json") +
               bad + "\"}");
    LaunchConfig config{};
    std::string error;
    assert(!LaunchConfig::load_from_file(file.string(), config, error));
    assert(error.find("displayResolution") != std::string::npos);
  }
  std::cout << "  [PASS] displayResolution defaults to 1280x720 and rejects bad values\n";

  // Test 13: memoryWatch accepts hex strings, decimal strings and numbers, and
  // defaults to disabled.
  {
    TempFile file("watch.json");
    file.write(R"json({
      "sessionDir": "C:/sessions/x",
      "contentPath": "C:/Games/X",
      "memoryWatch": ["0x829DDEBC", "2191220416", 2191220420, "0x8293B930->0x8->0x0"],
      "memoryWatchHistory": 128,
      "memoryWatchPollMs": 5
    })json");

    LaunchConfig config{};
    std::string error;
    const bool ok = LaunchConfig::load_from_file(file.string(), config, error);
    assert(ok);
    assert(config.memory_watch_targets.size() == 4u);
    assert(config.memory_watch_targets[0] == xenon::core::WatchTarget{0x829DDEBCu});
    assert(config.memory_watch_targets[1] == xenon::core::WatchTarget{2191220416u});
    assert(config.memory_watch_targets[2] == xenon::core::WatchTarget{2191220420u});
    assert((config.memory_watch_targets[3] ==
            xenon::core::WatchTarget{0x8293B930u, {0x8u, 0x0u}}));

    TempFile bad("watch_bad.json");
    bad.write(R"json({
      "sessionDir": "C:/sessions/x",
      "contentPath": "C:/Games/X",
      "memoryWatch": ["0x8293B930->"]
    })json");
    LaunchConfig rejected{};
    assert(!LaunchConfig::load_from_file(bad.string(), rejected, error));
    assert(error.find("0x8293B930->") != std::string::npos);
    assert(config.memory_watch_history == 128u);
    assert(config.memory_watch_poll_ms == 5u);

    TempFile absent("watch_absent.json");
    absent.write(R"json({"sessionDir": "C:/sessions/x", "contentPath": "C:/Games/X"})json");
    LaunchConfig defaults{};
    assert(LaunchConfig::load_from_file(absent.string(), defaults, error));
    assert(defaults.memory_watch_targets.empty());
    assert(defaults.memory_watch_history == 4096u);
    assert(defaults.memory_watch_poll_ms == 1u);
  }
  std::cout << "  [PASS] memoryWatch addresses parse and default to disabled\n";

  // Test 14: malformed memoryWatch entries are rejected rather than ignored.
  for (const char* bad : {R"json("memoryWatch": "0x1000")json", R"json("memoryWatch": ["nope"])json",
                          R"json("memoryWatch": ["0x1000zz"])json",
                          R"json("memoryWatch": ["0x100000000"])json",
                          R"json("memoryWatch": [-4])json", R"json("memoryWatch": [true])json"}) {
    TempFile file("watch_bad.json");
    file.write(std::string(R"json({"sessionDir": "C:/sessions/x", "contentPath": "C:/Games/X", )json") +
               bad + "}");
    LaunchConfig config{};
    std::string error;
    assert(!LaunchConfig::load_from_file(file.string(), config, error) &&
           "an invalid memoryWatch must fail the launch config");
    assert(error.find("memoryWatch") != std::string::npos);
  }
  std::cout << "  [PASS] Invalid memoryWatch entries are rejected\n";

  // Test 15: temporalProbeFrames arms the temporal probe, defaults to off and
  // rejects values that are not a whole number of frames.
  {
    TempFile file("probe.json");
    file.write(R"json({"sessionDir": "C:/sessions/x", "contentPath": "C:/Games/X",
                      "temporalProbeFrames": 60})json");
    LaunchConfig config{};
    std::string error;
    assert(LaunchConfig::load_from_file(file.string(), config, error));
    assert(config.temporal_probe_frames == 60u);

    TempFile absent("probe_absent.json");
    absent.write(R"json({"sessionDir": "C:/sessions/x", "contentPath": "C:/Games/X"})json");
    LaunchConfig defaults{};
    assert(LaunchConfig::load_from_file(absent.string(), defaults, error));
    assert(defaults.temporal_probe_frames == 0u);

    for (const char* bad : {"-1", "2.5", "1000001"}) {
      TempFile invalid("probe_bad.json");
      invalid.write(std::string(R"json({"sessionDir": "C:/sessions/x", "contentPath": "C:/Games/X", "temporalProbeFrames": )json") +
                    bad + "}");
      LaunchConfig rejected{};
      assert(!LaunchConfig::load_from_file(invalid.string(), rejected, error));
      assert(error.find("temporalProbeFrames") != std::string::npos);
    }
  }
  std::cout << "  [PASS] temporalProbeFrames parses, defaults to off and rejects bad values\n";

  // Per-run error logs: a folder per run named by its start time, the newest
  // kept, one file per subsystem.
  {
    std::tm when{};
    when.tm_year = 2026 - 1900; when.tm_mon = 9; when.tm_mday = 30;
    when.tm_hour = 20; when.tm_min = 5; when.tm_sec = 9;
    assert(xenon::runtime_host::error_log_run_name(when) == "2026-10-30_20-05-09");

    const auto session = std::filesystem::temp_directory_path() / "xenon_error_log_runs_test";
    std::filesystem::remove_all(session);
    const auto errors = session / "errors";
    std::filesystem::create_directories(errors);
    const char* existing[] = {"2026-10-29_10-00-00", "2026-10-29_10-00-00-2",
                              "2026-10-30_09-00-00", "2026-10-28_23-59-59"};
    for (const auto* name : existing) std::filesystem::create_directories(errors / name);
    std::filesystem::create_directories(errors / "keep-me");  // not a run folder
    std::ofstream(errors / "notes.txt") << "x";

    // Keeping two removes the two oldest runs only.
    xenon::runtime_host::prune_error_log_runs(errors, 2);
    assert(!std::filesystem::exists(errors / "2026-10-28_23-59-59"));
    assert(!std::filesystem::exists(errors / "2026-10-29_10-00-00"));
    assert(std::filesystem::exists(errors / "2026-10-29_10-00-00-2"));
    assert(std::filesystem::exists(errors / "2026-10-30_09-00-00"));
    assert(std::filesystem::exists(errors / "keep-me") && std::filesystem::exists(errors / "notes.txt"));

    // Opening keeps `keep_runs` including the new one and routes the logger there.
    const auto run = xenon::runtime_host::open_error_logs(session.string(), 2);
    assert(!run.empty() && std::filesystem::is_directory(run));
    assert(run.parent_path() == errors);
    assert(!std::filesystem::exists(errors / "2026-10-29_10-00-00-2"));
    assert(std::filesystem::exists(errors / "2026-10-30_09-00-00"));
    auto& logger = xenon::logging::Logger::instance();
    logger.set_sink([](xenon::logging::Level, std::string_view, std::string_view) {});
    logger.log(xenon::logging::Level::Error, "filesystem", "game:\\missing.bin was not found");
    assert(std::filesystem::exists(run / "filesystem.log"));
    // A second run in the same second gets its own folder.
    const auto again = xenon::runtime_host::open_error_logs(session.string(), 5);
    assert(again != run && again.parent_path() == errors);
    logger.set_error_directory("");
    logger.set_sink({});
    std::filesystem::remove_all(session);
  }
  std::cout << "  [PASS] Error logs get a timestamped folder per run, oldest pruned\n";

  // runtimeMenu: defaults when absent, custom values, and precise failures.
  {
    const auto base = [](const std::string& extra) {
      return std::string(R"json({"configVersion": 1, "sessionId": "s", "sessionDir": "d",
        "gameId": "g", "title": "t", "contentPath": "c")json") + extra + "}";
    };
    TempFile defaults("menu_defaults.json");
    defaults.write(base(""));
    LaunchConfig config;
    std::string error;
    assert(LaunchConfig::load_from_file(defaults.string(), config, error));
    assert(config.runtime_menu.enabled && config.runtime_menu.guide_button);
    assert(config.runtime_menu.keyboard_hotkey == "F10" && config.runtime_menu.hotkey_code == 0x43);
    assert(config.runtime_menu.chord_hold_ms == 1500 && config.runtime_menu.confirm_quit);
    assert(!config.runtime_menu.guide_passthrough && config.runtime_menu.language == "auto");
    assert(config.runtime_menu.chord_mask == (xenon::input::Back | xenon::input::Start));

    TempFile custom("menu_custom.json");
    custom.write(base(R"json(, "runtimeMenu": {"enabled": false, "keyboardHotkey": "",
      "guideButton": false, "controllerChord": ["lb", "RB", "Y"], "chordHoldMs": 800,
      "guidePassthrough": true, "language": "fr", "confirmQuit": false})json"));
    LaunchConfig custom_config;
    assert(LaunchConfig::load_from_file(custom.string(), custom_config, error));
    const auto& m = custom_config.runtime_menu;
    assert(!m.enabled && !m.guide_button && m.hotkey_code == 0 && m.chord_hold_ms == 800);
    assert(m.guide_passthrough && m.language == "fr" && !m.confirm_quit);
    assert(m.chord_mask == (xenon::input::LeftShoulder | xenon::input::RightShoulder | xenon::input::Y));

    const auto rejects = [&](const std::string& extra, const std::string& field) {
      TempFile bad("menu_bad.json");
      bad.write(base(extra));
      LaunchConfig rejected;
      std::string message;
      return !LaunchConfig::load_from_file(bad.string(), rejected, message) &&
             message.find(field) != std::string::npos;
    };
    assert(rejects(R"json(, "runtimeMenu": {"keyboardHotkey": "NotAKey"})json", "runtimeMenu.keyboardHotkey"));
    assert(rejects(R"json(, "runtimeMenu": {"controllerChord": ["Back", "Banana"]})json", "runtimeMenu.controllerChord"));
    assert(rejects(R"json(, "runtimeMenu": {"controllerChord": ["Guide"]})json", "runtimeMenu.controllerChord"));
    assert(rejects(R"json(, "runtimeMenu": {"chordHoldMs": 5})json", "runtimeMenu.chordHoldMs"));
    assert(rejects(R"json(, "runtimeMenu": 3)json", "runtimeMenu"));
  }
  std::cout << "  [PASS] runtimeMenu defaults, custom values and precise load errors\n";

  std::cout << "All LaunchConfig tests passed!\n";
  return 0;
}

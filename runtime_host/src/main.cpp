// Generic Xenon runtime/game-host process entry point. See
// docs/runtime/RUNTIME_HOST.md for the full process/IPC contract this implements.
//
// This process is the only thing that ever creates and owns a XenonSession.
// The launcher never executes guest code itself (see
// docs/architecture/PROJECT_STRUCTURE.md); it spawns one of these per Play
// action, hands it a launch configuration, and supervises it entirely
// through files in the session directory (status.json out, stop.signal in).
// Running detached from the launcher process is what makes "the game
// continues if the launcher exits" true: there is no parent/child
// relationship the OS would tear down together.

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <io.h>
#else
#include <unistd.h>
#endif

#include "content_source.hpp"
#include "crash_report.hpp"
#include "launch_config.hpp"
#include "menu/builtin_items.hpp"
#include "menu/runtime_menu.hpp"
#include "menu/ui_builder.hpp"
#include "session_supervisor.hpp"
#include "presentation_host.hpp"
#include "status_writer.hpp"
#include "xenon/core/session.hpp"
#include "xenon/filesystem/title_update_file.hpp"
#include "xenon/gpu/perf_stats.hpp"
#include "xenon/logging/activity_trace.hpp"
#include "xenon/logging/diagnostic_events.hpp"
#include "xenon/logging/logger.hpp"
#include "xenon/logging/probe_log.hpp"
#if defined(XENON_RUNTIME_HAS_MEMORY) && XENON_RUNTIME_HAS_MEMORY
#include "xenon/memory/host_vm.hpp"
#include "xenon/memory/types.hpp"
#endif
#include "xenon/xam/content_graph.hpp"
#include "xenon/xbox/xex_loader.hpp"
#include "host_setup.hpp"

using xenon::runtime_host::LaunchConfig;
using xenon::runtime_host::StatusWriter;
using namespace xenon::runtime_host;

namespace {

// The session as the supervisor sees it.
class SessionAdapter final : public xenon::runtime_host::SessionControl {
 public:
  explicit SessionAdapter(xenon::core::XenonSession& session) : session_(session) {}
  std::string stop() override { return session_.stop().message; }
  void shutdown() override { session_.shutdown(); }

 private:
  xenon::core::XenonSession& session_;
};

[[nodiscard]] std::filesystem::path executable_directory(const char* argv0) {
  std::error_code error;
  auto path = std::filesystem::absolute(argv0 ? argv0 : "", error);
  return error ? std::filesystem::path{} : path.parent_path();
}

// The language the menu text uses: the launch setting, or for "auto" the
// title's XAM language (so the overlay matches the game).
[[nodiscard]] std::string menu_language(const LaunchConfig& launch,
                                        xenon::core::XenonSession& session) {
  if (launch.runtime_menu.language != "auto") return launch.runtime_menu.language;
  static const char* const kCodes[] = {"",   "en", "ja", "de", "fr", "es",
                                       "it", "ko", "zh", "pt", "pl", "ru"};
  if (auto* xam = session.xam()) {
    const auto id = static_cast<std::size_t>(xam->locale().language());
    if (id < std::size(kCodes) && kCodes[id][0] != '\0') return kCodes[id];
  }
  return "en";
}

}  // namespace

int main(int argc, char** argv) {
  const auto config_path = parse_launch_config_argument(argc, argv);
  if (!config_path) {
    std::cerr << "xenon_runtime_host: missing --launch-config <path>\n";
    return 2;
  }

  LaunchConfig launch{};
  std::string load_error;
  if (!LaunchConfig::load_from_file(*config_path, launch, load_error)) {
    std::cerr << "xenon_runtime_host: " << load_error << "\n";
    return 2;
  }

  redirect_log(launch.session_dir);
  std::cout << "[runtime_host] Starting session '" << launch.session_id << "' for game '"
            << launch.game_id << "' (" << launch.title << ")" << std::endl;
  if (const auto error_logs = open_error_logs(launch.session_dir); !error_logs.empty()) {
    std::cout << "[runtime_host] Error logs (one file per subsystem): " << error_logs.string()
              << std::endl;
    // A host crash ends the process before any of the above can report it;
    // probes (when on) belong to the same run.
    install_crash_report(error_logs);
    xenon::logging::set_probe_log_directory((error_logs / "probes").string());
  } else {
    std::cout << "[runtime_host] Error logs could not be created under " << launch.session_dir
              << std::endl;
  }
  // Opt-in diagnostics; XENON_DIAG_EVENTS / XENON_PROBE_LOGS turn them on too.
  if (launch.diagnostic_events) xenon::logging::events::set_enabled(true);
  if (launch.probe_logs) xenon::logging::set_probe_logs_enabled(true);
  std::cout << "[runtime_host] Diagnostic events: "
            << (xenon::logging::events::enabled() ? "on" : "off")
            << ", probe logs: " << (xenon::logging::probe_logs_enabled() ? "on" : "off")
            << ", activity trace: "
            << (xenon::logging::activity_trace_enabled() ? "on" : "off") << std::endl;
  log_host_capabilities();

  StatusWriter status(launch.session_dir, launch);

  xenon::core::XenonSession session;
  auto init_result = session.initialize(build_session_config(launch));
  if (!init_result.success) {
    // A real audio/input backend failing to construct (see
    // init_audio()/init_input()) is the dominant real-world cause of session
    // init failure in Normal Play; graphics backend failure is caught
    // earlier still, inside initialize() itself, with the same category.
    // Distinguishing them precisely here would require XenonSession to
    // surface which subsystem failed structurally, which it does not yet do
    // - init_result.message already names it in free text.
    auto category = xenon::runtime_host::LaunchFailureCategory::SessionInitFailed;
    if (init_result.message.find("audio") != std::string::npos) {
      category = xenon::runtime_host::LaunchFailureCategory::AudioBackendFailed;
    } else if (init_result.message.find("input") != std::string::npos ||
               init_result.message.find("Input") != std::string::npos) {
      category = xenon::runtime_host::LaunchFailureCategory::InputBackendFailed;
    }
    status.write_fatal("Session initialization failed: " + init_result.message, category);
    std::cerr << "[runtime_host] " << init_result.message << std::endl;
    return 1;
  }
  status.write(session, "Session initialized");

  const std::filesystem::path content_path(launch.content_path);
  xenon::runtime_host::BaseContent base_content{};
  std::string content_error;
  if (!xenon::runtime_host::load_base_content(content_path, base_content, content_error)) {
    status.write_fatal("Could not load base game content: " + content_error,
                       xenon::runtime_host::LaunchFailureCategory::MissingRequiredContent);
    return 1;
  }
  auto& xex_bytes = base_content.xex_bytes;
  std::cout << "[runtime_host] Base executable loaded from '"
            << base_content.executable_description << "'; game:/ backing path='"
            << base_content.mount_path.string() << "'" << std::endl;

  // Peek the XEX header for the title ID before loading, so content mounting
  // (game:/dlcN:/saves: VFS devices) happens with the real title identity
  // instead of the placeholder "always 0" the launcher used previously.
  xenon::xbox::XexImage probed_image{};
  std::string parse_error;
  const bool parsed = xenon::xbox::parse_xex_image(xex_bytes, probed_image, &parse_error);
  const std::uint32_t title_id = parsed ? probed_image.title_id : 0;
  if (!parsed) {
    std::cout << "[runtime_host] Could not read XEX header for content identity: " << parse_error
              << std::endl;
  }

  // Normal Play (the default - see LaunchConfig::headless_mode) requires the
  // title's base content to actually mount: a game whose game:/ device never
  // got mounted would otherwise run straight into an XEX Loader V2 that
  // loads fine but a filesystem that has nothing behind it, surfacing as a
  // confusing, much-later NtCreateFile failure instead of the real cause.
  // Only an explicit headless/test launch may continue without it (Part 5.2
  // of the Gracemeria readiness pass).
  if (title_id != 0) {
    auto mount_result = session.mount_content_graph(
        title_id, base_content.mount_path,
        launch.title_update_path.empty() ? std::filesystem::path{}
                                         : std::filesystem::path(launch.title_update_path),
        launch.dlc_root_path.empty() ? std::filesystem::path{}
                                     : std::filesystem::path(launch.dlc_root_path),
        launch.profile_xuid);
    if (!mount_result.success) {
      if (!launch.headless_mode) {
        std::cerr << "[runtime_host] " << mount_result.message << std::endl;
        status.write_fatal("Required base content could not be mounted: " + mount_result.message,
                           xenon::runtime_host::LaunchFailureCategory::ContentMountFailed);
        return 1;
      }
      std::cout << "[runtime_host] Content graph mount failed (explicit headless mode; "
                   "continuing without it): "
                << mount_result.message << std::endl;
    }
  } else if (!launch.headless_mode) {
    const std::string message =
        "Could not determine the title ID from the XEX header; required base content cannot be "
        "resolved" +
        (parsed ? std::string() : (": " + parse_error));
    std::cerr << "[runtime_host] " << message << std::endl;
    status.write_fatal(message, xenon::runtime_host::LaunchFailureCategory::MissingRequiredContent);
    return 1;
  } else {
    std::cout << "[runtime_host] Skipping content graph mount (explicit headless mode): title ID "
                 "could not be determined"
              << std::endl;
  }
  status.write(session, "Content resolved");

  // Content Services (ContentManager::build_content_graph(), run above by
  // mount_content_graph()) is the one place a launch's title update is
  // discovered/selected - read its decision back here rather than
  // rediscovering a (potentially different) update independently. A
  // selected update whose file cannot be read is a hard launch failure
  // (never a silent fallback to the base XEX - see docs/runtime/RUNTIME_SESSION.md).
  std::vector<std::byte> title_update_bytes;
  if (const auto* content_graph = session.content_graph();
      content_graph != nullptr && content_graph->has_title_update()) {
    const auto& update_path = content_graph->selected_title_update->source_path;
    std::string update_error;
    if (!xenon::filesystem::read_title_update_payload(update_path, title_update_bytes, update_error)) {
      status.write_fatal("Could not read the selected title update: " + update_error,
                         xenon::runtime_host::LaunchFailureCategory::MissingRequiredContent);
      return 1;
    }
    std::cout << "[runtime_host] Selected title update: " << update_path.string() << std::endl;
  }

  // Headless runs may go on without content, but never without the update that
  // was asked for: that would run a different executable.
  if (!launch.title_update_path.empty() && title_update_bytes.empty()) {
    const std::string message = "No title update for this game was found at " + launch.title_update_path;
    std::cerr << "[runtime_host] " << message << std::endl;
    status.write_fatal(message, xenon::runtime_host::LaunchFailureCategory::MissingRequiredContent);
    return 1;
  }

  auto load_result = session.load_game(xex_bytes, launch.game_id, title_update_bytes);
  status.write(session, load_result.success ? "Game loaded" : "Game load failed");
  if (!load_result.success) {
    std::cerr << "[runtime_host] " << load_result.message << std::endl;
    // A module whose native extension declares an incompatible effective-
    // executable revision (see XenonSession::load_native_extension()) fails
    // load_game() itself only when the failure happens to be treated as
    // fatal upstream; today it is instead a soft "not bound" diagnostic (see
    // below) that later fails at start() - tag the message-detectable case
    // here too so status.json is useful either way.
    auto category = xenon::runtime_host::LaunchFailureCategory::GameLoadFailed;
    if (load_result.message.find("revision") != std::string::npos ||
        load_result.message.find("title update") != std::string::npos) {
      category = xenon::runtime_host::LaunchFailureCategory::ModuleRevisionMismatch;
    }
    status.write_fatal(load_result.message, category);
    // Keep publishing status briefly so the launcher can read the specific
    // failure (missing native extension, unresolved imports, malformed/
    // incompatible title update, etc.) before this process exits.
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    return 1;
  }

  // Launch diagnostics: identify the pieces that determine what actually ran,
  // without leaking sensitive key material (see docs/runtime/RUNTIME_HOST.md).
  {
    const auto* loaded = session.loaded_xex();
    std::cout << "[runtime_host] module='" << launch.module_name << "' version='"
              << launch.module_version << "' game_id='" << launch.game_id << "'"
              << " title_id=0x" << std::hex << title_id << std::dec
              << " entry_point=0x" << std::hex
              << (loaded ? loaded->image.entry_point : 0u) << std::dec
              << " renderer='" << launch.renderer << "' (active="
              << (session.gpu() != nullptr ? "yes" : "no") << ")"
              << " audio_active=" << (session.audio() != nullptr ? "yes" : "no")
              << " input_backend='" << launch.input_backend << "'"
              << " (active=" << (session.input() != nullptr ? "yes" : "no") << ")"
              << std::endl;
    if (const auto& identity = session.effective_identity(); identity.has_value()) {
      std::cout << "[runtime_host] effective executable: title_update_applied="
                << (identity->title_update_applied ? "yes" : "no")
                << " base_version=0x" << std::hex << identity->base_version.value
                << " effective_version=0x" << identity->effective_version.value << std::dec
                << " hash=" << xenon::xbox::format_effective_image_hash(identity->effective_image_hash)
                << std::endl;
    }
    if (!session.native_extension_bound() && !session.native_extension_error().empty()) {
      std::cout << "[runtime_host] native extension not bound: " << session.native_extension_error()
                << std::endl;
    }
    if (launch.log_verbose) {
      for (const auto& unresolved : session.unresolved_imports()) {
        std::cout << "[runtime_host] unresolved import: " << unresolved.library << "!"
                  << unresolved.symbol << " (ordinal " << unresolved.ordinal << ")"
                  << std::endl;
      }
    }
  }

  // Presentation: the game window belongs to this process, not the launcher
  // (see docs/runtime/RUNTIME_HOST.md). Only created when a real graphics backend is
  // active - session.gpu() is null for a graphics-less session, and
  // NullBackend (explicit headless/test mode) has no presentation path
  // PresentationHost will accept (see its create()). Created BEFORE
  // session.start() so a window/surface failure is caught before any guest
  // code ever runs, instead of stopping an already-started game (Part 5.3 of
  // the Gracemeria readiness pass: a real graphics backend with no usable
  // window must never let Normal Play continue).
#if defined(XENON_HAS_PRESENTATION_HOST)
  xenon::runtime_host::PresentationHost presentation;
  bool presentation_active = false;
  // A new window takes focus; focus events keep this current.
  bool window_focused = true;
  if (session.gpu() != nullptr) {
    std::string presentation_error;
    presentation_active = presentation.create(launch.display_width, launch.display_height,
                                              launch.title.empty() ? "Xenon" : launch.title,
                                              *session.gpu(), &presentation_error);
    if (!presentation_active) {
      if (!launch.headless_mode) {
        std::cerr << "[runtime_host] " << presentation_error << std::endl;
        status.write_fatal("Presentation window/surface could not be created: " + presentation_error,
                           xenon::runtime_host::LaunchFailureCategory::WindowCreationFailed);
        return 1;
      }
      std::cout << "[runtime_host] Presentation window not created (explicit headless mode; "
                   "continuing without it): "
                << presentation_error << std::endl;
    } else {
      std::cout << "[runtime_host] Presentation window created (" << launch.display_width << "x"
                << launch.display_height << ")" << std::endl;
      session.set_presentation_window(presentation.native_window());
    }
  }
#endif

  auto start_result = session.start();
  status.write(session, start_result.success ? "Running" : "Start failed");
  if (!start_result.success) {
    // A real, confirmed crash lived here: create_guest_process() (called
    // inside start()) can already have spawned the audio/GPU-pump/timer
    // threads - which persist across a failed start() the same way they
    // persist across stop()/start() cycles, per their own documented
    // process-lifetime design - before some later step in start() fails and
    // returns here. Those threads may already be logging through
    // XenonSession's console_log_mutex()-guarded paths concurrently with
    // this write; writing here without the same lock corrupted the shared
    // freopen'd stdout/stderr FILE*'s internal CRT state, observed as a
    // debug-CRT invalid_parameter fast-fail (STATUS_STACK_BUFFER_OVERRUN)
    // inside fwrite/unlock_file - the same class of bug the stdout/stderr
    // race fix elsewhere in this codebase addressed, just at a call site
    // that fix didn't reach.
    std::scoped_lock console_log_lock(xenon::core::XenonSession::console_log_mutex());
    std::cerr << "[runtime_host] " << start_result.message << std::endl;
    status.write_fatal("Game execution failed to start: " + start_result.message,
                       xenon::runtime_host::LaunchFailureCategory::StartFailed);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    return 1;
  }

  // Supervise: publish status regularly, drive the runtime menu, and stop the
  // session through one path (SessionSupervisor) whatever asks for it: window
  // close, stop.signal, the menu's Quit or a game request. There is no way to
  // preempt already-running native compiled code, so a game that never
  // reaches a stop point is ended by ending this process once the grace
  // period has run out.
  constexpr auto kPollInterval = std::chrono::milliseconds(16);
  constexpr auto kStatusInterval = std::chrono::milliseconds(250);
  auto next_status_write = std::chrono::steady_clock::now();
  // The capability report (GPU backend counters, CPU fallback) is heavier to
  // build than status.json, so it is published less often.
  constexpr auto kCapabilityReportInterval = std::chrono::seconds(5);
  auto next_capability_report = std::chrono::steady_clock::now() + kCapabilityReportInterval;

  const auto log_line = [](const std::string& message) {
    std::scoped_lock console_log_lock(xenon::core::XenonSession::console_log_mutex());
    std::cout << "[runtime_host] " << message << std::endl;
  };
  SessionAdapter session_control(session);
  SupervisorHooks supervisor_hooks;
  supervisor_hooks.log = log_line;
  supervisor_hooks.publish_phase = [&](const std::string& message) { status.write(session, message); };
  SessionSupervisor supervisor(session_control, supervisor_hooks);

  // The Guide button belongs to the system, so the game never sees it - unless
  // the runtime menu is off (nothing else would take it) or passthrough is set.
  if (auto* input = session.input()) {
    input->set_guide_passthrough(launch.runtime_menu.guide_passthrough || !launch.runtime_menu.enabled);
  }

#if defined(XENON_HAS_PRESENTATION_HOST)
  // ---- The runtime menu ("Xenon Guide") ----
  namespace menu = xenon::runtime_host::menu;
  using MenuClock = menu::Clock;
  menu::Strings menu_strings;
  if (const auto language = menu_language(launch, session); language != "en") {
    const auto strings_path = executable_directory(argv[0]) / "strings" / (language + ".json");
    std::ifstream strings_file(strings_path, std::ios::binary);
    if (strings_file) {
      std::ostringstream text;
      text << strings_file.rdbuf();
      std::string strings_error;
      if (!menu_strings.merge_json(text.str(), &strings_error)) {
        log_line("Runtime menu strings '" + strings_path.string() + "' ignored: " + strings_error);
      }
    }
  }
  struct MenuBridge final : menu::MenuHost {
    xenon::core::XenonSession* session{};
    SessionSupervisor* supervisor{};
    std::string game_name{};
    void menu_opened() override {
      session->set_host_input_capture(true);
      session->set_system_ui_active(true);
    }
    void menu_closed() override {
      session->set_host_input_capture(false);
      session->set_system_ui_active(false);
    }
    void begin_quit() override { supervisor->request_stop(StopReason::RuntimeMenu); }
    std::size_t open_title_content_count() override { return session->open_title_content_count(); }
    int quit_seconds_left() override { return supervisor->grace_seconds_left(); }
    std::string game_title() override { return game_name; }
  } menu_bridge;
  menu_bridge.session = &session;
  menu_bridge.supervisor = &supervisor;
  menu_bridge.game_name = launch.title.empty() ? "the game" : launch.title;

  menu::MenuConfig menu_config;
  menu_config.enabled = launch.runtime_menu.enabled && presentation_active;
  menu_config.hotkey = launch.runtime_menu.hotkey_code;
  menu_config.guide_button = launch.runtime_menu.guide_button;
  menu_config.chord_buttons = launch.runtime_menu.chord_mask;
  menu_config.chord_hold = std::chrono::milliseconds(launch.runtime_menu.chord_hold_ms);
  menu_config.confirm_quit = launch.runtime_menu.confirm_quit;
  menu::RuntimeMenu runtime_menu(menu_config, session.runtime_actions(), menu_strings, menu_bridge);

  menu::BuiltinContext builtin;
  builtin.close_menu = [&] { runtime_menu.close(MenuClock::now()); };
  builtin.quit = [&](bool confirmed) { runtime_menu.request_quit(confirmed, MenuClock::now()); };
  const auto screenshot_directory = [&]() -> std::filesystem::path {
    return launch.screenshots_path.empty() ? std::filesystem::path(launch.session_dir) / "screenshots"
                                           : std::filesystem::path(launch.screenshots_path);
  };
  if (session.gpu() != nullptr && presentation_active) {
    builtin.screenshot = [&] { return session.request_screenshot(screenshot_directory()); };
    builtin.gpu_capture = [&] {
      return session.request_gpu_capture(std::filesystem::path(launch.session_dir) / "gpu-captures", 2u);
    };
  }
  if (session.audio() != nullptr) {
    builtin.get_volume = [&] { return session.audio_volume(); };
    builtin.set_volume = [&](float volume) {
      static_cast<void>(session.set_audio_volume(volume));
      log_line("Runtime menu: volume set to " + std::to_string(static_cast<int>(volume * 100.0f + 0.5f)) + "%");
    };
  }
  builtin.get_events = [] { return xenon::logging::events::enabled(); };
  builtin.set_events = [](bool on) { xenon::logging::events::set_enabled(on); };
  builtin.get_probes = [] { return xenon::logging::probe_logs_enabled(); };
  builtin.set_probes = [](bool on) { xenon::logging::set_probe_logs_enabled(on); };
  if (!menu::register_builtin_actions(session.runtime_actions(), builtin)) {
    log_line("Runtime menu: a built-in action failed to register");
  }
  session.runtime_actions().set_string_provider(
      [&menu_strings](std::string_view key, std::string& out) {
        if (!menu_strings.has(key)) return false;
        out = menu_strings.get(key);
        return true;
      });

  // Keys whose key-down reached the session: only those get a key-up, so a key
  // pressed while the menu was open never leaves a release behind.
  std::set<std::uint16_t> forwarded_keys;
  std::set<std::uint16_t> forwarded_buttons;
  std::string last_fingerprint;
  std::pair<std::uint32_t, std::uint32_t> last_overlay_size{0, 0};
  std::uint64_t overlay_revision = 0;
  std::uint64_t hud_window_index = 0;
  std::optional<MenuClock::time_point> overlay_pending_since;
  bool title_fallback_active = false;
#endif

  while (true) {
    const bool active = session.is_running() || session.execution_active();
    const auto now = std::chrono::steady_clock::now();
    if (now >= next_status_write) {
      status.write(session);
      next_status_write = now + kStatusInterval;
    }
    if (now >= next_capability_report) {
      status.write_capability_report(session);
      // The activity summary so far, so a run that dies still leaves one.
      xenon::logging::write_activity_summary();
      next_capability_report = now + kCapabilityReportInterval;
    }

    if (!active) break;

#if defined(XENON_HAS_PRESENTATION_HOST)
    if (presentation_active) {
      xenon::runtime_host::PresentationEvents events{};
      presentation.pump_events(events);
      if (events.close_requested) {
        // Window close requests an orderly session shutdown, matching
        // real Xbox 360 dashboard/game-close behavior - it does not
        // terminate this process directly (the grace period below applies
        // if the game does not cooperate).
        supervisor.request_stop(StopReason::WindowClose, now);
      }
      if (events.focus_changed) {
        session.set_focused(events.focused);
        window_focused = events.focused;
      }
      // A context that steers with the mouse needs the cursor captured; it is
      // released while the window is in the background so the desktop works,
      // and while the menu is open so the pointer can reach it.
      presentation.set_mouse_capture(window_focused && !runtime_menu.is_open() &&
                                     session.wants_mouse_capture());
      for (const auto& input : events.input) {
        using Kind = xenon::runtime_host::PresentationInput::Kind;
        switch (input.kind) {
          case Kind::Key:
            if (input.pressed) {
              if (!runtime_menu.handle_key(input.code, true, now)) {
                forwarded_keys.insert(input.code);
                session.input_key(input.code, true);
              }
            } else {
              static_cast<void>(runtime_menu.handle_key(input.code, false, now));
              if (forwarded_keys.erase(input.code) != 0u) session.input_key(input.code, false);
            }
            break;
          case Kind::MouseButton:
            if (input.pressed) {
              if (runtime_menu.is_open()) {
                if (input.code == 1) runtime_menu.handle_mouse_button(input.x, input.y, true);
              } else {
                forwarded_buttons.insert(input.code);
                session.input_mouse_button(static_cast<std::uint8_t>(input.code), true);
              }
            } else if (forwarded_buttons.erase(input.code) != 0u) {
              session.input_mouse_button(static_cast<std::uint8_t>(input.code), false);
            }
            break;
          case Kind::MouseMotion:
            if (runtime_menu.is_open()) {
              runtime_menu.handle_mouse_move(input.x, input.y);
            } else {
              session.input_mouse_motion(input.dx, input.dy);
            }
            break;
          case Kind::MouseWheel:
            // Scrolls the menu; the guest has no mouse wheel input.
            if (runtime_menu.is_open()) runtime_menu.handle_mouse_wheel(input.dy, now);
            break;
        }
      }
      if (events.resized) {
        std::scoped_lock console_log_lock(xenon::core::XenonSession::console_log_mutex());
        std::cout << "[runtime_host] Presentation resized to " << events.width << "x"
                  << events.height << std::endl;
      }

      if (menu_config.enabled) {
        const auto menu_now = MenuClock::now();
        xenon::input::GamepadState pad{};
        if (!session.poll_host_pad(0, pad)) pad = {};
        runtime_menu.handle_pad(pad, menu_now);
        runtime_menu.tick(menu_now);
        // Actions posted by the menu, by game hooks and by the module.
        static_cast<void>(session.runtime_actions().drain());
        if (const auto page = session.runtime_actions().take_overlay_request()) {
          runtime_menu.open_page(*page, menu_now);
        }
        if (const auto result = session.take_host_request_result()) {
          const auto key = result->kind == "screenshot"
                               ? (result->ok ? "toast.screenshot" : "toast.screenshot.failed")
                               : (result->ok ? "toast.capture" : "toast.capture.failed");
          runtime_menu.post_toast(
              menu_strings.format(key, result->message,
                                  {{result->ok ? "path" : "reason", result->message}}),
              menu_now);
          log_line("Runtime menu: " + result->kind + (result->ok ? " saved: " : " failed: ") +
                   result->message);
        }
        const int hud_mode = builtin.hud_mode->load();
        if (hud_mode <= 0) {
          runtime_menu.set_hud_lines({});
          hud_window_index = 0;
        } else if (const auto window = xenon::gpu::perf::last_window();
                   window.window_index != hud_window_index) {
          hud_window_index = window.window_index;
          runtime_menu.set_hud_lines(menu::perf_hud_lines(hud_mode, window, menu_strings));
        }

        // Rebuild the overlay only when what it draws, or the window, changed.
        auto size = presentation.pixel_size();
        if (size.first == 0u || size.second == 0u) size = {launch.display_width, launch.display_height};
        const auto model = runtime_menu.model();
        const auto fingerprint = menu::ui_fingerprint(model);
        if (fingerprint != last_fingerprint || size != last_overlay_size) {
          last_fingerprint = fingerprint;
          last_overlay_size = size;
          const bool empty = !model.panel_visible && !model.dialog && model.toasts.empty() &&
                             model.hud_lines.empty();
          if (empty || session.gpu() == nullptr) {
            session.set_overlay(nullptr);
            overlay_revision = 0;
          } else {
            const auto fonts = menu::FontSet::create(menu::ui_text_pixels(size.second),
                                                     menu_strings.all_text());
            auto built = menu::build_ui(model, size.first, size.second, *fonts, ++overlay_revision);
            runtime_menu.set_layout(built.layout);
            session.set_overlay(std::move(built.frame));
          }
          overlay_pending_since = overlay_revision != 0 ? std::optional(menu_now) : std::nullopt;
        }
        // If the GPU worker cannot present the overlay (wedged), say how to
        // leave in the window title; keyboard navigation keeps working.
        const bool presented = session.gpu() == nullptr || overlay_revision == 0 ||
                               session.gpu()->overlay_revision_presented() == overlay_revision;
        if (presented) {
          overlay_pending_since.reset();
          if (title_fallback_active) {
            presentation.set_title(launch.title.empty() ? "Xenon" : launch.title);
            title_fallback_active = false;
          }
        } else if (overlay_pending_since &&
                   menu_now - *overlay_pending_since > std::chrono::milliseconds(500) &&
                   !title_fallback_active) {
          presentation.set_title("Xenon menu - Enter: quit, Esc: resume");
          title_fallback_active = true;
        }
      }
    }
#endif

    if (status.stop_requested()) supervisor.request_stop(StopReason::LauncherSignal, now);

    if (supervisor.grace_expired(now)) {
      std::scoped_lock console_log_lock(xenon::core::XenonSession::console_log_mutex());
      std::cout << "[runtime_host] Guest execution did not stop cooperatively within 5s; "
                   "terminating"
                << std::endl;
      status.write_fatal("Stopped: game did not exit cooperatively and was terminated");
      std::fflush(stdout);
      std::_Exit(0);
    }

    std::this_thread::sleep_for(kPollInterval);
  }

  status.write(session, "Session ended");
  status.write_capability_report(session);
  const bool session_failed = session.state() == xenon::core::SessionState::Failed;
  {
    // Same reasoning as the "Start failed" write above: the audio/GPU-pump/
    // timer threads are process-lifetime (stopped only in shutdown()), so they
    // may still be alive and logging concurrently with this final write.
    std::scoped_lock console_log_lock(xenon::core::XenonSession::console_log_mutex());
    std::cout << "[runtime_host] Session ended: " << session.last_error() << std::endl;
  }
  if (session_failed) {
    xenon::logging::Logger::instance().record(xenon::logging::Level::Error, "runtime",
                                              "session failed: " + session.last_error());
  }

  // The session is shut down - the GPU pump stopped, guest threads joined -
  // before the window goes: the pump presents into it until then. A shutdown
  // that does not finish in 10 s ends the process.
  const auto outcome = supervisor.shutdown_then([&] {
#if defined(XENON_HAS_PRESENTATION_HOST)
    presentation.destroy();
#endif
  });
  if (outcome == SessionSupervisor::ShutdownOutcome::WatchdogExpired) {
    std::scoped_lock console_log_lock(xenon::core::XenonSession::console_log_mutex());
    std::cout << "[runtime_host] Session shutdown did not finish within 10s; terminating"
              << std::endl;
    status.write_fatal("Stopped: session shutdown did not finish and was terminated");
    std::fflush(stdout);
    std::_Exit(0);
  }
  return session_failed ? 1 : 0;
}

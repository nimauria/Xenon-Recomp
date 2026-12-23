#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "xenon/core/boot_checkpoints.hpp"
#include "xenon/core/callback_watch.hpp"
#include "xenon/core/capability_report.hpp"
#include "xenon/core/export_registry.hpp"
#include "xenon/core/export_trace.hpp"
#include "xenon/core/frame_anomaly.hpp"
#include "xenon/core/guest_memory_watch.hpp"
#include "xenon/core/guest_profiler.hpp"
#include "xenon/core/bottleneck_report.hpp"
#include "xenon/core/hitch_monitor.hpp"
#include "xenon/core/in_flight_calls.hpp"
#include "xenon/core/runtime_actions.hpp"
#include "xenon/core/guest_thread_context.hpp"
#include "xenon/core/wake_signal.hpp"
#include "xenon/cpu/dynamic_fallback.hpp"
#include "xenon/cpu/executable_code_cache.hpp"
#include "xenon/cpu/external_calls.hpp"
#include "xenon/cpu/runtime.hpp"
#include "xenon/cpu/state.hpp"
#include "xenon/filesystem/virtual_file_system.hpp"
#include "xenon/gpu/backend.hpp"
#include "xenon/gpu/graphics_system.hpp"
#include "xenon/gpu/overlay.hpp"
#include "xenon/gpu/register_aperture.hpp"
#include "xenon/input/keyboard_mouse_driver.hpp"
#include "xenon/input/system.hpp"
#include "xenon/input/xam_guest.hpp"
#include "xenon/kernel/exception.hpp"
#include "xenon/runtime/runtime_actions_api.h"
#include "xenon/kernel/io_manager.hpp"
#include "xenon/kernel/process.hpp"
#include "xenon/kernel/time_stamp_bundle.hpp"
#include "xenon/kernel/xbox_io_guest.hpp"
#include "xenon/logging/logger.hpp"
#include "xenon/memory/address_space.hpp"
#include "xenon/xam/xam_session.hpp"
#include "xenon/xbox/imports.hpp"
#include "xenon/xbox/module_registry.hpp"
#include "xenon/xbox/xex_loader.hpp"

namespace xenon::audio {
class AudioSystem;
}

namespace xenon::core {

// Configuration for a Xenon runtime session
struct SessionConfig {
  bool enable_graphics{false};
  std::string graphics_backend{"null"};
  // Where the graphics backend keeps compiled shaders between sessions;
  // empty keeps them for this session only.
  std::string shader_cache_directory{};
  // Vulkan instance extensions the host's window system needs to give the
  // backend a presentation surface (VK_KHR_surface and the platform's
  // surface extension), supplied by the host that owns the window, so the
  // renderer stays independent of the windowing library.
  std::vector<std::string> vulkan_instance_extensions{};
  bool enable_input{false};
  std::vector<std::string> input_drivers{};

  // Runtime input preferences written by the launcher.  Keep these in the
  // core session contract rather than runtime_host so direct embedders and
  // tests receive identical input behavior.
  std::string input_preferred_device{"Automatic"};
  double input_deadzone{0.10};
  bool input_rumble{true};
  bool input_background{false};
  int input_module_api_version{1};
  std::string input_profile_store_path{};
  // A scripted controller for player 1 (input/scripted_driver.hpp): the file's
  // timed presses play from the title's first input poll, with the window in
  // the background too. Empty: none.
  std::string input_script_path{};
  // Per-user source selectors. runtime_host indexes this table by the
  // launch-config userIndex (0..kMaxUsers-1), and XenonSession resolves each
  // string against enumerated device identity/persistent key/display name/
  // driver name. A fixed-size table keeps the launcher/core contract
  // deterministic and prevents duplicate user records.
  std::array<std::vector<std::string>, input::kMaxUsers> input_user_sources{};

  bool enable_audio{false};
  float audio_master_volume{1.0f};
  // Consumed by XenonSession::set_focused(): when true, losing focus mutes
  // the AudioSystem via AudioSystem::set_muted(). There is no window/focus
  // event source wired into set_focused() yet (see docs/runtime/RUNTIME_HOST.md) -
  // presentation/window creation is required before anything calls it
  // automatically - but the behavior itself is real and callable/testable.
  bool audio_mute_unfocused{false};
  // Recorded for status/diagnostics only: AudioSystem's render-driver frame
  // pump is hard-tied to the Xbox render-driver's fixed 256-sample callback
  // contract (kRenderFrameSamples), so a host-side latency/buffer-size knob
  // cannot be layered on without decoupling that guest-visible timing first.
  // Intentionally metadata-only for this phase - not silently dropped, just
  // not yet actionable.
  std::string audio_latency_profile{};
  bool enable_network{false};
  memory::GuestTranslationMode memory_mode{memory::GuestTranslationMode::Auto};
  // Guest RAM uses native access (AddressSpace::set_native_access) unless
  // this is set, or XENON_MEMORY_STRICT=1 is in the environment. Strict
  // access keeps byte-exact write history and store-invalidated
  // reservations at the cost of shared atomics on every guest access; it is
  // for chasing accuracy bugs, not for play.
  bool strict_memory{false};
  bool enable_dynamic_compilation{false};
  // Gen 7 correctness/discovery safety net. AOT remains primary; this only
  // executes a bounded PPC fragment after a compiled lookup genuinely misses.
  bool enable_dynamic_fallback{true};
  bool enable_logging{true};
  // Mirrors the launcher's "developer/verboseLogging" preference
  // (LaunchConfig::log_verbose). Consumed by the runtime host to decide how
  // much diagnostic detail to print beyond XenonSession's own always-on
  // lifecycle lines (see runtime_host/src/main.cpp).
  bool verbose_logging{false};
  bool enable_export_diagnostics{true};
  // Fixed-capacity export history used only for post-fault diagnostics.
  // Kept separate from general diagnostics so normal embedders pay no
  // per-export locking cost unless they explicitly opt in.
  bool enable_export_trace{false};

  // Optional diagnostic history of 32-bit big-endian guest words (see
  // GuestMemoryWatch). Empty disables the facility entirely. Each change is
  // logged when it is observed and the retained history is dumped in the stop
  // report. The words are sampled at kernel-call and compiled-dispatch
  // boundaries plus by a background poll thread, never by hooking guest stores,
  // so a change is attributed to the observer, not to the storing instruction.
  std::vector<WatchTarget> memory_watch_targets{};
  std::uint32_t memory_watch_history{static_cast<std::uint32_t>(GuestMemoryWatch::kDefaultCapacity)};
  // Poll thread period in milliseconds; 0 disables the poll thread (boundary
  // sampling alone still runs).
  std::uint32_t memory_watch_poll_ms{1};

  // Optional newline-delimited adaptive-analysis trace. Every compiled-code
  // lookup miss records the exact target, current guest CIA and whether the
  // transfer was call-like or branch-like. recomp-driver can consume this on
  // a later pass via --observations; empty disables collection entirely.
  std::filesystem::path adaptive_observation_path{};
  // Optional second path used for per-session diagnostics/support bundles.
  // The stable path above is what feeds the next preparation pass; this mirror
  // keeps each runtime session self-contained for debugging.
  std::filesystem::path adaptive_observation_mirror_path{};

  // Optional host root for this launch's save data. The launcher already
  // resolves profile/game-specific savePath; wiring it through SessionConfig
  // keeps SaveManager out of guessed platform folders. Empty means use a
  // conservative temporary fallback for direct/headless callers.
  std::filesystem::path save_root_path{};

  // Optional path to a game-specific native extension library ("module" in
  // launcher terms: symbols, patches, and the recomp-driver-generated
  // compiled-code registry for one title). See docs/runtime/RUNTIME_HOST.md for the
  // export contract. Left empty, the session has no compiled guest code to
  // run and start() will report that clearly rather than pretending to
  // execute anything.
  std::string native_extension_path{};

  // The game module's hint package (<module>/xenon-analysis). At launch the
  // session reads per-revision runtime data from it, such as the temporal
  // rendering profile revisions/<effective image hash>/rendering.json
  // (gpu/temporal_profile.hpp). Empty: the game has none.
  std::filesystem::path module_package_path{};
  // Temporal probe: every this many frames, log the temporal classification
  // of a frame, with the camera-matrix and HUD-shader candidates a module
  // author needs to write a rendering profile. 0 disables it.
  std::uint32_t temporal_probe_interval{0};
};

// Diagnostic summary of a single unresolved XEX import, kept for status
// reporting/support bundles. This is informational only: unresolved imports
// are resolved lazily at call time through ExportRegistry (see
// XenonSession::external_call), not patched at load time.
struct UnresolvedImport {
  std::string library{};
  std::string symbol{};
  std::uint32_t ordinal{};
};

// Lifecycle state of a session
enum class SessionState : std::uint8_t {
  Uninitialized,
  Initializing,
  Ready,
  LoadingGame,
  Running,
  Paused,
  Stopping,
  Stopped,
  Failed
};

// Result of a session operation
struct SessionResult {
  bool success{false};
  std::string message{};
  SessionState state{SessionState::Failed};

  [[nodiscard]] static SessionResult ok(std::string message = {},
                                       SessionState state = SessionState::Ready) {
    return {true, std::move(message), state};
  }

  [[nodiscard]] static SessionResult failure(std::string message,
                                            SessionState state = SessionState::Failed) {
    return {false, std::move(message), state};
  }
};

// The single Xenon runtime session
class XenonSession final : public cpu::RuntimeServices {
 public:
  XenonSession();
  ~XenonSession() override;

  XenonSession(const XenonSession&) = delete;
  XenonSession& operator=(const XenonSession&) = delete;

  // Shared, process-wide lock for every "[XenonSession]"/"[runtime_host]"
  // diagnostic line written to std::cout. main.cpp's own supervision loop
  // runs concurrently with every guest thread this class dispatches, and all
  // of them write to the SAME std::cout the launcher's main() has freopen'd
  // to this session's log file. This forwards to logging::Logger's own
  // stream_mutex() (rather than keeping a second, independent mutex) because
  // xenon::logging::Logger::log()'s default (no-sink) path writes to that
  // exact same std::cout/std::cerr from every subsystem in the process - two
  // separate locks would each serialize their own call sites but do nothing
  // to stop the two mechanisms from racing each other.
  [[nodiscard]] static std::mutex& console_log_mutex() noexcept {
    return logging::Logger::stream_mutex();
  }

  // Lifecycle
  [[nodiscard]] SessionResult initialize(const SessionConfig& config);
  
  // Loads the game. `xex_bytes` is always the immutable base executable;
  // when `title_update_bytes` is non-empty, it is validated and applied via
  // xbox::apply_title_update() (XEX Loader V2's canonical XEXP patcher)
  // before anything is mapped into memory, and the resulting *effective*
  // (patched) image - not the base image - becomes what actually gets
  // mapped, analyzed for imports, and executed. An empty (default)
  // `title_update_bytes` preserves the base-only launch path unchanged. See
  // effective_identity() for the resulting executable's identity and
  // docs/runtime/RUNTIME_SESSION.md for the full title-update integration.
  [[nodiscard]] SessionResult load_game(std::span<const std::byte> xex_bytes,
                                       std::string_view game_id = {},
                                       std::span<const std::byte> title_update_bytes = {});
  
  // Build and mount content graph for a title
  [[nodiscard]] SessionResult mount_content_graph(
      std::uint32_t title_id,
      const std::filesystem::path& base_content_path,
      const std::filesystem::path& title_update_path,
      const std::filesystem::path& dlc_path,
      std::uint64_t profile_xuid);
  
  // Legacy entry point that mounts nothing: it always fails, naming
  // mount_content_graph(), which is the supported way to mount content.
  [[nodiscard]] SessionResult mount_content(std::string_view host_path,
                                           std::string_view guest_mount_point);
  
  [[nodiscard]] SessionResult start();
  [[nodiscard]] SessionResult pause();
  [[nodiscard]] SessionResult resume();
  [[nodiscard]] SessionResult stop();
  void shutdown();

  // State. Execution runs on a dedicated thread once start() succeeds, so
  // these are safe to call from another thread (e.g. a runtime host's
  // status-reporting loop) while the game is running.
  [[nodiscard]] SessionState state() const noexcept;
  [[nodiscard]] bool is_initialized() const noexcept;
  [[nodiscard]] bool is_running() const noexcept;
  [[nodiscard]] std::string last_error() const;

  // True once the guest execution thread has actually started running
  // compiled code (distinct from SessionState::Running, which is set the
  // moment start() is accepted).
  [[nodiscard]] bool execution_active() const noexcept { return execution_active_.load(); }
  // True once the native extension's compiled-code registry has been bound
  // successfully; see load_native_extension(). Surfaced in status/UI as
  // "recompilation state".
  [[nodiscard]] bool native_extension_bound() const noexcept { return native_extension_bound_; }
  [[nodiscard]] const std::string& native_extension_error() const noexcept {
    return native_extension_error_;
  }
  [[nodiscard]] const std::vector<UnresolvedImport>& unresolved_imports() const noexcept {
    return unresolved_imports_;
  }
  // Ask a running game to stop. This does not forcibly preempt already
  // executing native compiled code (there is no interpreter/yield point to
  // preempt at) - it flips a flag a well-behaved native extension may poll,
  // and callers that need a hard stop should terminate the hosting process.
  [[nodiscard]] bool stop_requested() const noexcept { return stop_requested_.load(); }

  // Host focus signal (e.g. the presentation window gaining/losing OS
  // keyboard/input focus). Forwards to InputSystem::set_focused() always,
  // and additionally mutes AudioSystem when SessionConfig::audio_mute_unfocused
  // was requested. Safe to call before graphics/audio/input are enabled.
  void set_focused(bool focused);

  // Host keyboard and mouse events from the presentation window, fed to the
  // keyboard + mouse virtual controller (player 1's companion source). `key`
  // is a USB HID keyboard usage (SDL scancodes are HID usages); `button` is
  // 1 = left, 2 = right, 3 = middle, 4/5 = extra. No-ops without input.
  void input_key(std::uint16_t key, bool pressed);
  void input_mouse_button(std::uint8_t button, bool pressed);
  void input_mouse_motion(float dx, float dy);
  // True while the module's active input context steers with the mouse, so
  // the presentation window should capture the cursor (relative motion).
  [[nodiscard]] bool wants_mouse_capture() const;

  // ---- Host runtime menu ("Xenon Guide") hooks. The runtime host owns the
  // menu; these are the session-side effects it needs, so the Xbox-visible
  // semantics (neutral guest input, XN_SYS_UI, XamIsUIActive) live in Xenon.

  // The action registry shared by the overlay, the module C ABI and
  // game-native menu hooks (core/runtime_actions.hpp).
  [[nodiscard]] RuntimeActions& runtime_actions() noexcept { return runtime_actions_; }
  // While captured the title reads connected controllers with nothing pressed
  // and no keystrokes, and keyboard/mouse state is released; leaving capture
  // hides controls still held (InputSystem::set_host_capture()).
  void set_host_input_capture(bool captured);
  // Releases every key and mouse button held in the virtual controller.
  void release_host_keyboard();
  // Raw controller state of `user` for the host UI (includes Guide); false
  // without input or a controller.
  [[nodiscard]] bool poll_host_pad(std::uint32_t user_index, input::GamepadState& out);
  // System UI is up: broadcasts XN_SYS_UI and makes XamIsUIActive true until
  // cleared. No-op when the state does not change.
  void set_system_ui_active(bool active);
  [[nodiscard]] bool system_ui_active() const noexcept { return system_ui_active_.load(); }
  // Hands the GPU backend the overlay drawn after every present (null clears).
  void set_overlay(std::shared_ptr<const gpu::OverlayFrame> frame);
  // Session-local master volume, 0..1 (SessionConfig::audio_master_volume
  // seeds it); false without audio.
  [[nodiscard]] bool set_audio_volume(float volume);
  [[nodiscard]] float audio_volume() const noexcept { return audio_volume_.load(); }
  // Title-created content (saves) currently open; see ContentManager.
  [[nodiscard]] std::size_t open_title_content_count();
  // Asks the GPU worker to write the current front buffer (without the
  // overlay) as a PNG into `directory`, or to arm a frame capture of `frames`
  // frames in `directory`. Both return at once; the outcome is taken with
  // take_host_request_result(). False when one is already pending or there is
  // no graphics.
  [[nodiscard]] bool request_screenshot(const std::filesystem::path& directory);
  [[nodiscard]] bool request_gpu_capture(const std::filesystem::path& directory,
                                         std::uint32_t frames);
  struct HostRequestResult {
    std::string kind{};  // "screenshot" or "gpu capture"
    bool ok{};
    std::string message{};  // the path written, or why it failed
  };
  [[nodiscard]] std::optional<HostRequestResult> take_host_request_result();
  // Snapshot of the module's attach state, for diagnostics and tests.
  [[nodiscard]] bool module_actions_attached() const noexcept { return module_actions_attached_; }

  // Subsystem access
  [[nodiscard]] memory::AddressSpace* memory() noexcept { return memory_.get(); }
  [[nodiscard]] filesystem::VirtualFileSystem* filesystem() noexcept;
  [[nodiscard]] kernel::KernelIoManager* kernel_io() noexcept;
  [[nodiscard]] input::InputSystem* input() noexcept { return input_.get(); }
  [[nodiscard]] gpu::Backend* gpu() noexcept { return gpu_.get(); }
  // The native window frames are presented to (an HWND on Windows). Guest
  // vblanks lock to the refresh of the display it is on (gpu/display_vblank.hpp);
  // without one they run from a 60 Hz timer.
  void set_presentation_window(void* native_window) noexcept {
    presentation_window_.store(native_window, std::memory_order_release);
  }
  // The Xenos PM4 frontend (register file, EDRAM, IR stream, command
  // processor) that decodes a guest's GPU command ring buffer into IR and
  // plays it into gpu_. Constructed in init_gpu() once memory_ exists (it
  // holds a reference, not a copy, of the session's AddressSpace) - null
  // whenever gpu_ itself is null (graphics disabled). Read by the GPU pump
  // thread (see start_gpu_pump_thread()/run_gpu_pump_thread()).
  [[nodiscard]] gpu::GraphicsSystem* graphics_system() noexcept { return graphics_system_.get(); }
  [[nodiscard]] audio::AudioSystem* audio() noexcept {
#if defined(XENON_HAS_AUDIO)
    return audio_.get();
#else
    return nullptr;
#endif
  }
  [[nodiscard]] xam::XamSession* xam() noexcept { return xam_.get(); }
  [[nodiscard]] ExportRegistry* exports() noexcept { return &export_registry_; }
  // History of the words named by SessionConfig::memory_watch_targets. Inactive
  // (and empty) when none were configured.
  [[nodiscard]] const GuestMemoryWatch& memory_watch() const noexcept { return memory_watch_; }
  // Replaces the watched set (see SessionConfig::memory_watch_targets), clearing
  // history. Takes effect for boundary sampling immediately and for the poll thread
  // at the next start().
  void configure_memory_watch(std::vector<WatchTarget> targets,
                              std::size_t history = GuestMemoryWatch::kDefaultCapacity) {
    memory_watch_.configure(std::move(targets), history);
  }
  // Samples the watched words now, attributing any change to `observer`. Used by
  // the session's own boundaries; public so embedders/tests can add their own.
  void sample_memory_watch(const WatchObserver& observer);
  [[nodiscard]] const xbox::LoadedXex* loaded_xex() const noexcept;
  // The content graph built by mount_content_graph(), if any - null before
  // that call succeeds. load_game() reads selected_title_update() from this
  // (via the runtime host, which owns the two calls' ordering) rather than
  // rediscovering a title update itself; Content Services remains the one
  // place a launch's update selection is decided.
  [[nodiscard]] const xam::ContentGraph* content_graph() const noexcept { return content_graph_.get(); }
  // Identity of the executable actually mapped/run by the most recent
  // load_game() call: null before load_game() succeeds. Distinguishes a
  // base-only launch from a title-update-patched one (see
  // xbox::XexEffectiveIdentity) - this is what module-compatibility
  // validation and status/diagnostics reporting compare against, never the
  // raw base XEX's own identity once a title update has been applied.
  [[nodiscard]] const std::optional<xbox::XexEffectiveIdentity>& effective_identity() const noexcept {
    return effective_identity_;
  }
  // Builds the current capability/diagnostic report (Phase 0 of the AC6
  // Runtime Readiness pass): every section any subsystem has published to
  // capability_report_builder() so far, tagged with a run fingerprint
  // computed from this session's current identity/config. Safe to call at
  // any point in the session's lifetime, including before a title is loaded
  // (fingerprint fields default to empty strings rather than throwing).
  [[nodiscard]] JsonValue capability_report() const;
  // Direct access to the underlying builder so subsystems (import capability
  // audit, fallback accounting, GPU telemetry, ...) can publish their own
  // named sections without XenonSession needing to know about each one.
  [[nodiscard]] CapabilityReportBuilder& capability_report_builder() noexcept {
    return capability_report_builder_;
  }
  // Direct access to the exception dispatcher (Phase 5 of the AC6 Runtime
  // Readiness pass) so a caller (tests, a native extension, a future
  // guest-callable exception-registration export) can install a handler
  // scoped to one specific guest thread via
  // ExceptionDispatcher::register_thread_handler() - see that class's own
  // doc comment for why this is the "independent per-thread chain" the
  // previous single, session-wide handlers_ vector could not provide.
  [[nodiscard]] kernel::ExceptionDispatcher& exception_dispatcher() noexcept {
    return exception_dispatcher_;
  }
  // Part 15 of the AC6 Runtime Readiness pass ("boot phase checkpoints").
  // Read-only public access so a caller (or a future runtime-host UI) can
  // inspect boot progress independently of capability_report().
  [[nodiscard]] const BootCheckpointTracker& boot_checkpoints() const noexcept {
    return boot_checkpoints_;
  }
  // The canonical owner/context for the running title once load_game()
  // succeeds: null before that. Normal execution is
  // XenonSession -> KernelProcess -> KernelThread -> CPU V2, not a bare
  // CpuState (see create_guest_process()/run_execution()).
  [[nodiscard]] kernel::KernelProcess* kernel_process() noexcept { return kernel_process_.get(); }
  [[nodiscard]] kernel::KernelThread* main_thread() noexcept { return main_thread_.get(); }

  // RuntimeServices implementation
  cpu::ExecutionResult call(cpu::GuestAddress target, cpu::CpuState& state,
                           cpu::MemoryPort& memory) override;
  cpu::ExecutionResult syscall(std::uint32_t level, cpu::CpuState& state,
                              cpu::MemoryPort& memory) override;
  cpu::ExecutionResult trap(std::uint32_t trap_code, cpu::CpuState& state,
                           cpu::MemoryPort& memory) override;
  std::uint64_t read_spr(std::uint32_t spr, const cpu::CpuState& state) override;
  void write_spr(std::uint32_t spr, std::uint64_t value, cpu::CpuState& state) override;
  std::uint64_t read_time_base(const cpu::CpuState& state) override;
  kernel::KernelProcess* current_process() noexcept override { return kernel_process_.get(); }
  // Parks a suspended guest thread at a compiled loop back-edge, or takes a
  // terminated one out of compiled code (cpu::GuestThreadTerminated).
  void enter_safepoint(cpu::CpuState& state) override;
  bool external_call(std::string_view module, std::uint32_t ordinal,
                    cpu::CpuState& state, cpu::MemoryPort& memory) override;
  bool is_recognized_import_thunk(cpu::GuestAddress target) override;
  const cpu::ModuleServicesV1* module_services() noexcept override { return &module_services_; }

 private:
  // Applies the module's input profile (input.json beside its analysis) to
  // the keyboard + mouse controller: its contexts and initial context.
  bool configure_module_input();
  static std::int32_t module_set_input_context(void* context, const char* name);
  friend struct SessionExecutionTestAccess;
  bool init_memory();
  bool init_filesystem();
  bool init_kernel();
  bool init_cpu();
  bool init_gpu();
  bool init_input();
  bool init_audio();
  bool init_xam();
  bool init_exports();
  // init_exports() phases, in registration order (src/core/session/exports/).
  bool register_process_free_kernel_exports();
  bool register_kernel_object_exports();
  bool register_session_bound_kernel_exports();
  bool register_subsystem_bridge_exports();
  bool init_kernel_variable_exports();
  bool bind_xex_variable_imports();
  bool refresh_dynamic_kernel_variables();
  bool resolve_xex_imports();
  bool bind_compiled_code();
  // Loads the running revision's temporal rendering profile from the
  // module package and arms the temporal probe (lifecycle/temporal_rendering.cpp).
  bool configure_temporal_rendering();
  bool create_guest_process();
  // Stack size for the main thread and for thread creation that passes zero.
  [[nodiscard]] std::uint32_t default_guest_stack_size() const noexcept;
  // Releases whatever create_guest_process() had already allocated when a
  // later step in that same call fails (guest stack, kernel_process_ and the
  // kernel_memory_/module registration it owns). Without this, a failure
  // partway through create_guest_process() (e.g. TLS setup) used to leave
  // those resources permanently alive with nothing left referencing them
  // meaningfully - a real leak, not a hypothetical one. Safe to call whether
  // or not each resource was actually allocated yet.
  void release_partial_guest_process() noexcept;
  void set_state(SessionState new_state, std::string message = {});
  void set_error(std::string error);

  // Outcome of dispatch_guest_thread() - enough information for a caller to
  // decide what THREAD-SPECIFIC session bookkeeping to apply (SessionState
  // transitions, execution_active_, last_error()) without dispatch_guest_thread()
  // itself needing to know which guest thread (main vs. a created one) is
  // running it.
  struct GuestDispatchOutcome {
    bool crashed{false};
    std::string crash_message{};
    std::uint32_t crash_exit_code{0xC0000005u};  // NTSTATUS-style default (access violation).
    cpu::ExecutionResult final_result{};
    bool stop_requested{false};
    // True when the loop exited because thread->is_terminated() was
    // observed at a safepoint (terminate() was called - possibly while this
    // thread was mid-dispatch, not just parked/blocked). Distinct from
    // stop_requested (session-wide): this is a per-thread terminate(). When
    // set, the caller should use thread->exit_code() (terminate()'s own
    // committed value), not any in-flight CpuState register, as the
    // authoritative exit code.
    bool thread_terminated{false};
  };
  // Shared AOT/fallback guest-code dispatch core: runs `entry` on `state`
  // (a CPU V2 ExecutionContext built around it) until the guest returns,
  // faults, traps, halts, stop_requested_ (session-wide) is set, or `thread`
  // (if non-null) is suspended/terminated. Used by BOTH run_execution() (the
  // main thread) and run_created_guest_thread() (ExCreateThread-spawned
  // threads) so the dispatch loop, fault handling, exception-dispatch logic,
  // and preemptive safepoint exist exactly once rather than being duplicated
  // per thread kind. Deliberately does NOT touch any caller/thread-specific
  // session state (execution_active_, SessionState transitions,
  // last_error()) - see GuestDispatchOutcome above.
  //
  // Preemptive safepoint (Phase 2 of the AC6 Runtime Readiness pass): at
  // every compiled-block boundary (Branch/Fallthrough dispatch), calls
  // thread->wait_while_suspended() (parks if suspended, cheap no-op
  // otherwise) and checks thread->is_terminated() (lock-free), so
  // suspend()/terminate() from another host thread are honored within
  // roughly one block's latency for any guest thread actually executing
  // code - not only one blocked in a wait/sleep of its own. `thread` may be
  // null (no safepoint checks performed) for callers that do not have a
  // KernelThread yet.
  [[nodiscard]] GuestDispatchOutcome dispatch_guest_thread(
      cpu::CpuState& state, cpu::GuestAddress entry,
      const std::shared_ptr<kernel::KernelThread>& thread,
      bool trace_dispatches = true);
  // Runs a guest callback (vsync interrupt, audio render) to completion on the
  // calling host thread. A callback is ordinary guest code: it crosses compiled-
  // function boundaries, so it must be driven through the same dispatch loop as any
  // thread - running only its first function and stopping at the first handoff
  // drops the rest of the callback, including the code that releases what it took.
  // Returns false if the callback trapped or crashed. `watch` records the
  // callback for the stop report; `kind` (static storage) names it there and
  // in the CallbackBegin/CallbackEnd diagnostic events.
  [[nodiscard]] bool run_guest_callback(cpu::CpuState& state, cpu::GuestAddress entry,
                                        const std::shared_ptr<kernel::KernelThread>& thread,
                                        CallbackWatch& watch, const char* kind);
  // Runs `routine` to completion on the calling guest thread, nested below
  // `caller`'s stack pointer and with its KPCR, with `arguments` in r3
  // onwards; `caller` is not modified. What exports reach through
  // ExportCallContext::guest_call (user APCs, completion routines). Returns
  // false if the routine trapped or crashed, or the caller is not a guest
  // thread.
  [[nodiscard]] bool call_guest_routine(cpu::CpuState& caller, cpu::GuestAddress routine,
                                        std::span<const std::uint64_t> arguments);
  // Guest execution thread body: builds a CPU V2 ExecutionContext, binds the
  // native extension's compiled registry into it, looks up the entry point,
  // and invokes it via dispatch_guest_thread(), then applies main-thread-only
  // session bookkeeping to the outcome. Runs entirely on main_thread_'s own
  // host thread (it is the kernel::KernelThread's ThreadEntry - see
  // create_guest_process()). Returns the guest exit code.
  [[nodiscard]] std::uint32_t run_execution();
  // ExCreateThread's ThreadEntry body (Phase 1/2 of the AC6 Runtime
  // Readiness pass): registers `thread` as the current guest thread
  // identity, dispatches start_address(start_context) on a fresh
  // CpuState/stack/KPCR-TLS via dispatch_guest_thread(), and releases that
  // stack/TLS once the thread exits (naturally or via crash) - see
  // docs/kernel/THREADING_V2.md. The exit code is the PPC ABI return value
  // (gpr[3]) on a natural return, matching real ExCreateThread/
  // ExTerminateThread semantics (returning from the thread function is an
  // implicit ExTerminateThread(returnValue)). `second_argument` is passed
  // in r4, for an XAPI startup routine called as (start, context).
  [[nodiscard]] std::uint32_t run_created_guest_thread(
      std::shared_ptr<kernel::KernelThread> thread, cpu::GuestAddress start_address,
      std::uint64_t start_context, memory::GuestAddress stack_base,
      std::uint32_t stack_size, GuestThreadTlsContext tls,
      std::uint64_t second_argument = 0u);
  // ExCreateThread export handler: allocates a guest stack and KPCR/TLS
  // block, creates the KernelThread via kernel_process_->thread_manager()
  // (honoring ThreadCreationParams::create_suspended from the guest's
  // CREATE_SUSPENDED flag), publishes its Handle through
  // kernel_process_->handle_table() (the same shared dispatcher-object table
  // NtWaitForSingleObjectEx et al. already use, so a thread handle is
  // waitable like any other kernel object), and starts it.
  [[nodiscard]] bool export_ex_create_thread(ExportCallContext& context);
  // XamTaskSchedule (xam.xex ordinal 0x01AF): spawns a real guest-executing
  // thread running the given callback with the given XTASK_MESSAGE* as its
  // argument - the same create_thread()/run_created_guest_thread() primitive
  // export_ex_create_thread() above uses, with this session's own default
  // guest thread stack size (stack_size_) rather than a caller-supplied one,
  // since XamTaskSchedule's real ABI has no stack-size argument.
  [[nodiscard]] bool export_xam_task_schedule(ExportCallContext& context);
  static void record_compiled_lookup_miss(void* observer,
                                          cpu::ExecutionContext& context,
                                          cpu::GuestAddress target,
                                          cpu::CompiledLookupKind kind);
  void record_dynamic_fallback_observation(
      const cpu::DynamicFallbackObservation& observation);
#if defined(XENON_HAS_AUDIO)
  [[nodiscard]] bool invoke_audio_callback(cpu::GuestAddress callback,
                                           cpu::GuestAddress argument);
  // Creates and starts the audio callback's own kernel::KernelThread (with
  // its own KPCR/static-TLS block, distinct from main_thread_tls_) and wires
  // AudioSystem's guest-callback invoker to run through it. Called once from
  // create_guest_process(), after kernel_process_/loaded_xex_ exist, so guest
  // render-driver callbacks always execute with a legitimate
  // KernelProcess/KernelThread/KPCR/TLS identity instead of a bare CpuState -
  // see docs/audio/AUDIO_V1.md and docs/runtime/RUNTIME_SESSION.md for the execution model.
  [[nodiscard]] bool start_audio_guest_thread();
  // Entry point (kernel::ThreadEntry) for audio_thread_: registers itself as
  // the current KernelThread for this host thread, then blocks running
  // AudioSystem's guest-callback pump loop until stop_guest_callback_pump().
  [[nodiscard]] std::uint32_t run_audio_callback_thread();
#endif
  // GPU pump thread (the ordered frontend): drains the guest's PM4 command
  // ring through graphics_system_'s command processor, raises PM4 interrupts
  // and, at each vblank, asks for the current front buffer to be presented.
  // The graphics IR it decodes, and the presents, are executed by
  // graphics_system_'s backend thread (gpu::BackendExecutor) in the order
  // they were handed over. gpu::Backend's begin_submission()/consume()/
  // end_submission()/present() have no internal synchronization over shared
  // mutable state (pipeline caches, EDRAM trackers, presentation state), so
  // the executor never lets two backend operations overlap: each runs on the
  // backend thread, or inline on the pump while that thread is idle and held
  // off. Mirrors the audio
  // callback thread's KernelThread/KPCR/TLS machinery exactly (see
  // start_audio_guest_thread()/invoke_audio_callback() above) because vsync
  // also needs to call INTO GUEST CODE (the registered graphics interrupt
  // callback) with a real guest thread identity, not a bare CpuState.
  // `source` is the interrupt source the title's callback dispatches on: 0 = vertical
  // sync (the pump's vsync tick), 1 = raised by a PM4_INTERRUPT packet in the
  // command stream (xenia: DispatchInterruptCallback(1, cpu)).
  [[nodiscard]] bool invoke_gpu_interrupt_callback(cpu::GuestAddress callback,
                                                   cpu::GuestAddress context,
                                                   std::uint32_t source = 0u,
                                                   std::uint32_t cpu = 2u);
  // Creates and starts gpu_pump_thread_ (its own KPCR/static-TLS block,
  // distinct from main_thread_tls_/audio_thread_tls_) and marks the pump
  // loop active. Called once from create_guest_process(), after
  // kernel_process_/loaded_xex_ exist and init_gpu() has already constructed
  // gpu_/graphics_system_ (see initialize()), so the pump thread always has
  // a legitimate KernelProcess/KernelThread/KPCR/TLS identity before it ever
  // touches the guest ring buffer or calls a guest interrupt callback.
  [[nodiscard]] bool start_gpu_pump_thread();
  // Entry point (kernel::ThreadEntry) for gpu_pump_thread_: registers itself
  // as the current KernelThread, then runs run_gpu_pump_thread()'s loop body
  // until stop_gpu_pump_thread() clears gpu_pump_running_. The GPU worker:
  // drains the ring, renders and presents, woken by gpu_wake_.
  [[nodiscard]] std::uint32_t run_gpu_pump_thread();
  // XENON_FRAME_DUMP: writes sampled presented frames as BMPs (gpu_pump.cpp).
  void dump_presented_frame(const gpu::PresentationFrame& frame, std::uint64_t timeline_frame);
  // Luminance samples the GPU has finished (frame_timeline.log); never waits.
  void collect_scanout_samples(std::uint64_t timeline_frame);
  std::uint64_t dumped_frame_candidates_{};  // GPU pump thread only.
  // XENON_FRAME_ANOMALY: the previous frame's colours and how many frames
  // after an anomaly are still saved (GPU pump thread only).
  FrameColorStats last_frame_stats_{};
  int anomaly_followups_{};
  // How often post_history.log has been written this run (GPU pump thread).
  int post_history_reports_{};
  // XENON_ANOMALY_CAPTURE=1: a detected frame anomaly also arms the GPU frame
  // capture (limits: XENON_ANOMALY_CAPTURE_COUNT / _COOLDOWN_MS).
  AnomalyCaptureGate anomaly_capture_gate_{AnomalyCaptureGate::options_from_environment()};
  // Sustained dark frames (anomalies.log "sustained black"), GPU backend task.
  DarkRunDetector dark_run_{};
  // What was last on screen: the last frame presented successfully and what
  // its readback measured (when a diagnostic reads it back), for the stop
  // report. Written by the present path, read by the stop report.
  mutable std::mutex last_presented_mutex_;
  gpu::PresentationFrame last_presented_frame_{};
  bool have_last_presented_frame_{};
  FrameColorStats last_presented_stats_{};
  std::uint64_t last_presented_stats_frame_{};  // presented-frame index of the stats
  std::uint64_t last_presented_count_{};        // frames presented successfully
  // av_sync.log (XENON_AV_SYNC_LOG=1, or with the frame timeline): one line
  // per presented frame comparing audio moved against host time.
  void log_av_sync(std::chrono::steady_clock::time_point when, std::uint64_t presented_frames);
  std::mutex av_sync_mutex_;
  AvSyncTracker av_sync_{};
  // Entry point for gpu_vsync_thread_: at 60 Hz, asks the worker to present
  // and delivers the vsync interrupt, whatever the worker is doing - as on
  // hardware, vertical blank does not wait for the GPU.
  [[nodiscard]] std::uint32_t run_gpu_vsync_thread();
  // Presents `front_buffer` (the front buffer as the pump saw it at the
  // vblank) if the title swapped in a frame since the last one presented.
  // Runs as a GPU backend task, in order behind the work decoded before the
  // vblank (GraphicsSystem::post_backend_task()).
  void present_front_buffer(const kernel::KernelProcess::GpuFrontBufferState& front_buffer);
  // The front buffer generation (VdSwap count) last presented successfully;
  // written by GPU backend tasks, read by the pump's vblank path.
  std::atomic<std::uint64_t> last_presented_generation_{0};
  // Present each frame where the command processor executes its flip, as
  // soon as the work that drew it is done, rather than at the next vblank
  // behind whatever the backend decoded after it (XENON_PRESENT_AT_SWAP=0
  // restores presenting at the vblank). A frame waiting behind the next
  // frame's draws reached the screen 0-27 ms late, so frames the title paced
  // at 33.3 ms arrived 17-44 ms apart; and the vblank interrupt, held until
  // the frame was presented, reached the title late with it.
  bool present_at_swap_{true};
  // Signals the pump loop to stop and joins gpu_pump_thread_ if it was ever
  // started. Safe to call unconditionally (including when the thread was
  // never created, e.g. graphics disabled or start_gpu_pump_thread() never
  // reached).
  void stop_gpu_pump_thread() noexcept;
  // Terminates every guest thread (KernelThread::terminate()), which ends
  // any kernel wait or delay it is blocked in; the dispatch loop then stops
  // it at its next block boundary. The GPU and audio pump threads are left
  // running unless include_pumps.
  void terminate_guest_threads(bool include_pumps) noexcept;
  void load_native_extension();
  void unload_native_extension() noexcept;
  void start_memory_watch_poll();
  void stop_memory_watch_poll() noexcept;
  // XENON_GUEST_PROFILE=<file> (or 1 for guest_profile.log): samples every
  // guest thread's position each millisecond from start() and writes the
  // per-second profile when the session stops (diagnostics/guest_profile.cpp).
  void start_guest_profile();
  void stop_guest_profile() noexcept;
  // blocked_callers.log: guest call sites of blocked kernel waits, by thread.
  [[nodiscard]] std::filesystem::path blocked_callers_path() const;
  void write_blocked_callers(std::ostream& out) const;
  // Performance watch (diagnostics/perf_watch.cpp), on unless
  // XENON_HITCH_LOG=0: samples where every guest thread is every 2 ms, and
  // writes hitches.log (each presented frame well over the recent median,
  // with what the GPU, every thread and every long kernel call did in it) and
  // slow_events.log (any kernel call, callback or present over 5 ms that is
  // not a wait).
  void start_perf_watch();
  void stop_perf_watch() noexcept;
  // From the presenting thread after each present.
  void note_presented_frame_for_hitches(std::chrono::steady_clock::time_point when);
  // A kernel call, callback or present that took `duration_ns`; slow ones are
  // logged with `detail` (thread, arguments).
  void note_timed_event(const char* category, std::string_view name, std::uint64_t duration_ns,
                        std::uint32_t thread_id, const std::string& detail);
  // bottlenecks.log: the run's ranked bottlenecks, rewritten every 5 s and at
  // stop (diagnostics/bottlenecks.cpp).
  void write_bottleneck_report();
  void write_hitch_report(std::uint64_t at_ns, const HitchMonitor::FrameVerdict& verdict,
                          const std::string& frame_line);
  // Text describing which guest threads were executing (outside a kernel call)
  // when the poll thread noticed a change; racy diagnostic read.
  [[nodiscard]] std::string describe_running_guest_threads() const;
  // The thread's last `limit` completed kernel calls (oldest first) with their
  // return addresses; empty when export tracing is off or the thread is unknown.
  [[nodiscard]] std::string describe_recent_exports(std::uint32_t thread_id,
                                                    std::size_t limit) const;
  // Stall evidence logged by stop() when the guest is still executing
  // (src/core/session/diagnostics/stop_report.cpp).
  void report_stop_diagnostics();
  // GPU and audio pump state, one line each: the guest callback each pump is
  // in, vsync interrupt deliveries and each audio render client's credits.
  // Logged by the stop report and whenever a guest thread crashes, so a run
  // that ends in a fault still shows whether the pumps were still running.
  [[nodiscard]] std::vector<std::string> describe_pump_state();
  // " (N ok, M error, ...)" for the presents so far; empty before any.
  [[nodiscard]] std::string describe_present_results();
  void report_pump_state(std::string_view reason);

  SessionConfig config_{};
  GuestMemoryWatch memory_watch_{};
  std::thread memory_watch_thread_{};
  std::atomic<bool> memory_watch_poll_running_{false};
  GuestProfiler guest_profiler_{};
  HitchMonitor hitch_monitor_{};
  std::thread perf_watch_thread_{};
  BottleneckLedger bottleneck_ledger_{};
  std::atomic<bool> perf_watch_running_{false};
  std::atomic<bool> perf_watch_enabled_{false};
  std::chrono::steady_clock::time_point perf_watch_start_{};
  struct PendingHitch {
    std::uint64_t at_ns{};
    HitchMonitor::FrameVerdict verdict{};
    std::string frame_line;
  };
  std::mutex pending_hitches_mutex_{};
  std::vector<PendingHitch> pending_hitches_{};
  std::thread guest_profile_thread_{};
  std::atomic<bool> guest_profile_running_{false};
  std::string guest_profile_path_{};
  // Keeps the KeTimeStampBundle variable export ticking from session init.
  kernel::TimeStampBundleClock time_stamp_clock_{};
  // Deep enough that a quiet thread's history survives a chatty polling thread.
  ExportTrace export_trace_{8192};
  // Kernel calls a guest thread has entered but not yet returned from (no lock
  // on the call path; see InFlightCalls).
  using InFlightExport = InFlightCalls::Call;
  InFlightCalls in_flight_exports_{};
  // Live register files of executing guest threads, registered once per
  // dispatch (not per kernel call).
  mutable std::mutex guest_thread_states_mutex_{};
  std::map<std::uint32_t, const cpu::CpuState*> guest_thread_states_{};
  mutable std::mutex status_mutex_{};
  // Runtime feedback can be emitted from the main guest thread, audio guest
  // thread, or future worker callbacks. Serialize JSONL append operations so
  // individual facts remain line-atomic and ingestible.
  mutable std::mutex adaptive_observation_mutex_{};
  // A missing compiled entry may sit on a hot indirect-call path. Record each
  // (target, site, transfer-kind) fact once per session rather than performing
  // append-only disk I/O on every execution of the same edge. Cross-session
  // repetition is still preserved by the JSONL ingest/aggregation layer.
  std::set<std::tuple<cpu::GuestAddress, cpu::GuestAddress, cpu::CompiledLookupKind>>
      adaptive_observation_seen_{};
  std::set<std::pair<cpu::GuestAddress, std::uint64_t>>
      dynamic_fallback_observation_seen_{};
  SessionState state_{SessionState::Uninitialized};
  std::string last_error_{};
  // shared_ptr: kernel::KernelMemory (owned by kernel_process_ via
  // KernelProcess's own shared_ptr<KernelMemory>) needs shared ownership of
  // the same AddressSpace XenonSession itself uses - not a second Memory V2
  // instance or mapping set, just a second reference to this one.
  std::shared_ptr<memory::AddressSpace> memory_{};
  std::unique_ptr<cpu::ExecutableCodeCache> code_cache_{};
  std::unique_ptr<cpu::DynamicFallbackExecutor> dynamic_fallback_{};
  // shared_ptr: kernel::KernelIoManager takes shared ownership of the VFS.
  std::shared_ptr<filesystem::VirtualFileSystem> filesystem_{};
  std::unique_ptr<kernel::KernelIoManager> kernel_io_{};
  // Guest-memory marshalling for xboxkrnl file I/O (NtCreateFile et al.),
  // wrapping this same kernel_io_ - not a second filesystem/kernel-I/O
  // implementation. xbox_imports_ is the ordinal/thunk table
  // register_xboxkrnl_io_imports() already defines; init_exports() bridges
  // each of its entries into export_registry_ so guest calls reach it
  // through the one canonical registry instead of being unreachable (see
  // xbox::ImportRegistry's doc comment history - previously only exercised
  // by tests/xbox/xbox_import_tests.cpp, never constructed by any session).
  std::unique_ptr<kernel::xbox::GuestIoBridge> io_bridge_{};
  xbox::ImportRegistry xbox_imports_{};
  std::unique_ptr<input::InputSystem> input_{};
  // Owned by input_ (a registered driver); null when keyboard + mouse is off.
  input::KeyboardMouseInputDriver* keyboard_mouse_{};
  // Bridges guest XamInput* calls to input_. Registered into the same
  // export_registry_ that XAM/Audio use (see init_exports()) rather than the
  // separate cpu::ExternalCallRegistry input::xam::guest historically
  // targeted, so guest input calls reach the active session through the one
  // canonical dispatch path. Declared after input_ so it is destroyed first.
  std::unique_ptr<input::xam::guest::GuestInputBridge> input_bridge_{};
  cpu::ModuleServicesV1 module_services_{cpu::ModuleServicesV1::kAbiVersion,
                                         sizeof(cpu::ModuleServicesV1), this,
                                         &XenonSession::module_set_input_context};
  std::unique_ptr<gpu::Backend> gpu_{};
  // See graphics_system()'s doc comment above. Declared after gpu_ (destroyed
  // first) since nothing here holds a reference the other way.
  std::unique_ptr<gpu::GraphicsSystem> graphics_system_{};
  // Guest-visible Xenos register aperture (0x7FC80000); declared after
  // graphics_system_ because it references that object's register file.
  std::unique_ptr<gpu::XenosRegisterAperture> register_aperture_{};
#if defined(XENON_HAS_AUDIO)
  std::unique_ptr<audio::AudioSystem> audio_{};
#endif
  std::unique_ptr<xam::XamSession> xam_{};
  ExportRegistry export_registry_{};
  cpu::ExternalCallRegistry legacy_call_registry_{};
  std::optional<xbox::LoadedXex> loaded_xex_{};
  // The loaded XEX's callable import thunks by guest address, each with its
  // export lookup key built once: a title calls kernel exports (TLS, waits,
  // critical sections) constantly, and per-call key building and a linear
  // import scan made every one cost several allocations. Rebuilt by
  // index_import_thunks() whenever loaded_xex_ is set.
  struct ImportThunkBinding {
    ImportThunkBinding(std::string module_in, std::uint32_t ordinal_in, std::string key_in)
        : module(std::move(module_in)), ordinal(ordinal_in), export_key(std::move(key_in)) {}
    std::string module;
    std::uint32_t ordinal{};
    std::string export_key;
    // The export this thunk resolved to, at registry generation
    // `resolved_generation` (0: not resolved yet): a call reuses it without
    // the registry's shared lock and string lookup while the generation holds.
    mutable std::atomic<const ExportDescriptor*> descriptor{nullptr};
    mutable std::atomic<std::uint64_t> resolved_generation{0};
  };
  const ExportDescriptor* resolve_import(const ImportThunkBinding& import);
  std::unordered_map<cpu::GuestAddress, ImportThunkBinding> import_thunks_{};
  void index_import_thunks();
  bool dispatch_export(std::string_view module, std::uint32_t ordinal,
                       const ExportDescriptor* descriptor, cpu::CpuState& state,
                       cpu::MemoryPort& memory);
  // Throws cpu::GuestThreadTerminated when the calling guest thread was
  // terminated by (or during) the kernel call that is returning.
  void leave_guest_code_if_terminated();
  // Guest module records (XexGetModuleHandle) and dynamic export thunks
  // (XexGetProcedureAddress); consulted by call()/is_recognized_import_thunk()
  // alongside the loaded XEX's own import thunks. Created by init_exports().
  std::unique_ptr<xbox::GuestModuleRegistry> module_registry_{};
  std::optional<xbox::XexEffectiveIdentity> effective_identity_{};
  std::unique_ptr<xam::ContentGraph> content_graph_{};
  std::string game_id_{};
  std::unique_ptr<cpu::CpuState> main_cpu_state_{};
  // read_spr()/write_spr() are reachable concurrently from every guest
  // thread (they are RuntimeServices overrides shared by the whole
  // session), so these are atomics, not the plain counters GPU telemetry
  // uses on its own single render thread. Counts any SPR access outside
  // the small set of SPRs read_spr()/write_spr() (or mfspr/mtspr's own
  // xer/lr/ctr/vrsave/pvr/time-base fast paths in dynamic_fallback.cpp)
  // actually model - see capability_report()'s "fallback" section.
  std::atomic<std::uint64_t> unsupported_spr_reads_{0};
  std::atomic<std::uint64_t> unsupported_spr_writes_{0};

  // Real guest process/thread model: XenonSession -> KernelProcess ->
  // KernelThread -> CPU V2, replacing the previous bare
  // "CpuState + stack + entry point" startup. kernel_memory_ wraps this same
  // memory_ (shared, not a second Memory V2 instance/mapping set).
  // kernel_process_ becomes the canonical owner/context for the running
  // title once create_guest_process() succeeds: it holds the loaded module's
  // identity (KernelModule: base/size/entry/TLS info) and the main
  // KernelThread. main_thread_ replaces what used to be a bare
  // execution_thread_ std::thread; its ThreadEntry runs run_execution().
  std::shared_ptr<kernel::KernelMemory> kernel_memory_{};
  std::shared_ptr<kernel::KernelProcess> kernel_process_{};
  std::shared_ptr<kernel::KernelThread> main_thread_{};
  // Guest-visible KPCR + compiler-emitted static TLS block for main_thread_,
  // pointed to by that thread's CpuState::gpr[13] - see
  // guest_thread_context.hpp for the field layout and why this lives in
  // xenon_core rather than xenon_kernel.
  GuestThreadTlsContext main_thread_tls_{};
  // Connects Memory V2 faults (thrown as memory::MemoryFault from guest
  // memory accesses during run_execution()) and CPU traps to a structured,
  // process/thread-scoped guest exception path instead of only a stringified
  // last_error(). See run_execution()'s catch clauses.
  kernel::ExceptionDispatcher exception_dispatcher_{};
  BootCheckpointTracker boot_checkpoints_{};
  // Logs (category "boot") and idempotently marks `checkpoint` reached.
  void reach_boot_checkpoint(BootCheckpoint checkpoint);
  // Maps a handled export dispatch to the boot checkpoint (if any) it
  // represents - see the .cpp for the real ordinal table this is built
  // from. Called from external_call() right after a successful dispatch;
  // `state` is post-dispatch (the export's own return value, e.g. gpr[3],
  // has already been written), since some checkpoints (ProfileReady) need
  // the actual result, not just "the call happened".
  void observe_boot_checkpoint_from_export_call(std::string_view module,
                                                std::uint32_t ordinal,
                                                const cpu::CpuState& state);

  // Native extension (module) dynamic loading. See docs/runtime/RUNTIME_HOST.md for
  // the export contract a module's compiled-code library must provide.
  void* native_extension_handle_{};
  std::function<void(cpu::ExecutionContext&)> compiled_registry_binder_{};
  bool native_extension_bound_{false};
  std::string native_extension_error_{};
  std::vector<UnresolvedImport> unresolved_imports_{};
  CapabilityReportBuilder capability_report_builder_{};

  // Guest stack allocated for the main thread's CpuState (r1) in
  // create_guest_process().
  memory::GuestAddress stack_base_{};
  std::uint32_t stack_size_{};
#if defined(XENON_HAS_AUDIO)
  memory::GuestAddress audio_callback_stack_base_{};
  std::uint32_t audio_callback_stack_size_{};
  // The audio callback's own KernelThread + KPCR/TLS context - a real guest
  // thread identity distinct from main_thread_/main_thread_tls_ (see
  // start_audio_guest_thread()). Created once in create_guest_process() and
  // joined/released in shutdown() before kernel_process_ is destroyed.
  std::shared_ptr<kernel::KernelThread> audio_thread_{};
  GuestThreadTlsContext audio_thread_tls_{};
  // XENON_AUDIO_STALL_PROBE: a host thread that, while a guest audio render
  // callback overruns, logs what every guest thread is doing
  // (audio_stall_probe.log) - what the callback is waiting on when the
  // device underruns.
  std::thread audio_stall_probe_thread_{};
  std::atomic<bool> audio_stall_probe_running_{false};
  void run_audio_stall_probe();
  void stop_audio_stall_probe();
#endif

  // GPU pump thread state. Not gated behind a feature macro like
  // XENON_HAS_AUDIO's audio_* members above - graphics is always compiled
  // in (config_.enable_graphics/gpu_/graphics_system_ decide whether it
  // actually runs, not a build-time flag). Stack is allocated once in
  // init_gpu() (mirroring audio_callback_stack_base_'s allocation in
  // init_audio()); the KPCR/TLS context and KernelThread are created once in
  // start_gpu_pump_thread() (called from create_guest_process(), mirroring
  // start_audio_guest_thread()) and torn down in shutdown()/
  // release_partial_guest_process() in the same relative order as the audio
  // thread's own teardown (stop flag -> join -> release TLS/stack), before
  // gpu_.reset()/graphics_system_.reset().
  memory::GuestAddress gpu_pump_callback_stack_base_{};
  std::uint32_t gpu_pump_callback_stack_size_{};
  std::shared_ptr<kernel::KernelThread> gpu_pump_thread_{};
  GuestThreadTlsContext gpu_pump_thread_tls_{};
  std::atomic<bool> gpu_pump_running_{false};
  // Why the GPU worker woke; WakeSignal counts each reason for the report.
  static constexpr std::uint32_t kGpuWakeRingWork = 1u << 0u;  // write pointer moved
  static constexpr std::uint32_t kGpuWakePresent = 1u << 1u;   // vsync: present a frame
  static constexpr std::uint32_t kGpuWakeStop = 1u << 2u;
  static constexpr std::uint32_t kGpuWakeHostRequest = 1u << 3u;  // overlay / screenshot / capture
  WakeSignal gpu_wake_{};

  // Host runtime menu state (see the public "Host runtime menu" section).
  RuntimeActions runtime_actions_{};
  std::atomic<bool> system_ui_active_{false};
  std::atomic<float> audio_volume_{1.0f};
  // A request for the GPU worker: 0 none, 1 screenshot, 2 GPU capture.
  std::atomic<int> host_request_kind_{0};
  std::mutex host_request_mutex_{};
  std::filesystem::path host_request_directory_{};
  std::uint32_t host_request_frames_{};
  std::optional<HostRequestResult> host_request_result_{};
  // Steady-clock nanoseconds of the last frame a guest swap presented.
  std::atomic<std::int64_t> last_game_present_ns_{0};
  // GPU worker: services host requests and overlay-only re-presents.
  void service_host_requests();
  void present_overlay_refresh();
  // The module's runtime-actions attachment (native_extension.cpp).
  using AttachRuntimeActionsFn = void (*)(const XenonRuntimeActionsV1*);
  XenonRuntimeActionsV1 module_actions_table_{};
  AttachRuntimeActionsFn module_attach_fn_{nullptr};
  bool module_actions_attached_{false};
  std::vector<memory::GuestAddress> module_guest_allocations_{};
  void attach_module_runtime_actions();
  void detach_module_runtime_actions() noexcept;
  [[nodiscard]] void* resolve_native_export(const char* name) const;
  [[nodiscard]] bool allocate_module_guest_memory(std::uint32_t size, std::uint32_t alignment,
                                                  std::uint32_t& out);
  bool gpu_capture_pending_{false};  // GPU worker only
  std::atomic<std::uint64_t> overlay_refreshes_{0};
  // Scan-out latching. The display samples the front buffer at vertical blank,
  // and the title waits for the vblank interrupt before it renders into that
  // buffer again (AC6 resolves every frame into one front buffer). The vsync
  // thread numbers each vblank in scanout_requested_ and delivers the interrupt
  // once the worker has presented what the front buffer held then
  // (scanout_latched_); delivering it first let the next frame's resolve
  // overwrite the buffer before it was read, tearing its top rows.
  std::atomic<std::uint64_t> scanout_requested_{0};
  SequenceLatch scanout_latched_{};
  // Who settled the latest vblank's scan-out, as (vblank << 1) | abandoned:
  // the worker claims a vblank as it starts presenting it; the vsync thread,
  // its wait over, either finds the present under way (and waits for it to
  // finish) or claims the vblank abandoned, and the worker then skips that
  // present - the screen keeps the previous frame for one vblank rather than
  // being scanned out while the title already renders into it.
  std::atomic<std::uint64_t> scanout_claim_{0};
  // Vblanks whose interrupt went out without the scan-out latched in time:
  // a frame was waiting to be shown and the host did not get it there.
  std::atomic<std::uint64_t> scanout_latch_timeouts_{0};
  // Vblanks since the title's first flip that showed a frame the screen had
  // not shown yet, and that showed the previous one again. Repeats are never
  // counted as new frames.
  std::atomic<std::uint64_t> scanout_new_frame_vblanks_{0};
  std::atomic<std::uint64_t> scanout_repeated_vblanks_{0};
  // Flips whose frame never reached the screen: a later one replaced it first.
  std::atomic<std::uint64_t> scanout_frames_skipped_{0};
  std::atomic<std::uint64_t> gpu_presents_{0};
  // Presents by gpu::PresentStatus: a window that stays black because
  // every present fails looks the same as one showing a black frame.
  std::array<std::atomic<std::uint64_t>, 8> gpu_present_results_{};
  std::mutex gpu_present_error_mutex_{};
  std::string gpu_present_error_{};  // the backend's error at the latest failed present
  // The vsync thread: its own KernelThread, KPCR/static TLS and callback
  // stack, so the title's vsync handler runs on its own guest context.
  memory::GuestAddress gpu_vsync_callback_stack_base_{};
  std::uint32_t gpu_vsync_callback_stack_size_{};
  std::shared_ptr<kernel::KernelThread> gpu_vsync_thread_{};
  GuestThreadTlsContext gpu_vsync_thread_tls_{};
  CallbackWatch gpu_vsync_callback_watch_{};
  // The title's graphics interrupt callback runs once at a time, whether a
  // PM4_INTERRUPT (GPU worker) or vsync (vsync thread) raised it: on
  // hardware both are the one GPU interrupt, taken on one processor, and
  // xenia's ExecuteInterrupt serialises them the same way.
  std::mutex gpu_interrupt_mutex_{};
  // Vsync interrupt deliveries into the title's registered callback (diagnostics).
  std::atomic<std::uint64_t> gpu_interrupts_delivered_{0};
  std::atomic<std::uint64_t> gpu_interrupts_failed_{0};
  // See set_presentation_window().
  std::atomic<void*> presentation_window_{nullptr};
  // Guest vblanks the vsync thread delivered on a host display vblank, rather
  // than from its timer (diagnostics).
  std::atomic<std::uint64_t> gpu_vblanks_display_locked_{0};
  // The guest callback each pump is running and how long its callbacks take.
  CallbackWatch gpu_callback_watch_{};
  CallbackWatch audio_callback_watch_{};
  const GuestCall guest_call_{[this](cpu::CpuState& caller, cpu::GuestAddress routine,
                                     std::span<const std::uint64_t> arguments) {
    return call_guest_routine(caller, routine, arguments);
  }};

  std::atomic<bool> stop_requested_{false};
  std::atomic<bool> execution_active_{false};
};

}  // namespace xenon::core

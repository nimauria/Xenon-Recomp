#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "menu/ui_text.hpp"
#include "xenon/core/runtime_actions.hpp"
#include "xenon/gpu/perf_stats.hpp"

namespace xenon::runtime_host::menu {

// What Xenon's own menu actions do, as callbacks the runtime host wires to the
// session (and tests fake). An empty callback makes its action Unavailable, so
// a headless session shows "Not available yet" rather than doing nothing.
struct BuiltinContext {
  std::function<void()> close_menu{};
  std::function<void(bool confirmed)> quit{};
  std::function<bool()> screenshot{};
  std::function<bool()> gpu_capture{};
  std::function<float()> get_volume{};
  std::function<void(float)> set_volume{};
  std::function<bool()> get_events{};
  std::function<void(bool)> set_events{};
  std::function<bool()> get_probes{};
  std::function<void(bool)> set_probes{};
  // Performance overlay mode: 0 off, 1 compact, 2 detailed.
  std::shared_ptr<std::atomic<int>> hud_mode{std::make_shared<std::atomic<int>>(0)};
};

// Registers every built-in action (xenon.resume, xenon.quit, xenon.screenshot,
// xenon.audio.volume, xenon.perf.hud, xenon.gpu_capture, xenon.diagnostics.*,
// xenon.graphics.*, xenon.freeze) with the registry. False when one failed to
// register.
[[nodiscard]] bool register_builtin_actions(core::RuntimeActions& actions, BuiltinContext context);

// The performance overlay's lines for `mode` from the last measured window.
[[nodiscard]] std::vector<std::string> perf_hud_lines(int mode,
                                                      const gpu::perf::WindowSummary& window,
                                                      const Strings& strings);

}  // namespace xenon::runtime_host::menu

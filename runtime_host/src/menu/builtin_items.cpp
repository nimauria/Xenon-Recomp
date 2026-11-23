#include "menu/builtin_items.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <tuple>

namespace xenon::runtime_host::menu {
namespace {

using core::ActionDescriptor;
using core::ActionKind;
using core::ActionState;
using core::Availability;
using core::InvokeResult;

ActionDescriptor describe(const char* id, const char* page, const char* label_key,
                          const char* fallback, ActionKind kind, std::int32_t order) {
  ActionDescriptor d{};
  d.id = id;
  d.page = page;
  d.label_key = label_key;
  d.fallback_label = fallback;
  d.kind = kind;
  d.order = order;
  return d;
}

ActionState available(bool is_available) {
  ActionState s{};
  s.availability = is_available ? Availability::Available : Availability::Unavailable;
  return s;
}

}  // namespace

bool register_builtin_actions(core::RuntimeActions& actions, BuiltinContext ctx) {
  bool ok = true;

  ok = actions.register_action(
           describe("xenon.resume", "main", "menu.resume", "Resume game", ActionKind::Command, 0),
           [ctx] { return available(static_cast<bool>(ctx.close_menu)); },
           [ctx](std::int64_t) {
             if (!ctx.close_menu) return InvokeResult::Unavailable;
             ctx.close_menu();
             return InvokeResult::Ok;
           }) && ok;

  ok = actions.register_action(
           describe("xenon.audio.volume", "main", "menu.volume", "Volume", ActionKind::Range, 100),
           [ctx] {
             auto s = available(ctx.get_volume && ctx.set_volume);
             s.min = 0;
             s.max = 100;
             if (ctx.get_volume) s.value = std::lround(std::clamp(ctx.get_volume(), 0.0f, 1.0f) * 100.0f);
             return s;
           },
           [ctx](std::int64_t value) {
             if (!ctx.set_volume) return InvokeResult::Unavailable;
             if (value < 0 || value > 100) return InvokeResult::BadArgument;
             ctx.set_volume(static_cast<float>(value) / 100.0f);
             return InvokeResult::Ok;
           }) && ok;

  ok = actions.register_action(
           describe("xenon.screenshot", "main", "menu.screenshot", "Take screenshot",
                    ActionKind::Command, 200),
           [ctx] { return available(static_cast<bool>(ctx.screenshot)); },
           [ctx](std::int64_t) {
             if (!ctx.screenshot) return InvokeResult::Unavailable;
             // Closed first, so the player sees the game while it is captured
             // (the overlay is never in a screenshot either way).
             if (ctx.close_menu) ctx.close_menu();
             return ctx.screenshot() ? InvokeResult::Ok : InvokeResult::Busy;
           }) && ok;

  ok = actions.register_action(
           describe("xenon.freeze", "main", "freeze", "Freeze game", ActionKind::Toggle, 900),
           [] { return available(false); },  // the guest is never paused (console behaviour)
           [](std::int64_t) { return InvokeResult::Unavailable; }) && ok;

  ok = actions.register_action(
           describe("xenon.quit", "main", "menu.quit", "Quit game", ActionKind::Command, 1000),
           [ctx] { return available(static_cast<bool>(ctx.quit)); },
           [ctx](std::int64_t arg) {
             if (!ctx.quit) return InvokeResult::Unavailable;
             ctx.quit((arg & 1) != 0);
             return InvokeResult::Ok;
           }) && ok;

  ok = actions.register_action(
           describe("xenon.perf.hud", "performance", "perf.hud", "Performance overlay",
                    ActionKind::Choice, 10),
           [ctx] {
             auto s = available(true);
             s.min = 0;
             s.max = 2;
             s.value = std::clamp(ctx.hud_mode->load(), 0, 2);
             static const char* const kKeys[] = {"perf.hud.off", "perf.hud.compact",
                                                 "perf.hud.detailed"};
             s.value_label_key = kKeys[s.value];
             return s;
           },
           [ctx](std::int64_t mode) {
             if (mode < 0 || mode > 2) return InvokeResult::BadArgument;
             ctx.hud_mode->store(static_cast<int>(mode));
             return InvokeResult::Ok;
           }) && ok;

  ok = actions.register_action(
           describe("xenon.gpu_capture", "performance", "perf.gpu_capture", "Capture GPU frames",
                    ActionKind::Command, 20),
           [ctx] { return available(static_cast<bool>(ctx.gpu_capture)); },
           [ctx](std::int64_t) {
             if (!ctx.gpu_capture) return InvokeResult::Unavailable;
             return ctx.gpu_capture() ? InvokeResult::Ok : InvokeResult::Busy;
           }) && ok;

  const auto toggle = [&](const char* id, const char* key, const char* fallback, std::int32_t order,
                          std::function<bool()> get, std::function<void(bool)> set) {
    return actions.register_action(
        describe(id, "performance", key, fallback, ActionKind::Toggle, order),
        [get, set] {
          auto s = available(get && set);
          s.enabled = get ? get() : false;
          return s;
        },
        [set](std::int64_t value) {
          if (!set) return InvokeResult::Unavailable;
          set(value != 0);
          return InvokeResult::Ok;
        });
  };
  ok = toggle("xenon.diagnostics.events", "perf.diag.events", "Diagnostic events", 30,
              ctx.get_events, ctx.set_events) && ok;
  ok = toggle("xenon.diagnostics.probes", "perf.diag.probes", "Probe logs", 40, ctx.get_probes,
              ctx.set_probes) && ok;

  // Reserved ids for the upscaler / frame generation work: shown, not usable.
  for (const auto& [id, key, fallback, order] :
       {std::tuple{"xenon.graphics.upscaler", "graphics.upscaler", "Upscaler", 10},
        std::tuple{"xenon.graphics.framegen", "graphics.framegen", "Frame generation", 20}}) {
    ok = actions.register_action(
             describe(id, "graphics", key, fallback, ActionKind::Choice, order),
             [] { return available(false); },
             [](std::int64_t) { return InvokeResult::Unavailable; }) && ok;
  }
  return ok;
}

std::vector<std::string> perf_hud_lines(int mode, const gpu::perf::WindowSummary& w,
                                        const Strings& strings) {
  std::vector<std::string> lines;
  if (mode <= 0) return lines;
  char buffer[160];
  std::snprintf(buffer, sizeof(buffer), "%s %.1f", strings.get("hud.fps", "FPS").c_str(), w.fps);
  lines.emplace_back(buffer);
  std::snprintf(buffer, sizeof(buffer), "%s %.1f / %.1f", strings.get("hud.frame", "Frame ms").c_str(),
                w.frame_ms_p50, w.frame_ms_p95);
  lines.emplace_back(buffer);
  if (mode >= 2) {
    std::snprintf(buffer, sizeof(buffer), "p99 %.1f  max %.1f", w.frame_ms_p99, w.frame_ms_max);
    lines.emplace_back(buffer);
    const double total = w.gpu_busy_ms + w.gpu_idle_ms;
    std::snprintf(buffer, sizeof(buffer), "%s %.0f%%", strings.get("hud.gpu", "GPU busy").c_str(),
                  total > 0.0 ? 100.0 * w.gpu_busy_ms / total : 0.0);
    lines.emplace_back(buffer);
    std::snprintf(buffer, sizeof(buffer), "%s %.0f", strings.get("hud.draws", "Draws/s").c_str(),
                  w.draws_per_second);
    lines.emplace_back(buffer);
  }
  return lines;
}

}  // namespace xenon::runtime_host::menu

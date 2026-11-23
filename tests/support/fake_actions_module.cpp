// A fake game module for tests/core/module_runtime_actions_tests.cpp: exports a
// no-op Xenon_BindCompiledRegistry and the optional
// Xenon_AttachRuntimeActionsV1, and records what the runtime did to it so the
// test can read the report back through Fake_ActionsReport().

#include <cstdint>
#include <cstring>

#include "xenon/cpu/runtime.hpp"
#include "xenon/runtime/runtime_actions_api.h"

#if defined(_WIN32)
#define FAKE_EXPORT extern "C" __declspec(dllexport)
#else
#define FAKE_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace {

struct Report {
  int attach_calls;
  int detach_calls;
  int abi_version;
  int struct_size_ok;
  int register_ok;
  int register_reserved_rejected;
  int string_code_small;      // get_string into a too-small buffer
  std::uint32_t string_needed;
  int string_code_full;
  char string_text[32];
  std::uint32_t language;
  int alloc_ok;
  std::uint32_t alloc_address;
  int invoke_code;            // invoke("xenon.fake_target") posted from the module
  int invoke_unknown_code;
  int toggle_value;           // flipped by the host through the registered item
};

Report g_report{};
const XenonRuntimeActionsV1* g_actions = nullptr;

int32_t item_query(void*, XenonActionStateV1* out) {
  out->struct_size = sizeof(*out);
  out->availability = XENON_AVAILABLE;
  out->enabled = static_cast<uint8_t>(g_report.toggle_value != 0);
  return XENON_ACTION_OK;
}

int32_t item_invoke(void*, int64_t arg) {
  g_report.toggle_value = arg != 0 ? 1 : 0;
  return XENON_ACTION_OK;
}

}  // namespace

FAKE_EXPORT void Xenon_BindCompiledRegistry(xenon::cpu::ExecutionContext& context) {
  context.compiled_registry = nullptr;
  context.compiled_lookup = nullptr;
}

FAKE_EXPORT void Xenon_AttachRuntimeActionsV1(const XenonRuntimeActionsV1* actions) {
  if (actions == nullptr) {
    ++g_report.detach_calls;
    g_actions = nullptr;
    return;
  }
  ++g_report.attach_calls;
  g_actions = actions;
  g_report.abi_version = static_cast<int>(actions->abi_version);
  g_report.struct_size_ok = actions->struct_size >= sizeof(XenonRuntimeActionsV1);

  XenonMenuItemV1 item{};
  item.struct_size = sizeof(item);
  item.id = "fake.toggle";
  item.label_key = "fake.toggle";
  item.fallback_label_utf8 = "Fake toggle";
  item.kind = XENON_KIND_TOGGLE;
  item.order = 5;
  item.query = &item_query;
  item.invoke = &item_invoke;
  g_report.register_ok = actions->register_item(actions->context, &item) == XENON_ACTION_OK;
  XenonMenuItemV1 reserved = item;
  reserved.id = "xenon.stolen";
  g_report.register_reserved_rejected =
      actions->register_item(actions->context, &reserved) != XENON_ACTION_OK;

  char tiny[2] = {};
  g_report.string_code_small =
      actions->get_string(actions->context, "menu.quit", tiny, sizeof(tiny), &g_report.string_needed);
  g_report.string_code_full =
      actions->get_string(actions->context, "menu.quit", g_report.string_text,
                          sizeof(g_report.string_text), &g_report.string_needed);
  g_report.language = actions->title_language(actions->context);
  g_report.alloc_ok = actions->alloc_guest(actions->context, 64, 16, &g_report.alloc_address) ==
                      XENON_ACTION_OK;
  g_report.invoke_code = actions->invoke(actions->context, "xenon.fake_target", 1);
  g_report.invoke_unknown_code = actions->invoke(actions->context, "xenon.nope", 0);
  // register_item outside the attach call must be refused: remember the table
  // and try again later from Fake_TryLateRegister().
}

FAKE_EXPORT int Fake_TryLateRegister() {
  if (!g_actions) return -1;
  XenonMenuItemV1 item{};
  item.struct_size = sizeof(item);
  item.id = "fake.late";
  item.fallback_label_utf8 = "Late";
  item.query = &item_query;
  item.invoke = &item_invoke;
  return g_actions->register_item(g_actions->context, &item);
}

FAKE_EXPORT void Fake_ActionsReport(void* out) { std::memcpy(out, &g_report, sizeof(g_report)); }
FAKE_EXPORT int Fake_ReportSize() { return static_cast<int>(sizeof(Report)); }

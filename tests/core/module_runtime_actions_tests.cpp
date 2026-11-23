// The module-facing runtime actions table (runtime_actions_api.h): attach after
// the module binds, registered items reach the registry, detach (NULL) before
// the module is unloaded, and a module without the export loads unchanged.

#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include "xenon/core/session.hpp"
#include "xenon/runtime/runtime_actions_api.h"
#include "../support/test_xex.hpp"

namespace {

// Mirrors Report in tests/support/fake_actions_module.cpp.
struct Report {
  int attach_calls;
  int detach_calls;
  int abi_version;
  int struct_size_ok;
  int register_ok;
  int register_reserved_rejected;
  int string_code_small;
  std::uint32_t string_needed;
  int string_code_full;
  char string_text[32];
  std::uint32_t language;
  int alloc_ok;
  std::uint32_t alloc_address;
  int invoke_code;
  int invoke_unknown_code;
  int toggle_value;
};

struct ModuleHandle {
  void* handle{};
  explicit ModuleHandle(const char* path) {
#if defined(_WIN32)
    handle = ::LoadLibraryA(path);
#else
    handle = ::dlopen(path, RTLD_NOW);
#endif
    assert(handle);
  }
  ~ModuleHandle() {
#if defined(_WIN32)
    ::FreeLibrary(static_cast<HMODULE>(handle));
#else
    ::dlclose(handle);
#endif
  }
  void* symbol(const char* name) const {
#if defined(_WIN32)
    return reinterpret_cast<void*>(::GetProcAddress(static_cast<HMODULE>(handle), name));
#else
    return ::dlsym(handle, name);
#endif
  }
  Report report() const {
    using SizeFn = int (*)();
    using ReportFn = void (*)(void*);
    assert(reinterpret_cast<SizeFn>(symbol("Fake_ReportSize"))() == static_cast<int>(sizeof(Report)));
    Report report{};
    reinterpret_cast<ReportFn>(symbol("Fake_ActionsReport"))(&report);
    return report;
  }
};

std::vector<std::byte> make_xex() {
  using namespace xenon::test::xex;
  auto pe = build_pe_body(0x82000000u, false);
  XexBuildOptions options{};
  options.with_import_libraries = false;
  options.with_native_tls = false;
  return build_base_xex(pe, options).file;
}

xenon::core::SessionConfig make_config(const char* module_path) {
  xenon::core::SessionConfig config{};
  config.enable_logging = false;
  config.enable_input = false;
  config.enable_audio = false;
  config.native_extension_path = module_path;
  return config;
}

void test_attach_register_detach() {
  ModuleHandle probe(XENON_FAKE_ACTIONS_MODULE_PATH);  // keeps the report alive past unload
  xenon::core::XenonSession session;
  assert(session.initialize(make_config(XENON_FAKE_ACTIONS_MODULE_PATH)).success);

  // What a host registers before the module loads: a target the module posts
  // to, and the strings the module reads.
  int target_runs = 0;
  auto& actions = session.runtime_actions();
  assert(actions.register_action(
      {"xenon.fake_target", "main", "k", "Target", xenon::core::ActionKind::Command, 1},
      [] { return xenon::core::ActionState{}; },
      [&](std::int64_t arg) {
        ++target_runs;
        assert(arg == 1);
        return xenon::core::InvokeResult::Ok;
      }));
  actions.set_string_provider([](std::string_view key, std::string& out) {
    if (key != "menu.quit") return false;
    out = "Quit game";
    return true;
  });

  const auto loaded = session.load_game(make_xex(), "fake_actions");
  assert(loaded.success);
  assert(session.native_extension_bound());
  assert(session.module_actions_attached());

  auto report = probe.report();
  assert(report.attach_calls == 1 && report.detach_calls == 0);
  assert(report.abi_version == XENON_RUNTIME_ACTIONS_ABI && report.struct_size_ok);
  assert(report.register_ok && report.register_reserved_rejected);
  // A buffer that is too small gets code 5 and the size it needs (text + NUL).
  assert(report.string_code_small == XENON_ACTION_BUFFER_TOO_SMALL);
  assert(report.string_needed == std::strlen("Quit game") + 1);
  assert(report.string_code_full == XENON_ACTION_OK && std::string(report.string_text) == "Quit game");
  assert(report.language == 1u);  // English until the title says otherwise
  assert(report.alloc_ok && report.alloc_address != 0u);
  assert(session.memory()->query(report.alloc_address).has_value());
  // The module posted to a host action: queued, not run on the module's thread.
  assert(report.invoke_code == XENON_ACTION_OK && report.invoke_unknown_code == XENON_ACTION_UNKNOWN);
  assert(target_runs == 0);
  assert(actions.drain() == 1 && target_runs == 1);

  // The registered item is visible, runs on drain, and reflects its state.
  const auto view = actions.find("fake.toggle");
  assert(view && view->from_module && view->descriptor.page == "game");
  assert(view->descriptor.kind == xenon::core::ActionKind::Toggle && !view->state.enabled);
  assert(actions.post("fake.toggle", 1) == xenon::core::InvokeResult::Ok);
  assert(actions.drain() == 1);
  assert(actions.find("fake.toggle")->state.enabled);
  assert(probe.report().toggle_value == 1);

  // Registration closed with the attach call.
  using LateFn = int (*)();
  assert(reinterpret_cast<LateFn>(probe.symbol("Fake_TryLateRegister"))() != XENON_ACTION_OK);
  assert(!actions.find("fake.late"));

  // Detach (NULL) happens before the module is unloaded, and takes its items.
  session.shutdown();
  report = probe.report();
  assert(report.attach_calls == 1 && report.detach_calls == 1);
  assert(!actions.find("fake.toggle"));
  assert(actions.find("xenon.fake_target"));  // the host's own actions stay
}

void test_module_without_the_export_loads_unchanged() {
  xenon::core::XenonSession session;
  assert(session.initialize(make_config(XENON_TITLE_UPDATE_TEST_MODULE_PATH)).success);
  assert(session.load_game(make_xex(), "no_actions_export").success);
  assert(session.native_extension_bound());
  assert(!session.module_actions_attached());
  assert(session.runtime_actions().snapshot().empty());
  session.shutdown();
}

}  // namespace

int main() {
  test_attach_register_detach();
  test_module_without_the_export_loads_unchanged();
  std::cout << "Module runtime actions tests passed\n";
  return 0;
}

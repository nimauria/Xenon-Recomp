#include <atomic>
#include <cassert>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "xenon/core/runtime_actions.hpp"

using xenon::core::ActionDescriptor;
using xenon::core::ActionKind;
using xenon::core::ActionState;
using xenon::core::InvokeResult;
using xenon::core::RuntimeActions;

namespace {

ActionDescriptor describe(std::string id, int order = 0) {
  ActionDescriptor d;
  d.id = std::move(id);
  d.label_key = "k";
  d.fallback_label = "Label";
  d.order = order;
  return d;
}

bool add(RuntimeActions& actions, const std::string& id, std::vector<std::string>* ran = nullptr,
         int order = 0) {
  return actions.register_action(
      describe(id, order), [] { return ActionState{}; },
      [ran, id](std::int64_t) {
        if (ran) ran->push_back(id);
        return InvokeResult::Ok;
      });
}

void test_post_from_many_threads_never_runs_callbacks() {
  RuntimeActions actions;
  std::atomic<int> runs{0};
  const auto main_thread = std::this_thread::get_id();
  std::atomic<bool> wrong_thread{false};
  assert(actions.register_action(
      describe("xenon.test"), [] { return ActionState{}; },
      [&](std::int64_t) {
        ++runs;
        if (std::this_thread::get_id() != main_thread) wrong_thread = true;
        return InvokeResult::Ok;
      }));
  std::vector<std::thread> threads;
  std::atomic<int> accepted{0};
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&] {
      for (int i = 0; i < 20; ++i) {
        if (actions.post("xenon.test", 1) == InvokeResult::Ok) ++accepted;
      }
    });
  }
  for (auto& t : threads) t.join();
  assert(runs == 0);  // posting never runs anything
  assert(accepted == static_cast<int>(RuntimeActions::kQueueCapacity));  // the rest were Busy
  assert(actions.pending() == RuntimeActions::kQueueCapacity);
  assert(actions.drain() == RuntimeActions::kQueueCapacity);
  assert(runs == accepted && !wrong_thread);
  assert(actions.pending() == 0);
}

void test_drain_runs_in_posting_order() {
  RuntimeActions actions;
  std::vector<std::string> ran;
  assert(add(actions, "xenon.a", &ran));
  assert(add(actions, "xenon.b", &ran));
  assert(actions.post("xenon.b", 0) == InvokeResult::Ok);
  assert(actions.post("xenon.a", 0) == InvokeResult::Ok);
  assert(actions.post("xenon.b", 0) == InvokeResult::Ok);
  assert(actions.drain() == 3);
  const std::vector<std::string> expected{"xenon.b", "xenon.a", "xenon.b"};
  assert(ran == expected);
}

void test_queue_full_returns_busy() {
  RuntimeActions actions;
  assert(add(actions, "xenon.a"));
  for (std::size_t i = 0; i < RuntimeActions::kQueueCapacity; ++i) {
    assert(actions.post("xenon.a", 0) == InvokeResult::Ok);
  }
  assert(actions.post("xenon.a", 0) == InvokeResult::Busy);
  assert(actions.drain() == RuntimeActions::kQueueCapacity);
  assert(actions.post("xenon.a", 0) == InvokeResult::Ok);  // room again
}

void test_unknown_and_malformed_ids_are_rejected() {
  RuntimeActions actions;
  assert(add(actions, "xenon.a"));
  assert(actions.post("xenon.missing", 0) == InvokeResult::UnknownId);
  assert(actions.post("", 0) == InvokeResult::BadArgument);
  assert(actions.post("Xenon.A", 0) == InvokeResult::BadArgument);
  assert(actions.post("xenon a", 0) == InvokeResult::BadArgument);
  assert(actions.post(std::string(64, 'a'), 0) == InvokeResult::BadArgument);
  assert(actions.request_overlay_page("Bad Page") == InvokeResult::BadArgument);
  assert(RuntimeActions::valid_id(std::string(63, 'a')));
  assert(RuntimeActions::valid_id("mod.item_1-x"));
  // Registration validates the id too.
  assert(!actions.register_action(describe("xenon.UPPER"), [] { return ActionState{}; },
                                  [](std::int64_t) { return InvokeResult::Ok; }));
  // And refuses duplicates.
  assert(!add(actions, "xenon.a"));
}

void test_xenon_prefix_is_reserved_and_module_items_need_the_attach_window() {
  RuntimeActions actions;
  // Plain registration is Xenon's own: only xenon.* ids.
  assert(!add(actions, "mod.item"));
  const auto module_add = [&](const std::string& id) {
    return actions.register_module_action(
        describe(id), [] { return ActionState{}; },
        [](std::int64_t) { return InvokeResult::Ok; });
  };
  assert(!module_add("mod.item"));  // outside attach
  actions.begin_module_attach();
  assert(!module_add("xenon.sneaky"));  // reserved
  assert(module_add("mod.item"));
  assert(!module_add("mod.item"));
  actions.end_module_attach();
  assert(!module_add("mod.other"));  // window closed
  const auto view = actions.find("mod.item");
  assert(view && view->from_module && view->descriptor.page == "game");

  // Removing the module drops its items and anything of theirs still queued.
  assert(add(actions, "xenon.keep"));
  assert(actions.post("mod.item", 0) == InvokeResult::Ok);
  assert(actions.post("xenon.keep", 0) == InvokeResult::Ok);
  actions.remove_module_actions();
  assert(!actions.find("mod.item"));
  assert(actions.post("mod.item", 0) == InvokeResult::UnknownId);
  assert(actions.drain() == 1);
}

void test_snapshot_sorted_by_order_and_overlay_requests_and_strings() {
  RuntimeActions actions;
  assert(add(actions, "xenon.c", nullptr, 30));
  assert(add(actions, "xenon.a", nullptr, 10));
  assert(add(actions, "xenon.b", nullptr, 20));
  const auto views = actions.snapshot();
  assert(views.size() == 3 && views[0].descriptor.id == "xenon.a" &&
         views[2].descriptor.id == "xenon.c");

  assert(!actions.take_overlay_request());
  assert(actions.request_overlay_page("graphics") == InvokeResult::Ok);
  const auto page = actions.take_overlay_request();
  assert(page && *page == "graphics" && !actions.take_overlay_request());

  std::string text;
  assert(!actions.get_string("menu.quit", text));
  actions.set_string_provider([](std::string_view key, std::string& out) {
    if (key != "menu.quit") return false;
    out = "Quit game";
    return true;
  });
  assert(actions.get_string("menu.quit", text) && text == "Quit game");
  assert(!actions.get_string("nope", text));
}

}  // namespace

int main() {
  test_post_from_many_threads_never_runs_callbacks();
  test_drain_runs_in_posting_order();
  test_queue_full_returns_busy();
  test_unknown_and_malformed_ids_are_rejected();
  test_xenon_prefix_is_reserved_and_module_items_need_the_attach_window();
  test_snapshot_sorted_by_order_and_overlay_requests_and_strings();
  std::cout << "Runtime actions tests passed\n";
  return 0;
}

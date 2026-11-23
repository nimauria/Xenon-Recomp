#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace xenon::core {

enum class ActionKind : std::uint8_t { Command, Toggle, Range, Choice };
enum class Availability : std::uint8_t { Available, Unavailable, Hidden };

// Codes shared with the module C ABI (runtime_actions_api.h).
enum class InvokeResult : std::int32_t {
  Ok = 0,
  UnknownId = 1,
  Unavailable = 2,
  BadArgument = 3,
  Busy = 4,
  BufferTooSmall = 5,
};

struct ActionState {
  Availability availability{Availability::Available};
  bool enabled{};
  std::int64_t value{};
  std::int64_t min{};
  std::int64_t max{};
  // Text of the current value of a Choice (a string key or a literal).
  std::string value_label_key{};
};

struct ActionDescriptor {
  std::string id{};
  std::string page{"main"};  // "main", "performance", "graphics", "game"
  std::string label_key{};
  std::string fallback_label{};
  ActionKind kind{ActionKind::Command};
  std::int32_t order{};
};

struct ActionView {
  ActionDescriptor descriptor{};
  ActionState state{};
  bool from_module{};
};

// The action registry shared by the host overlay, the module C ABI and
// game-native menu hooks. Guest threads only ever post(): nothing registered
// runs on the posting thread (so `xenon.quit` from a hook cannot call stop()
// on the thread it would terminate). The runtime host drains the queue on its
// own thread.
class RuntimeActions {
 public:
  using QueryFn = std::function<ActionState()>;
  using InvokeFn = std::function<InvokeResult(std::int64_t)>;
  using StringProvider = std::function<bool(std::string_view key, std::string& out)>;

  static constexpr std::size_t kQueueCapacity = 64;

  // [a-z0-9._-]{1,63}.
  [[nodiscard]] static bool valid_id(std::string_view id) noexcept;
  [[nodiscard]] static bool is_reserved_id(std::string_view id) noexcept;

  // Xenon's own actions: ids must start with "xenon.". Callbacks run on the
  // host thread. False for a bad or duplicate id.
  [[nodiscard]] bool register_action(ActionDescriptor descriptor, QueryFn query, InvokeFn invoke);

  // A module's items are accepted only between begin_module_attach() and
  // end_module_attach() (the attach call), never under the reserved prefix.
  void begin_module_attach();
  void end_module_attach();
  [[nodiscard]] bool register_module_action(ActionDescriptor descriptor, QueryFn query,
                                            InvokeFn invoke);
  // Drops every module item and anything of theirs still queued: the module
  // is about to be unloaded, so its callbacks must never run again.
  void remove_module_actions();

  // Any thread; never blocks, never runs the action. Ok means queued.
  [[nodiscard]] InvokeResult post(std::string_view id, std::int64_t arg);
  // Runs every queued invocation in order. Host thread only. Returns how many
  // ran.
  std::size_t drain();
  [[nodiscard]] std::size_t pending() const;

  [[nodiscard]] std::vector<ActionView> snapshot() const;
  [[nodiscard]] std::optional<ActionView> find(std::string_view id) const;

  // A page the guest asked the overlay to open (open_overlay). Host thread.
  [[nodiscard]] InvokeResult request_overlay_page(std::string_view page);
  [[nodiscard]] std::optional<std::string> take_overlay_request();

  // Menu strings (translated by the host); false for an unknown key.
  void set_string_provider(StringProvider provider);
  [[nodiscard]] bool get_string(std::string_view key, std::string& out) const;

 private:
  struct Entry {
    ActionDescriptor descriptor{};
    QueryFn query{};
    InvokeFn invoke{};
    bool from_module{};
  };
  struct Queued {
    std::string id{};
    std::int64_t arg{};
  };

  [[nodiscard]] bool add_locked(ActionDescriptor&& descriptor, QueryFn&& query, InvokeFn&& invoke,
                                bool from_module);

  mutable std::mutex mutex_{};
  std::vector<Entry> entries_{};
  std::deque<Queued> queue_{};
  bool attaching_{};
  std::optional<std::string> overlay_request_{};
  StringProvider strings_{};
};

}  // namespace xenon::core

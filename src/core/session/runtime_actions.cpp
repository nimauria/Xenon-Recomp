#include "xenon/core/runtime_actions.hpp"

#include <algorithm>

namespace xenon::core {

bool RuntimeActions::valid_id(std::string_view id) noexcept {
  if (id.empty() || id.size() > 63u) return false;
  return std::all_of(id.begin(), id.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
  });
}

bool RuntimeActions::is_reserved_id(std::string_view id) noexcept {
  return id.substr(0, 6) == "xenon.";
}

bool RuntimeActions::add_locked(ActionDescriptor&& descriptor, QueryFn&& query, InvokeFn&& invoke,
                                bool from_module) {
  if (!valid_id(descriptor.id) || !query || !invoke) return false;
  if (std::any_of(entries_.begin(), entries_.end(),
                  [&](const Entry& e) { return e.descriptor.id == descriptor.id; })) {
    return false;
  }
  entries_.push_back({std::move(descriptor), std::move(query), std::move(invoke), from_module});
  return true;
}

bool RuntimeActions::register_action(ActionDescriptor descriptor, QueryFn query, InvokeFn invoke) {
  if (!is_reserved_id(descriptor.id)) return false;
  std::scoped_lock lock(mutex_);
  return add_locked(std::move(descriptor), std::move(query), std::move(invoke), false);
}

void RuntimeActions::begin_module_attach() {
  std::scoped_lock lock(mutex_);
  attaching_ = true;
}

void RuntimeActions::end_module_attach() {
  std::scoped_lock lock(mutex_);
  attaching_ = false;
}

bool RuntimeActions::register_module_action(ActionDescriptor descriptor, QueryFn query,
                                            InvokeFn invoke) {
  if (is_reserved_id(descriptor.id)) return false;
  std::scoped_lock lock(mutex_);
  if (!attaching_) return false;
  descriptor.page = "game";
  return add_locked(std::move(descriptor), std::move(query), std::move(invoke), true);
}

void RuntimeActions::remove_module_actions() {
  std::scoped_lock lock(mutex_);
  std::erase_if(queue_, [&](const Queued& q) {
    return std::any_of(entries_.begin(), entries_.end(), [&](const Entry& e) {
      return e.from_module && e.descriptor.id == q.id;
    });
  });
  std::erase_if(entries_, [](const Entry& e) { return e.from_module; });
}

InvokeResult RuntimeActions::post(std::string_view id, std::int64_t arg) {
  if (!valid_id(id)) return InvokeResult::BadArgument;
  std::scoped_lock lock(mutex_);
  if (std::none_of(entries_.begin(), entries_.end(),
                   [&](const Entry& e) { return e.descriptor.id == id; })) {
    return InvokeResult::UnknownId;
  }
  if (queue_.size() >= kQueueCapacity) return InvokeResult::Busy;
  queue_.push_back({std::string(id), arg});
  return InvokeResult::Ok;
}

std::size_t RuntimeActions::drain() {
  std::size_t ran = 0;
  for (;;) {
    InvokeFn invoke;
    std::int64_t arg = 0;
    {
      std::scoped_lock lock(mutex_);
      while (!queue_.empty() && !invoke) {
        auto item = std::move(queue_.front());
        queue_.pop_front();
        const auto it = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& e) {
          return e.descriptor.id == item.id;
        });
        if (it != entries_.end()) {
          invoke = it->invoke;
          arg = item.arg;
        }
      }
    }
    if (!invoke) break;
    // Outside the lock: an action may register, post or query.
    static_cast<void>(invoke(arg));
    ++ran;
  }
  return ran;
}

std::size_t RuntimeActions::pending() const {
  std::scoped_lock lock(mutex_);
  return queue_.size();
}

std::vector<ActionView> RuntimeActions::snapshot() const {
  std::vector<Entry> copy;
  {
    std::scoped_lock lock(mutex_);
    copy = entries_;
  }
  std::vector<ActionView> views;
  views.reserve(copy.size());
  for (const auto& entry : copy) {
    views.push_back({entry.descriptor, entry.query(), entry.from_module});
  }
  std::stable_sort(views.begin(), views.end(), [](const ActionView& a, const ActionView& b) {
    return a.descriptor.order < b.descriptor.order;
  });
  return views;
}

std::optional<ActionView> RuntimeActions::find(std::string_view id) const {
  Entry copy;
  {
    std::scoped_lock lock(mutex_);
    const auto it = std::find_if(entries_.begin(), entries_.end(),
                                 [&](const Entry& e) { return e.descriptor.id == id; });
    if (it == entries_.end()) return std::nullopt;
    copy = *it;
  }
  return ActionView{copy.descriptor, copy.query(), copy.from_module};
}

InvokeResult RuntimeActions::request_overlay_page(std::string_view page) {
  if (!valid_id(page)) return InvokeResult::BadArgument;
  std::scoped_lock lock(mutex_);
  overlay_request_ = std::string(page);
  return InvokeResult::Ok;
}

std::optional<std::string> RuntimeActions::take_overlay_request() {
  std::scoped_lock lock(mutex_);
  auto request = std::move(overlay_request_);
  overlay_request_.reset();
  return request;
}

void RuntimeActions::set_string_provider(StringProvider provider) {
  std::scoped_lock lock(mutex_);
  strings_ = std::move(provider);
}

bool RuntimeActions::get_string(std::string_view key, std::string& out) const {
  StringProvider provider;
  {
    std::scoped_lock lock(mutex_);
    provider = strings_;
  }
  return provider && provider(key, out);
}

}  // namespace xenon::core

#include "xenon/cpu/executable_code_cache.hpp"
#include "xenon/cpu/dispatch_generation.hpp"

#include <algorithm>
#include <limits>
#include <mutex>
#include <thread>

namespace xenon::cpu {
namespace {
constexpr std::uint32_t kGuestPageSize = 0x1000u;
constexpr std::uint32_t kGuestPageMask = kGuestPageSize - 1u;

[[nodiscard]] bool valid_range(GuestAddress base, std::uint32_t size) noexcept {
  if (!size) return false;
  return std::uint64_t{base} + size <= (std::uint64_t{1} << 32u);
}
}  // namespace

ExecutableCodeCache::ExecutableCodeCache(CompileCallback compiler)
    : compiler_(std::move(compiler)) {}

std::optional<ExecutableSourceSnapshot> ExecutableCodeCache::capture_source(
    MemoryPort& memory, GuestAddress base, std::uint32_t size) {
  if (!valid_range(base, size)) return std::nullopt;

  const auto first_page = base & ~kGuestPageMask;
  const auto last_address = static_cast<GuestAddress>(
      std::uint64_t{base} + size - 1u);
  const auto last_page = last_address & ~kGuestPageMask;
  const auto page_count =
      ((last_page - first_page) / kGuestPageSize) + 1u;

  ExecutableSourceSnapshot snapshot{};
  snapshot.base = base;
  snapshot.size = size;
  snapshot.pages.reserve(page_count);
  for (std::uint32_t i = 0; i < page_count; ++i) {
    const auto page = first_page + i * kGuestPageSize;
    const auto stamp = memory.executable_page_stamp(page);
    if (!stamp.executable()) return std::nullopt;
    snapshot.pages.push_back(stamp);
  }
  return snapshot;
}

bool ExecutableCodeCache::snapshot_matches(
    MemoryPort& memory, const ExecutableSourceSnapshot& snapshot) noexcept {
  if (!snapshot.valid() || !valid_range(snapshot.base, snapshot.size)) {
    return false;
  }
  const auto first_page = snapshot.base & ~kGuestPageMask;
  const auto last_address = static_cast<GuestAddress>(
      std::uint64_t{snapshot.base} + snapshot.size - 1u);
  const auto last_page = last_address & ~kGuestPageMask;
  const auto page_count =
      ((last_page - first_page) / kGuestPageSize) + 1u;
  if (snapshot.pages.size() != page_count) return false;

  for (std::uint32_t i = 0; i < page_count; ++i) {
    const auto page = first_page + i * kGuestPageSize;
    if (memory.executable_page_stamp(page) != snapshot.pages[i]) return false;
  }
  return true;
}

bool ExecutableCodeCache::snapshot_matches(
    MemoryAccessContext& memory,
    const ExecutableSourceSnapshot& snapshot) noexcept {
  if (!snapshot.valid() || !valid_range(snapshot.base, snapshot.size)) {
    return false;
  }
  const auto first_page = snapshot.base & ~kGuestPageMask;
  const auto last_address = static_cast<GuestAddress>(
      std::uint64_t{snapshot.base} + snapshot.size - 1u);
  const auto last_page = last_address & ~kGuestPageMask;
  const auto page_count =
      ((last_page - first_page) / kGuestPageSize) + 1u;
  if (snapshot.pages.size() != page_count) return false;

  for (std::uint32_t i = 0; i < page_count; ++i) {
    const auto page = first_page + i * kGuestPageSize;
    if (memory.executable_page_stamp(page) != snapshot.pages[i]) return false;
  }
  return true;
}

std::uint64_t ExecutableCodeCache::encode_stamp(
    const ExecutablePageStamp& stamp) noexcept {
  return (std::uint64_t{stamp.physical_page} << 32u) |
         std::uint64_t{stamp.generation};
}

ExecutablePageStamp ExecutableCodeCache::decode_stamp(
    std::uint64_t stamp) noexcept {
  return {static_cast<std::uint32_t>(stamp >> 32u),
          static_cast<std::uint32_t>(stamp)};
}

std::size_t ExecutableCodeCache::hot_index(GuestAddress entry) noexcept {
  // Code is four-byte aligned; ignore those guaranteed-zero bits and mix a
  // little of the page number so adjacent function tables do not all alias.
  const auto value = (entry >> 2u) ^ (entry >> 12u) ^ (entry >> 20u);
  return static_cast<std::size_t>(value) & (kHotEntryCount - 1u);
}

bool ExecutableCodeCache::try_lock_hot(HotEntry& hot, std::uint64_t& sequence) noexcept {
  sequence = hot.sequence.load(std::memory_order_relaxed);
  if (sequence & 1u) return false;
  if (!hot.sequence.compare_exchange_strong(sequence, sequence + 1u,
                                            std::memory_order_acq_rel,
                                            std::memory_order_relaxed)) {
    return false;
  }
  // The payload stores below are not visible before the odd sequence.
  std::atomic_thread_fence(std::memory_order_release);
  return true;
}

void ExecutableCodeCache::unlock_hot(HotEntry& hot, std::uint64_t sequence) noexcept {
  hot.sequence.store(sequence + 2u, std::memory_order_release);
}

void ExecutableCodeCache::publish_hot(const Entry& entry) noexcept {
  if (!entry.function_v2 || entry.source.pages.size() != 1u) return;
  auto& hot = hot_entries_[hot_index(entry.entry)];
  std::uint64_t sequence = 0u;
  if (!try_lock_hot(hot, sequence)) return;  // another publisher owns the slot
  // +1 reserves zero as an unpublished slot while supporting guest address 0.
  hot.guest_key.store(std::uint64_t{entry.entry} + 1u, std::memory_order_relaxed);
  hot.function.store(entry.function_v2, std::memory_order_relaxed);
  hot.page_stamp.store(encode_stamp(entry.source.pages.front()),
                       std::memory_order_relaxed);
  hot.flags.store(entry.direct_call_safe ? 1u : 0u, std::memory_order_relaxed);
  unlock_hot(hot, sequence);
}

// Called with the registry lock held exclusively, so no publisher runs; the
// slot is still taken through its sequence so lock-free readers see either
// the old payload or none.
void ExecutableCodeCache::clear_hot(GuestAddress entry) noexcept {
  auto& hot = hot_entries_[hot_index(entry)];
  std::uint64_t sequence = 0u;
  while (!try_lock_hot(hot, sequence)) std::this_thread::yield();
  if (hot.guest_key.load(std::memory_order_relaxed) == std::uint64_t{entry} + 1u)
    hot.guest_key.store(0u, std::memory_order_relaxed);
  unlock_hot(hot, sequence);
}

void ExecutableCodeCache::clear_hot_all() noexcept {
  for (auto& hot : hot_entries_) {
    std::uint64_t sequence = 0u;
    while (!try_lock_hot(hot, sequence)) std::this_thread::yield();
    hot.guest_key.store(0u, std::memory_order_relaxed);
    unlock_hot(hot, sequence);
  }
}

bool ExecutableCodeCache::lookup_visible_change(const Entry& previous,
                                                const Entry& next) noexcept {
  return previous.function != next.function || previous.function_v2 != next.function_v2 ||
         previous.direct_call_safe != next.direct_call_safe;
}

bool ExecutableCodeCache::register_current(
    MemoryPort& memory, GuestAddress entry, GuestAddress source_base,
    std::uint32_t source_size, NativeGuestFunction function) {
  if (!function) return false;
  auto snapshot = capture_source(memory, source_base, source_size);
  if (!snapshot) return false;
  return register_compiled(
      memory, CompiledTranslation{entry, function, std::move(*snapshot)});
}

bool ExecutableCodeCache::register_current_v2(
    MemoryPort& memory, GuestAddress entry, GuestAddress source_base,
    std::uint32_t source_size, NativeCompiledEntry function,
    bool direct_call_safe) {
  if (!function) return false;
  auto snapshot = capture_source(memory, source_base, source_size);
  if (!snapshot) return false;
  return register_compiled_v2(
      memory, CompiledTranslationV2{entry, function, std::move(*snapshot),
                                    direct_call_safe});
}

bool ExecutableCodeCache::register_compiled(
    MemoryPort& memory, const CompiledTranslation& translation) {
  if (!translation.function || !translation.source.valid() ||
      !snapshot_matches(memory, translation.source)) {
    compilation_rejections_.fetch_add(1u, std::memory_order_relaxed);
    return false;
  }
  const auto source_end =
      std::uint64_t{translation.source.base} + translation.source.size;
  if (translation.entry < translation.source.base ||
      std::uint64_t{translation.entry} >= source_end) {
    compilation_rejections_.fetch_add(1u, std::memory_order_relaxed);
    return false;
  }

  std::unique_lock lock(mutex_);
  auto serial = next_serial_++;
  if (!serial) serial = next_serial_++;
  Entry next{translation.entry, translation.function, nullptr, translation.source, false, serial};
  const auto previous = entries_.find(translation.entry);
  const bool changed =
      previous != entries_.end() && lookup_visible_change(previous->second, next);
  entries_.insert_or_assign(translation.entry, std::move(next));
  clear_hot(translation.entry);
  // Call sites that cached the replaced translation look up again.
  if (changed) bump_dispatch_generation();
  return true;
}

bool ExecutableCodeCache::register_compiled_v2(
    MemoryPort& memory, const CompiledTranslationV2& translation) {
  if (!translation.function || !translation.source.valid() ||
      !snapshot_matches(memory, translation.source)) {
    compilation_rejections_.fetch_add(1u, std::memory_order_relaxed);
    return false;
  }
  const auto source_end =
      std::uint64_t{translation.source.base} + translation.source.size;
  if (translation.entry < translation.source.base ||
      std::uint64_t{translation.entry} >= source_end) {
    compilation_rejections_.fetch_add(1u, std::memory_order_relaxed);
    return false;
  }

  std::unique_lock lock(mutex_);
  auto serial = next_serial_++;
  if (!serial) serial = next_serial_++;
  Entry next{translation.entry, nullptr, translation.function,
             translation.source, translation.direct_call_safe, serial};
  const auto previous = entries_.find(translation.entry);
  const bool changed =
      previous != entries_.end() && lookup_visible_change(previous->second, next);
  auto [it, inserted] = entries_.insert_or_assign(translation.entry, std::move(next));
  static_cast<void>(inserted);
  clear_hot(translation.entry);
  publish_hot(it->second);
  // Call sites that cached the replaced translation look up again. (They
  // used to keep calling it: replacement did not move the generation.)
  if (changed) bump_dispatch_generation();
  return true;
}

NativeGuestFunction ExecutableCodeCache::lookup(MemoryPort& memory,
                                                 GuestAddress entry) {
  std::uint64_t serial = 0u;
  {
    std::shared_lock lock(mutex_);
    const auto it = entries_.find(entry);
    if (it == entries_.end()) return nullptr;
    if (snapshot_matches(memory, it->second.source)) {
      aot_lookup_hits_.fetch_add(1u, std::memory_order_relaxed);
      return it->second.function;
    }
    serial = it->second.serial;
  }

  std::unique_lock lock(mutex_);
  const auto it = entries_.find(entry);
  if (it != entries_.end() && it->second.serial == serial &&
      !snapshot_matches(memory, it->second.source)) {
    entries_.erase(it);
    stale_evictions_.fetch_add(1u, std::memory_order_relaxed);
  }
  return nullptr;
}

NativeGuestFunction ExecutableCodeCache::resolve(MemoryPort& memory,
                                                  GuestAddress entry) {
  if (auto* function = lookup(memory, entry)) return function;
  if (!compiler_) return nullptr;

  // One compilation per target at a time: a request that finds the target
  // being compiled waits for that compilation and uses its result. If it
  // failed, the waiter compiles itself - a failure is never cached.
  {
    std::unique_lock lock(compile_mutex_);
    while (compiling_.contains(entry)) {
      compile_done_.wait(lock);
      lock.unlock();
      if (auto* function = lookup(memory, entry)) return function;
      lock.lock();
    }
    compiling_.insert(entry);
  }
  struct InFlight {
    ExecutableCodeCache& cache;
    GuestAddress entry;
    ~InFlight() {
      {
        std::scoped_lock lock(cache.compile_mutex_);
        cache.compiling_.erase(entry);
      }
      cache.compile_done_.notify_all();
    }
  } in_flight{*this, entry};

  // A compiler may race SMC. It must capture the source snapshot used for
  // decoding; register_compiled rejects the result if any source page changed.
  auto compiled = compiler_(entry, memory);
  if (!compiled || compiled->entry != entry) return nullptr;
  if (!register_compiled(memory, *compiled)) return nullptr;
  return lookup(memory, entry);
}

NativeCompiledEntry ExecutableCodeCache::lookup_v2(ExecutionContext& context,
                                                    GuestAddress entry,
                                                    CompiledLookupKind kind) {
  // Lock-free direct-mapped fast path. Only single-page translations are
  // published here, so one executable-page stamp proves the complete source
  // snapshot. Re-read the key after the payload to reject concurrent publish.
  auto& hot = hot_entries_[hot_index(entry)];
  const auto wanted_key = std::uint64_t{entry} + 1u;
  const auto sequence_before = hot.sequence.load(std::memory_order_acquire);
  if ((sequence_before & 1u) == 0u &&
      hot.guest_key.load(std::memory_order_relaxed) == wanted_key) {
    const auto function = hot.function.load(std::memory_order_relaxed);
    const auto stamp_bits = hot.page_stamp.load(std::memory_order_relaxed);
    const auto flags = hot.flags.load(std::memory_order_relaxed);
    // The payload reads complete before the sequence is read again.
    std::atomic_thread_fence(std::memory_order_acquire);
    const auto sequence_after = hot.sequence.load(std::memory_order_relaxed);
    const auto call_allowed =
        kind != CompiledLookupKind::Call || (flags & 1u) != 0u;
    if (sequence_after == sequence_before && function && call_allowed) {
      const auto current = context.memory_access.executable_page_stamp(entry);
      if (current == decode_stamp(stamp_bits)) {
        aot_lookup_hits_.fetch_add(1u, std::memory_order_relaxed);
        return function;
      }
    }
  }

  std::uint64_t serial = 0u;
  {
    std::shared_lock lock(mutex_);
    const auto it = entries_.find(entry);
    if (it == entries_.end() || !it->second.function_v2) return nullptr;
    if (kind == CompiledLookupKind::Call && !it->second.direct_call_safe)
      return nullptr;
    if (snapshot_matches(context.memory_access, it->second.source)) {
      publish_hot(it->second);
      aot_lookup_hits_.fetch_add(1u, std::memory_order_relaxed);
      return it->second.function_v2;
    }
    serial = it->second.serial;
  }

  std::unique_lock lock(mutex_);
  const auto it = entries_.find(entry);
  if (it != entries_.end() && it->second.serial == serial &&
      !snapshot_matches(context.memory_access, it->second.source)) {
    clear_hot(entry);
    entries_.erase(it);
    bump_dispatch_generation();
    stale_evictions_.fetch_add(1u, std::memory_order_relaxed);
  }
  return nullptr;
}

NativeCompiledEntry ExecutableCodeCache::lookup_callback(
    void* registry, ExecutionContext& context, GuestAddress target,
    CompiledLookupKind kind) {
  if (!registry) return nullptr;
  return static_cast<ExecutableCodeCache*>(registry)->lookup_v2(context,
                                                                target, kind);
}

void ExecutableCodeCache::bind(ExecutionContext& context) noexcept {
  context.compiled_registry = this;
  context.compiled_lookup = &ExecutableCodeCache::lookup_callback;
}

std::optional<ExecutionResult> ExecutableCodeCache::execute(
    GuestAddress entry, CpuState& state, MemoryPort& memory,
    RuntimeServices& runtime) {
  auto* function = resolve(memory, entry);
  if (!function) return std::nullopt;
  return function(state, memory, runtime);
}

std::optional<ExecutionResult> ExecutableCodeCache::execute_v2(
    GuestAddress entry, ExecutionContext& context) {
  auto* function = lookup_v2(context, entry);
  if (!function) return std::nullopt;
  return function(context);
}

bool ExecutableCodeCache::ranges_overlap(GuestAddress a,
                                         std::uint32_t a_size,
                                         GuestAddress b,
                                         std::uint32_t b_size) noexcept {
  if (!a_size || !b_size) return false;
  const auto a_begin = std::uint64_t{a};
  const auto b_begin = std::uint64_t{b};
  const auto a_end = std::min<std::uint64_t>(a_begin + a_size,
                                              std::uint64_t{1} << 32u);
  const auto b_end = std::min<std::uint64_t>(b_begin + b_size,
                                              std::uint64_t{1} << 32u);
  return a_begin < b_end && b_begin < a_end;
}

// The dispatch generation moves after the entries are gone, not before: a
// call site reads the generation before it looks up (aot::lookup_cached), so
// a lookup that still found an erased entry is stamped with an older
// generation and looked up again. Bumped first, a lookup racing the erase
// cached the erased entry under the new generation and kept calling it.
void ExecutableCodeCache::invalidate_guest_range(GuestAddress base,
                                                  std::uint32_t size) {
  if (!size) return;
  std::unique_lock lock(mutex_);
  std::erase_if(entries_, [&](const auto& pair) {
    const auto erase = ranges_overlap(pair.second.source.base,
                                      pair.second.source.size, base, size);
    if (erase) clear_hot(pair.first);
    return erase;
  });
  bump_dispatch_generation();
}

void ExecutableCodeCache::clear() {
  std::unique_lock lock(mutex_);
  entries_.clear();
  clear_hot_all();
  bump_dispatch_generation();
}

std::size_t ExecutableCodeCache::size() const {
  std::shared_lock lock(mutex_);
  return entries_.size();
}

}  // namespace xenon::cpu

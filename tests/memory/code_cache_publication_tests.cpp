// Publication of native translations in the executable code cache
// (runtime programme 3.5).
//
// Regressions:
//   1. Hot-slot tearing: lookup_v2() publishes into the lock-free hot table
//      while holding only the shared lock, so two lookups publishing
//      different entries into one slot interleaved their stores and could
//      leave {key A, function of B}. Two entries on one page share the page
//      stamp, so the stamp check passed and entry A ran entry B's code.
//   2. invalidate_guest_range()/clear() bumped the dispatch generation before
//      erasing: a call site could read the new generation, still find the
//      old entry, and keep calling invalidated code for good.
//   3. Re-registering an entry with a different native function did not bump
//      the dispatch generation: call sites kept calling the replaced code.
//   4. Concurrent resolve() of one target compiled it once per caller.
// Plus: a failed compilation leaves nothing behind and is retried.

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <stdexcept>
#include <thread>
#include <vector>

#include "xenon/cpu/aot_semantics.hpp"
#include "xenon/cpu/dispatch_generation.hpp"
#include "xenon/cpu/executable_code_cache.hpp"
#include "xenon/memory/address_space.hpp"

using namespace xenon::cpu;
using namespace xenon::memory;
using namespace std::chrono_literals;

namespace {

constexpr GuestAddress kCode = 0x00600000u;
// Same page, same hot slot: the hot index ignores the low two bits and keeps
// eight bits of (entry >> 2), so entries 1 KiB apart in one page collide.
constexpr GuestAddress kEntryA = kCode;
constexpr GuestAddress kEntryB = kCode + 0x400u;

ExecutionResult function_a(ExecutionContext&) { return {FlowReason::Fallthrough, kEntryA, 0u}; }
ExecutionResult function_b(ExecutionContext&) { return {FlowReason::Fallthrough, kEntryB, 0u}; }
ExecutionResult function_a2(ExecutionContext&) { return {FlowReason::Fallthrough, kEntryA, 1u}; }

ExecutionResult v1_a(CpuState&, MemoryPort&, RuntimeServices&) {
  return {FlowReason::Fallthrough, kEntryA, 0u};
}

void prepare(AddressSpace& memory) {
  assert(memory.initialize());
  assert(memory.commit_fixed(kCode, kBasePageSize, kReadWriteExecute));
  memory.write32_be(kEntryA, 0x60000000u);
  memory.write32_be(kEntryB, 0x60000000u);
}

// 1.
void test_colliding_hot_publications_never_mix_entries() {
  AddressSpace memory;
  prepare(memory);
  ExecutableCodeCache cache;
  assert(cache.register_current_v2(memory, kEntryA, kEntryA, 4u, function_a));
  assert(cache.register_current_v2(memory, kEntryB, kEntryB, 4u, function_b));

  std::atomic<bool> stop{false};
  std::atomic<std::uint64_t> wrong{0};
  std::atomic<std::uint64_t> lookups{0};
  std::vector<std::thread> threads;
  for (unsigned t = 0; t < 4u; ++t) {
    threads.emplace_back([&, t] {
      CpuState state{};
      NullRuntimeServices runtime;
      ExecutionContext context(state, memory, runtime);
      cache.bind(context);
      // Alternating entries keep evicting each other from the shared slot,
      // so most lookups take the slow path and publish concurrently.
      std::uint64_t local = 0;
      while (!stop.load(std::memory_order_relaxed)) {
        const bool a = ((local + t) & 1u) == 0u;
        const auto found =
            cache.lookup_v2(context, a ? kEntryA : kEntryB, CompiledLookupKind::Branch);
        if (found != (a ? &function_a : &function_b)) wrong.fetch_add(1u);
        ++local;
      }
      lookups.fetch_add(local);
    });
  }
  std::this_thread::sleep_for(800ms);
  stop = true;
  for (auto& thread : threads) thread.join();
  std::cout << "    " << lookups.load() << " lookups, " << wrong.load() << " wrong\n";
  assert(wrong.load() == 0u && "a lookup must return its own entry's native function");
  std::cout << "  [PASS] colliding hot publications never mix entries\n";
}

// 2.
void test_invalidated_entries_never_stay_cached_at_a_call_site() {
  AddressSpace memory;
  prepare(memory);
  ExecutableCodeCache cache;
  std::uint64_t stale = 0;
  constexpr int kRounds = 1500;
  for (int round = 0; round < kRounds; ++round) {
    assert(cache.register_current_v2(memory, kEntryA, kEntryA, 4u, function_a));
    std::atomic<bool> go{false};
    std::atomic<bool> stop{false};
    aot::IndirectSite site{};
    std::thread reader([&] {
      CpuState state{};
      NullRuntimeServices runtime;
      ExecutionContext context(state, memory, runtime);
      cache.bind(context);
      context.dispatch_generation = &dispatch_generation();
      go = true;
      while (!stop.load(std::memory_order_relaxed))
        static_cast<void>(aot::lookup_cached(site, context, kEntryA, CompiledLookupKind::Branch));
    });
    while (!go.load()) std::this_thread::yield();
    if ((round & 1) == 0)
      cache.invalidate_guest_range(kEntryA, 4u);
    else
      cache.clear();
    stop = true;
    reader.join();
    // After the invalidation returned, no call site may still hand out the
    // erased entry.
    CpuState state{};
    NullRuntimeServices runtime;
    ExecutionContext context(state, memory, runtime);
    cache.bind(context);
    context.dispatch_generation = &dispatch_generation();
    if (aot::lookup_cached(site, context, kEntryA, CompiledLookupKind::Branch) != nullptr) ++stale;
  }
  std::cout << "    " << stale << " of " << kRounds << " call sites kept an invalidated entry\n";
  assert(stale == 0u);
  std::cout << "  [PASS] invalidated entries never stay cached at a call site\n";
}

// 3.
void test_replacing_an_entry_invalidates_call_sites() {
  AddressSpace memory;
  prepare(memory);
  ExecutableCodeCache cache;
  assert(cache.register_current_v2(memory, kEntryA, kEntryA, 4u, function_a));
  CpuState state{};
  NullRuntimeServices runtime;
  ExecutionContext context(state, memory, runtime);
  cache.bind(context);
  context.dispatch_generation = &dispatch_generation();
  aot::IndirectSite site{};
  assert(aot::lookup_cached(site, context, kEntryA, CompiledLookupKind::Branch) == &function_a);
  assert(cache.register_current_v2(memory, kEntryA, kEntryA, 4u, function_a2));
  assert(aot::lookup_cached(site, context, kEntryA, CompiledLookupKind::Branch) == &function_a2 &&
         "a call site must not keep calling the replaced translation");
  // Re-registering the same function changes nothing a site could see.
  const auto generation = dispatch_generation().load();
  assert(cache.register_current_v2(memory, kEntryA, kEntryA, 4u, function_a2));
  assert(dispatch_generation().load() == generation);
  std::cout << "  [PASS] replacing an entry invalidates call sites\n";
}

// 5. Self-modifying code: after the guest's store + icbi, a call site that
// cached the old translation must not call it again.
void test_icbi_invalidates_call_sites() {
  AddressSpace memory;
  prepare(memory);
  ExecutableCodeCache cache;
  assert(cache.register_current_v2(memory, kEntryA, kEntryA, 4u, function_a));
  CpuState state{};
  NullRuntimeServices runtime;
  ExecutionContext context(state, memory, runtime);
  cache.bind(context);
  context.dispatch_generation = &dispatch_generation();
  aot::IndirectSite site{};
  assert(aot::lookup_cached(site, context, kEntryA, CompiledLookupKind::Branch) == &function_a);
  memory.write32_be(kEntryA, 0x60000123u);  // new code
  memory.instruction_cache_invalidate(kEntryA);
  assert(aot::lookup_cached(site, context, kEntryA, CompiledLookupKind::Branch) == nullptr &&
         "after icbi the stale translation is not called");
  std::cout << "  [PASS] icbi invalidates call sites\n";
}

// 4. and the failure path.
void test_concurrent_resolves_compile_once_and_failures_do_not_poison() {
  AddressSpace memory;
  prepare(memory);
  std::atomic<unsigned> compiles{0};
  std::atomic<bool> fail{false};
  ExecutableCodeCache cache([&](GuestAddress target, MemoryPort& port)
                                -> std::optional<CompiledTranslation> {
    compiles.fetch_add(1u);
    std::this_thread::sleep_for(50ms);  // long enough for every caller to arrive
    if (fail.load()) return std::nullopt;
    auto source = ExecutableCodeCache::capture_source(port, target, 4u);
    if (!source) return std::nullopt;
    return CompiledTranslation{target, v1_a, *source};
  });

  constexpr unsigned kCallers = 8u;
  std::vector<std::thread> callers;
  std::atomic<unsigned> resolved{0};
  for (unsigned i = 0; i < kCallers; ++i) {
    callers.emplace_back([&] {
      if (cache.resolve(memory, kEntryA) == v1_a) resolved.fetch_add(1u);
    });
  }
  for (auto& caller : callers) caller.join();
  assert(resolved.load() == kCallers);
  std::cout << "    " << compiles.load() << " compilation(s) for " << kCallers << " callers\n";
  assert(compiles.load() == 1u && "concurrent requests for one target compile it once");

  // A failing compilation leaves no entry and no in-flight marker behind:
  // the next request compiles again and succeeds.
  ExecutableCodeCache retry([&](GuestAddress target, MemoryPort& port)
                                -> std::optional<CompiledTranslation> {
    compiles.fetch_add(1u);
    if (fail.load()) return std::nullopt;
    auto source = ExecutableCodeCache::capture_source(port, target, 4u);
    if (!source) return std::nullopt;
    return CompiledTranslation{target, v1_a, *source};
  });
  compiles = 0;
  fail = true;
  assert(retry.resolve(memory, kEntryA) == nullptr);
  assert(retry.size() == 0u);
  fail = false;
  assert(retry.resolve(memory, kEntryA) == v1_a);
  assert(compiles.load() == 2u);

  // A compiler that throws does not leave the target marked in flight.
  ExecutableCodeCache throwing([&](GuestAddress, MemoryPort&) -> std::optional<CompiledTranslation> {
    if (compiles.fetch_add(1u) == 2u) throw std::runtime_error("compiler failure");
    return std::nullopt;
  });
  bool threw = false;
  try {
    static_cast<void>(throwing.resolve(memory, kEntryA));
  } catch (const std::runtime_error&) {
    threw = true;
  }
  assert(threw);
  assert(throwing.resolve(memory, kEntryA) == nullptr && "not stuck waiting on a dead compile");
  std::cout << "  [PASS] concurrent resolves compile once; failures do not poison the cache\n";
}

}  // namespace

// With an argument, runs only that case (each is its own ctest entry).
int main(int argc, char** argv) {
  const std::string only = argc > 1 ? argv[1] : "";
  const auto run = [&](const char* name, void (*test)()) {
    if (only.empty() || only == name) test();
  };
  std::cout << std::unitbuf << "Testing executable code cache publication...\n";
  run("replace", test_replacing_an_entry_invalidates_call_sites);
  run("compile", test_concurrent_resolves_compile_once_and_failures_do_not_poison);
  run("invalidate", test_invalidated_entries_never_stay_cached_at_a_call_site);
  run("hot", test_colliding_hot_publications_never_mix_entries);
  run("icbi", test_icbi_invalidates_call_sites);
  std::cout << "All code cache publication tests passed!\n";
  return 0;
}

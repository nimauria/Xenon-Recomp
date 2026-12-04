// lwarx/stwcx. reservations across threads (runtime programme 3.4).
//
// Pins down the reservation contract Xenon implements in both guest memory
// access modes, through the paths guest code really takes:
//   * the dynamic-fallback interpreter executing real lwarx/addi/stwcx./bne-
//     loops, and
//   * MemoryAccessContext::reserve32/store_conditional32, the exact calls the
//     native backend emits for Op::ReserveLoad/Op::StoreConditional
//     (instruction_emission.cpp),
// contending on one word from several host threads at once: no increment may
// be lost, so the two paths implement one reservation protocol.
//
// Invalidation, cross-thread:
//   * strict access: any store to the 128-byte reservation granule by another
//     thread - a plain store, a store of the same value, a store to another
//     word of the granule, a device (GPU/DMA) write through write_physical -
//     defeats the reservation; a store outside the granule does not.
//   * native access (xenia/rexglue/XenonRecomp model): the conditional store is
//     a compare-and-swap against the reserved value, so any store that changes
//     the word - CPU or device - defeats it; a store leaving the value in place
//     does not (documented ABA limitation of the native model).

#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <thread>
#include <vector>

#include "xenon/cpu/dynamic_fallback.hpp"
#include "xenon/memory/address_space.hpp"

using namespace xenon::cpu;
using namespace xenon::memory;

namespace {

constexpr GuestAddress kCode = 0x00640000u;
constexpr GuestAddress kData = kCode + kBasePageSize;
constexpr GuestAddress kReturn = 0x0064F000u;

std::uint32_t xo31(unsigned xo, unsigned rt, unsigned ra, unsigned rb, bool rc = false) {
  return (31u << 26) | (rt << 21) | (ra << 16) | (rb << 11) | (xo << 1) | (rc ? 1u : 0u);
}
std::uint32_t d_form(unsigned opcode, unsigned rt, unsigned ra, std::int16_t simm) {
  return (opcode << 26) | (rt << 21) | (ra << 16) | static_cast<std::uint16_t>(simm);
}

void prepare(AddressSpace& memory, bool native) {
  assert(memory.initialize());
  memory.set_native_access(native);
  assert(memory.commit_fixed(kCode, kBasePageSize, kReadWriteExecute));
  assert(memory.commit_fixed(kData, kBasePageSize, kReadWrite));
  // r5 times: lwarx r3,0,r4 / addi r3,r3,1 / stwcx. r3,0,r4 / bne- retry /
  // addic. r5,r5,-1 / bne loop ; blr
  const std::array<std::uint32_t, 7> loop{
      xo31(20, 3, 0, 4),        d_form(14, 3, 3, 1), xo31(150, 3, 0, 4, true),
      0x4082FFF4u,              d_form(13, 5, 5, -1), 0x4082FFECu,
      0x4E800020u};
  GuestAddress at = kCode;
  for (const auto word : loop) {
    memory.write32_be(at, word);
    at += 4u;
  }
}

void interpreter_increments(AddressSpace& memory, std::uint32_t count) {
  NullRuntimeServices runtime;
  CpuState state{};
  DynamicFallbackExecutor fallback{};
  ExecutionContext context(state, memory, runtime);
  fallback.bind(context);
  state.lr = kReturn;
  state.gpr[4] = kData;
  state.gpr[5] = count;
  GuestAddress pc = kCode;
  for (;;) {
    const auto result = context.try_dynamic_fallback(pc, CompiledLookupKind::Call);
    assert(result.handled && !result.result.terminal());
    if (result.result.reason == FlowReason::Return) break;
    pc = result.result.next_address;  // an instruction-limit yield
  }
  assert(state.gpr[5] == 0u);
}

void compiled_path_increments(AddressSpace& memory, std::uint32_t count) {
  auto access = memory.access_context();
  for (std::uint32_t i = 0; i < count; ++i) {
    for (;;) {
      std::uint32_t value = 0u;
      const auto token = access.reserve32(kData, value);
      if (token && access.store_conditional32(kData, token, value + 1u)) break;
    }
  }
}

void test_interpreter_and_compiled_path_share_one_reservation_protocol(bool native) {
  AddressSpace memory;
  prepare(memory, native);
  memory.write32_be(kData, 0u);
  constexpr std::uint32_t kPerThread = 1500u;
  std::vector<std::thread> threads;
  for (int i = 0; i < 3; ++i) {
    threads.emplace_back([&] { interpreter_increments(memory, kPerThread); });
    threads.emplace_back([&] { compiled_path_increments(memory, kPerThread); });
  }
  for (auto& thread : threads) thread.join();
  assert(memory.read32_be(kData) == 6u * kPerThread && "no increment is lost");
  std::cout << "  [PASS] interpreter and compiled path contend correctly ("
            << (native ? "native" : "strict") << ")\n";
}

// One reservation held by this thread, a store from another thread, then the
// conditional store: does it succeed?
template <class Interfere>
bool reservation_survives(AddressSpace& memory, Interfere interfere) {
  auto access = memory.access_context();
  std::uint32_t value = 0u;
  const auto token = access.reserve32(kData, value);
  std::thread other([&] { interfere(memory); });
  other.join();
  return token != 0u && access.store_conditional32(kData, token, value + 1u);
}

void test_cross_thread_invalidation(bool native) {
  AddressSpace memory;
  prepare(memory, native);
  memory.write32_be(kData, 10u);
  const auto physical = memory.get_physical_address(kData);
  assert(physical != 0xFFFFFFFFu);

  // A plain store that changes the reserved word defeats it in both modes.
  assert(!reservation_survives(memory, [](AddressSpace& m) {
    auto b = m.access_context();
    b.write32_be(kData, 500u);
  }));
  // So does a device write (GPU resolve / DMA) through write_physical.
  assert(!reservation_survives(memory, [physical](AddressSpace& m) {
    const std::array<std::byte, 4> bytes{std::byte{0}, std::byte{0}, std::byte{0x12},
                                         std::byte{0x34}};
    assert(m.write_physical(physical, bytes));
  }));
  // Nothing touching the granule: the conditional store succeeds.
  assert(reservation_survives(memory, [](AddressSpace& m) {
    auto b = m.access_context();
    b.write32_be(kData + 0x100u, 1u);  // another granule
  }));

  const auto before = memory.read32_be(kData);
  const bool same_value_survives = reservation_survives(memory, [](AddressSpace& m) {
    auto b = m.access_context();
    b.write32_be(kData, b.read32_be(kData));  // same value
  });
  const bool neighbour_survives = reservation_survives(memory, [](AddressSpace& m) {
    auto b = m.access_context();
    b.write32_be(kData + 0x40u, 7u);  // same 128-byte granule, other word
  });
  if (native) {
    // Compare-and-swap model: only a change of the reserved word is seen.
    assert(same_value_survives && neighbour_survives);
  } else {
    // Exact Xenon semantics: any store to the granule clears the reservation.
    assert(!same_value_survives && !neighbour_survives);
  }
  static_cast<void>(before);
  std::cout << "  [PASS] cross-thread invalidation (" << (native ? "native" : "strict") << ")\n";
}

// A new lwarx replaces the thread's reservation, as on hardware: both guest
// paths cancel the token held in CpuState before reserving again
// (Op::ReserveLoad and the interpreter's lwarx), so a stwcx. for the older
// address fails. A token lives only in its own thread's CpuState; in native
// mode the memory system also refuses one presented by another thread.
void test_a_new_reservation_replaces_the_old_one(bool native) {
  AddressSpace memory;
  prepare(memory, native);
  memory.write32_be(kData, 5u);
  auto access = memory.access_context();
  std::uint32_t value = 0u;
  const auto older = access.reserve32(kData, value);
  access.cancel_reservation(older);  // what lwarx does with the held token
  const auto newer = access.reserve32(kData + 0x200u, value);
  assert(!access.store_conditional32(kData, older, 98u) && "the older reservation is gone");
  // That failed stwcx. also cleared the thread's (newer) reservation, as
  // stwcx. does whether or not it stores; the guest path clears CpuState's
  // copy too. A fresh reservation then stores.
  access.cancel_reservation(newer);
  const auto fresh = access.reserve32(kData + 0x200u, value);
  assert(access.store_conditional32(kData + 0x200u, fresh, value + 1u));
  assert(memory.read32_be(kData) == 5u);
  if (native) {
    const auto token = access.reserve32(kData, value);
    bool stolen = true;
    std::thread([&] {
      auto other = memory.access_context();
      stolen = other.store_conditional32(kData, token, 99u);
    }).join();
    assert(!stolen && "a native reservation belongs to the thread that made it");
    access.cancel_reservation(token);
    assert(memory.read32_be(kData) == 5u);
  }
  std::cout << "  [PASS] a new reservation replaces the old one ("
            << (native ? "native" : "strict") << ")\n";
}

}  // namespace

int main() {
  std::cout << std::unitbuf;  // progress survives a failed assert
  std::cout << "Testing lwarx/stwcx. reservations across threads...\n";
  for (const bool native : {true, false}) {
    test_interpreter_and_compiled_path_share_one_reservation_protocol(native);
    test_cross_thread_invalidation(native);
    test_a_new_reservation_replaces_the_old_one(native);
  }
  std::cout << "All reservation contention tests passed!\n";
  return 0;
}

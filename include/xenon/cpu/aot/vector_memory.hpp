#pragma once

// The out-of-line vector entry point, VMX load/store helpers and the string
// instructions.

#include <cstddef>
#include <cstdint>
#include <span>

#include "xenon/cpu/runtime.hpp"
#include "xenon/cpu/vector_semantic.hpp"

namespace xenon::cpu::aot {

// Vector semantic entry point used by statically-generated code. The argument
// is an internal semantic enum chosen by the compiler, not a guest opcode. It
// therefore cannot decode or dispatch arbitrary PPC at runtime.
Vector128 execute_vector(VectorSemantic semantic, std::uint32_t guest_word,
                         CpuState& state, const Vector128& a,
                         const Vector128& b = {}, const Vector128& c = {},
                         const Vector128& d = {});

// VMX memory/permute helpers shared by the AOT backend and tests.
Vector128 vector_load_shift_left(std::uint64_t ea) noexcept;
Vector128 vector_load_shift_right(std::uint64_t ea) noexcept;
Vector128 vector_load_element(const Vector128& old, MemoryAccessContext& memory,
                              GuestAddress ea, unsigned width);
void vector_store_element(const Vector128& value, MemoryAccessContext& memory,
                          GuestAddress ea, unsigned width);

// lvlx/lvrx/stvlx/stvrx (and the 128 forms): the part of the aligned 16-byte
// block holding ea from ea up (left) or below ea (right), against the first
// or last bytes of the register. Inline over MemoryAccessContext's
// quadword-part accessors: AC6's audio mixer stores its unaligned output
// with stvlx/stvrx pairs, and the general byte-range path cost it 8% of its
// thread.
inline Vector128 vector_load_left(const Vector128& old, MemoryAccessContext& memory,
                                  GuestAddress ea) {
  (void)old;
  return memory.read_vector_left(ea);
}
inline Vector128 vector_load_right(const Vector128& old, MemoryAccessContext& memory,
                                   GuestAddress ea) {
  (void)old;
  return memory.read_vector_right(ea);
}
inline void vector_store_left(const Vector128& value, MemoryAccessContext& memory,
                              GuestAddress ea) {
  const auto n = static_cast<unsigned>(ea & 15u);
  memory.write_quadword_part(ea, std::as_bytes(std::span(value.bytes)).first(16u - n));
}
inline void vector_store_right(const Vector128& value, MemoryAccessContext& memory,
                               GuestAddress ea) {
  const auto n = static_cast<unsigned>(ea & 15u);
  if (n)
    memory.write_quadword_part(GuestAddress(ea & ~15u),
                               std::as_bytes(std::span(value.bytes)).subspan(16u - n, n));
}

void string_load(CpuState& state, MemoryAccessContext& memory, GuestAddress ea,
                 std::uint32_t count, unsigned first_reg);
void string_store(CpuState& state, MemoryAccessContext& memory, GuestAddress ea,
                  std::uint32_t count, unsigned first_reg);

}  // namespace xenon::cpu::aot

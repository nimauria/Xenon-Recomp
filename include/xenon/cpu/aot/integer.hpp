#pragma once

// Integer semantics: carry/overflow, multiply-high, divide, shifts, CR
// compare results and traps.

#include <cstdint>
#include <limits>
#include <string_view>
#include <type_traits>

#include "xenon/cpu/runtime.hpp"

namespace xenon::cpu::aot {

template <typename T>
[[nodiscard]] constexpr T add_wrap(T a, T b) noexcept {
  using U = std::make_unsigned_t<T>;
  return static_cast<T>(static_cast<U>(a) + static_cast<U>(b));
}

[[nodiscard]] inline std::uint64_t add_carry(std::uint64_t a, std::uint64_t b,
                                             bool carry) noexcept {
  return a + b + static_cast<std::uint64_t>(carry);
}
// The add/subtract family's XER.CA and XER.OV follow 32-bit mode, as on the
// console: CA is the carry out of the low word and OV the signed overflow of
// the low word (xenia's AddDidCarry/SubDidCarry truncate to INT32, XenonRecomp
// compares u32). The register still receives the full 64-bit sum.
[[nodiscard]] inline bool carry_out(std::uint64_t a, std::uint64_t b,
                                    bool carry) noexcept {
  const std::uint64_t sum = std::uint64_t{static_cast<std::uint32_t>(a)} +
                            static_cast<std::uint32_t>(b) + static_cast<std::uint64_t>(carry);
  return (sum >> 32) != 0;
}

[[nodiscard]] inline bool signed_add_overflow(std::uint64_t a, std::uint64_t b,
                                              bool carry = false) noexcept {
  const auto r = static_cast<std::uint32_t>(add_carry(a, b, carry));
  const auto a32 = static_cast<std::uint32_t>(a);
  const auto b32 = static_cast<std::uint32_t>(b);
  return ((a32 ^ r) & (b32 ^ r) & 0x80000000u) != 0;
}

[[nodiscard]] inline std::uint64_t mul_hi_unsigned(std::uint64_t a,
                                                   std::uint64_t b) noexcept {
  const std::uint64_t a0 = static_cast<std::uint32_t>(a), a1 = a >> 32;
  const std::uint64_t b0 = static_cast<std::uint32_t>(b), b1 = b >> 32;
  const std::uint64_t p00 = a0*b0;
  const std::uint64_t p01 = a0*b1;
  const std::uint64_t p10 = a1*b0;
  const std::uint64_t p11 = a1*b1;
  const std::uint64_t middle = (p00>>32) + static_cast<std::uint32_t>(p01) +
                               static_cast<std::uint32_t>(p10);
  return p11 + (p01>>32) + (p10>>32) + (middle>>32);
}

[[nodiscard]] inline std::uint64_t mul_hi_signed(std::int64_t a,
                                                 std::int64_t b) noexcept {
  const auto ua = static_cast<std::uint64_t>(a);
  const auto ub = static_cast<std::uint64_t>(b);
  std::uint64_t hi = mul_hi_unsigned(ua, ub);
  if (a < 0) hi -= ub;
  if (b < 0) hi -= ua;
  return hi;
}

[[nodiscard]] inline std::uint64_t div_signed(std::uint64_t a, std::uint64_t b,
                                              unsigned width) noexcept {
  if (width == 32) {
    const auto x = static_cast<std::int32_t>(a);
    const auto y = static_cast<std::int32_t>(b);
    if (y == 0 || (x == std::numeric_limits<std::int32_t>::min() && y == -1)) return 0;
    return static_cast<std::uint32_t>(x / y);
  }
  const auto x = static_cast<std::int64_t>(a);
  const auto y = static_cast<std::int64_t>(b);
  if (y == 0 || (x == std::numeric_limits<std::int64_t>::min() && y == -1)) return 0;
  return static_cast<std::uint64_t>(x / y);
}

[[nodiscard]] inline std::uint64_t div_unsigned(std::uint64_t a, std::uint64_t b,
                                                unsigned width) noexcept {
  if (width == 32) {
    const auto x = static_cast<std::uint32_t>(a), y = static_cast<std::uint32_t>(b);
    return y ? static_cast<std::uint32_t>(x / y) : 0;
  }
  return b ? a / b : 0;
}

[[nodiscard]] inline bool div_overflow(std::uint64_t a, std::uint64_t b,
                                       unsigned width, bool uns) noexcept {
  if (uns) return width == 32 ? static_cast<std::uint32_t>(b)==0 : b==0;
  if (width == 32) {
    const auto x=static_cast<std::int32_t>(a), y=static_cast<std::int32_t>(b);
    return y==0 || (x==std::numeric_limits<std::int32_t>::min() && y==-1);
  }
  const auto x=static_cast<std::int64_t>(a), y=static_cast<std::int64_t>(b);
  return y==0 || (x==std::numeric_limits<std::int64_t>::min() && y==-1);
}

[[nodiscard]] inline std::uint64_t ppc_shift(std::string_view mnemonic,
                                             std::uint64_t value,
                                             std::uint64_t shift) noexcept {
  if (mnemonic == "slwx") {
    const unsigned sh = unsigned(shift & 0x3Fu);
    return sh >= 32 ? 0 : std::uint64_t(std::uint32_t(value) << sh);
  }
  if (mnemonic == "srwx") {
    const unsigned sh = unsigned(shift & 0x3Fu);
    return sh >= 32 ? 0 : std::uint64_t(std::uint32_t(value) >> sh);
  }
  if (mnemonic == "srawx" || mnemonic == "srawix") {
    const unsigned sh = unsigned(shift & 0x3Fu);
    const auto v = static_cast<std::int32_t>(value);
    const auto r = sh >= 32 ? (v < 0 ? -1 : 0) : (v >> sh);
    return static_cast<std::uint64_t>(static_cast<std::int64_t>(r));
  }
  if (mnemonic == "sldx") {
    const unsigned sh = unsigned(shift & 0x7Fu);
    return sh >= 64 ? 0 : value << sh;
  }
  if (mnemonic == "srdx") {
    const unsigned sh = unsigned(shift & 0x7Fu);
    return sh >= 64 ? 0 : value >> sh;
  }
  if (mnemonic == "sradx" || mnemonic == "sradix") {
    const unsigned sh = unsigned(shift & 0x7Fu);
    const auto v = static_cast<std::int64_t>(value);
    return static_cast<std::uint64_t>(sh >= 64 ? (v < 0 ? -1 : 0) : (v >> sh));
  }
  return value;
}

[[nodiscard]] inline bool ppc_shift_carry(std::string_view mnemonic,
                                          std::uint64_t value,
                                          std::uint64_t shift) noexcept {
  if (mnemonic == "srawx" || mnemonic == "srawix") {
    const unsigned sh = unsigned(shift & 0x3Fu);
    const auto v = static_cast<std::int32_t>(value);
    if (v >= 0 || sh == 0) return false;
    if (sh >= 32) return true;
    const std::uint32_t mask=(std::uint32_t{1}<<sh)-1u;
    return (static_cast<std::uint32_t>(v)&mask)!=0;
  }
  if (mnemonic == "sradx" || mnemonic == "sradix") {
    const unsigned sh = unsigned(shift & 0x7Fu);
    const auto v = static_cast<std::int64_t>(value);
    if (v >= 0 || sh == 0) return false;
    if (sh >= 64) return true;
    const std::uint64_t mask=(std::uint64_t{1}<<sh)-1u;
    return (static_cast<std::uint64_t>(v)&mask)!=0;
  }
  return false;
}

inline void write_cr_compare(CpuState& state, unsigned field, std::int64_t a,
                             std::int64_t b, bool is_signed) noexcept {
  std::uint8_t nibble{};
  if (is_signed) nibble = a < b ? 0x8u : (a > b ? 0x4u : 0x2u);
  else {
    const auto ua=static_cast<std::uint64_t>(a), ub=static_cast<std::uint64_t>(b);
    nibble=ua<ub?0x8u:(ua>ub?0x4u:0x2u);
  }
  if(state.xer_so()) nibble|=1u;
  state.set_cr_field(field,nibble);
}

inline void update_cr6_from_vector_compare(CpuState& state, const Vector128& v) noexcept {
  bool all_true=true, all_false=true;
  for(auto b:v.bytes){ all_true &= b==0xFFu; all_false &= b==0; }
  std::uint8_t cr6=0;
  if(all_true) cr6|=0x8u;
  if(all_false) cr6|=0x2u;
  state.set_cr_field(6,cr6);
}

inline bool trap_condition(std::uint32_t to, std::uint64_t a, std::uint64_t b,
                           bool word) noexcept {
  if(word){ a=static_cast<std::uint32_t>(a); b=static_cast<std::uint32_t>(b); }
  const auto sa=word?static_cast<std::int64_t>(static_cast<std::int32_t>(a)):static_cast<std::int64_t>(a);
  const auto sb=word?static_cast<std::int64_t>(static_cast<std::int32_t>(b)):static_cast<std::int64_t>(b);
  if((to&0x10u)&&sa<sb) return true;
  if((to&0x08u)&&sa>sb) return true;
  if((to&0x04u)&&a==b) return true;
  if((to&0x02u)&&a<b) return true;
  if((to&0x01u)&&a>b) return true;
  return false;
}

[[nodiscard]] inline std::uint64_t mul_hi_signed_width(std::uint64_t a, std::uint64_t b,
                                                        unsigned width) noexcept {
  if (width == 32) {
    const std::int64_t p = std::int64_t(static_cast<std::int32_t>(a)) *
                           std::int64_t(static_cast<std::int32_t>(b));
    return static_cast<std::uint32_t>(static_cast<std::uint64_t>(p) >> 32);
  }
  return mul_hi_signed(static_cast<std::int64_t>(a), static_cast<std::int64_t>(b));
}
[[nodiscard]] inline std::uint64_t mul_hi_unsigned_width(std::uint64_t a, std::uint64_t b,
                                                          unsigned width) noexcept {
  if (width == 32) {
    return static_cast<std::uint32_t>((std::uint64_t(static_cast<std::uint32_t>(a)) *
                                       std::uint64_t(static_cast<std::uint32_t>(b))) >> 32);
  }
  return mul_hi_unsigned(a,b);
}
[[nodiscard]] inline bool mul_overflow_signed(std::uint64_t a, std::uint64_t b,
                                               unsigned width) noexcept {
  if (width == 32) {
    const std::int64_t p = std::int64_t(static_cast<std::int32_t>(a)) *
                           std::int64_t(static_cast<std::int32_t>(b));
    return p > std::numeric_limits<std::int32_t>::max() || p < std::numeric_limits<std::int32_t>::min();
  }
  const auto x=static_cast<std::int64_t>(a), y=static_cast<std::int64_t>(b);
  if (x == 0 || y == 0) return false;
  if (x == -1) return y == std::numeric_limits<std::int64_t>::min();
  if (y == -1) return x == std::numeric_limits<std::int64_t>::min();
  if (x > 0) {
    if (y > 0) return x > std::numeric_limits<std::int64_t>::max()/y;
    return y < std::numeric_limits<std::int64_t>::min()/x;
  }
  if (y > 0) return x < std::numeric_limits<std::int64_t>::min()/y;
  return x != 0 && y < std::numeric_limits<std::int64_t>::max()/x;
}

}  // namespace xenon::cpu::aot

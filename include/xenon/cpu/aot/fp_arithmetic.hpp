#pragma once

// Scalar floating-point operations and the raw-bit operations on FPR values.

#include <bit>
#include <cfenv>
#include <cmath>
#include <cstdint>

#if defined(__AVX2__) || defined(__FMA__)
#include <immintrin.h>
#endif

#include "xenon/cpu/aot/fp_environment.hpp"

namespace xenon::cpu::aot {

[[nodiscard]] inline double fp_abs_bits(double v) noexcept {
  return std::bit_cast<double>(std::bit_cast<std::uint64_t>(v) & 0x7FFFFFFFFFFFFFFFull);
}
[[nodiscard]] inline double fp_neg_bits(double v) noexcept {
  return std::bit_cast<double>(std::bit_cast<std::uint64_t>(v) ^ 0x8000000000000000ull);
}
[[nodiscard]] inline double fp_select(double condition, double nonnegative,
                                      double negative_or_nan) noexcept {
  const auto bits=std::bit_cast<std::uint64_t>(condition);
  const auto mag=bits & 0x7FFFFFFFFFFFFFFFull;
  const bool nan=((mag & 0x7FF0000000000000ull)==0x7FF0000000000000ull) &&
                 ((mag & 0x000FFFFFFFFFFFFFull)!=0);
  if(nan) return negative_or_nan;
  if(mag==0) return nonnegative; // both +0 and -0 compare equal to zero.
  return (bits>>63)==0 ? nonnegative : negative_or_nan;
}

enum class FpOpKind : std::uint8_t { AddSub, Mul, Div, Sqrt, Fma, Rsqrt };

// Cold path: an operation returned a NaN. Records VXSNAN when an operand was
// signalling, nothing when a quiet NaN was merely propagated, and the
// operation's own VX* bit when the NaN was created from non-NaN operands.
inline void fp_note_nan_result(CpuState& state, FpOpKind kind, double a, double b = 0.0,
                               double c = 0.0) noexcept {
  if (fp_legacy_status) return;
  const bool has_c = kind == FpOpKind::Fma;
  if (is_signaling_nan(a) || is_signaling_nan(b) || (has_c && is_signaling_nan(c))) {
    state.raise_fp_invalid(fpscr_bits::VXSNAN);
    return;
  }
  if (std::isnan(a) || std::isnan(b) || (has_c && std::isnan(c))) return;
  std::uint32_t detail = fpscr_bits::VXSOFT;
  switch (kind) {
    case FpOpKind::AddSub: detail = fpscr_bits::VXISI; break;
    case FpOpKind::Mul: detail = fpscr_bits::VXIMZ; break;
    case FpOpKind::Div:
      if (a == 0.0 && b == 0.0) detail = fpscr_bits::VXZDZ;
      else if (std::isinf(a) && std::isinf(b)) detail = fpscr_bits::VXIDI;
      break;
    case FpOpKind::Sqrt:
    case FpOpKind::Rsqrt:
      detail = a < 0.0 ? fpscr_bits::VXSQRT : fpscr_bits::VXSOFT;
      break;
    case FpOpKind::Fma:
      detail = ((a == 0.0 && std::isinf(b)) || (b == 0.0 && std::isinf(a)))
                   ? fpscr_bits::VXIMZ : fpscr_bits::VXISI;
      break;
  }
  state.raise_fp_invalid(detail);
}

// Tier A result guard: a NaN is the only way an arithmetic helper creates or
// forwards invalid-operation status.
#define XENON_FP_GUARD(STATE, KIND, R, ...)                                   \
  do { if (R != R) [[unlikely]] fp_note_nan_result(STATE, KIND, __VA_ARGS__); } while (0)

[[nodiscard]] inline double fp_add(CpuState& state, double a, double b) noexcept {
  if (fp_native(state)) {
    const double r = a + b;
    XENON_FP_GUARD(state, FpOpKind::AddSub, r, a, b);
    return r;
  }
  state.fp_sync();
  begin_fp_operation(state);
  if (is_signaling_nan(a) || is_signaling_nan(b)) last_fp_invalid_detail |= fpscr_bits::VXSNAN;
  volatile double r = fp_operand(a) + fp_operand(b);
  finish_fp_operation();
  if ((last_fp_exceptions & FE_INVALID) && !last_fp_invalid_detail) last_fp_invalid_detail |= fpscr_bits::VXISI;
  fp_decide_suppress(state);
  return r;
}
[[nodiscard]] inline double fp_sub(CpuState& state, double a, double b) noexcept {
  if (fp_native(state)) {
    const double r = a - b;
    XENON_FP_GUARD(state, FpOpKind::AddSub, r, a, b);
    return r;
  }
  state.fp_sync();
  begin_fp_operation(state);
  if (is_signaling_nan(a) || is_signaling_nan(b)) last_fp_invalid_detail |= fpscr_bits::VXSNAN;
  volatile double r = fp_operand(a) - fp_operand(b);
  finish_fp_operation();
  if ((last_fp_exceptions & FE_INVALID) && !last_fp_invalid_detail) last_fp_invalid_detail |= fpscr_bits::VXISI;
  fp_decide_suppress(state);
  return r;
}
[[nodiscard]] inline double fp_mul(CpuState& state, double a, double b) noexcept {
  if (fp_native(state)) {
    const double r = a * b;
    XENON_FP_GUARD(state, FpOpKind::Mul, r, a, b);
    return r;
  }
  state.fp_sync();
  begin_fp_operation(state);
  if (is_signaling_nan(a) || is_signaling_nan(b)) last_fp_invalid_detail |= fpscr_bits::VXSNAN;
  volatile double r = fp_operand(a) * fp_operand(b);
  finish_fp_operation();
  if ((last_fp_exceptions & FE_INVALID) && !last_fp_invalid_detail) last_fp_invalid_detail |= fpscr_bits::VXIMZ;
  fp_decide_suppress(state);
  return r;
}
[[nodiscard]] inline double fp_div(CpuState& state, double a, double b) noexcept {
  if (fp_native(state)) {
    const double r = a / b;
    XENON_FP_GUARD(state, FpOpKind::Div, r, a, b);
    return r;
  }
  state.fp_sync();
  begin_fp_operation(state);
  if (is_signaling_nan(a) || is_signaling_nan(b)) last_fp_invalid_detail |= fpscr_bits::VXSNAN;
  volatile double r = fp_operand(a) / fp_operand(b);
  finish_fp_operation();
  if ((last_fp_exceptions & FE_INVALID) && !last_fp_invalid_detail) {
    if (a == 0.0 && b == 0.0) last_fp_invalid_detail |= fpscr_bits::VXZDZ;
    else if (std::isinf(a) && std::isinf(b)) last_fp_invalid_detail |= fpscr_bits::VXIDI;
    else last_fp_invalid_detail |= fpscr_bits::VXSOFT;
  }
  fp_decide_suppress(state);
  return r;
}
[[nodiscard]] inline double fp_sqrt(CpuState& state, double a) noexcept {
  if (fp_native(state)) {
    const double r = std::sqrt(a);
    XENON_FP_GUARD(state, FpOpKind::Sqrt, r, a);
    return r;
  }
  state.fp_sync();
  begin_fp_operation(state);
  if (is_signaling_nan(a)) last_fp_invalid_detail |= fpscr_bits::VXSNAN;
  volatile double r = std::sqrt(fp_operand(a));
  finish_fp_operation();
  if ((last_fp_exceptions & FE_INVALID) && !last_fp_invalid_detail) last_fp_invalid_detail |= fpscr_bits::VXSQRT;
  fp_decide_suppress(state);
  return r;
}
[[nodiscard]] inline double fp_fma(CpuState& state, double a, double b, double c) noexcept {
  if (fp_native(state)) {
#if defined(__AVX2__) || defined(__FMA__)
    // The FMA instruction itself: std::fma is a call into the C runtime here,
    // in AC6's audio mixer and every other title's float-heavy loops. One
    // rounding either way, so the result is the same.
    const double r = _mm_cvtsd_f64(_mm_fmadd_sd(_mm_set_sd(a), _mm_set_sd(b), _mm_set_sd(c)));
#else
    const double r = std::fma(a, b, c);
#endif
    XENON_FP_GUARD(state, FpOpKind::Fma, r, a, b, c);
    return r;
  }
  state.fp_sync();
  begin_fp_operation(state);
  if (is_signaling_nan(a) || is_signaling_nan(b) || is_signaling_nan(c)) last_fp_invalid_detail |= fpscr_bits::VXSNAN;
  volatile double r = std::fma(fp_operand(a), fp_operand(b), fp_operand(c));
  finish_fp_operation();
  if ((last_fp_exceptions & FE_INVALID) && !last_fp_invalid_detail) {
    if ((a == 0.0 && std::isinf(b)) || (b == 0.0 && std::isinf(a))) last_fp_invalid_detail |= fpscr_bits::VXIMZ;
    else last_fp_invalid_detail |= fpscr_bits::VXISI;
  }
  fp_decide_suppress(state);
  return r;
}
[[nodiscard]] inline double fp_reciprocal(CpuState& state, double a) noexcept {
  return fp_div(state, 1.0, a);
}
[[nodiscard]] inline double fp_rsqrt(CpuState& state, double a) noexcept {
  if (fp_native(state)) {
    const double r = 1.0 / std::sqrt(a);
    XENON_FP_GUARD(state, FpOpKind::Rsqrt, r, a);
    return r;
  }
  state.fp_sync();
  begin_fp_operation(state);
  if (is_signaling_nan(a)) last_fp_invalid_detail |= fpscr_bits::VXSNAN;
  volatile double root = std::sqrt(fp_operand(a));
  volatile double r = 1.0 / root;
  finish_fp_operation();
  if ((last_fp_exceptions & FE_INVALID) && !last_fp_invalid_detail) {
    last_fp_invalid_detail |= a < 0.0 ? fpscr_bits::VXSQRT : fpscr_bits::VXSOFT;
  }
  fp_decide_suppress(state);
  return r;
}
[[nodiscard]] inline double fp_round_single(CpuState& state, double a) noexcept {
  if (fp_native(state)) {
    // cvtsd2ss raises the host's OE/UE/PE flags exactly as frsp does.
    const double r = static_cast<double>(static_cast<float>(a));
    if (a != a) [[unlikely]] {
      if (!fp_legacy_status && is_signaling_nan(a)) state.raise_fp_invalid(fpscr_bits::VXSNAN);
    }
    return r;
  }
  // This helper is used both by frsp and as the final rounding step of the
  // single-precision arithmetic instructions. Preserve status captured by a
  // preceding arithmetic helper in the same guest instruction and merge the
  // exceptions raised by the narrowing conversion.
  const int pending_exceptions = last_fp_exceptions;
  const std::uint32_t pending_invalid = last_fp_invalid_detail;
  const bool pending_incremented = last_fp_result_incremented;

  state.fp_sync();
  begin_fp_operation(state);
  if (is_signaling_nan(a)) last_fp_invalid_detail |= fpscr_bits::VXSNAN;
  volatile float f = static_cast<float>(fp_operand(a));
  volatile double r = static_cast<double>(f);
  finish_fp_operation();

  if (std::isfinite(a) && static_cast<double>(r) != a) {
    last_fp_exceptions |= FE_INEXACT;
    last_fp_result_incremented = static_cast<double>(r) > a;
  }
  last_fp_exceptions |= pending_exceptions;
  last_fp_invalid_detail |= pending_invalid;
  last_fp_result_incremented = last_fp_result_incremented || pending_incremented;
  fp_decide_suppress(state);
  return r;
}
[[nodiscard]] inline double fp_from_i64(CpuState& state, std::uint64_t bits) noexcept {
  if (fp_native(state)) return static_cast<double>(static_cast<std::int64_t>(bits));
  state.fp_sync();
  begin_fp_operation(state);
  volatile double r = static_cast<double>(static_cast<std::int64_t>(fp_operand(bits)));
  finish_fp_operation();
  state.fp_suppress = 0;  // fcfid raises no invalid-operation or zero-divide exception
  return r;
}

// lfs/stfs conversions are pure integer operations: a single-precision value
// moving to or from memory raises no floating-point status on the guest, and
// must not leave host flags that would reach FPSCR. Widening is exact and keeps
// a NaN's payload and quiet bit; narrowing rounds to nearest-even like frsp's
// result (denormal and overflowing values included) without touching MXCSR.
[[nodiscard]] inline std::uint64_t fp_single_to_double_bits(std::uint32_t w) noexcept {
  const std::uint64_t sign = static_cast<std::uint64_t>(w >> 31) << 63;
  std::uint32_t exp = (w >> 23) & 0xFFu;
  std::uint64_t frac = w & 0x7FFFFFu;
  if (exp == 0xFFu) return sign | 0x7FF0000000000000ull | (frac << 29);
  if (exp == 0u) {
    if (frac == 0) return sign;
    // A single denormal is a normal double: shift the leading one up.
    const int lead = 31 - std::countl_zero(static_cast<std::uint32_t>(frac));
    const int shift = 23 - lead;
    frac = (frac << shift) & 0x7FFFFFu;
    return sign | (static_cast<std::uint64_t>(1023 - 126 - shift) << 52) | (frac << 29);
  }
  return sign | (static_cast<std::uint64_t>(exp + 896u) << 52) | (frac << 29);
}
[[nodiscard]] inline std::uint32_t fp_double_to_single_bits(std::uint64_t b) noexcept {
  const std::uint32_t sign = static_cast<std::uint32_t>(b >> 63) << 31;
  const std::int32_t exp = static_cast<std::int32_t>((b >> 52) & 0x7FFu);
  const std::uint64_t frac = b & 0x000FFFFFFFFFFFFFull;
  if (exp == 0x7FF) {
    if (frac == 0) return sign | 0x7F800000u;
    std::uint32_t payload = static_cast<std::uint32_t>(frac >> 29);
    if (payload == 0) payload = 0x400000u;  // never turn a NaN into infinity
    return sign | 0x7F800000u | payload;
  }
  if (exp == 0) return sign;  // zero, and double denormals far below single range
  const std::int32_t e = exp - 1023;
  if (e > 127) return sign | 0x7F800000u;
  if (e >= -126) {
    std::uint32_t m = static_cast<std::uint32_t>(frac >> 29);
    const std::uint64_t low = frac & 0x1FFFFFFFull;
    if (low > 0x10000000ull || (low == 0x10000000ull && (m & 1u))) ++m;
    // A carry out of the mantissa bumps the exponent (and may reach infinity).
    return sign | (static_cast<std::uint32_t>(e + 127) << 23) + m;
  }
  if (e >= -150) {
    const std::uint64_t M = (1ull << 52) | frac;
    const unsigned shift = static_cast<unsigned>(29 + (-126 - e));
    std::uint32_t m = static_cast<std::uint32_t>(M >> shift);
    const std::uint64_t rem = M & ((1ull << shift) - 1u);
    const std::uint64_t half = 1ull << (shift - 1u);
    if (rem > half || (rem == half && (m & 1u))) ++m;
    return sign | m;
  }
  return sign;
}
[[nodiscard]] inline double fp_promote_f32(float f) noexcept {
  return std::bit_cast<double>(fp_single_to_double_bits(std::bit_cast<std::uint32_t>(f)));
}
[[nodiscard]] inline float fp_demote_f64(double d) noexcept {
  return std::bit_cast<float>(fp_double_to_single_bits(std::bit_cast<std::uint64_t>(d)));
}

}  // namespace xenon::cpu::aot

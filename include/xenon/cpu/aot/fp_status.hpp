#pragma once

// FPSCR updates: result class, compares, float-to-integer conversion and the
// mtfs*/mcrfs forms.

#include <bit>
#include <cfenv>
#include <cmath>
#include <cstdint>
#include <limits>

#include "xenon/cpu/aot/fp_environment.hpp"

namespace xenon::cpu::aot {

inline std::uint8_t fprf_for(double v) noexcept {
  // PowerPC FPSCR[FPRF] (C, FL, FG, FE, FU) result classification.
  // Keep denormalized results distinct from normalized results; games may
  // observe this through mffs/mcrfs even when host FP arithmetic is native.
  if (std::isnan(v)) return 0x11u;          // 1 0 0 0 1 : quiet NaN
  if (std::isinf(v)) return std::signbit(v) ? 0x09u : 0x05u;
  if (v == 0.0) return std::signbit(v) ? 0x12u : 0x02u;
  if (std::fpclassify(v) == FP_SUBNORMAL)
    return std::signbit(v) ? 0x18u : 0x14u;
  return std::signbit(v) ? 0x08u : 0x04u;
}

inline void update_fpscr(CpuState& state, double result) noexcept {
  if (fp_native(state)) {
    // Tier A: remember the result; fp_sync() classifies it (FPRF) on observation.
    if (fp_legacy_status) return;
    state.fp_last_bits = std::bit_cast<std::uint64_t>(result);
    state.fp_pending = 1;
    return;
  }
  if (fp_legacy_status && !fp_strict_mode) return;
  state.fp_pending = 0;
  const bool suppressed = state.fp_suppress != 0;
  state.fp_suppress = 0;
  if (!suppressed) {
    state.fpscr = (state.fpscr & ~fpscr_bits::FPRF_MASK) |
                  (std::uint32_t(fprf_for(result)&0x1Fu) << 12);
  }
  state.fpscr &= ~(fpscr_bits::FR | fpscr_bits::FI);
  const int ex = last_fp_exceptions;
  if (last_fp_invalid_detail) {
    fp_set_sticky(state, last_fp_invalid_detail);
  }
  if(ex & FE_DIVBYZERO) fp_set_sticky(state, fpscr_bits::ZX);
  if(ex & FE_OVERFLOW) fp_set_sticky(state, fpscr_bits::OX);
  if(ex & FE_UNDERFLOW) fp_set_sticky(state, fpscr_bits::UX);
  if(ex & FE_INEXACT) { fp_set_sticky(state, fpscr_bits::XX); state.fpscr |= fpscr_bits::FI; }
  if(last_fp_result_incremented) state.fpscr |= fpscr_bits::FR;
  recompute_fpscr_summaries(state);
  last_fp_exceptions = 0;
  last_fp_invalid_detail = 0;
  last_fp_result_incremented = false;
}

[[nodiscard]] inline std::uint8_t fp_compare_field(double a, double b) noexcept {
  if (std::isnan(a) || std::isnan(b)) return 0x1u;
  if (a < b) return 0x8u;
  if (a > b) return 0x4u;
  return 0x2u;
}

[[nodiscard]] inline std::uint64_t fp_to_integer_bits_impl(CpuState& state,
                                                            double value,
                                                            unsigned width,
                                                            bool toward_zero) noexcept {
  // fctiw/fctid place a signed integer bit-pattern in the FPR while recording
  // invalid-conversion and inexact status for the following FUpdateStatus IR.
  last_fp_exceptions = 0;
  last_fp_invalid_detail = 0;
  last_fp_result_incremented = false;

  const bool snan = is_signaling_nan(value);
  if (snan) last_fp_invalid_detail |= fpscr_bits::VXSNAN;

  const long double lo = width == 32
      ? static_cast<long double>(std::numeric_limits<std::int32_t>::min())
      : static_cast<long double>(std::numeric_limits<std::int64_t>::min());
  const long double hi = width == 32
      ? static_cast<long double>(std::numeric_limits<std::int32_t>::max())
      : static_cast<long double>(std::numeric_limits<std::int64_t>::max());

  if (std::isnan(value)) {
    last_fp_invalid_detail |= fpscr_bits::VXCVI;
    return width == 32 ? 0xFFFFFFFF80000000ull : 0x8000000000000000ull;
  }
  if (static_cast<long double>(value) > hi) {
    last_fp_invalid_detail |= fpscr_bits::VXCVI;
    return width == 32 ? 0x000000007FFFFFFFull
                       : static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
  }
  if (static_cast<long double>(value) < lo) {
    last_fp_invalid_detail |= fpscr_bits::VXCVI;
    return width == 32 ? 0xFFFFFFFF80000000ull : 0x8000000000000000ull;
  }

  const long double input = static_cast<long double>(value);
  long double rounded{};
  if (toward_zero) {
    // Truncation does not depend on the rounding mode.
    rounded = std::trunc(input);
  } else if (fp_native(state)) {
    // The host already rounds to nearest, as the guest asked.
    rounded = std::nearbyint(input);
  } else {
    const int old_round = std::fegetround();
    std::fesetround(host_rounding(state.fp_rounding_mode()));
    rounded = std::nearbyint(input);
    std::fesetround(old_round);
  }

  if (rounded != input) {
    last_fp_exceptions |= FE_INEXACT;
    // FR is set when rounding increments the infinitely precise result. In the
    // signed conversion case this corresponds to the rounded result being
    // numerically greater than the input.
    last_fp_result_incremented = rounded > input;
  }

  if (width == 32) {
    return static_cast<std::uint64_t>(
        static_cast<std::int64_t>(static_cast<std::int32_t>(rounded)));
  }
  return static_cast<std::uint64_t>(static_cast<std::int64_t>(rounded));
}

[[nodiscard]] inline std::uint64_t fp_to_integer_bits(CpuState& state,
                                                       double value,
                                                       unsigned width,
                                                       bool toward_zero) noexcept {
  const auto bits = fp_to_integer_bits_impl(state, value, width, toward_zero);
  // An invalid conversion with VE set leaves the target FPR unchanged. Tier A
  // has no enables, so the check is a flag test.
  if (state.fpscr & fpscr_bits::VE) fp_decide_suppress(state);
  return bits;
}

// Compare status is separate from arithmetic status: fcmpu only raises
// VXSNAN for an SNaN, while fcmpo additionally raises VXVC for unordered
// ordered comparisons (QNaN always; SNaN when invalid exceptions are masked).
inline void update_fp_compare_status(CpuState& state, double a, double b,
                                     bool ordered) noexcept {
  if (fp_legacy_status && !fp_strict_mode) return;
  const bool any_nan = std::isnan(a) || std::isnan(b);
  const bool any_snan = is_signaling_nan(a) || is_signaling_nan(b);
  // An invalid compare (an SNaN, or a QNaN under fcmpo) with VE set raises the
  // exception without updating FPSCR[FPCC] (Power ISA 4.4).
  const bool invalid_trap = (any_snan || (ordered && any_nan)) &&
                            (state.fpscr & fpscr_bits::VE) != 0;
  if (!invalid_trap) {
    state.fp_pending = 0;  // the compare code replaces FPRF outright
    const auto fpcc = fp_compare_field(a, b);
    state.fpscr = (state.fpscr & ~fpscr_bits::FPRF_MASK) |
                  (std::uint32_t(fpcc & 0xFu) << 12);
  } else {
    state.fp_commit_fprf();
  }
  if (any_snan) {
    fp_set_sticky(state, fpscr_bits::VXSNAN);
  }
  if (ordered && any_nan) {
    const bool invalid_enabled = (state.fpscr & fpscr_bits::VE) != 0;
    const bool quiet_nan_present = any_nan && !any_snan;
    if (quiet_nan_present || !invalid_enabled) {
      fp_set_sticky(state, fpscr_bits::VXVC);
    }
  }
  recompute_fpscr_summaries(state);
}

// Status update for floating-to-integer conversions. The FPRF field is
// architecturally undefined for fctid/fctidz, so preserve it rather than
// manufacturing a classification from the source operand. fctiw likewise has
// undefined class bits; the sticky/rounding status is the observable contract.
inline void update_fp_conversion_status(CpuState& state) noexcept {
  if (fp_legacy_status && !fp_strict_mode) return;
  state.fp_commit_fprf();
  state.fp_suppress = 0;
  state.fpscr &= ~(fpscr_bits::FR | fpscr_bits::FI);
  if (last_fp_invalid_detail) {
    fp_set_sticky(state, last_fp_invalid_detail);
  }
  if (last_fp_exceptions & FE_INEXACT) {
    fp_set_sticky(state, fpscr_bits::XX);
    state.fpscr |= fpscr_bits::FI;
  }
  if (last_fp_result_incremented) state.fpscr |= fpscr_bits::FR;
  recompute_fpscr_summaries(state);
  last_fp_exceptions = 0;
  last_fp_invalid_detail = 0;
  last_fp_result_incremented = false;
}

inline void set_fpscr_bit(CpuState& state, unsigned architectural_bit, bool value) noexcept {
  state.fp_sync();
  architectural_bit &= 31u;
  const std::uint32_t mask = 0x80000000u >> architectural_bit;
  // FEX and VX are derived summaries, not directly writable via mtfsb.
  if (mask == fpscr_bits::FEX || mask == fpscr_bits::VX) return;
  if (value) state.fpscr |= mask; else state.fpscr &= ~mask;
  recompute_fpscr_summaries(state);
}

inline void write_fpscr_field(CpuState& state, unsigned field, std::uint8_t value) noexcept {
  state.fp_sync();
  field &= 7u;
  const unsigned shift = (7u - field) * 4u;
  const std::uint32_t mask = 0xFu << shift;
  std::uint32_t writable = mask;
  // FEX and VX are summary bits (architectural bits 1 and 2) and are not
  // directly writable by mtfsb/mtfsfi/mtfsf.
  writable &= ~(fpscr_bits::FEX | fpscr_bits::VX);
  const std::uint32_t incoming = (std::uint32_t(value) & 0xFu) << shift;
  state.fpscr = (state.fpscr & ~writable) | (incoming & writable);
  recompute_fpscr_summaries(state);
}

inline void write_fpscr_fields(CpuState& state, std::uint8_t field_mask,
                               std::uint32_t source) noexcept {
  state.fp_sync();
  for (unsigned field = 0; field < 8; ++field) {
    const bool selected = (field_mask & (0x80u >> field)) != 0;
    if (!selected) continue;
    const unsigned shift = (7u - field) * 4u;
    write_fpscr_field(state, field, std::uint8_t((source >> shift) & 0xFu));
  }
}

inline void move_fpscr_field_to_cr(CpuState& state, unsigned cr_field,
                                   unsigned fpscr_field) noexcept {
  state.fp_sync();
  fpscr_field &= 7u;
  const unsigned shift = (7u - fpscr_field) * 4u;
  state.set_cr_field(cr_field, std::uint8_t((state.fpscr >> shift) & 0xFu));
  // mcrfs clears the exception status bits contained in fields 0..3. FEX and VX
  // are summaries and are recomputed by software-visible status producers.
  if (fpscr_field <= 3) {
    const std::uint32_t clear_masks[4] = {
      fpscr_bits::FX | fpscr_bits::OX,
      fpscr_bits::UX | fpscr_bits::ZX | fpscr_bits::XX | fpscr_bits::VXSNAN,
      fpscr_bits::VXISI | fpscr_bits::VXIDI | fpscr_bits::VXZDZ | fpscr_bits::VXIMZ,
      fpscr_bits::VXVC,
    };
    state.fpscr &= ~clear_masks[fpscr_field];
    recompute_fpscr_summaries(state);
  }
}

}  // namespace xenon::cpu::aot

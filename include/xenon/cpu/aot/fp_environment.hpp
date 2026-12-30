#pragma once

// Guest floating-point environment: FPSCR summaries and sticky bits, the two
// status tiers and the host rounding/exception state around an operation.

#include <bit>
#include <cfenv>
#include <cstdint>
#include <cstdlib>

#if defined(_M_X64) || defined(__x86_64__)
#include <xmmintrin.h>
#endif

#include "xenon/cpu/runtime.hpp"

namespace xenon::cpu::aot {

inline constexpr std::uint32_t fpscr_invalid_detail_mask =
    fpscr_bits::VXSNAN | fpscr_bits::VXISI | fpscr_bits::VXIDI |
    fpscr_bits::VXZDZ | fpscr_bits::VXIMZ | fpscr_bits::VXVC |
    fpscr_bits::VXSOFT | fpscr_bits::VXSQRT | fpscr_bits::VXCVI;

inline void recompute_fpscr_summaries(CpuState& state) noexcept {
  if (state.fpscr & fpscr_invalid_detail_mask) state.fpscr |= fpscr_bits::VX;
  else state.fpscr &= ~fpscr_bits::VX;

  const bool enabled =
      ((state.fpscr & fpscr_bits::VX) && (state.fpscr & fpscr_bits::VE)) ||
      ((state.fpscr & fpscr_bits::OX) && (state.fpscr & fpscr_bits::OE)) ||
      ((state.fpscr & fpscr_bits::UX) && (state.fpscr & fpscr_bits::UE)) ||
      ((state.fpscr & fpscr_bits::ZX) && (state.fpscr & fpscr_bits::ZE)) ||
      ((state.fpscr & fpscr_bits::XX) && (state.fpscr & fpscr_bits::XE));
  if (enabled) state.fpscr |= fpscr_bits::FEX;
  else state.fpscr &= ~fpscr_bits::FEX;
}

[[nodiscard]] inline bool is_signaling_nan(double v) noexcept {
  const auto bits = std::bit_cast<std::uint64_t>(v);
  const auto exp = bits & 0x7FF0000000000000ull;
  const auto frac = bits & 0x000FFFFFFFFFFFFFull;
  const auto quiet = bits & 0x0008000000000000ull;
  return exp == 0x7FF0000000000000ull && frac != 0 && quiet == 0;
}

inline int host_rounding(FpRoundingMode m) noexcept {
  switch(m){
    case FpRoundingMode::Nearest:return FE_TONEAREST;
    case FpRoundingMode::TowardZero:return FE_TOWARDZERO;
    case FpRoundingMode::TowardPositive:return FE_UPWARD;
    case FpRoundingMode::TowardNegative:return FE_DOWNWARD;
  }
  return FE_TONEAREST;
}

inline thread_local int last_fp_exceptions = 0;
inline thread_local std::uint32_t last_fp_invalid_detail = 0;
inline thread_local bool last_fp_result_incremented = false;

// A module hook is host code running between guest instructions. The guest's
// sticky flags stay in the host register (they fold lazily), whatever flags the
// hook's own float math raises are dropped when it returns, so they never
// reach the guest's FPSCR (state.hpp, invariant I2). Two register reads, no
// write unless the hook raised a flag.
template <typename Hook, typename Context>
inline auto fp_hook_call(Hook hook, Context& context) -> decltype(hook(context)) {
  const FpHostScope scope;
  return hook(context);
}

// Tier B: with an enabled invalid-operation (VE) or zero-divide (ZE)
// exception, the instruction does not write its target FPR and leaves FPRF
// alone (Power ISA 4.4: FR and FI are cleared). Decided from the status the
// operation just produced; fp_commit_result() applies it to the FPR value and
// the status update (update_fpscr/update_fp_conversion_status) consumes it.
// Overflow, underflow and inexact enables do not suppress the write.
// Sets sticky exception bits; FX (a summary) rises only when one of them was
// previously clear (Power ISA: FX is set on a 0->1 transition of an exception bit).
inline void fp_set_sticky(CpuState& state, std::uint32_t bits) noexcept {
  if (bits & ~state.fpscr) state.fpscr |= fpscr_bits::FX;
  state.fpscr |= bits;
}

inline void fp_decide_suppress(CpuState& state) noexcept {
  const bool invalid = last_fp_invalid_detail != 0 || (last_fp_exceptions & FE_INVALID) != 0;
  const bool zero_divide = (last_fp_exceptions & FE_DIVBYZERO) != 0;
  state.fp_suppress = ((invalid && (state.fpscr & fpscr_bits::VE) != 0) ||
                       (zero_divide && (state.fpscr & fpscr_bits::ZE) != 0))
                          ? 1u : 0u;
}

// The value an FPR-writing floating-point instruction stores: the operation's
// result, or the register's old value when an enabled exception suppressed the
// write. One load and a select in the default (Tier A) path.
template <typename T>
[[nodiscard]] inline T fp_commit_result(const CpuState& state, T result, T old_value) noexcept {
  return state.fp_suppress ? old_value : result;
}

// Each guest FP operation runs with the guest's rounding mode and clear
// exception flags, then hands the host its own state back. On x64 all scalar
// double/float arithmetic is SSE, so that state is exactly MXCSR: reading and
// writing it directly costs a few cycles, where fegetenv/fesetenv also save
// and reload the x87 environment and made FP-heavy guest code (AC6's audio
// mixer) spend half its time in the CRT.
#if defined(_M_X64) || defined(__x86_64__)
inline thread_local unsigned saved_host_mxcsr = 0;

[[nodiscard]] inline unsigned mxcsr_rounding(FpRoundingMode m) noexcept {
  switch (m) {
    case FpRoundingMode::Nearest: return 0x0000u;
    case FpRoundingMode::TowardNegative: return 0x2000u;
    case FpRoundingMode::TowardPositive: return 0x4000u;
    case FpRoundingMode::TowardZero: return 0x6000u;
  }
  return 0x0000u;
}

inline void begin_fp_operation(CpuState& state) noexcept {
  last_fp_exceptions = 0;
  last_fp_invalid_detail = 0;
  last_fp_result_incremented = false;
  saved_host_mxcsr = _mm_getcsr();
  // Clear the six exception flags and replace the rounding control; the
  // host's masks, flush-to-zero and denormals-are-zero settings are kept.
  // NI (non-IEEE mode) flushes denormal inputs and results to zero.
  _mm_setcsr((saved_host_mxcsr & ~(0x003Fu | 0x6000u)) | ((state.fpscr & fpscr_bits::NI) ? 0x8040u : 0u) |
             mxcsr_rounding(state.fp_rounding_mode()));
}

inline void finish_fp_operation() noexcept {
  const unsigned flags = _mm_getcsr();
  _mm_setcsr(saved_host_mxcsr);
  last_fp_exceptions = ((flags & 0x01u) ? FE_INVALID : 0) | ((flags & 0x04u) ? FE_DIVBYZERO : 0) |
                       ((flags & 0x08u) ? FE_OVERFLOW : 0) | ((flags & 0x10u) ? FE_UNDERFLOW : 0) |
                       ((flags & 0x20u) ? FE_INEXACT : 0);
}
#else
inline thread_local fenv_t saved_host_fp_environment{};
inline thread_local bool saved_host_fp_environment_valid = false;

inline void begin_fp_operation(CpuState& state) noexcept {
  last_fp_exceptions = 0;
  last_fp_invalid_detail = 0;
  last_fp_result_incremented = false;
  saved_host_fp_environment_valid = std::fegetenv(&saved_host_fp_environment) == 0;
  std::feclearexcept(FE_ALL_EXCEPT);
  // Set every time: finish_fp_operation() restores the host's rounding.
  std::fesetround(host_rounding(state.fp_rounding_mode()));
}

inline void finish_fp_operation() noexcept {
  last_fp_exceptions = std::fetestexcept(FE_INVALID | FE_DIVBYZERO | FE_OVERFLOW | FE_UNDERFLOW | FE_INEXACT);
  if (saved_host_fp_environment_valid) {
    std::fesetenv(&saved_host_fp_environment);
    saved_host_fp_environment_valid = false;
  }
}
#endif

// Exact floating-point status in two tiers.
//
// Tier A (the default whenever the guest's FPSCR control bits RN, NI and the
// five exception enables are all zero - what every title runs with): each
// helper below is the plain host instruction plus a guard on the result.
//   * ZX/OX/UX/XX are not tracked per operation. The host's sticky MXCSR flags
//     accumulate them and CpuState::fp_sync() folds them into FPSCR at every
//     observation point (mffs, mcrfs, mtfsf, mtfsb*, Rc=1 CR1 updates, the host
//     boundary, thread/context code). Host and guest agree on these exactly:
//     both raise them for the same operation under round-to-nearest.
//   * VX* detail needs to know why a NaN appeared, so a NaN result takes a
//     cold path (fp_note_nan_result) that classifies it from the operands.
//   * FPRF costs one store: update_fpscr() remembers the result bits and the
//     fold classifies them.
// Tier B (an enabled exception, a non-nearest rounding mode, NI, or
// XENON_FP_STRICT=1) is the exact per-operation path: the host's exception
// flags are read around every operation, FPSCR is updated immediately, and
// NI maps to flush-to-zero/denormals-are-zero. Entering Tier B first folds
// any pending Tier A status so the two never interleave.
//
// XENON_FP_EXACT_STATUS=0 restores the previous behaviour: the default native
// path never updates FPSCR status (only a non-nearest rounding mode leaves it).
// The flags are read when each module loads, so the runtime and a game module
// always agree; a test may assign them before running guest code.
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)  // getenv: read once, never written
#endif
inline bool fp_strict_mode = [] {
  const char* value = std::getenv("XENON_FP_STRICT");
  return value && *value && *value != '0';
}();
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

[[nodiscard]] inline bool fp_native(const CpuState& state) noexcept {
  return !fp_strict_mode && (state.fpscr & (fp_legacy_status ? 0x3u : 0xFFu)) == 0;
}

// The strict path reads the host's exception flags around one operation, so
// that operation has to happen at run time. Once a helper is inlined with
// constant operands the compiler can fold "a + b" away, raising no flag (a
// strict-mode test lost FE_INEXACT that way); a volatile read of each operand
// keeps it a real instruction. The result store is volatile for the same reason.
template <typename T>
[[nodiscard]] inline T fp_operand(T value) noexcept {
  volatile T held = value;
  return held;
}

}  // namespace xenon::cpu::aot

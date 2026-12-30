#pragma once

// MSR writes (mtmsr/mtmsrd).

#include <cstdint>

#include "xenon/cpu/runtime.hpp"

namespace xenon::cpu::aot {

// PowerPC v2.02 MSR write semantics used by Xbox-era Xenon code. PowerPC
// architectural bit numbers are MSB-first, so bit N maps to integer bit 63-N.
[[nodiscard]] constexpr std::uint64_t msr_arch_bit(unsigned n) noexcept {
  return std::uint64_t{1} << (63u - n);
}
[[nodiscard]] constexpr std::uint64_t msr_arch_range(unsigned first, unsigned last) noexcept {
  std::uint64_t mask = 0;
  for (unsigned n = first; n <= last; ++n) mask |= msr_arch_bit(n);
  return mask;
}

inline void write_msr(CpuState& state, std::uint64_t source, bool limited,
                      bool doubleword) noexcept {
  constexpr auto EE = msr_arch_bit(48);
  constexpr auto PR = msr_arch_bit(49);
  constexpr auto IR = msr_arch_bit(58);
  constexpr auto DR = msr_arch_bit(59);
  constexpr auto RI = msr_arch_bit(62);

  // L=1 is identical for mtmsr and mtmsrd: only EE and RI are replaced.
  if (limited) {
    constexpr std::uint64_t mask = EE | RI;
    state.msr = (state.msr & ~mask) | (source & mask);
    return;
  }

  if (doubleword) {
    // PowerPC OEA v2.02 mtmsrd L=0. HV (architectural bit 3) and ME (51)
    // are intentionally preserved. SF (0) is RS[0] | RS[1].
    constexpr std::uint64_t copy_mask =
        msr_arch_range(1, 2) | msr_arch_range(4, 47) |
        msr_arch_range(49, 50) | msr_arch_range(52, 57) |
        msr_arch_range(60, 63);
    state.msr = (state.msr & ~copy_mask) | (source & copy_mask);
    const bool sf = (source & (msr_arch_bit(0) | msr_arch_bit(1))) != 0;
    if (sf) state.msr |= msr_arch_bit(0); else state.msr &= ~msr_arch_bit(0);
  } else {
    // 32-bit mtmsr L=0 only changes the low architectural half and preserves
    // ME. Xenon is POWER4+-era, so PR participates in EE/IR/DR derivation.
    constexpr std::uint64_t copy_mask =
        msr_arch_range(32, 47) | msr_arch_range(49, 50) |
        msr_arch_range(52, 57) | msr_arch_range(60, 63);
    state.msr = (state.msr & ~copy_mask) | (source & copy_mask);
  }

  // POWER4+ OEA rule: setting PR also forces EE, IR and DR. Otherwise these
  // three bits take RS-bit OR PR as specified by mtmsr[d].
  const bool pr = (source & PR) != 0;
  const auto set_from_source_or_pr = [&](std::uint64_t bit) {
    if ((source & bit) != 0 || pr) state.msr |= bit;
    else state.msr &= ~bit;
  };
  set_from_source_or_pr(EE);
  set_from_source_or_pr(IR);
  set_from_source_or_pr(DR);
}

}  // namespace xenon::cpu::aot

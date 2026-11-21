// Shared cases for the enabled-floating-point-exception behaviour (Power ISA
// 4.4): with FPSCR[VE] set an invalid operation, and with FPSCR[ZE] set a zero
// divide, suppresses the target FPR write and the FPRF update (the status bits
// are still recorded and FR/FI are cleared); a compare leaves FPSCR[FPCC]
// alone. The same table runs against the compiled (lifter + C++ backend) code
// and against the dynamic fallback interpreter, so the two cannot drift.
#pragma once

#include <bit>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

#include "xenon/cpu/state.hpp"

namespace fpx {

namespace fb = xenon::cpu::fpscr_bits;

inline constexpr unsigned kFrt = 3, kFra = 1, kFrb = 2, kFrc = 4;
inline constexpr unsigned kCrfd = 2;
inline constexpr std::uint32_t kMarkerFprf = 0x12u;  // -0: differs from every expected class
inline constexpr std::uint64_t kOldBits = 0x123456789ABCDEF0ull;
inline constexpr std::uint8_t kSkipFprf = 0xFFu;

struct Case {
  const char* name;
  std::uint32_t word;
  double ra, rb, rc;
  std::uint32_t control;     // FPSCR enable bits
  bool compare;              // writes CR[kCrfd], not an FPR
  bool suppressed;           // the FPR keeps kOldBits
  std::uint32_t must_set;    // status bits that must be set afterwards
  std::uint32_t must_clear;  // status bits that must be clear afterwards
  std::uint8_t fprf;         // expected FPRF/FPCC afterwards; kMarkerFprf = unchanged
  std::uint64_t expect_bits; // expected FPR when written (0 = just "changed")
  int cr_field;              // expected CR field (compare: kCrfd, Rc: 1), or -1
};

inline constexpr double kInf = std::numeric_limits<double>::infinity();
inline const double kQnan = std::numeric_limits<double>::quiet_NaN();
inline const double kSnan = std::bit_cast<double>(0x7FF0000000000001ull);

inline std::uint32_t a_form(unsigned opcode, unsigned xo, unsigned frt, unsigned fra,
                            unsigned frb, unsigned frc, bool rc = false) {
  return (opcode << 26) | (frt << 21) | (fra << 16) | (frb << 11) | (frc << 6) | (xo << 1) |
         (rc ? 1u : 0u);
}
inline std::uint32_t x_form63(unsigned xo, unsigned frt, unsigned fra, unsigned frb) {
  return (63u << 26) | (frt << 21) | (fra << 16) | (frb << 11) | (xo << 1);
}

inline constexpr std::uint32_t kAllVz = fb::VE | fb::ZE;
inline constexpr std::uint32_t kAllEnables = fb::VE | fb::ZE | fb::OE | fb::UE | fb::XE;
inline constexpr std::uint32_t kInvalidSummary = fb::VX | fb::FX | fb::FEX;

inline std::vector<Case> cases() {
  using std::uint64_t;
  const auto fadd = a_form(63, 21, kFrt, kFra, kFrb, 0);
  const auto fsub = a_form(63, 20, kFrt, kFra, kFrb, 0);
  const auto fdiv = a_form(63, 18, kFrt, kFra, kFrb, 0);
  const auto fmul = a_form(63, 25, kFrt, kFra, 0, kFrc);
  const auto fmadd = a_form(63, 29, kFrt, kFra, kFrb, kFrc);
  const auto fsqrt = a_form(63, 22, kFrt, 0, kFrb, 0);
  const auto fadds = a_form(59, 21, kFrt, kFra, kFrb, 0);
  const auto fmuls = a_form(59, 25, kFrt, kFra, 0, kFrc);
  const auto fdivs = a_form(59, 18, kFrt, kFra, kFrb, 0);
  const auto fres = a_form(59, 24, kFrt, 0, kFrb, 0);
  const auto frsqrte = a_form(63, 26, kFrt, 0, kFrb, 0);
  const auto frsp = x_form63(12, kFrt, 0, kFrb);
  const auto fctiw = x_form63(14, kFrt, 0, kFrb);
  const auto fctiwz = x_form63(15, kFrt, 0, kFrb);
  const auto fctidz = x_form63(815, kFrt, 0, kFrb);
  const auto fcmpu = (63u << 26) | (kCrfd << 23) | (kFra << 16) | (kFrb << 11) | (0u << 1);
  const auto fcmpo = (63u << 26) | (kCrfd << 23) | (kFra << 16) | (kFrb << 11) | (32u << 1);
  const auto M = kMarkerFprf;
  const auto kDefaultNaNChanged = 0ull;

  return {
      // ---- Invalid operation, VE set: the FPR write and FPRF update are suppressed.
      {"fadd inf+(-inf) VE", fadd, kInf, -kInf, 0, fb::VE, false, true,
       fb::VXISI | kInvalidSummary, fb::FR | fb::FI, (std::uint8_t)M, 0, -1},
      {"fadd snan+1 VE", fadd, kSnan, 1.0, 0, fb::VE, false, true,
       fb::VXSNAN | kInvalidSummary, fb::FR | fb::FI, (std::uint8_t)M, 0, -1},
      {"fsub inf-inf VE", fsub, kInf, kInf, 0, fb::VE, false, true,
       fb::VXISI | kInvalidSummary, 0, (std::uint8_t)M, 0, -1},
      {"fmul 0*inf VE", fmul, 0.0, 0, kInf, fb::VE, false, true,
       fb::VXIMZ | kInvalidSummary, 0, (std::uint8_t)M, 0, -1},
      {"fdiv 0/0 VE", fdiv, 0.0, 0.0, 0, fb::VE, false, true,
       fb::VXZDZ | kInvalidSummary, 0, (std::uint8_t)M, 0, -1},
      {"fdiv inf/inf VE", fdiv, kInf, kInf, 0, fb::VE, false, true,
       fb::VXIDI | kInvalidSummary, 0, (std::uint8_t)M, 0, -1},
      {"fmadd inf*0+1 VE", fmadd, kInf, 1.0, 0.0, fb::VE, false, true,
       fb::VXIMZ | kInvalidSummary, 0, (std::uint8_t)M, 0, -1},
      {"fsqrt -1 VE", fsqrt, 0, -1.0, 0, fb::VE, false, true,
       fb::VXSQRT | kInvalidSummary, 0, (std::uint8_t)M, 0, -1},
      {"frsp snan VE", frsp, 0, kSnan, 0, fb::VE, false, true,
       fb::VXSNAN | kInvalidSummary, 0, (std::uint8_t)M, 0, -1},
      {"fadds inf+(-inf) VE", fadds, kInf, -kInf, 0, fb::VE, false, true,
       fb::VXISI | kInvalidSummary, 0, (std::uint8_t)M, 0, -1},
      {"fmuls 0*inf VE", fmuls, 0.0, 0, kInf, fb::VE, false, true,
       fb::VXIMZ | kInvalidSummary, 0, (std::uint8_t)M, 0, -1},
      {"fctiw nan VE", fctiw, 0, kQnan, 0, fb::VE, false, true,
       fb::VXCVI | kInvalidSummary, 0, (std::uint8_t)M, 0, -1},
      {"fctiwz 1e20 VE", fctiwz, 0, 1e20, 0, fb::VE, false, true,
       fb::VXCVI | kInvalidSummary, 0, (std::uint8_t)M, 0, -1},
      {"fctidz -1e30 VE", fctidz, 0, -1e30, 0, fb::VE, false, true,
       fb::VXCVI | kInvalidSummary, 0, (std::uint8_t)M, 0, -1},
      {"fctiw snan VE", fctiw, 0, kSnan, 0, fb::VE, false, true,
       fb::VXSNAN | fb::VXCVI | kInvalidSummary, 0, (std::uint8_t)M, 0, -1},
      // With every enable set the same operation is still suppressed.
      {"fadd inf+(-inf) all enables", fadd, kInf, -kInf, 0, kAllEnables, false, true,
       fb::VXISI | kInvalidSummary, 0, (std::uint8_t)M, 0, -1},

      // ---- Zero divide, ZE set.
      {"fdiv 1/0 ZE", fdiv, 1.0, 0.0, 0, fb::ZE, false, true,
       fb::ZX | fb::FX | fb::FEX, fb::FR | fb::FI | fb::VX, (std::uint8_t)M, 0, -1},
      {"fdivs 1/0 ZE", fdivs, 1.0, 0.0, 0, fb::ZE, false, true,
       fb::ZX | fb::FX | fb::FEX, 0, (std::uint8_t)M, 0, -1},
      {"fres 0 ZE", fres, 0, 0.0, 0, fb::ZE, false, true,
       fb::ZX | fb::FX | fb::FEX, 0, (std::uint8_t)M, 0, -1},
      {"frsqrte 0 ZE", frsqrte, 0, 0.0, 0, fb::ZE, false, true,
       fb::ZX | fb::FX | fb::FEX, 0, (std::uint8_t)M, 0, -1},

      // ---- The same operations with the matching enable clear are written.
      {"fdiv 1/0 VE only", fdiv, 1.0, 0.0, 0, fb::VE, false, false,
       fb::ZX | fb::FX, fb::FEX, 0x05, 0x7FF0000000000000ull, -1},
      {"fadd inf+(-inf) ZE|OE|UE|XE", fadd, kInf, -kInf, 0, fb::ZE | fb::OE | fb::UE | fb::XE,
       false, false, fb::VXISI | fb::VX | fb::FX, fb::FEX, 0x11, kDefaultNaNChanged, -1},
      {"fdiv 1/0 no enables", fdiv, 1.0, 0.0, 0, 0, false, false,
       fb::ZX | fb::FX, fb::FEX, 0x05, 0x7FF0000000000000ull, -1},
      {"fctiw 2.5 VE", fctiw, 0, 2.5, 0, fb::VE, false, false,
       fb::XX | fb::FX, fb::VX | fb::FEX, kSkipFprf, 2ull, -1},
      // Overflow, underflow and inexact enables raise FEX but do not suppress the write.
      {"fadd overflow OE", fadd, 1.7e308, 1.7e308, 0, fb::OE, false, false,
       fb::OX | fb::FX | fb::FEX, fb::VX, kSkipFprf, kDefaultNaNChanged, -1},
      {"fadd inexact XE", fadd, 1.0, 0x1p-60, 0, fb::XE, false, false,
       fb::XX | fb::FI | fb::FX | fb::FEX, fb::VX, 0x04, 0x3FF0000000000000ull, -1},
      {"fadd exact all enables", fadd, 1.0, 2.0, 0, kAllEnables, false, false,
       0, fb::FEX | fb::FX | fb::VX | fb::XX, 0x04, 0x4008000000000000ull, -1},

      // ---- Record form: CR1 snapshots the exception summary of the suppressed op.
      {"fadd. inf+(-inf) VE", a_form(63, 21, kFrt, kFra, kFrb, 0, true), kInf, -kInf, 0, fb::VE,
       false, true, fb::VXISI | kInvalidSummary, 0, (std::uint8_t)M, 0, 0xE},

      // ---- Compares: an invalid compare with VE set leaves FPCC alone.
      {"fcmpu snan,1 VE", fcmpu, kSnan, 1.0, 0, fb::VE, true, false,
       fb::VXSNAN | kInvalidSummary, fb::VXVC, (std::uint8_t)M, 0, 0x1},
      {"fcmpo qnan,1 VE", fcmpo, kQnan, 1.0, 0, fb::VE, true, false,
       fb::VXVC | kInvalidSummary, fb::VXSNAN, (std::uint8_t)M, 0, 0x1},
      {"fcmpo snan,1 VE", fcmpo, kSnan, 1.0, 0, fb::VE, true, false,
       fb::VXSNAN | kInvalidSummary, fb::VXVC, (std::uint8_t)M, 0, 0x1},
      {"fcmpu qnan,1 VE", fcmpu, kQnan, 1.0, 0, fb::VE, true, false,
       0, fb::VX | fb::FEX | fb::VXSNAN | fb::VXVC, 0x1, 0, 0x1},
      {"fcmpu 1,2 VE", fcmpu, 1.0, 2.0, 0, fb::VE, true, false,
       0, kInvalidSummary, 0x8, 0, 0x8},
      {"fcmpo snan,1 no VE", fcmpo, kSnan, 1.0, 0, 0, true, false,
       fb::VXSNAN | fb::VXVC | fb::VX | fb::FX, fb::FEX, 0x1, 0, 0x1},
  };
}

// The state a case starts from: control bits plus a recognisable FPRF.
inline void prepare(const Case& c, xenon::cpu::CpuState& s) {
  xenon::cpu::CpuState discard{};
  discard.fp_sync();  // no stale host flags on this thread
  s.fpscr = c.control | (kMarkerFprf << 12);
  s.set_fpr(kFra, c.ra);
  s.set_fpr(kFrb, c.rb);
  s.set_fpr(kFrc, c.rc);
  s.fpr_bits[kFrt] = kOldBits;
}

// Checks the state after the case ran; prints what differed.
inline bool verify(const Case& c, xenon::cpu::CpuState& s) {
  bool ok = true;
  const auto fail = [&](const char* what) {
    std::fprintf(stderr, "fp exception case '%s': %s\n", c.name, what);
    ok = false;
  };
  const std::uint32_t f = s.observe_fpscr();
  if (c.compare) {
    if (s.fpr_bits[kFrt] != kOldBits) fail("a compare wrote an FPR");
  } else if (c.suppressed) {
    if (s.fpr_bits[kFrt] != kOldBits) fail("the FPR was written");
  } else {
    if (s.fpr_bits[kFrt] == kOldBits) fail("the FPR was not written");
    if (c.expect_bits && s.fpr_bits[kFrt] != c.expect_bits) fail("wrong FPR value");
  }
  if ((f & c.must_set) != c.must_set) {
    std::fprintf(stderr, "  fpscr=%08X missing %08X\n", f, c.must_set & ~f);
    fail("a status bit is missing");
  }
  if (f & c.must_clear) {
    std::fprintf(stderr, "  fpscr=%08X unexpected %08X\n", f, f & c.must_clear);
    fail("an unexpected status bit is set");
  }
  if (c.fprf != kSkipFprf && ((f & fb::FPRF_MASK) >> 12) != c.fprf) {
    std::fprintf(stderr, "  FPRF=%02X expected %02X\n", (f & fb::FPRF_MASK) >> 12, c.fprf);
    fail("wrong FPRF");
  }
  if (c.cr_field >= 0) {
    const unsigned field = c.compare ? kCrfd : 1u;
    if (s.cr_field(field) != c.cr_field) {
      std::fprintf(stderr, "  CR%u=%X expected %X\n", field, s.cr_field(field), c.cr_field);
      fail("wrong CR field");
    }
  }
  return ok;
}

}  // namespace fpx

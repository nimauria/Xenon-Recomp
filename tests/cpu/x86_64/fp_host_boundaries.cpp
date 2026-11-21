// The host-flag brackets (state.hpp, invariant I2): host code that runs on a
// guest thread between guest floating-point operations must never leave its
// sticky MXCSR flags where the guest's FPSCR fold would pick them up, and must
// never lose the guest's own pending flags. One test per bracket kind.
#include <cassert>
#include <cstdio>

#include "xenon/cpu/aot_semantics.hpp"
#include "xenon/cpu/aot_vector_inline.hpp"
#include "xenon/cpu/flat_memory.hpp"
#include "xenon/cpu/registry_runtime.hpp"
#include "xenon/cpu/state.hpp"

using namespace xenon::cpu;
namespace fb = xenon::cpu::fpscr_bits;

namespace {

constexpr std::uint32_t kHost = fb::OX | fb::ZX | fb::UX;

double v(double x) { return aot::fp_operand(x); }

void clean_thread() {
  CpuState discard{};
  discard.fp_sync();
}

// A guest inexact add: XX pending in the host register, FPRF pending in the state.
void guest_inexact(CpuState& s) { aot::update_fpscr(s, aot::fp_add(s, v(1.0), v(0x1p-60))); }

// Host float math raising overflow, divide-by-zero and (via 0x1p-1074 / 2) underflow.
void host_float_math() {
  volatile double big = 1e300;
  volatile double zero = 0.0;
  volatile double tiny = 0x1p-1074;
  volatile double r = big * big;
  r = 1.0 / zero;
  r = tiny / 2.0;
  static_cast<void>(r);
}

void expect_guest_only(CpuState& s) {
  const auto f = s.observe_fpscr();
  assert((f & fb::XX) != 0 && "the guest's flag survives");
  assert((f & kHost) == 0 && "the host's flags never reach the guest");
}

void test_host_scope() {
  clean_thread();
  CpuState s{};
  guest_inexact(s);
  {
    const FpHostScope scope;
    host_float_math();
  }
  expect_guest_only(s);
  assert((_mm_getcsr() & 0x3Fu) == 0);
}

void test_host_boundary() {
  clean_thread();
  CpuState s{};
  guest_inexact(s);
  {
    const FpHostBoundary boundary(s);
    host_float_math();
  }
  expect_guest_only(s);
}

void test_guest_run() {
  clean_thread();
  host_float_math();  // before the guest starts
  CpuState s{};
  {
    const FpGuestRun run(s);
    assert((_mm_getcsr() & 0x3Fu) == 0 && "the host's earlier flags were dropped");
    guest_inexact(s);
  }
  // Folded into the state when the run ended: no flag left in the host register.
  assert((_mm_getcsr() & 0x3Fu) == 0);
  assert((s.fpscr & fb::XX) != 0 && (s.fpscr & kHost) == 0);
  assert(((s.fpscr & fb::FPRF_MASK) >> 12) == 0x04u && "FPRF folded too");
}

// A module hook (the emitted call site wraps it in fp_hook_call).
void test_hook_call() {
  clean_thread();
  CpuState s{};
  guest_inexact(s);
  int calls = 0;
  const auto hook = [&](CpuState&) { ++calls; host_float_math(); };
  aot::fp_hook_call(hook, s);
  assert(calls == 1);
  // A bool-returning hook passes its result through.
  const auto decide = [&](CpuState&) { host_float_math(); return true; };
  assert(aot::fp_hook_call(decide, s));
  expect_guest_only(s);
}

// RegistryRuntimeServices (the tools/test runtime): an external call's handler
// is host code on the guest thread.
void test_registry_runtime_external_call() {
  clean_thread();
  ExternalCallRegistry registry;
  const bool added = registry.register_call("lib", 1u, "float_math",
                                            [](CpuState&, MemoryPort&) {
                                              host_float_math();
                                              return true;
                                            });
  assert(added);
  static_cast<void>(added);
  RegistryRuntimeServices runtime(registry);
  FlatMemory memory(0x1000u);
  CpuState s{};
  guest_inexact(s);
  assert(runtime.external_call("lib", 1u, s, memory));
  expect_guest_only(s);
}

// The same flags would reach the guest if nothing bracketed the host code: the
// protocol is what the tests above depend on.
void test_unbracketed_host_code_does_leak() {
  clean_thread();
  CpuState s{};
  guest_inexact(s);
  host_float_math();
  const auto f = s.observe_fpscr();
  assert((f & kHost) != 0 && "without a bracket host flags fold into the FPSCR");
}

// VMX never touches FPSCR: a vrefp128 with a zero lane raises the host's
// divide-by-zero flag, which the fold must not report as ZX (nor an inexact
// vector add as XX). Windows without VMX arithmetic stay exact.
void test_vmx_does_not_leak() {
  clean_thread();
  CpuState s{};
  Vector128 zero_lane{};
  for (int lane = 0; lane < 4; ++lane) {
    const float f = lane == 2 ? 0.0f : 3.0f;  // big-endian lanes
    const auto bits = std::bit_cast<std::uint32_t>(f);
    for (int b = 0; b < 4; ++b) zero_lane.bytes[lane * 4 + b] = static_cast<std::uint8_t>(bits >> (24 - 8 * b));
  }
  volatile int sink = 0;
  auto r = aot::vector_compute<aot::VectorSemantic::vrefp128>(0, s, zero_lane, zero_lane, zero_lane, zero_lane);
  sink = sink + r.bytes[0];
  Vector128 third = r;
  r = aot::vector_compute<aot::VectorSemantic::vaddfp>(0, s, third, zero_lane, zero_lane, zero_lane);
  sink = sink + r.bytes[1];
  // Out-of-line path as well.
  r = aot::execute_vector(aot::VectorSemantic::vrefp128, 0, s, zero_lane, zero_lane, zero_lane, zero_lane);
  sink = sink + r.bytes[2];
  const auto f = s.observe_fpscr();  // what mffs returns
  assert((f & (fb::ZX | fb::XX | fb::OX | fb::UX | fb::FX)) == 0 && "VMX status is not FPSCR status");
  assert((_mm_getcsr() & 0x3Fu) == 0);
  // The scalar unit is exact again afterwards.
  guest_inexact(s);
  assert((s.observe_fpscr() & fb::XX) != 0);
}

// FX is a summary: it rises on a 0->1 transition of an exception bit only.
void test_fx_only_on_transition() {
  clean_thread();
  {  // Conversion with XX and VXCVI already set, FX clear (after mtfsb0 FX).
    CpuState s{};
    s.fpscr = fb::XX | fb::VXCVI | fb::VX;
    const auto bits = aot::fp_to_integer_bits(s, 2.5, 32, false);
    assert(bits == 2u);
    aot::update_fp_conversion_status(s);
    assert((s.observe_fpscr() & fb::FX) == 0 && "no new exception bit: FX stays clear");
    assert((s.fpscr & fb::FI) != 0 && "FI still reports the inexact result");
    CpuState t{};
    (void)aot::fp_to_integer_bits(t, 2.5, 32, false);
    aot::update_fp_conversion_status(t);
    assert((t.observe_fpscr() & (fb::XX | fb::FX)) == (fb::XX | fb::FX) && "a new bit raises FX");
  }
  {  // Strict arithmetic path (round toward zero) with XX already set.
    CpuState s{};
    s.fpscr = static_cast<std::uint32_t>(FpRoundingMode::TowardZero) | fb::XX;
    aot::update_fpscr(s, aot::fp_add(s, v(1.0), v(0x1p-60)));
    assert((s.observe_fpscr() & fb::FX) == 0);
  }
}

}  // namespace

int main() {
  aot::fp_strict_mode = false;
  fp_legacy_status = false;
  test_host_scope();
  test_host_boundary();
  test_guest_run();
  test_hook_call();
  test_registry_runtime_external_call();
  test_unbracketed_host_code_does_leak();
  test_vmx_does_not_leak();
  test_fx_only_on_transition();
  std::puts("fp_host_boundaries: ok");
  return 0;
}

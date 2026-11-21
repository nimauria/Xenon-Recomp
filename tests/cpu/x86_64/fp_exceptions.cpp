// Enabled floating-point exceptions (Power ISA 4.4) in the compiled path: the
// lifter's FCommitResult and the Tier B status helpers must leave the target
// FPR and FPRF alone for an enabled invalid-operation / zero-divide exception,
// and write normally for every other combination. The cases are shared with
// the interpreter test (fp_exception_cases.hpp).
#include <cassert>
#include <cstdio>

#include "fp_exception_cases.hpp"
#include "xenon/cpu/aot_semantics.hpp"
#include "xenon/cpu/flat_memory.hpp"

using namespace xenon::cpu;

ExecutionResult fpx_run(unsigned index, CpuState& s, MemoryPort& m, RuntimeServices& r);

int main() {
  aot::fp_strict_mode = false;
  fp_legacy_status = false;
  FlatMemory mem(0x2000u, 0x200u);
  NullRuntimeServices rt;
  const auto table = fpx::cases();
  bool ok = true;
  for (unsigned n = 0; n < table.size(); ++n) {
    CpuState s{};
    fpx::prepare(table[n], s);
    const auto result = fpx_run(n, s, mem, rt);
    if (result.reason != FlowReason::Fallthrough) {
      std::fprintf(stderr, "case '%s' did not fall through\n", table[n].name);
      ok = false;
      continue;
    }
    ok = fpx::verify(table[n], s) && ok;
  }
  assert(ok && "enabled-exception behaviour");
  std::puts(ok ? "fp_exceptions: ok" : "fp_exceptions: FAILED");
  return ok ? 0 : 1;
}

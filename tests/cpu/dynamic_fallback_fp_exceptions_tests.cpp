// The enabled-floating-point-exception cases (fp_exception_cases.hpp) run
// through the dynamic fallback interpreter: it must agree with the compiled
// path (x86_64/fp_exceptions.cpp) on which instructions suppress their FPR
// write, FPRF and FPCC.
#include <cassert>
#include <cstdint>
#include <cstdio>

#include "x86_64/fp_exception_cases.hpp"
#include "xenon/cpu/aot_semantics.hpp"
#include "xenon/cpu/dynamic_fallback.hpp"
#include "xenon/memory/address_space.hpp"

using namespace xenon::cpu;
using namespace xenon::memory;

namespace {
constexpr GuestAddress kCode = 0x00640000u;
constexpr GuestAddress kReturn = 0x0064F000u;
}  // namespace

int main() {
  aot::fp_strict_mode = false;
  fp_legacy_status = false;
  AddressSpace memory;
  NullRuntimeServices runtime;
  CpuState state{};
  DynamicFallbackExecutor fallback{};
  ExecutionContext context(state, memory, runtime);
  const bool initialised = memory.initialize();
  const bool committed = memory.commit_fixed(kCode, kBasePageSize, kReadWriteExecute);
  assert(initialised && committed);
  static_cast<void>(initialised);
  static_cast<void>(committed);
  fallback.bind(context);

  bool ok = true;
  for (const auto& c : fpx::cases()) {
    memory.write32_be(kCode, c.word);
    memory.write32_be(kCode + 4u, 0x4E800020u);  // blr
    state = {};
    state.lr = kReturn;
    fpx::prepare(c, state);
    const auto result = context.try_dynamic_fallback(kCode, CompiledLookupKind::Call);
    if (!result.handled || result.result.reason != FlowReason::Return) {
      std::fprintf(stderr, "case '%s' was not executed by the fallback\n", c.name);
      ok = false;
      continue;
    }
    ok = fpx::verify(c, state) && ok;
  }
  assert(ok && "interpreter enabled-exception behaviour");
  std::puts(ok ? "dynamic_fallback_fp_exceptions: ok" : "dynamic_fallback_fp_exceptions: FAILED");
  return ok ? 0 : 1;
}

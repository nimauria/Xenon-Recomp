// Emits one native function per case of the enabled-FP-exception table
// (x86_64/fp_exception_cases.hpp), lifted by the production lifter and emitted
// by the production C++ backend, plus a dispatcher indexed by case number.
#include <fstream>
#include <iostream>

#include "../x86_64/fp_exception_cases.hpp"
#include "xenon/cpu/backend/cpp_aot.hpp"
#include "xenon/cpu/decoder.hpp"
#include "xenon/cpu/lifter.hpp"

using namespace xenon::cpu;

int main(int argc, char** argv) {
  if (argc != 2) return 2;
  std::ofstream out(argv[1]);
  if (!out) return 3;
  out << "#include <bit>\n#include <cmath>\n#include <cfenv>\n#include <cstdint>\n#include <limits>\n"
         "#include \"xenon/cpu/aot_semantics.hpp\"\nusing namespace xenon::cpu;\n";
  Decoder decoder;
  Lifter lifter;
  backend::CppAotBackend backend;
  const auto table = fpx::cases();
  for (std::size_t n = 0; n < table.size(); ++n) {
    const GuestAddress address = 0x1000u + static_cast<GuestAddress>(n) * 4u;
    const auto insn = decoder.decode(address, table[n].word);
    if (!insn.valid()) {
      std::cerr << "decode failed: " << table[n].name << "\n";
      return 4;
    }
    ir::Block block{address, {}};
    ir::Builder builder(block);
    if (!lifter.lift(insn, builder)) {
      std::cerr << "lift failed: " << table[n].name << " -> " << insn.mnemonic() << "\n";
      return 5;
    }
    out << backend.emit_function(block, "fpx_case_" + std::to_string(n)) << "\n";
  }
  out << "ExecutionResult fpx_run(unsigned index, CpuState& s, MemoryPort& m, RuntimeServices& r) {\n"
         "  switch (index) {\n";
  for (std::size_t n = 0; n < table.size(); ++n)
    out << "    case " << n << ": return fpx_case_" << n << "(s, m, r);\n";
  out << "  }\n  return {FlowReason::Trap, 0, 0};\n}\n";
  return 0;
}

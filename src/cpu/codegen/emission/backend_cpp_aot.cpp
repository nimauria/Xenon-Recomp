#include "xenon/cpu/backend/cpp_aot.hpp"

#include "cpu/codegen/emission/emission_internal.hpp"

namespace xenon::cpu::backend {

std::string alternate_entry_symbol(std::string_view function_name, GuestAddress entry) {
  std::ostringstream out;
  out << function_name << "_entry_" << std::hex << std::uppercase << entry << "_v2";
  return out.str();
}

namespace {
using namespace emission;

std::optional<std::uint64_t> constant_value(const ir::Block& block, ir::ValueId id) {
  for (const auto& insn : block.instructions) {
    if (insn.result == id && insn.op == Op::Constant) return insn.imm0;
  }
  return std::nullopt;
}

std::string local_label(GuestAddress address) {
  std::ostringstream o;
  o << "L_" << std::hex << std::uppercase << std::setw(8) << std::setfill('0') << address;
  return o.str();
}

bool has_guest_source(const Instruction& instruction) noexcept {
  return instruction.guest_opcode.valid();
}

void emit_guest_pc(std::ostringstream& out, const Instruction& instruction,
                   std::optional<GuestAddress>& current_guest,
                   std::optional<GuestAddress>& materialized_guest,
                   std::optional<GuestAddress>& materialized_next) {
  if (!has_guest_source(instruction)) return;
  current_guest = instruction.guest_address;
  const auto effect = ir::effects(instruction.op);
  const bool boundary = ir::has_effect(effect, ir::Effect::MayFault) ||
                        ir::has_effect(effect, ir::Effect::Call) ||
                        ir::has_effect(effect, ir::Effect::Trap) ||
                        ir::has_effect(effect, ir::Effect::ControlFlow) ||
                        ir::has_effect(effect, ir::Effect::Barrier) ||
                        ir::has_effect(effect, ir::Effect::Synchronization);
  if (!boundary) return;
  if (materialized_guest != current_guest) {
    materialized_guest = current_guest;
    out << "  state.cia=" << *current_guest << "u;\n";
  }
  // A load or store needs only its own address on record (a fault names
  // cia); nothing resumes from nia after one. Calls, traps, branches and
  // barriers still publish nia - their handlers continue from it - even when
  // an earlier access of the same instruction already stored cia. One store
  // instead of two before every memory access in generated code.
  const bool only_memory = !ir::has_effect(effect, ir::Effect::Call) &&
                           !ir::has_effect(effect, ir::Effect::Trap) &&
                           !ir::has_effect(effect, ir::Effect::ControlFlow) &&
                           !ir::has_effect(effect, ir::Effect::Barrier) &&
                           !ir::has_effect(effect, ir::Effect::Synchronization);
  if (only_memory || materialized_next == current_guest) return;
  materialized_next = current_guest;
  out << "  state.nia=" << static_cast<GuestAddress>(*current_guest + 4u)
      << "u;\n";
}

void emit_exit_pc(std::ostringstream& out, std::optional<GuestAddress> current_guest,
                  std::optional<GuestAddress>& materialized_guest) {
  if (!current_guest || materialized_guest == current_guest) return;
  materialized_guest = current_guest;
  out << "  state.cia=" << *current_guest << "u;\n";
}

std::optional<GuestAddress> local_fallthrough(const ir::Block& block) {
  for (const auto& edge : block.successors) {
    if (edge.local && edge.kind == ir::EdgeKind::Fallthrough) return edge.target;
  }
  return std::nullopt;
}

bool is_guaranteed_terminal(const ir::Block& block) {
  for (const auto& insn : block.instructions) {
    if (insn.op == Op::Branch || insn.op == Op::Return || insn.op == Op::Syscall)
      return true;
    if (insn.op == Op::Barrier && insn.imm0 == 4u) return true;
    if ((insn.op == Op::BranchIf || insn.op == Op::BranchIndirect) &&
        insn.imm0 == 0u && !insn.args.empty()) {
      const auto condition = constant_value(block, insn.args[0]);
      if (condition && *condition != 0u) return true;
    }
  }
  return false;
}

bool valid_cpp_identifier(std::string_view symbol) {
  if (symbol.empty()) return false;
  const auto first = static_cast<unsigned char>(symbol.front());
  if (!(std::isalpha(first) || symbol.front() == '_')) return false;
  for (const char c : symbol) {
    const auto ch = static_cast<unsigned char>(c);
    if (!(std::isalnum(ch) || c == '_')) return false;
  }
  return true;
}

// A runtime routine's name: identifiers joined by "::", optionally ending in
// one template argument list of digits ("ns::save_gpr_lr_v2<20>").
bool valid_cpp_runtime_symbol(std::string_view symbol) {
  if (const auto open = symbol.find('<'); open != std::string_view::npos) {
    if (symbol.back() != '>' || open + 2u >= symbol.size()) return false;
    for (const char c : symbol.substr(open + 1u, symbol.size() - open - 2u))
      if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    symbol = symbol.substr(0, open);
  }
  for (;;) {
    const auto separator = symbol.find("::");
    if (!valid_cpp_identifier(symbol.substr(0, separator))) return false;
    if (separator == std::string_view::npos) return true;
    symbol.remove_prefix(separator + 2u);
  }
}

bool valid_include_path(std::string_view header) {
  if (header.empty()) return false;
  for (const char c : header) {
    const auto ch = static_cast<unsigned char>(c);
    if (!(std::isalnum(ch) || c == '_' || c == '/' || c == '.' || c == '-')) return false;
  }
  return true;
}

const DirectCallBinding* find_direct_call(
    GuestAddress target, std::span<const DirectCallBinding> direct_calls) {
  for (const auto& binding : direct_calls)
    if (binding.guest_target == target) return &binding;
  return nullptr;
}

// A register save/restore helper bound with Spill info, made inline while the
// function holds its registers in locals (see DirectCallBinding::Spill): the
// same guest memory accesses as the helper in runtime_helpers.hpp, on the
// locals, with no flush/reload around them. Unlike the call, nothing here
// reads CpuState but lr.
const DirectCallBinding* find_inline_spill(
    GuestAddress target, std::span<const DirectCallBinding> direct_calls,
    const std::unordered_set<GuestAddress>& local_targets) {
  if (!t_promotion.active || local_targets.contains(target)) return nullptr;
  const auto* binding = find_direct_call(target, direct_calls);
  return binding && binding->spill != DirectCallBinding::Spill::None ? binding : nullptr;
}

bool spill_is_gpr_lr(DirectCallBinding::Spill s) {
  return s == DirectCallBinding::Spill::SaveGprLr || s == DirectCallBinding::Spill::RestoreGprLr;
}
bool spill_is_save(DirectCallBinding::Spill s) {
  using S = DirectCallBinding::Spill;
  return s == S::SaveGprLr || s == S::SaveFpr || s == S::SaveVmx || s == S::SaveVmx128;
}

// The registers a spill touches, and its base register (1 or 12).
void mark_spill_registers(const DirectCallBinding& b, std::array<bool, 32>& used_gpr,
                          std::array<bool, 32>& used_fpr, std::array<bool, 128>& used_vr) {
  using S = DirectCallBinding::Spill;
  switch (b.spill) {
    case S::SaveGprLr: case S::RestoreGprLr:
      used_gpr[1] = true;
      if (b.spill == S::SaveGprLr) used_gpr[12] = true;
      for (unsigned r = b.spill_first; r < 32u; ++r) used_gpr[r] = true;
      break;
    case S::SaveFpr: case S::RestoreFpr:
      used_gpr[1] = true;
      for (unsigned r = b.spill_first; r < 32u; ++r) used_fpr[r] = true;
      break;
    case S::SaveVmx: case S::RestoreVmx:
      used_gpr[12] = true;
      for (unsigned r = b.spill_first; r < 32u; ++r) used_vr[r] = true;
      break;
    case S::SaveVmx128: case S::RestoreVmx128:
      used_gpr[12] = true;
      for (unsigned r = b.spill_first; r < 128u; ++r) used_vr[r] = true;
      break;
    case S::None: break;
  }
}

std::string spill_address(unsigned base_gpr, std::int64_t offset) {
  std::ostringstream o;
  const auto magnitude = offset < 0 ? -offset : offset;
  o << "static_cast<GuestAddress>(" << gpr_ref(base_gpr) << (offset < 0 ? " - " : " + ")
    << "0x" << std::hex << std::uppercase << magnitude << "ull)";
  return o.str();
}

// The helper's loads or stores, in its order, as statements.
std::string spill_statements(const DirectCallBinding& b) {
  using S = DirectCallBinding::Spill;
  std::ostringstream o;
  const bool save = spill_is_save(b.spill);
  const bool vector = b.spill == S::SaveVmx || b.spill == S::RestoreVmx ||
                      b.spill == S::SaveVmx128 || b.spill == S::RestoreVmx128;
  const bool fpr = b.spill == S::SaveFpr || b.spill == S::RestoreFpr;
  const bool vmx128 = b.spill == S::SaveVmx128 || b.spill == S::RestoreVmx128;
  const unsigned base_gpr = vector ? 12u : 1u;
  const unsigned origin = vmx128 ? 64u : 14u;
  const unsigned last = vmx128 ? 127u : 31u;
  const unsigned width = vector ? 16u : 8u;
  for (unsigned r = b.spill_first; r <= last; ++r) {
    const auto address = spill_address(
        base_gpr, static_cast<std::int64_t>(b.spill_offset) +
                      static_cast<std::int64_t>((r - origin) * width));
    const auto reg = vector ? vr_ref(r) : fpr ? fpr_ref(r) : gpr_ref(r);
    if (save) o << "memory_access." << (vector ? "write128" : "write64_be") << "(" << address << ","
                << reg << "); ";
    else o << reg << "=memory_access." << (vector ? "read128" : "read64_be") << "(" << address << "); ";
  }
  if (spill_is_gpr_lr(b.spill)) {
    const auto address = spill_address(base_gpr, b.spill_link_offset);
    if (save) o << "memory_access.write32_be(" << address << ",static_cast<std::uint32_t>("
                << gpr_ref(12) << ")); ";
    else o << "state.lr=memory_access.read32_be(" << address << "); ";
  }
  return o.str();
}

// Every helper returns through lr once its moves are done.
constexpr std::string_view kSpillReturnTarget = "static_cast<GuestAddress>(state.lr & ~3ull)";

// As a call at `expected_return`: carries on unless the helper would have
// returned somewhere else (lr no longer the return address).
void emit_inline_spill_call(std::ostringstream& o, const DirectCallBinding& b,
                            GuestAddress expected_return, std::string_view indent) {
  o << indent << spill_statements(b) << "\n";
  o << indent << "{ const auto xenon_spill_target=" << kSpillReturnTarget
    << "; if(xenon_spill_target!=" << expected_return
    << "u) return {FlowReason::Return,xenon_spill_target,0}; }\n";
}

// Every call site used to inline a switch over all of the function's local
// labels to resume a guest longjmp. That made generated code O(call sites x
// labels) - about a fifth of every shard - and gave each function a dense
// goto web that MSVC optimizes super-linearly. Call sites now hand the result
// to one shared per-function block (emitted by emit_function()) with the
// identical behaviour: local targets resume with cia/nia set, anything else
// is returned to the caller.
constexpr std::string_view kLongJumpLabel = "xenon_longjump";
constexpr std::string_view kLongJumpResult = "xenon_longjump_rr";
constexpr std::string_view kLocalBranchLabel = "xenon_local_branch";
constexpr std::string_view kLocalBranchTarget = "xenon_branch_target";

std::string is_local_symbol(std::string_view local_dispatch_symbol) {
  return std::string(local_dispatch_symbol) + "_is_local";
}

void emit_longjump_dispatch(std::ostringstream& o, std::string_view rr,
                            std::string_view indent = "  ") {
  o << indent << "if(" << rr << ".reason==FlowReason::LongJump) { " << kLongJumpResult
    << "=" << rr << "; goto " << kLongJumpLabel << "; }\n";
}

// A callee ending in a tail branch returns Branch; following it here returns
// to this call site natively (see ExecutionContext::follow_tail_branches).
void emit_call_result_check(std::ostringstream& o, std::string_view rr,
                            GuestAddress expected_return,
                            std::string_view indent = "  ") {
  o << indent << "if(" << rr << ".reason==FlowReason::Branch) " << rr
    << "=context.follow_tail_branches(" << rr << ");\n";
  if (t_promotion.active) o << indent << reload_registers() << "\n";
  emit_longjump_dispatch(o, rr, indent);
  o << indent << "if(" << rr << ".reason==FlowReason::Return) { if("
    << rr << ".next_address!=" << expected_return << "u) return " << rr
    << "; } else if(" << rr << ".reason!=FlowReason::Fallthrough) return "
    << rr << ";\n";
}

// A local branch to an address at or before the branch closes a loop. Every
// such back-edge polls the thread's safepoint, so a guest thread spinning in
// one compiled function can still be suspended or terminated; forward edges
// cannot loop without passing a back-edge, so they need no poll.
bool is_back_edge(const Instruction& i, const ir::Block& block, GuestAddress target) {
  return target <= std::max<GuestAddress>(static_cast<GuestAddress>(i.guest_address),
                                          block.guest_address);
}

constexpr std::string_view kPlainSafepointPoll = "context.poll_safepoint(); ";
constexpr std::string_view kPromotedSafepointPoll =
    "if(context.safepoint_requested()) [[unlikely]] { xenon_flush(); "
    "runtime.enter_safepoint(state); xenon_reload(); } ";
std::string_view safepoint_poll() {
  return t_promotion.active ? kPromotedSafepointPoll : kPlainSafepointPoll;
}

// MSVC's global optimizer is far worse than linear in a function's size: an
// AC6 shard holding one 12,000-line dispatch function took over 15 minutes at
// /O2 and 4 s with global optimization off for that function alone, and a few
// dozen such functions made a cold AC6 preparation take hours. A function
// whose emitted body is longer than this many lines is compiled with global
// optimization off (local optimization and inlining stay on); every other
// function keeps the full command-line optimization. Other compilers are not
// affected (the pragma is MSVC's own).
constexpr std::size_t kGlobalOptimizationBodyLineLimit = 3000u;
constexpr std::string_view kReduceOptimizationBegin =
    "#if defined(_MSC_VER) && !defined(__clang__)\n#pragma optimize(\"g\", off)\n#endif\n";
constexpr std::string_view kReduceOptimizationEnd =
    "#if defined(_MSC_VER) && !defined(__clang__)\n#pragma optimize(\"\", on)\n#endif\n";

const std::string& hook_symbol(const Instruction& i, std::span<const std::string> hook_symbols) {
  if (i.imm0 >= hook_symbols.size())
    throw std::invalid_argument("CppAotBackend: host hook ordinal has no symbol");
  return hook_symbols[static_cast<std::size_t>(i.imm0)];
}

// One action of a host hook's boolean result (cpu::InstructionHookAction:
// 0 continue, 1 jump, 2 return).
void emit_hook_action(std::ostringstream& o, std::uint64_t action,
                      std::optional<GuestAddress> target, const Instruction& i,
                      const ir::Block& block,
                      const std::unordered_set<GuestAddress>& local_targets) {
  switch (action) {
    case 0: return;
    case 1:
      if (!target) throw std::invalid_argument("CppAotBackend: host hook jump has no target");
      o << "state.nia=" << *target << "u; ";
      if (local_targets.contains(*target)) {
        if (is_back_edge(i, block, *target)) o << safepoint_poll();
        o << "goto " << local_label(*target) << ";";
      } else {
        o << "return {FlowReason::Branch," << *target << "u,0};";
      }
      return;
    case 2:
      o << "const auto return_target=static_cast<GuestAddress>(state.lr & ~3ull); "
           "state.nia=return_target; return {FlowReason::Return,return_target,0};";
      return;
    default:
      throw std::invalid_argument("CppAotBackend: unknown host hook action");
  }
}

std::string emit_host_hook(const Instruction& i, const ir::Block& block,
                           const std::unordered_set<GuestAddress>& local_targets,
                           std::span<const std::string> hook_symbols) {
  const auto& symbol = hook_symbol(i, hook_symbols);
  const auto on_true = i.imm1 & 3u;
  const auto on_false = (i.imm1 >> 2u) & 3u;
  std::size_t next_target = 0;
  const auto take_target = [&]() -> std::optional<GuestAddress> {
    if (next_target >= i.args.size()) return std::nullopt;
    const auto value = constant_value(block, i.args[next_target++]);
    if (!value) return std::nullopt;
    return static_cast<GuestAddress>(*value);
  };
  std::optional<GuestAddress> true_target, false_target;
  if (on_true == 1u) true_target = take_target();
  if (on_false == 1u) false_target = take_target();

  std::ostringstream o;
  if (on_true == 0u && on_false == 0u) {
    o << "  " << flush_registers() << "aot::fp_hook_call(" << symbol << ",context); " << reload_registers() << "\n";
    return o.str();
  }
  o << "  { " << flush_registers() << "const bool xenon_hooked=aot::fp_hook_call(" << symbol << ",context); "
    << reload_registers() << "if(xenon_hooked) { ";
  emit_hook_action(o, on_true, true_target, i, block, local_targets);
  o << " } else { ";
  emit_hook_action(o, on_false, false_target, i, block, local_targets);
  o << " } }\n";
  return o.str();
}

// The expression resolving an indirect target (`guest_target`) for one site: the
// plain lookup, or - with indirect-site caching on - a lookup through a new
// per-site cache, whose declaration goes to `declaration`.
std::string indirect_lookup(std::string& declaration, std::string_view kind) {
  if (!t_promotion.cache_indirect)
    return "context.lookup_compiled(guest_target,CompiledLookupKind::" + std::string(kind) + ")";
  const auto site = "xenon_site_" + std::to_string(t_promotion.next_site++);
  declaration = "static thread_local aot::IndirectSite " + site + "; ";
  return "aot::lookup_cached(" + site + ",context,guest_target,CompiledLookupKind::" + std::string(kind) + ")";
}

std::string emit_one_in_function(const Instruction& i,
                                 const std::vector<Type>& value_types,
                                 const ir::Block& block,
                                 const std::unordered_set<GuestAddress>& local_targets,
                                 std::span<const DirectCallBinding> direct_calls,
                                 std::string_view local_dispatch_symbol,
                                 std::span<const std::string> hook_symbols) {
  if (i.op == Op::HostHook) return emit_host_hook(i, block, local_targets, hook_symbols);
  std::ostringstream o;
  if (i.op == Op::Branch) {
    const auto target = i.args.empty() ? std::optional<std::uint64_t>{} : constant_value(block, i.args[0]);
    if (target) {
      const auto guest_target = static_cast<GuestAddress>(*target);
      o << "  state.nia=" << guest_target << "u;\n";
      if (local_targets.contains(guest_target)) {
        if (is_back_edge(i, block, guest_target)) o << "  " << safepoint_poll() << "\n";
        o << "  goto " << local_label(guest_target) << ";\n";
      } else if (const auto* spill = find_inline_spill(guest_target, direct_calls, local_targets)) {
        o << "  { " << spill_statements(*spill) << "return {FlowReason::Return," << kSpillReturnTarget
          << ",0}; }\n";
      } else if (const auto* leaf = find_direct_call(guest_target, direct_calls);
                 leaf && leaf->leaf) {
        // What the caller's follow_tail_branches() would run, called here.
        o << "  { " << flush_registers() << "auto xr=" << leaf->native_symbol << "(context); "
          << reload_registers() << "return xr; }\n";
      } else {
        o << "  return {FlowReason::Branch," << guest_target << "u,0};\n";
      }
      return o.str();
    }
  }

  if (i.op == Op::Call && !i.args.empty()) {
    const auto target = constant_value(block, i.args[0]);
    if (target) {
      const auto guest_target = static_cast<GuestAddress>(*target);
      const auto expected_return = static_cast<GuestAddress>(i.guest_address + 4u);
      if (local_targets.contains(guest_target)) {
        o << "  { " << flush_registers() << "auto rr=" << local_dispatch_symbol << "(context," << guest_target << "u);\n";
        emit_call_result_check(o, "rr", expected_return, "    ");
        o << "  }\n";
        return o.str();
      }
      if (const auto* spill = find_inline_spill(guest_target, direct_calls, local_targets)) {
        o << "  {\n";
        emit_inline_spill_call(o, *spill, expected_return, "    ");
        o << "  }\n";
        return o.str();
      }
      if (const auto* binding = find_direct_call(guest_target, direct_calls)) {
        o << "  { " << flush_registers() << "auto rr=" << binding->native_symbol << "(context);\n";
        emit_call_result_check(o, "rr", expected_return, "    ");
        o << "  }\n";
        return o.str();
      }
      o << "  { ExecutionResult rr{}; " << flush_registers() << "if(auto* native=context.lookup_compiled("
        << guest_target << "u,CompiledLookupKind::Call)) rr=native(context); "
        << "else { auto fallback=context.try_dynamic_fallback(" << guest_target
        << "u,CompiledLookupKind::Call); rr=fallback.handled ? fallback.result : runtime.call("
        << guest_target << "u,state,memory); }\n";
      emit_call_result_check(o, "rr", expected_return, "    ");
      o << "  }\n";
      return o.str();
    }
  }

  if (i.op == Op::BranchIf && i.imm0 == 1 && i.args.size() >= 2) {
    const auto target = constant_value(block, i.args[1]);
    if (target) {
      const auto guest_target = static_cast<GuestAddress>(*target);
      const auto expected_return = static_cast<GuestAddress>(i.guest_address + 4u);
      o << "  if(" << arg(i,0) << ") {\n";
      if (const auto* spill = find_inline_spill(guest_target, direct_calls, local_targets)) {
        emit_inline_spill_call(o, *spill, expected_return, "    ");
        o << "  }\n";
        return o.str();
      }
      if (t_promotion.active) o << "    " << flush_registers() << "\n";
      if (local_targets.contains(guest_target)) {
        o << "    auto rr=" << local_dispatch_symbol << "(context," << guest_target << "u);\n";
      } else if (const auto* binding = find_direct_call(guest_target, direct_calls)) {
        o << "    auto rr=" << binding->native_symbol << "(context);\n";
      } else {
        o << "    ExecutionResult rr{}; if(auto* native=context.lookup_compiled("
          << guest_target << "u,CompiledLookupKind::Call)) rr=native(context); "
          << "else { auto fallback=context.try_dynamic_fallback(" << guest_target
          << "u,CompiledLookupKind::Call); rr=fallback.handled ? fallback.result : runtime.call("
          << guest_target << "u,state,memory); }\n";
      }
      emit_call_result_check(o, "rr", expected_return, "    ");
      o << "  }\n";
      return o.str();
    }
  }

  if (i.op == Op::BranchIf && i.imm0 == 0 && i.args.size() >= 2) {
    const auto target = constant_value(block, i.args[1]);
    if (target) {
      const auto guest_target = static_cast<GuestAddress>(*target);
      o << "  if(" << arg(i,0) << ") { state.nia=" << guest_target << "u; ";
      if (local_targets.contains(guest_target)) {
        if (is_back_edge(i, block, guest_target)) o << safepoint_poll();
        o << "goto " << local_label(guest_target) << "; }\n";
      } else if (const auto* spill = find_inline_spill(guest_target, direct_calls, local_targets)) {
        o << "{ " << spill_statements(*spill) << "return {FlowReason::Return," << kSpillReturnTarget
          << ",0}; } }\n";
      } else if (const auto* leaf = find_direct_call(guest_target, direct_calls);
                 leaf && leaf->leaf) {
        o << "{ " << flush_registers() << "auto xr=" << leaf->native_symbol << "(context); "
          << reload_registers() << "return xr; } }\n";
      } else {
        o << "return {FlowReason::Branch," << guest_target << "u,0}; }\n";
      }
      return o.str();
    }
  }

  if (i.op == Op::CallIndirect ||
      (i.op == Op::BranchIndirect && i.imm0 != 0u)) {
    const auto target_arg = i.op == Op::CallIndirect ? arg(i,0) : arg(i,1);
    const auto condition = i.op == Op::CallIndirect ? std::string{} : arg(i,0);
    const auto expected_return = static_cast<GuestAddress>(i.guest_address + 4u);
    if (!condition.empty()) o << "  if(" << condition << ") {\n";
    const auto indent = condition.empty() ? std::string("  ") : std::string("    ");
    o << indent << "const auto raw_target=static_cast<GuestAddress>(" << target_arg << ");\n";
    o << indent << "const auto guest_target=static_cast<GuestAddress>(raw_target & ~3u);\n";
    if (t_promotion.active) o << indent << flush_registers() << "\n";
    o << indent << "ExecutionResult rr{}; bool handled_local=false; if("
      << is_local_symbol(local_dispatch_symbol) << "(guest_target)) { rr="
      << local_dispatch_symbol << "(context,guest_target); handled_local=true; }\n";
    std::string site_declaration;
    const auto lookup = indirect_lookup(site_declaration, "Call");
    o << indent << site_declaration;
    o << indent << "if(!handled_local) { if(auto* native=" << lookup << ") rr=native(context); else { auto fallback=context.try_dynamic_fallback(guest_target,CompiledLookupKind::Call); rr=fallback.handled ? fallback.result : runtime.call(raw_target,state,memory); } }\n";
    emit_call_result_check(o, "rr", expected_return, indent);
    if (!condition.empty()) o << "  }\n";
    return o.str();
  }

  if (i.op == Op::BranchIndirect && i.imm0 == 0u && i.imm1 != 1u) {
    std::string site_declaration;
    const auto lookup = indirect_lookup(site_declaration, "Branch");
    o << "  if(" << arg(i,0) << ") { const auto guest_target=static_cast<GuestAddress>("
      << arg(i,1) << " & ~3ull); " << site_declaration << "if(" << is_local_symbol(local_dispatch_symbol)
      << "(guest_target)) { " << kLocalBranchTarget << "=guest_target; goto "
      << kLocalBranchLabel << "; } " << flush_registers() << "if(auto* native=" << lookup << ") { auto xr=native(context); " << reload_registers() << "return xr; } auto fallback=context.try_dynamic_fallback(guest_target,CompiledLookupKind::Branch); " << reload_registers() << "if(fallback.handled) return fallback.result; state.nia=guest_target; return {FlowReason::Branch,guest_target,0}; }\n";
    return o.str();
  }

  return emit_one(i, value_types);
}

} // namespace

std::string CppAotBackend::emit_function(const ir::Block& block,std::string_view name) const {
  std::ostringstream o;
  o<<"ExecutionResult "<<name<<"_v2([[maybe_unused]] ExecutionContext& context) {\n";
  o<<"  auto& state = context.state;\n";
  o<<"  auto& memory = context.memory;\n";
  o<<"  auto& runtime = context.runtime;\n";
  o<<"  auto& memory_access = context.memory_access;\n";
  std::vector<Type> value_types;
  for (const auto& i : block.instructions) if (i.result != ir::kNoValue) { if (value_types.size() <= i.result) value_types.resize(i.result + 1, Type::Void); value_types[i.result] = i.type; }
  std::optional<GuestAddress> current_guest;
  std::optional<GuestAddress> materialized_guest;
  std::optional<GuestAddress> materialized_next;
  if (block.instructions.empty() || !has_guest_source(block.instructions.front())) {
    o<<"  state.cia="<<block.guest_address<<"u;\n";
    o<<"  state.nia="<<static_cast<GuestAddress>(block.guest_address+4u)<<"u;\n";
  }
  for(const auto&i:block.instructions){
    emit_guest_pc(o,i,current_guest,materialized_guest,materialized_next);
    o<<emit_one(i,value_types);
  }
  emit_exit_pc(o,current_guest,materialized_guest);
  // Final CIA is an architectural property of the guest block, not of the
  // last IR node that survived optimization.  An optimizer may fold the last
  // guest instruction while preserving its state effect in earlier IR - so
  // this must still run even when emit_exit_pc() already materialized
  // something. But when nothing was folded, emit_exit_pc() above already
  // materialized this EXACT address (the last real guest instruction is
  // always at block.end_address-4u), and re-emitting the identical
  // "state.cia=<same value>u;" a second time is pure dead-code bloat, not a
  // second, distinct fact - guard on materialized_guest exactly as
  // emit_guest_pc()/emit_exit_pc() already do for every other redundant case.
  if (block.end_address && block.end_address >= block.guest_address + 4u) {
    const auto final_cia = static_cast<GuestAddress>(block.end_address - 4u);
    if (materialized_guest != final_cia) {
      materialized_guest = final_cia;
      o << "  state.cia=" << final_cia << "u;\n";
    }
  }
  GuestAddress fallthrough = block.end_address;
  if (!fallthrough) {
    fallthrough = current_guest ? static_cast<GuestAddress>(*current_guest + 4u)
                                : static_cast<GuestAddress>(block.guest_address + 4u);
  }
  o<<"  state.nia="<<fallthrough<<"u;\n";
  o<<"  return {FlowReason::Fallthrough,"<<fallthrough<<"u,0};\n}\n";
  o<<"ExecutionResult "<<name<<"([[maybe_unused]] CpuState& state, [[maybe_unused]] MemoryPort& memory, [[maybe_unused]] RuntimeServices& runtime) {\n";
  o<<"  ExecutionContext context(state, memory, runtime);\n";
  o<<"  return "<<name<<"_v2(context);\n}\n";
  return o.str();
}

std::string CppAotBackend::emit_translation_unit(const ir::Block& block,std::string_view name) const {
  std::ostringstream o;
  o<<"#include <bit>\n#include <cmath>\n#include <cfenv>\n#include <cstdint>\n#include <limits>\n";
  o<<"#include \"xenon/cpu/aot_semantics.hpp\"\n\n";
  o<<"using namespace xenon::cpu;\n";
  o<<emit_function(block,name);
  return o.str();
}


std::string CppAotBackend::emit_function(
    const ir::Function& function, std::string_view name,
    std::span<const DirectCallBinding> direct_calls,
    std::span<const GuestAddress> alternate_entries,
    std::span<const std::string> hook_symbols) const {
  if (function.blocks.empty()) throw std::runtime_error("CppAotBackend: empty function");

  // Register promotion for this function's emission (see the constructor);
  // the single-block path never promotes.
  struct PromotionScope {
    PromotionScope(bool on, bool cache_indirect) noexcept {
      t_promotion.active = on;
      t_promotion.cache_indirect = cache_indirect;
    }
    ~PromotionScope() { t_promotion = {}; }
  } promotion_scope(promote_registers_, cache_indirect_sites_);
  std::array<bool, 32> used_gpr{};
  std::array<bool, 32> used_fpr{};
  std::array<bool, 128> used_vr{};
  for (const auto& block : function.blocks) {
    for (const auto& i : block.instructions) {
      switch (i.op) {
        case Op::ReadGpr: case Op::WriteGpr: used_gpr[i.imm0 & 31u] = true; break;
        case Op::ReadFprBits: case Op::WriteFprBits: used_fpr[i.imm0 & 31u] = true; break;
        case Op::ReadVector: case Op::WriteVector: used_vr[i.imm0 & 127u] = true; break;
        case Op::Trap:  // its condition reads rA and rB directly
          used_gpr[(i.guest_word >> 16) & 31u] = true;
          used_gpr[(i.guest_word >> 11) & 31u] = true;
          break;
        default: break;
      }
    }
  }

  std::unordered_set<GuestAddress> local_targets;
  for (const auto& block : function.blocks) local_targets.insert(block.guest_address);
  // Register spills made inline read and write their registers as locals.
  for (const auto& block : function.blocks) {
    for (const auto& i : block.instructions) {
      std::optional<std::uint64_t> target;
      if ((i.op == Op::Call || i.op == Op::Branch) && !i.args.empty())
        target = constant_value(block, i.args[0]);
      else if (i.op == Op::BranchIf && i.args.size() >= 2 && i.imm0 <= 1u)
        target = constant_value(block, i.args[1]);
      if (!target) continue;
      if (const auto* spill = find_inline_spill(static_cast<GuestAddress>(*target),
                                                direct_calls, local_targets))
        mark_spill_registers(*spill, used_gpr, used_fpr, used_vr);
    }
  }
  for (const auto& block : function.blocks) {
    for (const auto& edge : block.successors) {
      if ((edge.kind == ir::EdgeKind::Branch || edge.kind == ir::EdgeKind::Fallthrough) &&
          edge.local && !local_targets.contains(edge.target)) {
        throw std::logic_error(
            "CppAotBackend: local control-flow edge has no materialized basic block");
      }
    }
  }

  std::ostringstream o;
  std::unordered_set<std::string> declared_symbols;
  std::unordered_set<std::string> included_headers;
  for (const auto& binding : direct_calls) {
    if (!binding.header.empty()) {
      // A runtime routine: declared by its header (a template the compiler
      // may inline), not forward-declared here.
      if (!valid_cpp_runtime_symbol(binding.native_symbol) || !valid_include_path(binding.header))
        throw std::invalid_argument("CppAotBackend: invalid runtime direct-call binding");
      if (included_headers.insert(binding.header).second)
        o << "#include \"" << binding.header << "\"\n";
      continue;
    }
    if (binding.leaf)
      throw std::invalid_argument("CppAotBackend: only runtime routines may be leaf bindings");
    if (!valid_cpp_identifier(binding.native_symbol))
      throw std::invalid_argument("CppAotBackend: invalid direct-call native symbol");
    if (declared_symbols.insert(binding.native_symbol).second)
      o << "ExecutionResult " << binding.native_symbol << "(ExecutionContext&);\n";
  }
  // Module-supplied hook routines, linked into the same module.
  for (const auto& block : function.blocks) {
    for (const auto& i : block.instructions) {
      if (i.op != Op::HostHook) continue;
      const auto& symbol = hook_symbol(i, hook_symbols);
      if (!valid_cpp_identifier(symbol))
        throw std::invalid_argument("CppAotBackend: invalid host hook symbol");
      if (declared_symbols.insert(symbol).second)
        o << (i.imm1 != 0u ? "bool " : "void ") << symbol << "(ExecutionContext&);\n";
    }
  }
  const std::string dispatch_symbol = std::string(name) + "_dispatch_v2";
  // Deterministic switch order (the set's iteration order is not).
  std::vector<GuestAddress> sorted_targets(local_targets.begin(), local_targets.end());
  std::sort(sorted_targets.begin(), sorted_targets.end());

  // Emit the blocks first so the shared long-jump / local-branch blocks and
  // the is_local() helper are only emitted for functions that use them.
  std::ostringstream body;
  for (const auto& block : function.blocks) {
    auto& o = body;
    o << local_label(block.guest_address) << ": {\n";

    std::vector<Type> value_types;
    for (const auto& i : block.instructions) {
      if (i.result != ir::kNoValue) {
        if (value_types.size() <= i.result) value_types.resize(i.result + 1, Type::Void);
        value_types[i.result] = i.type;
      }
    }

    std::optional<GuestAddress> current_guest;
    std::optional<GuestAddress> materialized_guest;
    std::optional<GuestAddress> materialized_next;
    if (block.instructions.empty() || !has_guest_source(block.instructions.front())) {
      o << "  state.cia=" << block.guest_address << "u;\n";
      o << "  state.nia=" << static_cast<GuestAddress>(block.guest_address + 4u) << "u;\n";
    }
    for (const auto& i : block.instructions) {
      emit_guest_pc(o, i, current_guest, materialized_guest, materialized_next);
      o << emit_one_in_function(i, value_types, block, local_targets, direct_calls, dispatch_symbol,
                                hook_symbols);
    }

    if (!is_guaranteed_terminal(block)) {
      emit_exit_pc(o, current_guest, materialized_guest);
      // See emit_function(const ir::Block&, ...)'s identical guard: only
      // re-emit "state.cia=" here if it differs from what emit_exit_pc()
      // (or the per-instruction loop above) already materialized - otherwise
      // this duplicates the exact same statement for the common case where
      // the optimizer folded nothing.
      if (block.end_address && block.end_address >= block.guest_address + 4u) {
        const auto final_cia = static_cast<GuestAddress>(block.end_address - 4u);
        if (materialized_guest != final_cia) {
          materialized_guest = final_cia;
          o << "  state.cia=" << final_cia << "u;\n";
        }
      }
      if (const auto fallthrough = local_fallthrough(block)) {
        o << "  state.nia=" << *fallthrough << "u;\n";
        o << "  goto " << local_label(*fallthrough) << ";\n";
      } else {
        const auto next = block.end_address
                              ? block.end_address
                              : (current_guest ? static_cast<GuestAddress>(*current_guest + 4u)
                                               : static_cast<GuestAddress>(block.guest_address + 4u));
        o << "  state.nia=" << next << "u;\n";
        o << "  return {FlowReason::Fallthrough," << next << "u,0};\n";
      }
    } else {
      // Keep the generated C++ well-formed even for IR terminals represented
      // as an always-true conditional (for example canonical blr). The host
      // compiler removes this unreachable fallback.
      const auto next = block.end_address
                            ? block.end_address
                            : (current_guest ? static_cast<GuestAddress>(*current_guest + 4u)
                                             : static_cast<GuestAddress>(block.guest_address + 4u));
      o << "  return {FlowReason::Fallthrough," << next << "u,0};\n";
    }
    o << "}\n";
  }
  const auto body_text = body.str();
  const auto uses = [&](std::string_view token) {
    return body_text.find(token) != std::string::npos;
  };
  const bool uses_longjump = uses("goto " + std::string(kLongJumpLabel) + ";");
  const bool uses_local_branch = uses("goto " + std::string(kLocalBranchLabel) + ";");
  const bool uses_is_local = uses(is_local_symbol(dispatch_symbol) + "(");
  const bool reduce_optimization =
      static_cast<std::size_t>(std::count(body_text.begin(), body_text.end(), '\n')) >
      kGlobalOptimizationBodyLineLimit;

  if (uses_is_local) {
    o << "static bool " << is_local_symbol(dispatch_symbol) << "(GuestAddress target) {\n"
      << "  switch(target) {\n";
    for (const auto target : sorted_targets) o << "    case " << target << "u:\n";
    o << "      return true;\n    default: return false;\n  }\n}\n";
  }
  if (reduce_optimization) o << kReduceOptimizationBegin;
  o << "static ExecutionResult " << dispatch_symbol << "([[maybe_unused]] ExecutionContext& context, GuestAddress entry) {\n";
  o << "  auto& state = context.state;\n";
  o << "  auto& memory = context.memory;\n";
  o << "  auto& runtime = context.runtime;\n";
  o << "  auto& memory_access = context.memory_access;\n";
  if (promote_registers_) {
    // The registers this function uses, held in locals from entry; written
    // back by xenon_flush() before anything else reads CpuState and on every
    // exit (FlushOnExit), reloaded by xenon_reload() after.
    std::ostringstream flush, reload;
    for (unsigned n = 0; n < 32u; ++n) {
      if (!used_gpr[n]) continue;
      o << "  [[maybe_unused]] std::uint64_t g" << n << "=state.gpr[" << n << "];\n";
      flush << "state.gpr[" << n << "]=g" << n << "; ";
      reload << "g" << n << "=state.gpr[" << n << "]; ";
    }
    for (unsigned n = 0; n < 32u; ++n) {
      if (!used_fpr[n]) continue;
      o << "  [[maybe_unused]] std::uint64_t fp" << n << "=state.fpr_bits[" << n << "];\n";
      flush << "state.fpr_bits[" << n << "]=fp" << n << "; ";
      reload << "fp" << n << "=state.fpr_bits[" << n << "]; ";
    }
    for (unsigned n = 0; n < 128u; ++n) {
      if (!used_vr[n]) continue;
      o << "  [[maybe_unused]] Vector128 vr" << n << "=state.vr[" << n << "];\n";
      flush << "state.vr[" << n << "]=vr" << n << "; ";
      reload << "vr" << n << "=state.vr[" << n << "]; ";
    }
    o << "  [[maybe_unused]] auto xenon_flush=[&]() noexcept { " << flush.str() << "};\n";
    o << "  [[maybe_unused]] auto xenon_reload=[&]() noexcept { " << reload.str() << "};\n";
    o << "  const aot::FlushOnExit<decltype(xenon_flush)> xenon_flush_on_exit{xenon_flush};\n";
  }
  if (uses_longjump) o << "  ExecutionResult " << kLongJumpResult << "{};\n";
  if (uses_local_branch) o << "  GuestAddress " << kLocalBranchTarget << "{};\n";
  o << "  switch(entry) {\n";
  for (const auto target : sorted_targets)
    o << "    case " << target << "u: goto " << local_label(target) << ";\n";
  o << "    default: return {FlowReason::Trap,entry,0x80000003u};\n  }\n";
  o << body_text;
  if (uses_longjump) {
    o << kLongJumpLabel << ":\n  switch(" << kLongJumpResult << ".next_address) {\n";
    for (const auto target : sorted_targets) {
      o << "    case " << target << "u: state.cia=" << target << "u; state.nia="
        << static_cast<GuestAddress>(target + 4u) << "u; goto " << local_label(target)
        << ";\n";
    }
    o << "    default: return " << kLongJumpResult << ";\n  }\n";
  }
  if (uses_local_branch) {
    // An indirect local branch may go backwards (a jump table inside a loop).
    o << kLocalBranchLabel << ":\n  " << safepoint_poll() << "\n  switch("
      << kLocalBranchTarget << ") {\n";
    for (const auto target : sorted_targets) {
      o << "    case " << target << "u: state.nia=" << target << "u; goto "
        << local_label(target) << ";\n";
    }
    o << "    default: return {FlowReason::Trap," << kLocalBranchTarget
      << ",0x80000003u};\n  }\n";
  }
  o << "}\n";
  if (reduce_optimization) o << kReduceOptimizationEnd;
  o << "ExecutionResult " << name << "_v2([[maybe_unused]] ExecutionContext& context) {\n";
  o << "  return " << dispatch_symbol << "(context," << function.guest_address << "u);\n}\n";
  for (const auto entry : alternate_entries) {
    if (entry == function.guest_address) continue;
    if (!local_targets.contains(entry))
      throw std::invalid_argument("CppAotBackend: alternate entry has no local basic block");
    o << "ExecutionResult " << alternate_entry_symbol(name, entry)
      << "([[maybe_unused]] ExecutionContext& context) {\n";
    o << "  return " << dispatch_symbol << "(context," << entry << "u);\n}\n";
  }
  o << "ExecutionResult " << name
    << "([[maybe_unused]] CpuState& state, [[maybe_unused]] MemoryPort& memory, "
       "[[maybe_unused]] RuntimeServices& runtime) {\n";
  o << "  ExecutionContext context(state, memory, runtime);\n";
  o << "  return " << name << "_v2(context);\n}\n";
  return o.str();
}

std::vector<GuestAddress> CppAotBackend::static_call_targets(
    const ir::Function& function) {
  std::unordered_set<GuestAddress> local_targets;
  for (const auto& block : function.blocks) local_targets.insert(block.guest_address);
  std::vector<GuestAddress> targets;
  for (const auto& block : function.blocks) {
    for (const auto& i : block.instructions) {
      std::optional<std::uint64_t> target;
      if (i.op == Op::Call && !i.args.empty()) {
        target = constant_value(block, i.args[0]);
      } else if (i.op == Op::BranchIf && i.imm0 == 1 && i.args.size() >= 2) {
        target = constant_value(block, i.args[1]);
      }
      if (!target) continue;
      const auto guest_target = static_cast<GuestAddress>(*target);
      if (!local_targets.contains(guest_target)) targets.push_back(guest_target);
    }
  }
  std::sort(targets.begin(), targets.end());
  targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
  return targets;
}

std::vector<GuestAddress> CppAotBackend::static_tail_branch_targets(
    const ir::Function& function) {
  std::unordered_set<GuestAddress> local_targets;
  for (const auto& block : function.blocks) local_targets.insert(block.guest_address);
  std::vector<GuestAddress> targets;
  for (const auto& block : function.blocks) {
    for (const auto& i : block.instructions) {
      std::optional<std::uint64_t> target;
      if (i.op == Op::Branch && !i.args.empty()) {
        target = constant_value(block, i.args[0]);
      } else if (i.op == Op::BranchIf && i.imm0 == 0 && i.args.size() >= 2) {
        target = constant_value(block, i.args[1]);
      }
      if (!target) continue;
      const auto guest_target = static_cast<GuestAddress>(*target);
      if (!local_targets.contains(guest_target)) targets.push_back(guest_target);
    }
  }
  std::sort(targets.begin(), targets.end());
  targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
  return targets;
}

std::string CppAotBackend::emit_translation_unit(
    const ir::Function& function, std::string_view name,
    std::span<const DirectCallBinding> direct_calls,
    std::span<const GuestAddress> alternate_entries,
    std::span<const std::string> hook_symbols) const {
  std::ostringstream o;
  o << "#include <bit>\n#include <cmath>\n#include <cfenv>\n#include <cstdint>\n#include <limits>\n";
  o << "#include \"xenon/cpu/aot_semantics.hpp\"\n\n";
  o << "using namespace xenon::cpu;\n";
  o << emit_function(function, name, direct_calls, alternate_entries, hook_symbols);
  return o.str();
}

} // namespace xenon::cpu::backend

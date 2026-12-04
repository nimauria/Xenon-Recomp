// Revision mapping: carrying a module's hints from one executable revision of
// a title to another (AC6 US retail -> Europe Rev 1 is the real case).
//
// Synthetic revisions: the target inserts code before and between functions
// (so every branch displacement changes), swaps the order of two look-alike
// thunks and changes their `this` adjustment, as a later build with a grown
// class layout does.

#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <vector>

#include "xenon/recomp/revision_mapping.hpp"

using namespace xenon::recomp;

namespace {

constexpr std::uint32_t kBase = 0x82000000u;
constexpr std::uint32_t kBlr = 0x4E800020u;

// Distinct immediate-free words (or rA,rS,rB), so anchors are unique.
std::uint32_t distinct(std::uint32_t i) { return 0x7C000378u | ((i >> 5u) & 31u) << 16u | (i & 31u) << 11u; }
std::uint32_t branch(std::uint32_t from, std::uint32_t to, bool link) {
  return 0x48000000u | ((to - from) & 0x03FFFFFCu) | (link ? 1u : 0u);
}
std::uint32_t addi_r3(std::int16_t value) { return 0x38630000u | static_cast<std::uint16_t>(value); }

xenon::xbox::XexImage image(const std::vector<std::uint32_t>& words) {
  xenon::xbox::XexImage image{};
  xenon::xbox::XexSection text{};
  text.name = ".text";
  text.virtual_address = kBase;
  text.virtual_size = static_cast<std::uint32_t>(words.size() * 4u);
  text.executable = true;
  for (const auto word : words)
    for (int shift = 24; shift >= 0; shift -= 8)
      text.bytes.push_back(static_cast<std::byte>(word >> shift));
  image.sections.push_back(std::move(text));
  return image;
}

std::uint32_t at(std::size_t index) { return kBase + static_cast<std::uint32_t>(index * 4u); }

// Adds a read-only data section holding a table of pointers to code words.
void add_pointer_table(xenon::xbox::XexImage& image, const std::vector<std::size_t>& indices) {
  xenon::xbox::XexSection data{};
  data.name = ".rdata";
  data.virtual_address = kBase + 0x100000u;
  data.virtual_size = static_cast<std::uint32_t>(indices.size() * 4u);
  for (const auto index : indices)
    for (int shift = 24; shift >= 0; shift -= 8) data.bytes.push_back(static_cast<std::byte>(at(index) >> shift));
  image.sections.push_back(std::move(data));
}

std::uint32_t lwz_r3(std::int16_t offset) { return 0x80630000u | static_cast<std::uint16_t>(offset); }

// Regression (AC6 US retail -> Title Update 2: two getters landed on one
// address): sibling functions that differ only in a field offset swap places.
// A window running from the shared code before one of them into it, or from it
// into the code after, is unique after masking and paired it with the other;
// extension did the same.
void test_siblings_are_not_paired_across_a_boundary() {
  std::vector<std::uint32_t> source, target;
  const auto block = [](std::vector<std::uint32_t>& out, std::uint32_t seed, std::size_t words) {
    for (std::uint32_t i = 0; i < words; ++i) out.push_back(distinct(seed + i));
    out.push_back(kBlr);
    out.push_back(0u);
  };
  // A getter: loads its field, then tail-calls the first block.
  const auto getter = [](std::vector<std::uint32_t>& out, std::int16_t offset) {
    out.push_back(lwz_r3(offset));
    out.push_back(distinct(900));
    out.push_back(branch(at(out.size()), at(0), false));
    out.push_back(0u);
    return out.size() - 4u;
  };
  block(source, 1, 30);
  block(target, 1, 30);
  const auto s_first = getter(source, 0x14);
  const auto t_second = getter(target, 0x20);
  const auto s_middle = source.size(), t_middle = target.size();
  block(source, 101, 30);
  block(target, 101, 30);
  block(source, 201, 30);
  block(target, 201, 30);
  const auto s_second = getter(source, 0x20);
  const auto t_first = getter(target, 0x14);
  block(source, 301, 30);
  block(target, 301, 30);

  const auto map = RevisionAddressMap::build(image(source), image(target));
  assert(map.translate(at(0)) == at(0));
  assert(map.translate(at(s_middle)) == at(t_middle));
  // Neither getter is paired with the other.
  assert(!map.translate(at(s_first)) || map.translate(at(s_first)) == at(t_first));
  assert(!map.translate(at(s_second)) || map.translate(at(s_second)) == at(t_second));
  // Each is found where its own offset went.
  assert(map.translate_entry(at(s_first)) == at(t_first));
  assert(map.translate_entry(at(s_second)) == at(t_second));
  assert(!map.same_function(at(s_first), at(s_second)));

  xenon::recomp::analysis::AnalysisHintSetV2 hints{};
  hints.functions = {{.address = at(s_first), .name = "first"}, {.address = at(s_second), .name = "second"}};
  HintPortReport report;
  const auto ported = port_hint_set(hints, map, xenon::xbox::XexEffectiveIdentity{}, report);
  assert(ported.functions.size() == 2 && report.unmapped.empty());
  assert(ported.functions[0].address == at(t_first) && ported.functions[1].address == at(t_second));
}

// A later build may keep one copy of identical functions, or only one of two
// different ones: the folded pair is one hint, and two different functions
// never land on one address.
void test_two_hints_never_land_on_one_address() {
  for (const std::int16_t second_offset : {std::int16_t{0x14}, std::int16_t{0x20}}) {
    std::vector<std::uint32_t> source, target;
    const auto block = [](std::vector<std::uint32_t>& out, std::uint32_t seed) {
      for (std::uint32_t i = 0; i < 30; ++i) out.push_back(distinct(seed + i));
      out.push_back(kBlr);
      out.push_back(0u);
    };
    const auto getter = [](std::vector<std::uint32_t>& out, std::int16_t offset) {
      out.push_back(lwz_r3(offset));
      out.push_back(branch(at(out.size()), at(0), false));
      out.push_back(0u);
      return out.size() - 3u;
    };
    block(source, 1);
    block(target, 1);
    const auto s_first = getter(source, 0x14);
    block(source, 101);
    block(target, 101);
    const auto s_second = getter(source, second_offset);
    block(source, 201);
    // The target keeps a single getter, with a third offset.
    const auto t_only = getter(target, 0x30);
    block(target, 201);

    const auto map = RevisionAddressMap::build(image(source), image(target));
    assert(map.translate_entry(at(s_first)) == at(t_only));
    assert(map.translate_entry(at(s_second)) == at(t_only));
    assert(map.same_function(at(s_first), at(s_second)) == (second_offset == 0x14));

    xenon::recomp::analysis::AnalysisHintSetV2 hints{};
    hints.functions = {{.address = at(s_first), .name = "first"}, {.address = at(s_second), .name = "second"}};
    HintPortReport report;
    const auto ported = port_hint_set(hints, map, xenon::xbox::XexEffectiveIdentity{}, report);
    if (second_offset == 0x14) {
      assert(ported.functions.size() == 1 && ported.functions[0].address == at(t_only));
      assert(report.mapped == 2 && report.unmapped.empty());
    } else {
      assert(ported.functions.empty());
      assert(report.mapped == 0 && report.unmapped.size() == 2);
    }
  }
}

// Regression (same pair of executables): two tail-call stubs and the prologue
// after them are unique after masking, and put that prologue - and so the
// function's entry - in front of a different function.
void test_a_shared_prologue_does_not_place_a_function() {
  constexpr std::uint32_t kPrologue[] = {0x7D8802A6u, 0x9181FFF8u, 0xFBE1FFF0u, 0x9421FFA0u};
  std::vector<std::uint32_t> source, target;
  const auto block = [](std::vector<std::uint32_t>& out, std::uint32_t seed, std::size_t words) {
    for (std::uint32_t i = 0; i < words; ++i) out.push_back(distinct(seed + i));
    out.push_back(kBlr);
    out.push_back(0u);
  };
  const auto stubs = [](std::vector<std::uint32_t>& out) {
    for (int i = 0; i < 2; ++i) {
      out.push_back(addi_r3(4));
      out.push_back(branch(at(out.size()), at(0), false));
    }
  };
  const auto function = [&](std::vector<std::uint32_t>& out, std::uint32_t seed, std::size_t words) {
    const auto entry = out.size();
    out.insert(out.end(), std::begin(kPrologue), std::end(kPrologue));
    block(out, seed, words);
    return entry;
  };
  // Source: the stubs precede the long function; the short one stands alone.
  block(source, 1, 30);
  const auto s_short = function(source, 600, 20);
  block(source, 101, 30);
  stubs(source);
  const auto s_long = function(source, 200, 60);
  block(source, 301, 30);
  // Target: the link put them in front of the short one instead.
  block(target, 1, 30);
  block(target, 101, 30);
  stubs(target);
  const auto t_short = function(target, 600, 20);
  block(target, 301, 30);
  const auto t_long = function(target, 200, 60);
  block(target, 401, 30);

  const auto map = RevisionAddressMap::build(image(source), image(target));
  assert(map.translate(at(s_short)) == at(t_short));
  assert(map.translate(at(s_long)) == at(t_long));
}

// Regression (same pair of executables): virtual dispatchers that nothing
// calls directly, with no padding before them and no prologue, differ only in
// a field offset and a table address. Only the pointer tables in data say
// where they begin; without that, extension ran from the function before one
// of them straight into its sibling.
void test_pointer_tables_mark_where_functions_begin() {
  std::vector<std::uint32_t> source, target;
  const auto block = [](std::vector<std::uint32_t>& out, std::uint32_t seed) {
    for (std::uint32_t i = 0; i < 30; ++i) out.push_back(distinct(seed + i));
    out.push_back(kBlr);
  };
  const auto dispatcher = [](std::vector<std::uint32_t>& out, std::uint16_t offset, std::uint16_t table) {
    const auto entry = out.size();
    out.insert(out.end(), {0x81640000u, 0x3D408268u, 0x81240000u | offset, 0x394A0000u | table, 0x7D6B502Eu,
                           0x7D6903A6u, 0x4E800420u, 0u});
    return entry;
  };
  block(source, 1);
  block(target, 1);
  const auto s_first = dispatcher(source, 0xC, 0xA208);
  const auto t_second = dispatcher(target, 0x8, 0xA1D0);
  block(source, 101);
  block(target, 101);
  source.push_back(0u);
  target.push_back(0u);
  const auto s_second = dispatcher(source, 0x8, 0xA1D0);
  const auto t_first = dispatcher(target, 0xC, 0xA208);
  block(source, 201);
  block(target, 201);
  // Two more that differ only in the table address, which linking moves, and
  // that the later build keeps somewhere else: nothing can tell which is
  // which.
  const auto s_twin_a = dispatcher(source, 0x40, 0x1000);
  block(source, 301);
  block(target, 301);
  const auto s_twin_b = dispatcher(source, 0x40, 0x2000);
  block(source, 401);
  block(target, 401);
  // A second such pair, one of which stays between the same neighbours: that
  // accounts for it, and leaves the other one counterpart.
  const auto s_kept = dispatcher(source, 0x60, 0x3000);
  const auto t_kept = dispatcher(target, 0x60, 0x3000);
  block(source, 451);
  block(target, 451);
  const auto s_moved = dispatcher(source, 0x60, 0x4000);
  block(source, 601);
  block(target, 601);
  block(target, 501);  // only in the later build
  const auto t_twin_b = dispatcher(target, 0x40, 0x2000);
  const auto t_twin_a = dispatcher(target, 0x40, 0x1000);
  const auto t_moved = dispatcher(target, 0x60, 0x4000);

  auto source_image = image(source);
  auto target_image = image(target);
  add_pointer_table(source_image, {s_first, s_second, s_twin_a, s_twin_b, s_kept, s_moved});
  add_pointer_table(target_image, {t_second, t_first, t_twin_b, t_twin_a, t_kept, t_moved});
  const auto map = RevisionAddressMap::build(source_image, target_image);
  assert(map.translate(at(0)) == at(0));
  // The indirect jump of each goes to its own counterpart or nowhere.
  assert(!map.translate(at(s_first + 6)) || map.translate(at(s_first + 6)) == at(t_first + 6));
  assert(!map.translate(at(s_second + 6)) || map.translate(at(s_second + 6)) == at(t_second + 6));
  assert(map.translate_entry(at(s_first)) == at(t_first));
  assert(map.translate_entry(at(s_second)) == at(t_second));
  assert(!map.translate_entry(at(s_twin_a)) && !map.translate_entry(at(s_twin_b)));
  assert(map.translate_entry(at(s_kept)) == at(t_kept));
  assert(map.translate_entry(at(s_moved)) == at(t_moved));

  // An indirect call follows the function it is in; a twin's is left behind.
  xenon::recomp::analysis::AnalysisHintSetV2 hints{};
  xenon::recomp::analysis::KnownIndirectCall call{};
  call.callsite = at(s_first + 6);
  hints.indirect_calls.push_back(call);
  call.callsite = at(s_twin_a + 6);
  hints.indirect_calls.push_back(call);
  HintPortReport report;
  const auto ported = port_hint_set(hints, map, xenon::xbox::XexEffectiveIdentity{}, report);
  assert(ported.indirect_calls.size() == 1 && ported.indirect_calls[0].callsite == at(t_first + 6));
  assert(report.unmapped.size() == 1);
}

}  // namespace

int main() {
  test_a_shared_prologue_does_not_place_a_function();
  test_pointer_tables_mark_where_functions_begin();
  test_siblings_are_not_paired_across_a_boundary();
  test_two_hints_never_land_on_one_address();
  // The relocation-insensitive form keeps opcodes and registers, drops
  // displacements and address immediates.
  assert(relocation_insensitive_word(0x48001234u) == relocation_insensitive_word(0x48005678u));
  assert(relocation_insensitive_word(0x48001235u) != relocation_insensitive_word(0x48001234u));  // bl vs b
  assert(relocation_insensitive_word(0x3D608201u) == relocation_insensitive_word(0x3D608209u));  // lis
  assert(relocation_insensitive_word(0x7C000378u) == 0x7C000378u);

  // Source: function A (40 words, calls thunk1 at A[10]), thunk1 (b A[0]),
  // thunk2 (b A[5], called by nothing), function B (40 words).
  std::vector<std::uint32_t> source;
  for (std::uint32_t i = 0; i < 40; ++i) source.push_back(distinct(1 + i));
  const std::size_t s_thunk1 = 40, s_thunk2 = 42, s_b = 44;
  source[10] = branch(at(10), at(s_thunk1), true);
  source[39] = 0x4E800020u;  // blr
  source.push_back(addi_r3(-832));
  source.push_back(branch(at(41), at(0), false));
  source.push_back(addi_r3(-832));
  source.push_back(branch(at(43), at(5), false));
  for (std::uint32_t i = 0; i < 40; ++i) source.push_back(distinct(101 + i));

  // Target: two inserted words, A, the thunks swapped with -840, three
  // inserted words, B.
  std::vector<std::uint32_t> target = {distinct(500), distinct(501)};
  const std::size_t t_a = 2, t_thunk2 = 42, t_thunk1 = 44, t_b = 49;
  for (std::uint32_t i = 0; i < 40; ++i) target.push_back(distinct(1 + i));
  target[t_a + 10] = branch(at(t_a + 10), at(t_thunk1), true);
  target[t_a + 39] = 0x4E800020u;
  target.push_back(addi_r3(-840));
  target.push_back(branch(at(43), at(t_a + 5), false));
  target.push_back(addi_r3(-840));
  target.push_back(branch(at(45), at(t_a), false));
  for (std::uint32_t i = 0; i < 3; ++i) target.push_back(distinct(600 + i));
  for (std::uint32_t i = 0; i < 40; ++i) target.push_back(distinct(101 + i));

  const auto map = RevisionAddressMap::build(image(source), image(target));
  assert(map.source_words() == source.size());

  // Aligned code translates despite the shifted branches.
  assert(map.translate(at(0)) == at(t_a));
  assert(map.translate(at(10)) == at(t_a + 10));
  assert(map.translate(at(s_b)) == at(t_b));
  assert(map.translate(at(s_b + 39)) == at(t_b + 39));
  assert(!map.translate(at(s_b + 40)));  // past the end
  assert(!map.translate(at(1) + 2u));    // not an instruction

  // Extension past A must not pair thunk1 with thunk2, which now sits in its
  // place: thunk1 branches to A[0], the word there branches to A[5].
  assert(!map.translate(at(s_thunk1)));
  assert(!map.translate(at(s_thunk2)));

  // thunk1 is placed by its caller, thunk2 (no callers) by its body: the
  // one target thunk whose branch lands where A[5] maps. Neither matches
  // exactly (-832 vs -840), as after a class layout change.
  assert(map.translate_entry(at(s_thunk1)) == at(t_thunk1));
  assert(map.translate_entry(at(s_thunk2)) == at(t_thunk2));
  assert(!map.translate_entry(kBase + 0x10000u));  // outside the code

  // Porting a hint set: code addresses translate, data does not, and every
  // hint left behind is reported.
  xenon::recomp::analysis::AnalysisHintSetV2 hints{};
  hints.functions = {{.address = at(0), .end = at(40), .name = "a"},
                     {.address = at(s_thunk1), .name = "thunk1"},
                     {.address = at(s_thunk2), .name = "thunk2"},
                     {.address = at(s_b), .name = "b"}};
  xenon::recomp::analysis::SwitchTableHint table{};
  table.site = at(20);
  table.table_address = 0x82100000u;
  table.entry_count = 4;
  hints.switches.push_back(table);
  xenon::recomp::analysis::HookDeclaration hook{};
  hook.address = at(3);
  hook.kind = xenon::recomp::analysis::HookKind::Instruction;
  hook.symbol = "probe";
  hook.on_true = xenon::recomp::analysis::HookAction::Jump;
  hook.jump_on_true = at(7);
  xenon::recomp::analysis::HookDeclaration lost = hook;
  lost.address = kBase + 0x10000u;
  hints.hooks = {hook, lost};
  xenon::xbox::XexEffectiveIdentity identity{};
  identity.media_id = 0x0379EFB3u;

  HintPortReport report;
  const auto ported = port_hint_set(hints, map, identity, report);
  assert(ported.identity.media_id == 0x0379EFB3u);
  assert(ported.functions.size() == 4);
  assert(ported.functions[0].address == at(t_a) && ported.functions[0].end == at(t_a + 40));
  assert(ported.functions[1].address == at(t_thunk1));
  assert(ported.functions[2].address == at(t_thunk2));
  assert(ported.functions[3].address == at(t_b));
  assert(report.by_reference == 2);
  assert(ported.switches.empty());  // the table is data
  assert(ported.hooks.size() == 1);
  assert(ported.hooks[0].address == at(t_a + 3) && ported.hooks[0].jump_on_true == at(t_a + 7));
  assert(report.mapped == 5);
  assert(report.unmapped.size() == 2);
  std::cout << "revision mapping tests passed\n";
  return 0;
}

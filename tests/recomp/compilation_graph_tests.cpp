// Regression tests for the generated-code deduplication / shard ownership
// fix. These exercise the actual production bug that made a real title's
// (Ace Combat 6) generated module fail to compile with MSVC C2084 "function
// already has a body" errors: generate_project()'s per-function codegen
// cache was keyed ONLY by a content hash of guest instruction bytes, with no
// dependency on which guest address (and therefore which generated C++
// name) those bytes belonged to. Two different, unrelated functions with
// byte-identical machine code - extremely common for trivial stub bodies
// such as a bare `blr` across a real title's tens of thousands of functions
// - collided on that hash: whichever function reached the shared cache path
// first "won", and every other colliding function silently inherited the
// first function's own emitted text (defining the first function's symbols
// a second time under a different shard slot) instead of its own, while its
// own symbols were never emitted at all despite registry.cpp still
// declaring and referencing them.
//
// Uses the same small hand-built synthetic XEX technique as
// tests/recomp/recomp_driver_tests.cpp and
// tests/recomp/analysis_v2_consumption_tests.cpp.

#include <algorithm>
#include <cassert>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

#include "xenon/recomp/driver.hpp"
#include "xenon/recomp/compilation_graph.hpp"
#include "xenon/recomp/worker_pool.hpp"
#include "xenon/recomp/shard_plan.hpp"
#include <cmath>
#include <set>
#include <array>
#include <chrono>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace xenon::recomp;
using namespace xenon::recomp::analysis;
namespace xbox = xenon::xbox;

namespace {

void be32(std::vector<std::byte>& bytes, std::size_t offset, std::uint32_t value) {
  bytes[offset] = static_cast<std::byte>(value >> 24);
  bytes[offset + 1] = static_cast<std::byte>(value >> 16);
  bytes[offset + 2] = static_cast<std::byte>(value >> 8);
  bytes[offset + 3] = static_cast<std::byte>(value);
}

void le16(std::vector<std::byte>& bytes, std::size_t offset, std::uint16_t value) {
  bytes[offset] = static_cast<std::byte>(value);
  bytes[offset + 1] = static_cast<std::byte>(value >> 8);
}

void le32(std::vector<std::byte>& bytes, std::size_t offset, std::uint32_t value) {
  bytes[offset] = static_cast<std::byte>(value);
  bytes[offset + 1] = static_cast<std::byte>(value >> 8);
  bytes[offset + 2] = static_cast<std::byte>(value >> 16);
  bytes[offset + 3] = static_cast<std::byte>(value >> 24);
}

constexpr std::uint32_t kLoadAddress = 0x80000000u;
constexpr std::uint32_t kTextRva = 0x10000u;
constexpr std::uint32_t kDataRva = 0x20000u;

std::vector<std::byte> make_xex(const std::vector<std::uint32_t>& text_words, std::size_t data_size) {
  constexpr std::size_t header = 0x300;
  constexpr std::size_t security = 0x20;
  constexpr std::size_t pe = 0x380;
  constexpr std::size_t coff = pe + 4;
  constexpr std::size_t optional = coff + 20;
  constexpr std::size_t section = optional + 0xE0;
  constexpr std::size_t text_raw = kTextRva;
  const std::size_t data_raw = kDataRva;
  const std::size_t file_size = header + data_raw + std::max<std::size_t>(data_size, 0x10);

  std::vector<std::byte> bytes(file_size, std::byte{0});
  bytes[0] = std::byte{'X'}; bytes[1] = std::byte{'E'};
  bytes[2] = std::byte{'X'}; bytes[3] = std::byte{'2'};
  be32(bytes, 8, static_cast<std::uint32_t>(header));
  be32(bytes, 0x10, static_cast<std::uint32_t>(security));
  be32(bytes, 0x14, 0);

  be32(bytes, security + 0x000, 0x184);
  be32(bytes, security + 0x004, static_cast<std::uint32_t>(bytes.size() - header));
  be32(bytes, security + 0x110, kLoadAddress);

  bytes[header] = std::byte{'M'}; bytes[header + 1] = std::byte{'Z'};
  le32(bytes, header + 0x3C, static_cast<std::uint32_t>(pe - header));
  bytes[pe] = std::byte{'P'}; bytes[pe + 1] = std::byte{'E'};
  le16(bytes, coff, 0x14C);
  le16(bytes, coff + 2, 2);
  le16(bytes, coff + 0x10, 0xE0);
  le16(bytes, coff + 0x12, 0x0102);
  le16(bytes, optional, 0x10B);
  le32(bytes, optional + 0x10, kTextRva);
  le32(bytes, optional + 0x1C, kLoadAddress);
  le32(bytes, optional + 0x38, kDataRva + 0x10000u);

  bytes[section + 0] = std::byte{'.'}; bytes[section + 1] = std::byte{'t'};
  bytes[section + 2] = std::byte{'e'}; bytes[section + 3] = std::byte{'x'};
  bytes[section + 4] = std::byte{'t'};
  const auto text_size = static_cast<std::uint32_t>(text_words.size() * 4u + 0x40u);
  le32(bytes, section + 4, text_size);
  le32(bytes, section + 0xC, kTextRva);
  le32(bytes, section + 0x10, text_size);
  le32(bytes, section + 0x14, static_cast<std::uint32_t>(text_raw));
  le32(bytes, section + 0x24, 0x60000020);

  const std::size_t data_section = section + 0x28;
  bytes[data_section + 0] = std::byte{'.'}; bytes[data_section + 1] = std::byte{'d'};
  bytes[data_section + 2] = std::byte{'a'}; bytes[data_section + 3] = std::byte{'t'};
  bytes[data_section + 4] = std::byte{'a'};
  const auto data_section_size = static_cast<std::uint32_t>(std::max<std::size_t>(data_size, 0x10));
  le32(bytes, data_section + 4, data_section_size);
  le32(bytes, data_section + 0xC, kDataRva);
  le32(bytes, data_section + 0x10, data_section_size);
  le32(bytes, data_section + 0x14, static_cast<std::uint32_t>(data_raw));
  le32(bytes, data_section + 0x24, 0xC0000040);

  const std::size_t text_file_base = header + text_raw;
  for (std::size_t i = 0; i < text_words.size(); ++i) be32(bytes, text_file_base + i * 4u, text_words[i]);

  return bytes;
}

constexpr std::uint32_t kBlr = 0x4E800020u;

// I-form branch (opcode 18): `offset` is the byte displacement from this
// instruction's own address to its target; `link` sets LK (a `bl`).
std::uint32_t branch_word(std::int32_t offset, bool link) {
  return 0x48000000u | (static_cast<std::uint32_t>(offset) & 0x03FFFFFCu) | (link ? 1u : 0u);
}

std::string hex_of(std::uint32_t address) {
  std::ostringstream out;
  out << std::hex << address;
  return out.str();
}

std::size_t occurrences(const std::string& haystack, const std::string& needle) {
  std::size_t count = 0, pos = 0;
  while ((pos = haystack.find(needle, pos)) != std::string::npos) { ++count; pos += needle.size(); }
  return count;
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream input(path, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(input), {});
}

std::string read_all_shards(const std::filesystem::path& output) {
  std::string text;
  for (const auto& entry : std::filesystem::directory_iterator(output / "functions")) {
    if (entry.path().extension() != ".cpp") continue;
    std::ifstream source(entry.path());
    text.append(std::istreambuf_iterator<char>(source), {});
  }
  return text;
}

// Sets (or, for nullptr, removes) an environment variable for this process.
void set_environment(const char* name, const char* value) {
#if defined(_WIN32)
  _putenv_s(name, value ? value : "");
#else
  if (value) setenv(name, value, 1);
  else unsetenv(name);
#endif
}

struct Fixture {
  std::filesystem::path root;
  std::filesystem::path input;
  std::filesystem::path output;
};

Fixture make_fixture(const std::string& name, const std::vector<std::byte>& xex_bytes) {
  Fixture fixture;
  fixture.root = std::filesystem::temp_directory_path() / ("xenon_graph_" + name);
  std::filesystem::remove_all(fixture.root);
  std::filesystem::create_directories(fixture.root);
  fixture.input = fixture.root / "fixture.xex";
  fixture.output = fixture.root / "generated";
  std::ofstream(fixture.input, std::ios::binary)
      .write(reinterpret_cast<const char*>(xex_bytes.data()), static_cast<std::streamsize>(xex_bytes.size()));
  return fixture;
}

// Regression test for shard_max_bytes (byte-size shard budget, an
// alternative to the fixed-function-count default that produced wildly
// uneven shards on a real title - see gracemeria_recomp.cpp). Self-
// calibrates against the actual measured per-function generated size rather
// than a hardcoded byte count, so it stays correct if the C++ AOT backend's
// emitted boilerplate ever changes size.
// True off Windows (no MAX_PATH), and on Windows when the system-wide
// LongPathsEnabled policy is set.
bool windows_long_path_policy_enabled() {
#if defined(_WIN32)
  DWORD value = 0;
  DWORD size = sizeof(value);
  return RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\FileSystem",
                      L"LongPathsEnabled", RRF_RT_REG_DWORD, nullptr, &value,
                      &size) == ERROR_SUCCESS &&
         value != 0;
#else
  return true;
#endif
}

void test_shard_byte_budget() {
  const auto xex = make_xex(
      {branch_word(12, true), branch_word(16, true), kBlr, 0x38600001, kBlr, 0x38600002, kBlr}, 0x40);

  // Baseline: one function per shard tells us each function's own generated
  // size with no bundling involved.
  const auto baseline = make_fixture("shard_budget_baseline", xex);
  DriverOptions baseline_options;
  baseline_options.input = baseline.input;
  baseline_options.output = baseline.output;
  baseline_options.graph_cache = baseline.root / "cas";
  baseline_options.shard_function_count = 1;
  baseline_options.analysis_jobs = 1;
  baseline_options.codegen_jobs = 1;
  std::string error;
  AnalysisReport baseline_report;
  assert(load_and_analyze(baseline_options, baseline_report, error));
  assert(baseline_report.functions.size() == 3);
  assert(generate_project(baseline_options, baseline_report, error));
  std::vector<std::size_t> sizes;
  for (const auto& entry : std::filesystem::directory_iterator(baseline.output / "functions")) {
    if (entry.path().extension() == ".cpp") sizes.push_back(std::filesystem::file_size(entry.path()));
  }
  assert(sizes.size() == 3);
  std::sort(sizes.begin(), sizes.end());
  const std::string header = "// Generated by xenon codegen. Do not edit.\n";
  const auto header_size = header.size();
  // Each per-function shard is exactly one function's source plus the header.
  const auto smallest_function = sizes[0] - header_size;
  const auto two_smallest_functions = (sizes[0] - header_size) + (sizes[1] - header_size);
  // Order-independent content check: strip every shard header, then compare
  // as a sorted character multiset - directory_iterator's per-directory file
  // order isn't guaranteed to match processing order once file *counts*
  // differ between two runs, so byte-for-byte concatenation order cannot be
  // relied on here (unlike the same-file-set re-read a few lines above).
  const auto normalize = [&](std::string text) {
    for (std::size_t pos; (pos = text.find(header)) != std::string::npos;) text.erase(pos, header.size());
    std::sort(text.begin(), text.end());
    return text;
  };

  // Budget between the two smallest functions' combined size and adding the
  // third: the two smallest should bundle into one shard, the third gets a
  // shard of its own - genuine byte-based bundling, not just 1-per-function.
  const auto bundling = make_fixture("shard_budget_bundling", xex);
  DriverOptions bundling_options = baseline_options;
  bundling_options.input = bundling.input;
  bundling_options.output = bundling.output;
  bundling_options.graph_cache = bundling.root / "cas";
  bundling_options.shard_max_bytes = two_smallest_functions + header_size + 1;
  AnalysisReport bundling_report;
  assert(load_and_analyze(bundling_options, bundling_report, error));
  assert(generate_project(bundling_options, bundling_report, error));
  std::size_t bundling_shard_count = 0;
  std::size_t bundled_shard_functions = 0;
  for (const auto& entry : std::filesystem::directory_iterator(bundling.output / "functions")) {
    if (entry.path().extension() != ".cpp") continue;
    ++bundling_shard_count;
    if (occurrences(read_file(entry.path()), "static ExecutionResult ") > 1) ++bundled_shard_functions;
  }
  assert(bundling_shard_count == 2);
  assert(bundled_shard_functions == 1);
  // No function's own generated text is lost or duplicated by bundling.
  assert(normalize(read_all_shards(bundling.output)) == normalize(read_all_shards(baseline.output)));

  // Budget smaller than even the smallest function: every function still
  // gets its own (oversized-relative-to-budget) shard rather than an empty
  // shard, an infinite loop, or a silently-dropped function.
  const auto tiny = make_fixture("shard_budget_tiny", xex);
  DriverOptions tiny_options = baseline_options;
  tiny_options.input = tiny.input;
  tiny_options.output = tiny.output;
  tiny_options.graph_cache = tiny.root / "cas";
  tiny_options.shard_max_bytes = smallest_function > 8 ? smallest_function - 8 : 1;
  AnalysisReport tiny_report;
  assert(load_and_analyze(tiny_options, tiny_report, error));
  assert(generate_project(tiny_options, tiny_report, error));
  std::size_t tiny_shard_count = 0;
  for (const auto& entry : std::filesystem::directory_iterator(tiny.output / "functions")) {
    if (entry.path().extension() == ".cpp") ++tiny_shard_count;
  }
  assert(tiny_shard_count == 3);
  assert(normalize(read_all_shards(tiny.output)) == normalize(read_all_shards(baseline.output)));
  assert(tiny_report.diagnostics.codegen_max_shard_bytes > 0);

  // Regression (Ace Combat 6 preparation took hours): xenon-prepare
  // generated one function per shard, 12,480 translation units for AC6. A
  // whole-game preparation packs functions into byte-budget shards, so
  // these three share one.
  const auto game = make_fixture("shard_budget_game", xex);
  auto game_options = DriverOptions::for_game_preparation();
  game_options.input = game.input;
  game_options.output = game.output;
  game_options.graph_cache = game.root / "cas";
  game_options.analysis_jobs = 1;
  game_options.codegen_jobs = 1;
  assert(game_options.shard_max_bytes == DriverOptions::kGameShardMaxBytes);
  AnalysisReport game_report;
  assert(load_and_analyze(game_options, game_report, error));
  assert(generate_project(game_options, game_report, error));
  std::size_t game_shard_count = 0;
  for (const auto& entry : std::filesystem::directory_iterator(game.output / "functions")) {
    if (entry.path().extension() == ".cpp") ++game_shard_count;
  }
  assert(game_shard_count == 1);
  assert(normalize(read_all_shards(game.output)) == normalize(read_all_shards(baseline.output)));

  std::cout << "Shard byte-budget bundling/oversized-function tests passed\n";
}

// Phase 9 (incremental recompilation): byte-budget shard boundaries are
// content-defined. A game-sized layout under the 1 MiB game budget, with
// generated sizes spread like Ace Combat 6's (log-normal: median 11 KB, a
// tail past 150 KB) and two functions larger than the budget, is planned
// before and after one function grows, appears or disappears, at 120 places;
// only the shards around each change may differ. The greedy fill it
// replaces is measured on the same edits: its boundaries kept moving until
// some shard's slack absorbed the change, rewriting many more shards.
void test_shard_plan_is_content_defined() {
  using xenon::recomp::plan_shard_starts;
  constexpr std::size_t kBudget = DriverOptions::kGameShardMaxBytes;
  constexpr std::size_t kHeader = 44;
  struct Function {
    std::uint32_t address;
    std::size_t size;
  };
  std::uint64_t state = 0x5EEDu;
  const auto next = [&] {
    std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  };
  // Log-normal sizes, median 11 KB, sigma about 1.1, in integers only: the
  // layout - and the counts asserted below - must be the same with every
  // compiler and CPU (std::exp, std::log and std::cos differ in their last
  // bits between them, and the Windows CI runner once drew another layout).
  // A standard normal is the sum of 12 uniforms less 6, in 1/4096 units; the
  // size is 11000 * 2^(1.587 * normal), the fraction's power of two
  // interpolated linearly.
  const auto lognormal_size = [&]() -> std::size_t {
    std::int64_t normal = -6 * 4096;
    for (int k = 0; k < 12; ++k) normal += static_cast<std::int64_t>(next() % 4096u);
    const std::int64_t exponent = normal * 1625 / 1024;
    const std::int64_t whole = exponent >= 0 ? exponent / 4096 : -((-exponent + 4095) / 4096);
    const std::int64_t fraction = exponent - whole * 4096;
    const std::uint64_t scaled = 11000u * static_cast<std::uint64_t>(4096 + fraction) / 4096u;
    return static_cast<std::size_t>(whole >= 0 ? scaled << whole : scaled >> -whole);
  };
  std::vector<Function> functions;
  std::uint32_t address = 0x82000000u;
  for (int i = 0; i < 8000; ++i) {
    auto size = lognormal_size();
    if (i == 2500 || i == 6100) size = kBudget + 300000u;  // jump-table giants
    functions.push_back({address, (std::max)(size, std::size_t{200})});
    address += 4u * static_cast<std::uint32_t>(8u + next() % 3000u);
  }
  // A shard is unchanged when the same functions with the same generated
  // sizes land in it.
  using Layout = std::set<std::string>;
  const auto layout_of = [&](const std::vector<Function>& list,
                             const std::vector<std::size_t>& starts) {
    Layout shards;
    for (std::size_t s = 0; s < starts.size(); ++s) {
      const auto end = s + 1 < starts.size() ? starts[s + 1] : list.size();
      std::string key;
      for (auto i = starts[s]; i < end; ++i)
        key += std::to_string(list[i].address) + ':' + std::to_string(list[i].size) + ';';
      shards.insert(std::move(key));
    }
    return shards;
  };
  const auto plan = [&](const std::vector<Function>& list) {
    std::vector<std::uint32_t> addresses;
    std::vector<std::size_t> sizes;
    for (const auto& f : list) {
      addresses.push_back(f.address);
      sizes.push_back(f.size);
    }
    const auto starts = plan_shard_starts(addresses, sizes, kBudget, kHeader);
    // Every function exactly once, in order; within budget unless alone; a
    // shard short of half the budget only where the next function did not
    // fit.
    assert(!starts.empty() && starts.front() == 0);
    for (std::size_t s = 0; s < starts.size(); ++s) {
      const auto end = s + 1 < starts.size() ? starts[s + 1] : list.size();
      assert(end > starts[s]);
      std::size_t bytes = kHeader;
      for (auto i = starts[s]; i < end; ++i) bytes += list[i].size;
      assert(bytes <= kBudget || end - starts[s] == 1);
      if (end < list.size() && bytes < kBudget / 2u) assert(bytes + list[end].size > kBudget);
    }
    return layout_of(list, starts);
  };
  // The previous rule: fill until the next function overflows.
  const auto greedy = [&](const std::vector<Function>& list) {
    std::vector<std::size_t> starts;
    std::size_t bytes = 0;
    for (std::size_t i = 0; i < list.size(); ++i) {
      if (starts.empty() || bytes + list[i].size > kBudget) {
        starts.push_back(i);
        bytes = kHeader;
      }
      bytes += list[i].size;
    }
    return layout_of(list, starts);
  };
  const auto rewritten = [](const Layout& before, const Layout& after) {
    std::size_t count = 0;
    for (const auto& shard : after) count += before.count(shard) == 0u;
    return count;
  };
  const auto base = plan(functions);
  const auto base_greedy = greedy(functions);
  assert(base.size() > 100);
  std::size_t total = 0, most = 0, greedy_total = 0, greedy_most = 0, edits = 0;
  for (int place = 0; place < 120; ++place) {
    const auto at = static_cast<std::size_t>(next() % (functions.size() - 2u));
    const std::size_t delta = std::array<std::size_t, 4>{2000u, 8000u, 25000u, 60000u}[next() % 4u];
    for (int kind = 0; kind < 3; ++kind) {
      auto list = functions;
      if (kind == 0) list[at].size += delta;
      else if (kind == 1) list.insert(list.begin() + at + 1, Function{list[at].address + 4u, delta});
      else list.erase(list.begin() + at);
      const auto count = rewritten(base, plan(list));
      const auto greedy_count = rewritten(base_greedy, greedy(list));
      total += count;
      most = (std::max)(most, count);
      greedy_total += greedy_count;
      greedy_most = (std::max)(greedy_most, greedy_count);
      ++edits;
    }
  }
  std::cout << "shard plan: " << base.size() << " shards (greedy " << base_greedy.size()
            << "); per edit " << double(total) / double(edits) << " rewritten, at most " << most
            << " (greedy " << double(greedy_total) / double(edits) << ", at most "
            << greedy_most << ")" << std::endl;
  // Deterministic everywhere: 1.33 per edit, 13 at most (greedy: 3.85, 41).
  assert(most <= 16u);
  assert(total * 2u <= edits * 3u);  // 1.5 per edit at most on average
  // The measurement discriminates: the greedy fill rewrote far more.
  assert(greedy_total >= 2u * total && greedy_most > most);
  // Same input, same layout.
  assert(plan(functions) == base);
  std::cout << "Content-defined shard plan tests passed\n";
}

}  // namespace


int main() {
  namespace g = xenon::recomp::graph;
  assert(g::digest("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  assert(g::digest("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  {
    const auto root = std::filesystem::temp_directory_path() / "xenon_preparation_identity_inputs";
    std::filesystem::remove_all(root);
    const auto source = root / "source";
    const auto toolchain = root / "toolchain";
    for (const auto* dir : {"include", "src", "cmake", "tools"})
      std::filesystem::create_directories(source / dir);
    std::filesystem::create_directories(toolchain);
    std::ofstream(source / "CMakeLists.txt") << "cmake_minimum_required(VERSION 3.25)\n";
    std::ofstream(source / "tools/compilation_cache.py") << "# fixture\n";
    const auto cmake = toolchain / "cmake";
    const auto compiler = toolchain / "compiler";
    const auto unrelated = toolchain / "unrelated-tool";
    std::ofstream(cmake) << "cmake v1\n";
    std::ofstream(compiler) << "compiler v1\n";
    std::ofstream(unrelated) << "unrelated v1\n";
    const auto first = g::preparation_identity(source, cmake, compiler);
    std::ofstream(unrelated) << "unrelated v2\n";
    assert(g::preparation_identity(source, cmake, compiler) == first);
    std::ofstream(compiler) << "compiler v2\n";
    assert(g::preparation_identity(source, cmake, compiler) != first);

    // PATH's text differs between a terminal and the launcher, so only the
    // build tools it leads to count.
    {
      const auto* saved_path_env = std::getenv("PATH");
      const std::string saved_path = saved_path_env ? saved_path_env : "";
#if defined(_WIN32)
      const std::string separator = ";", linker = "link.exe";
#else
      const std::string separator = ":", linker = "ld";
#endif
      const auto extra = root / "path extra";
      std::filesystem::create_directories(extra);
      const auto before = g::preparation_identity(source, cmake, compiler);
      set_environment("PATH", (extra.string() + separator + saved_path).c_str());
      assert(g::preparation_identity(source, cmake, compiler) == before);
      std::ofstream(extra / linker) << "another linker\n";
      assert(g::preparation_identity(source, cmake, compiler) != before);
      set_environment("PATH", saved_path_env ? saved_path.c_str() : nullptr);
    }

    // Header/library trees named by INCLUDE and LIB are fingerprinted by
    // path, size and last-write time, not read: under an MSVC environment
    // they hold gigabytes, and hashing their contents exceeded the CTest
    // timeout on Windows CI.
    const auto* saved_include_env = std::getenv("INCLUDE");
    const std::string saved_include = saved_include_env ? saved_include_env : "";
    const auto sdk = root / "sdk include";
    std::filesystem::create_directories(sdk / "nested");
    const auto header_path = sdk / "nested" / "sdk.h";
    std::ofstream(header_path) << "#define SDK 1\n";
    set_environment("INCLUDE", (sdk.string() + ";").c_str());
    const auto with_sdk = g::preparation_identity(source, cmake, compiler);
    assert(g::preparation_identity(source, cmake, compiler) == with_sdk);
    const auto stamp = std::filesystem::last_write_time(header_path);
    std::ofstream(header_path) << "#define SDK 22\n";  // size changes
    std::filesystem::last_write_time(header_path, stamp);
    const auto resized = g::preparation_identity(source, cmake, compiler);
    assert(resized != with_sdk);
    std::filesystem::last_write_time(header_path, stamp + std::chrono::seconds(10));
    assert(g::preparation_identity(source, cmake, compiler) != resized);
    std::ofstream(sdk / "added.h") << "\n";
    const auto with_added = g::preparation_identity(source, cmake, compiler);
    assert(with_added != resized);
#if !defined(_WIN32)
    // An unreadable SDK file is still fingerprinted, which shows contents are
    // never read. Skipped when the process can read it anyway (root).
    std::filesystem::permissions(sdk / "added.h", std::filesystem::perms::none);
    if (!std::ifstream(sdk / "added.h")) {
      assert(g::preparation_identity(source, cmake, compiler) == with_added);
    }
    std::filesystem::permissions(sdk / "added.h", std::filesystem::perms::owner_all);
#endif
    set_environment("INCLUDE", saved_include_env ? saved_include.c_str() : nullptr);
    std::filesystem::remove_all(root);
  }
  const auto fixture = make_fixture("incremental",make_xex({branch_word(12,true),branch_word(16,true),kBlr,0x38600001,kBlr,0x38600002,kBlr},0x40));
  g::Store store(fixture.root/"cas");
  g::Node n{"source","test",{{"a","b"}}, {}};
  assert(!store.lookup(n));
  auto result=store.publish(n,"payload");assert(!result.hit);
  assert(store.lookup(n)->bytes=="payload");
  std::ofstream(store.root()/"nodes"/n.key()/"payload")<<"corrupt";
  assert(!store.lookup(n));
  assert(store.publish(n,"payload").bytes=="payload");
  // An abandoned private stage is never a valid entry.
  std::filesystem::create_directories(store.root()/"staging"/"incomplete");
  g::Node incomplete{"ir","test",{{"partial","yes"}}, {}};
  std::ofstream(store.root()/"staging"/"incomplete"/"payload")<<"partial";
  assert(!store.lookup(incomplete));
  // Concurrent same-key promotion produces one complete verified entry.
  g::Node shared{"source","test",{{"race","same"}}, {}};
  WorkerPool(8).parallel_for(24,[&](std::size_t){ assert(store.publish(shared,"same bytes").bytes=="same bytes"); });
  assert(store.lookup(shared)->bytes=="same bytes");
  // Regression: on Windows a cache root deep enough to put the staging
  // manifest past MAX_PATH (260) failed every publish ("graph cache write
  // failed") because no Xenon executable declared longPathAware. The
  // manifest is only honoured while the OS LongPathsEnabled policy is on.
  if (!windows_long_path_policy_enabled()) {
    std::cout << "  [SKIP] long cache root: Windows LongPathsEnabled policy is off on this host\n";
  } else {
    auto long_root = fixture.root / "long";
    while (long_root.string().size() < 200) long_root /= "nested-cache-directory";
    const g::Store long_store(long_root / "cas");
    g::Node deep{"source","test",{{"long","path"}}, {}};
    assert((long_store.root() / "staging" / (deep.key() + "-0000000000-0000") / "manifest.json")
               .string().size() > 260);
    assert(long_store.publish(deep,"deep bytes").bytes=="deep bytes");
    assert(long_store.lookup(deep)->bytes=="deep bytes");
    std::filesystem::remove_all(fixture.root / "long");
  }
  // publish() creates staging/ and nodes/ when it finds them missing (a new
  // cache root, or either one removed by hand) instead of checking both on
  // every call.
  {
    const g::Store fresh(fixture.root / "fresh");
    const auto check = [&](const char* name) {
      g::Node node{"source","test",{{"fresh",name}}, {}};
      assert(fresh.publish(node,name).bytes==name);
      assert(fresh.lookup(node) && fresh.lookup(node)->bytes==name);
    };
    check("new root");
    std::filesystem::remove_all(fresh.root() / "nodes");
    check("nodes removed");
    std::filesystem::remove_all(fresh.root() / "staging");
    check("staging removed");
  }
  // Only the IR of a compiled region is stored: its decoded and analysis
  // nodes are identities the IR key depends on, never looked up.
  {
    const g::Store regions(fixture.root / "regions");
    const std::array<std::uint32_t,2> words{0x38600001u, kBlr};
    const std::array<xenon::cpu::FunctionCodeRange,1> range{{{0x82000000u, words}}};
    const auto compiled = g::compile_region(regions, {}, 0x82000000u, range);
    assert(compiled.compiled.ok && compiled.nodes.size()==3);
    assert(!regions.lookup(compiled.nodes[0]) && !regions.lookup(compiled.nodes[1]));
    assert(regions.lookup(compiled.nodes[2]));
    assert(g::compile_region(regions, {}, 0x82000000u, range).ir_hit);
  }

  DriverOptions options;options.input=fixture.input;options.output=fixture.output;
  options.graph_cache=store.root();options.shard_function_count=1;options.analysis_jobs=1;options.codegen_jobs=1;
  std::string progress,error;
  options.progress=[&](const std::string& s){progress+=s+"\n";};
  AnalysisReport first;assert(load_and_analyze(options,first,error));assert(first.functions.size()==3);
  for(auto& f:first.functions) assert(!f.ir_cache_hit);
  assert(generate_project(options,first,error));
  auto manifest=read_file(options.output/"compilation-graph.json");auto sources=read_all_shards(options.output);
  auto registry_time=std::filesystem::last_write_time(options.output/"registry.cpp");
  options.analysis_jobs=4;options.codegen_jobs=4;
  AnalysisReport second;assert(load_and_analyze(options,second,error));
  for(auto& f:second.functions) assert(f.ir_cache_hit);
  progress.clear();assert(generate_project(options,second,error));
  assert(progress.find("source hits=3 misses=0")!=std::string::npos);
  assert(read_file(options.output/"compilation-graph.json")==manifest);
  assert(read_all_shards(options.output)==sources);
  assert(std::filesystem::last_write_time(options.output/"registry.cpp")==registry_time);
  // A different revision/title container with identical region bytes reuses IR.
  auto changed=make_xex({branch_word(12,true),branch_word(16,true),kBlr,0x38600009,kBlr,0x38600002,kBlr},0x60);
  std::ofstream(fixture.input,std::ios::binary).write(reinterpret_cast<const char*>(changed.data()),changed.size());
  AnalysisReport third;assert(load_and_analyze(options,third,error));
  assert(std::count_if(third.functions.begin(),third.functions.end(),[](auto& f){return f.ir_cache_hit;})==2);
  progress.clear();assert(generate_project(options,third,error));assert(progress.find("source hits=2 misses=1")!=std::string::npos);
  // Unrelated knowledge changes the global config, but cannot invalidate exact IR/source.
  KnowledgeRecord record; record.id="unrelated"; record.label="metadata"; options.knowledge_records.push_back(record);
  AnalysisReport knowledge;assert(load_and_analyze(options,knowledge,error));
  for(auto& f:knowledge.functions)assert(f.ir_cache_hit);
  progress.clear();assert(generate_project(options,knowledge,error));assert(progress.find("source hits=3 misses=0")!=std::string::npos);
  options.graph_versions.codegen="changed-codegen-abi";
  progress.clear();assert(generate_project(options,knowledge,error));assert(progress.find("source hits=0 misses=3")!=std::string::npos);
  options.graph_versions.semantics="changed-cpu-abi";
  AnalysisReport cpu;assert(load_and_analyze(options,cpu,error));for(auto& f:cpu.functions)assert(!f.ir_cache_hit);
  // Roundtrip every IR field; truncated and out-of-schema data is refused.
  auto encoded=g::serialize_ir(cpu.functions.front().ir);xenon::cpu::ir::Function decoded;
  assert(g::deserialize_ir(encoded,decoded));assert(g::serialize_ir(decoded)==encoded);
  assert(!g::deserialize_ir(encoded.substr(0,encoded.size()-1),decoded));
  // Address-bearing native symbols prohibit normalized-fingerprint-only reuse.
  std::array<std::uint32_t,1> words{kBlr};std::array<xenon::cpu::FunctionCodeRange,1> ranges{{{0x80010000,words}}};
  auto a=g::compile_region(store,{},0x80010000,ranges);ranges[0].base+=0x100;
  auto b=g::compile_region(store,{},0x80010100,ranges);assert(a.nodes.back().key()!=b.nodes.back().key());
  test_shard_byte_budget();
  test_shard_plan_is_content_defined();
  std::cout<<"Gen 10 graph integration passed; native fixture: "<<fixture.output<<"\n";
}

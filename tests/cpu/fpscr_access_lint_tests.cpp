// Lint: the guest FPSCR is lazy. Status lives partly in the host's MXCSR sticky
// flags and a pending FPRF result until CpuState::fp_sync() folds it (state.hpp,
// invariants I1/I2), so code that reads or writes `state.fpscr` directly sees a
// stale value or loses a flag. Everything outside the files that own that
// protocol must go through state.observe_fpscr() / state.write_fpscr() (or the
// aot:: FPSCR helpers, which fold first). This test fails when a direct
// `.fpscr` / `->fpscr` access appears in production code (the runtime, the
// compiler and its emitters, tools, hosts) outside the allow-list below.
//
// Adding a file to the allow-list is a statement that every access in it
// either folds first or reads only the control bits (RN, NI, enables), which
// are never lazy. Say which, next to the entry.
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <string>
#include <vector>

#ifndef XENON_SOURCE_ROOT
#error "XENON_SOURCE_ROOT must name the repository root"
#endif

namespace fs = std::filesystem;

namespace {

const std::set<std::string> kAllowed = {
    // The FP helpers: every status read/write follows fp_sync() or goes through
    // raise_fp_invalid(); direct reads elsewhere are of control bits only.
    "include/xenon/cpu/aot/fp_environment.hpp",
    "include/xenon/cpu/aot/fp_status.hpp",
    // Differential verifier: capture_*() folds both states (fp_sync) before they
    // are compared, reported or minimised; the initial value goes through write_fpscr.
    "src/cpu/verification/semantic_verifier.cpp",
};

const std::set<std::string> kSkippedDirectories = {
    ".git", ".xenon", ".claude", "build", "third_party", "node_modules", "docs", "tests",
};

bool scanned_extension(const fs::path& p) {
  static const std::set<std::string> extensions = {".cpp", ".hpp", ".h", ".c", ".cc", ".inl",
                                                   ".inc", ".in", ".tmpl", ".py", ".cmake"};
  return extensions.contains(p.extension().string());
}

// Code with `//` comments removed (the access is flagged in code, not prose).
std::string strip_line_comment(const std::string& line) {
  const auto at = line.find("//");
  return at == std::string::npos ? line : line.substr(0, at);
}

}  // namespace

int main() {
  const fs::path root = XENON_SOURCE_ROOT;
  const std::regex access(R"((\.|->)fpscr\b)");
  std::vector<std::string> violations;
  std::set<std::string> allowed_seen;
  std::size_t files = 0;

  for (const char* top : {"src", "include", "tools", "runtime_host", "launcher", "launcher-next",
                          "examples", "generated", "packaging"}) {
    const fs::path dir = root / top;
    if (!fs::exists(dir)) continue;
    for (auto it = fs::recursive_directory_iterator(dir); it != fs::recursive_directory_iterator();
         ++it) {
      if (it->is_directory()) {
        if (kSkippedDirectories.contains(it->path().filename().string())) it.disable_recursion_pending();
        continue;
      }
      if (!it->is_regular_file() || !scanned_extension(it->path())) continue;
      ++files;
      const std::string relative = fs::relative(it->path(), root).generic_string();
      std::ifstream in(it->path());
      std::string line;
      unsigned number = 0;
      while (std::getline(in, line)) {
        ++number;
        if (!std::regex_search(strip_line_comment(line), access)) continue;
        if (kAllowed.contains(relative)) {
          allowed_seen.insert(relative);
          continue;
        }
        violations.push_back(relative + ":" + std::to_string(number) + ": " + line);
      }
    }
  }
  assert(files > 100 && "the scan found the source tree");
  for (const auto& v : violations)
    std::fprintf(stderr, "direct FPSCR access outside the allow-list: %s\n", v.c_str());
  assert(violations.empty() &&
         "use CpuState::observe_fpscr()/write_fpscr(); see tests/cpu/fpscr_access_lint_tests.cpp");
  // A stale allow-list entry hides nothing: remove it.
  for (const auto& entry : kAllowed) {
    if (allowed_seen.contains(entry)) continue;
    std::fprintf(stderr, "allow-listed file no longer accesses .fpscr, remove it: %s\n", entry.c_str());
    assert(false && "stale allow-list entry");
  }
  std::puts("fpscr_access_lint: ok");
  return violations.empty() ? 0 : 1;
}

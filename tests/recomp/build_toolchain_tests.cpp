// Finding Xenon's source, CMake, Ninja and the compiler at run time
// (build_toolchain.hpp), and starting them (xenon_prepare/process.cpp).

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "prepare_internal.hpp"
#include "xenon/recomp/build_toolchain.hpp"

namespace fs = std::filesystem;
using namespace xenon::recomp;

namespace {

#if defined(_WIN32)
const std::string kSeparator = ";";
const std::string kExe = ".exe";
#else
const std::string kSeparator = ":";
const std::string kExe;
#endif

fs::path touch(const fs::path& file, const std::string& text = "x") {
  fs::create_directories(file.parent_path());
  std::ofstream(file, std::ios::binary) << text;
  return file;
}

fs::path make_source_tree(const fs::path& root) {
  touch(root / "CMakeLists.txt");
  touch(root / "tools/compilation_cache.py");
  touch(root / "include/xenon/recomp/driver.hpp");
  touch(root / "src/recomp/CMakeLists.txt");
  return root;
}

struct FakeHost {
  std::map<std::string, std::string> variables;
  fs::path executable_directory;
  std::vector<fs::path> visual_studio;

  ToolchainHost host() const {
    return {[this](const char* name) {
              const auto found = variables.find(name);
              return found == variables.end() ? std::string() : found->second;
            },
            executable_directory, [this] { return visual_studio; }};
  }
};

void test_source_tree(const fs::path& root) {
  const auto checkout = make_source_tree(root / "checkout");
  const auto elsewhere = make_source_tree(root / "elsewhere");
  FakeHost fake;
  fake.executable_directory = root / "nowhere/bin";
  fs::create_directories(fake.executable_directory);
  assert(!find_xenon_source(fake.host()));

  // A build folder outside the checkout: its cache names the source.
  touch(root / "out/build/CMakeCache.txt",
        "# comment\n// help text: a=b\nCMAKE_HOME_DIRECTORY:INTERNAL=" + checkout.generic_string() + "\r\n");
  fake.executable_directory = root / "out/build/bin/Release";
  assert(find_xenon_source(fake.host()) == checkout);

  // The checkout was moved after the build: its record is stale, and a build
  // folder inside it still finds it above itself.
  const auto moved = make_source_tree(root / "moved");
  touch(moved / "build/CMakeCache.txt",
        "CMAKE_HOME_DIRECTORY:INTERNAL=" + (root / "gone").generic_string() + "\n");
  fake.executable_directory = moved / "build";
  assert(find_xenon_source(fake.host()) == moved);

  // Installed beside the tools.
  make_source_tree(root / "installed/share/xenon/source");
  fake.executable_directory = root / "installed/bin";
  assert(find_xenon_source(fake.host()) == root / "installed/share/xenon/source");

  // The variable decides, and one naming something else is not ignored.
  fake.variables["XENON_RECOMP_ROOT"] = elsewhere.string();
  assert(find_xenon_source(fake.host()) == elsewhere);
  fake.variables["XENON_RECOMP_ROOT"] = (root / "gone").string();
  assert(!find_xenon_source(fake.host()));
}

void test_programs(const fs::path& root) {
  const auto on_path = root / "path dir";
  const auto cmake = touch(on_path / ("cmake" + kExe));
  const auto ninja = touch(on_path / ("ninja" + kExe));
  const auto recorded_cmake = touch(root / "recorded" / ("cmake" + kExe));
  const auto recorded_ninja = touch(root / "recorded" / ("ninja" + kExe));
  const auto recorded_compiler = touch(root / "recorded" / ("compiler" + kExe));
  const auto make = touch(root / "recorded" / ("make" + kExe));
  FakeHost fake;
  fake.executable_directory = root / "build/bin";
  fs::create_directories(fake.executable_directory);
  assert(!find_cmake(fake.host()) && !find_ninja(fake.host()));

  fake.variables["PATH"] = (root / "absent").string() + kSeparator + kSeparator + on_path.string();
  assert(find_program("cmake", fake.variables["PATH"]) == cmake);
  assert(!find_program("absent", fake.variables["PATH"]));
  assert(find_cmake(fake.host()) == cmake && find_ninja(fake.host()) == ninja);

  // The build tree's own tools come before PATH's...
  const auto write_cache = [&](const fs::path& cmake_path, const fs::path& make_program) {
    touch(root / "build/CMakeCache.txt",
          "CMAKE_COMMAND:INTERNAL=" + cmake_path.generic_string() +
              "\nCMAKE_CXX_COMPILER:FILEPATH=" + recorded_compiler.generic_string() +
              "\nCMAKE_MAKE_PROGRAM:FILEPATH=" + make_program.generic_string() + "\n");
  };
  write_cache(recorded_cmake, recorded_ninja);
  assert(find_cmake(fake.host()) == recorded_cmake);
  assert(find_ninja(fake.host()) == recorded_ninja);
  assert(find_native_compiler(fake.host()) == recorded_compiler);
  // ...unless they are gone, or the tree was built with something else.
  write_cache(root / "gone/cmake.exe", make);
  assert(find_cmake(fake.host()) == cmake && find_ninja(fake.host()) == ninja);

  // The variables win over both, as a path or as a name on PATH.
  const auto chosen = touch(root / "chosen" / ("cc" + kExe));
  fake.variables["XENON_NATIVE_COMPILER"] = chosen.string();
  assert(find_native_compiler(fake.host()) == chosen);
  fake.variables["XENON_NATIVE_COMPILER"] = "cmake";
  assert(find_native_compiler(fake.host()) == cmake);
}

#if defined(_WIN32)
void test_visual_studio(const fs::path& root) {
  const auto studio = root / "Studio";
#if defined(_M_ARM64)
  const std::string tools = "bin/Hostarm64/arm64/cl.exe";
#else
  const std::string tools = "bin/Hostx64/x64/cl.exe";
#endif
  touch(studio / "VC/Tools/MSVC/14.9.1" / tools);
  const auto newest = touch(studio / "VC/Tools/MSVC/14.44.35207" / tools);
  const auto cmake = touch(studio / "Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe");
  const auto ninja = touch(studio / "Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe");
  FakeHost fake;
  fake.executable_directory = root / "apart";
  fake.visual_studio = {root / "removed", studio};
  assert(find_native_compiler(fake.host()) == newest);
  assert(find_cmake(fake.host()) == cmake && find_ninja(fake.host()) == ninja);

  // The developer script's variables are read, whatever its folder is called;
  // a process that already has them is left alone.
#if defined(_M_ARM64)
  const std::string script = "VC/Auxiliary/Build/vcvarsarm64.bat";
#else
  const std::string script = "VC/Auxiliary/Build/vcvars64.bat";
#endif
  const auto named = root / fs::path(L"Studio (x86) & \u00e9\u65e5");
  touch(named / script,
        "@echo off\r\necho banner\r\nset \"INCLUDE=C:\\sdk include;C:\\b\"\r\nset \"LIB=C:\\lib\"\r\n"
        "set \"XENON_TEST_ROOT=%~dp0\"\r\n");
  fake.visual_studio = {named};
  std::map<std::string, std::string> found;
  for (const auto& [name, value] : missing_developer_environment(fake.host())) found[name] = value;
  assert(found["INCLUDE"] == "C:\\sdk include;C:\\b" && found["LIB"] == "C:\\lib");
  assert(fs::equivalent(found["XENON_TEST_ROOT"], (named / script).parent_path()));
  fake.variables["INCLUDE"] = "C:\\mine";
  fake.variables["LIB"] = "C:\\mine";
  assert(missing_developer_environment(fake.host()).empty());
}
#endif

void test_changed_environment() {
  const std::map<std::string, std::string> current{{"KEPT", "same"}, {"PATH", "C:\\old"}};
  const auto changes = changed_environment(
      "=C:=C:\\work\r\nKEPT=same\r\nPATH=C:\\new;C:\\old\r\nEQUATION=a=b\r\nPROMPT=$P$G\r\nnot a variable\r\n",
      [&](const char* name) {
        const auto found = current.find(name);
        return found == current.end() ? std::string() : found->second;
      });
  assert((changes == EnvironmentChanges{{"PATH", "C:\\new;C:\\old"}, {"EQUATION", "a=b"}}));

  apply_environment({{"XENON_TOOLCHAIN_TEST", "a value"}});
  assert(this_toolchain_host().environment("XENON_TOOLCHAIN_TEST") == "a value");
}

// This program started with --echo writes its arguments to a file, one a
// line, so what a child really receives can be compared.
void test_child_arguments(const fs::path& root) {
  const auto self = this_toolchain_host().executable_directory / ("xenon_build_toolchain_tests" + kExe);
  assert(fs::is_regular_file(self));
  const auto output = root / fs::path(u8"caf\u00e9 \u65e5\u672c.txt");
  const std::vector<std::string> sent{"plain", "two words", "C:\\ends in a slash\\", "a\"quote", "\\\\\"", "",
                                      "caf\xc3\xa9 \xe6\x97\xa5"};
  std::vector<std::string> args{self.string(), "--echo", output.string()};
  args.insert(args.end(), sent.begin(), sent.end());
  std::string error;
  bool cancelled = false;
  const bool ran = xenon::prepare_tool::run_cancellable_command(args, {}, error, cancelled);
  if (!ran) std::cerr << error << "\n";
  assert(ran && !cancelled);
  std::string expected;
  for (const auto& argument : sent) expected += argument + "\n";
  std::ifstream file(output, std::ios::binary);
  const std::string received((std::istreambuf_iterator<char>(file)), {});
  assert(received == expected);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 3 && std::string(argv[1]) == "--echo") {
    std::ofstream out(argv[2], std::ios::binary);
    for (int i = 3; i < argc; ++i) out << argv[i] << "\n";
    return out ? 0 : 1;
  }
  const auto root = fs::temp_directory_path() / "xenon_build_toolchain_tests";
  fs::remove_all(root);
  test_source_tree(root / "source");
  test_programs(root / "programs");
#if defined(_WIN32)
  test_visual_studio(root / "studio");
#endif
  test_changed_environment();
  test_child_arguments(root);
  fs::remove_all(root);
  std::cout << "Build toolchain tests passed\n";
  return 0;
}

#include "xenon_package/binaries.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <set>
#include <string_view>
#include <system_error>

#include "support/utf8_path.hpp"
#include "xenon/recomp/build_toolchain.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace xenon::package {
namespace {

namespace fs = std::filesystem;
using tool_support::path_text;

std::string lower(std::string text) {
  for (auto& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return text;
}

// The parts of a PE file (Microsoft's "PE Format") that name other libraries.
class PeFile {
 public:
  explicit PeFile(const fs::path& path) : path_(path), file_(path, std::ios::binary) {
    if (!file_) throw BinaryError("cannot read " + path_text(path));
    if (number<std::uint16_t>(0) != 0x5A4D) bad();  // "MZ"
    const std::uint64_t header = number<std::uint32_t>(0x3C);
    if (number<std::uint32_t>(header) != 0x00004550) bad();  // "PE\0\0"
    const auto section_count = number<std::uint16_t>(header + 6);
    const auto optional_size = number<std::uint16_t>(header + 20);
    const auto optional = header + 24;
    const auto magic = number<std::uint16_t>(optional);
    if (magic != 0x10B && magic != 0x20B) bad();
    image_base_ = magic == 0x20B ? number<std::uint64_t>(optional + 24) : number<std::uint32_t>(optional + 28);
    const auto directories = optional + (magic == 0x20B ? 112u : 96u);
    const auto count = number<std::uint32_t>(directories - 4);
    if (count > 1) imports_ = number<std::uint32_t>(directories + 1 * 8);
    if (count > 13) delay_imports_ = number<std::uint32_t>(directories + 13 * 8);
    for (std::uint32_t i = 0; i < section_count; ++i) {
      const auto section = optional + optional_size + i * 40ull;
      sections_.push_back({number<std::uint32_t>(section + 12),
                           std::max(number<std::uint32_t>(section + 8), number<std::uint32_t>(section + 16)),
                           number<std::uint32_t>(section + 20)});
    }
  }

  std::vector<std::string> libraries() {
    std::vector<std::string> names;
    if (imports_ != 0)
      for (std::uint64_t entry = offset(imports_);; entry += 20) {
        const auto name = number<std::uint32_t>(entry + 12);
        if (name == 0) break;
        add(names, text(offset(name)));
      }
    if (delay_imports_ != 0)
      for (std::uint64_t entry = offset(delay_imports_);; entry += 32) {
        const auto attributes = number<std::uint32_t>(entry);
        std::uint64_t name = number<std::uint32_t>(entry + 4);
        if (name == 0) break;
        // Bit 0: the fields are image-relative; old linkers wrote addresses.
        if ((attributes & 1u) == 0) name -= image_base_;
        add(names, text(offset(static_cast<std::uint32_t>(name))));
      }
    return names;
  }

 private:
  struct Section {
    std::uint32_t address, size, file_offset;
  };

  [[noreturn]] void bad() const { throw BinaryError(path_text(path_) + " is not a Windows program or library"); }

  void add(std::vector<std::string>& names, std::string name) const {
    if (names.size() > 4096) bad();
    names.push_back(std::move(name));
  }

  template <typename T>
  T number(std::uint64_t at) {
    std::array<unsigned char, sizeof(T)> bytes{};
    file_.clear();
    file_.seekg(static_cast<std::streamoff>(at));
    if (!file_.read(reinterpret_cast<char*>(bytes.data()), bytes.size())) bad();
    T value{};
    for (std::size_t i = 0; i < bytes.size(); ++i) value = static_cast<T>(value | (static_cast<T>(bytes[i]) << (i * 8)));
    return value;
  }

  std::string text(std::uint64_t at) {
    file_.clear();
    file_.seekg(static_cast<std::streamoff>(at));
    std::string value;
    for (char c = 0; value.size() < 260 && file_.get(c) && c != '\0';) value += c;
    if (value.empty()) bad();
    return value;
  }

  std::uint64_t offset(std::uint32_t address) const {
    for (const auto& section : sections_)
      if (address >= section.address && address - section.address < section.size)
        return std::uint64_t{section.file_offset} + (address - section.address);
    bad();
  }

  fs::path path_;
  std::ifstream file_;
  std::uint64_t image_base_{};
  std::uint32_t imports_{};
  std::uint32_t delay_imports_{};
  std::vector<Section> sections_;
};

#if defined(_WIN32)
bool is_part_of_windows(const std::string& name) {
  if (name.starts_with("api-ms-") || name.starts_with("ext-ms-")) return true;
  std::wstring folder(MAX_PATH, L'\0');
  folder.resize(GetSystemDirectoryW(folder.data(), static_cast<UINT>(folder.size())));
  std::error_code ec;
  return fs::is_regular_file(fs::path(folder) / name, ec);
}
#endif

}  // namespace

std::vector<std::string> imported_libraries(const fs::path& file) { return PeFile(file).libraries(); }

std::vector<fs::path> companion_libraries(const std::vector<fs::path>& programs, const fs::path& runtime_folder,
                                          const std::vector<fs::path>& redistributables) {
  std::vector<fs::path> found;
  std::error_code ec;
#if defined(_WIN32)
  std::set<std::string> seen;
  std::vector<fs::path> pending = programs;
  // Loaded by name when the renderer starts, so no import table shows them.
  for (const char* name : {"dxcompiler.dll", "dxil.dll", "vulkan-1.dll"})
    if (const auto file = runtime_folder / name; fs::is_regular_file(file, ec)) {
      seen.insert(name);
      found.push_back(file);
      pending.push_back(file);
    }
  while (!pending.empty()) {
    const auto program = pending.back();
    pending.pop_back();
    for (const auto& imported : imported_libraries(program)) {
      const auto name = lower(imported);
      if (!seen.insert(name).second) continue;
      auto file = runtime_folder / name;
      for (const auto& folder : redistributables)
        if (!fs::is_regular_file(file, ec)) file = folder / name;
      if (fs::is_regular_file(file, ec)) {
        found.push_back(file);
        pending.push_back(file);
        continue;
      }
      // On this PC only because Visual C++ is installed here.
      const bool visual_cpp = name.starts_with("vcruntime") || name.starts_with("msvcp") ||
                              name.starts_with("concrt") || name.starts_with("vccorlib");
      if (visual_cpp || !is_part_of_windows(name))
        throw BinaryError(path_text(program.filename()) + " needs " + name + ", which was not found in " +
                          path_text(runtime_folder) +
                          (visual_cpp ? " or Visual Studio's redistributable files" : ""));
    }
  }
#else
  static_cast<void>(programs);
  static_cast<void>(redistributables);
  // The host finds these beside itself ($ORIGIN); everything else it links is
  // the system's.
  for (const auto& entry : fs::directory_iterator(runtime_folder, ec)) {
    const auto name = lower(path_text(entry.path().filename()));
    for (const char* wanted : {"libavcodec", "libavutil", "libdxcompiler", "libdxil", "libvulkan", "libmoltenvk"})
      if (name.starts_with(wanted) && entry.is_regular_file(ec)) found.push_back(entry.path());
  }
#endif
  return found;
}

std::vector<fs::path> installed_redistributables() {
  std::vector<fs::path> folders;
#if defined(_WIN32)
#if defined(_M_ARM64)
  constexpr const char* kArchitecture = "arm64";
#else
  constexpr const char* kArchitecture = "x64";
#endif
  const auto host = recomp::this_toolchain_host();
  std::vector<fs::path> versions;
  if (const auto chosen = host.environment("VCToolsRedistDir"); !chosen.empty())
    versions.push_back(tool_support::text_path(chosen));
  std::error_code ec;
  for (const auto& root : host.visual_studio_roots()) {
    const auto first = static_cast<std::ptrdiff_t>(versions.size());
    for (const auto& entry : fs::directory_iterator(root / "VC/Redist/MSVC", ec)) versions.push_back(entry.path());
    std::sort(versions.begin() + first, versions.end(), std::greater<>());
  }
  for (const auto& version : versions)
    for (const auto& entry : fs::directory_iterator(version / kArchitecture, ec)) {
      const auto name = path_text(entry.path().filename());
      if (name.starts_with("Microsoft.VC") && name.ends_with(".CRT")) folders.push_back(entry.path());
    }
#endif
  return folders;
}

std::vector<std::string> supported_executables(const fs::path& module) {
  using RevisionsFn = const char* (*)();
  constexpr const char* kSymbol = "Xenon_SupportedExecutableRevisions";
#if defined(_WIN32)
  const auto absolute = fs::absolute(module);
  const auto library = LoadLibraryExW(absolute.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
  if (!library)
    throw BinaryError(path_text(module) + " cannot be loaded (Windows error " + std::to_string(GetLastError()) + ")");
  const auto function = reinterpret_cast<RevisionsFn>(reinterpret_cast<void*>(GetProcAddress(library, kSymbol)));
#else
  void* library = dlopen(fs::absolute(module).c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!library) throw BinaryError(path_text(module) + " cannot be loaded: " + dlerror());
  const auto function = reinterpret_cast<RevisionsFn>(dlsym(library, kSymbol));
#endif
  const std::string declared = function ? function() : "";
#if defined(_WIN32)
  FreeLibrary(library);
#else
  dlclose(library);
#endif
  std::vector<std::string> revisions;
  std::size_t begin = 0;
  while (begin < declared.size()) {
    const auto end = std::min(declared.find(';', begin), declared.size());
    if (end > begin) revisions.push_back(lower(declared.substr(begin, end - begin)));
    begin = end + 1;
  }
  if (revisions.empty())
    throw BinaryError(path_text(module) +
                      " is not a prepared game module: it does not say which game version it was made from");
  return revisions;
}

}  // namespace xenon::package

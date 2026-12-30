#pragma once

// Zip files for packaged games: written from files on disk without holding
// them in memory, and read either as a whole file or as the part of a program
// they were appended to.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace xenon::package {

// Every function reports failure by throwing this.
struct ArchiveError : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// A relative path with '/' that stays inside the folder it is extracted to
// and that Windows can create.
[[nodiscard]] bool is_safe_entry_name(std::string_view name);

class ArchiveWriter {
 public:
  // Writes at the end of `file`, which is created when missing.
  explicit ArchiveWriter(const std::filesystem::path& file);
  ~ArchiveWriter();
  ArchiveWriter(const ArchiveWriter&) = delete;
  ArchiveWriter& operator=(const ArchiveWriter&) = delete;

  void add_file(std::string_view name, const std::filesystem::path& source);
  void add_text(std::string_view name, std::string_view text);
  // Without it the file is not a zip.
  void finish();

  [[nodiscard]] std::uint64_t start() const;
  [[nodiscard]] std::uint64_t size() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

class ArchiveReader {
 public:
  struct Entry {
    std::string name;
    std::uint64_t size{};
  };

  explicit ArchiveReader(const std::filesystem::path& file);
  ArchiveReader(const std::filesystem::path& file, std::uint64_t start, std::uint64_t size);
  ~ArchiveReader();
  ArchiveReader(const ArchiveReader&) = delete;
  ArchiveReader& operator=(const ArchiveReader&) = delete;

  [[nodiscard]] const std::vector<Entry>& entries() const;
  [[nodiscard]] bool contains(std::string_view name) const;
  // Both check the entry's CRC.
  [[nodiscard]] std::string read_text(std::string_view name, std::uint64_t limit = 16u << 20u) const;
  void extract(std::string_view name, const std::filesystem::path& destination) const;
  // The entry's first bytes, at most `count`.
  [[nodiscard]] std::string read_start(std::string_view name, std::size_t count) const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

// A single-file package is the player program, a zip, then this trailer:
// the zip's start and size, 8 bytes little-endian each, and a 16-byte mark.
struct AppendedArchive {
  std::uint64_t start{};
  std::uint64_t size{};
};
void append_trailer(const std::filesystem::path& file, const AppendedArchive& archive);
// False when the file carries no archive; throws when its trailer is damaged.
[[nodiscard]] bool find_appended_archive(const std::filesystem::path& file, AppendedArchive& archive);

}  // namespace xenon::package

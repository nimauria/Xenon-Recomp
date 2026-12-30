#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "xenon/filesystem/content_materializer.hpp"
#include "xenon/filesystem/content_probe.hpp"
#include "xenon/filesystem/gdfx_image_source.hpp"
#include "xenon/filesystem/host_path_device.hpp"
#include "xenon/filesystem/null_device.hpp"
#include "xenon/filesystem/path.hpp"
#include "xenon/filesystem/read_only_content_device.hpp"
#include "xenon/filesystem/stfs_package.hpp"
#include "xenon/filesystem/stfs_package_source.hpp"
#include "xenon/filesystem/virtual_file_system.hpp"
#include "../support/test_gdfx.hpp"
#include "../support/test_stfs.hpp"

namespace fs = xenon::filesystem;

namespace {

class TempDirectory {
 public:
  TempDirectory() {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    path_ = std::filesystem::temp_directory_path() /
            ("xenon_filesystem_v1_" + std::to_string(stamp));
    std::error_code ec;
    std::filesystem::create_directories(path_, ec);
    assert(!ec);
  }

  ~TempDirectory() {
    std::error_code ec;
    std::filesystem::remove_all(path_, ec);
  }

  const std::filesystem::path& path() const noexcept { return path_; }

 private:
  std::filesystem::path path_{};
};

std::shared_ptr<fs::HostPathDevice> mount_host(fs::VirtualFileSystem& vfs,
                                               const std::filesystem::path& root,
                                               bool read_only = false) {
  fs::HostPathDeviceOptions options{};
  options.read_only = read_only;
  options.create_root = !read_only;
  options.case_insensitive = true;
  auto device = std::make_shared<fs::HostPathDevice>(
      "\\Device\\Harddisk0\\Partition1", root, options);
  assert(vfs.register_device(device) == fs::FsError::None);
  assert(vfs.register_symbolic_link("game:", device->mount_point()) ==
         fs::FsError::None);
  assert(vfs.register_symbolic_link("d:", "game:") == fs::FsError::None);
  return device;
}


using namespace xenon::test::gdfx;

using xenon::test::make_test_stfs;

void write_bytes(const std::filesystem::path& path,
                 const std::vector<std::byte>& bytes) {
  std::ofstream file(path, std::ios::binary);
  assert(file);
  file.write(reinterpret_cast<const char*>(bytes.data()),
             static_cast<std::streamsize>(bytes.size()));
  assert(file.good());
}

class TestContentSource final : public fs::ReadOnlyContentSource {
 public:
  [[nodiscard]] fs::FsError initialize() override {
    initialized_ = true;
    return fs::FsError::None;
  }

  [[nodiscard]] fs::FsError stat(std::string_view path,
                                 fs::FileInfo& out_info) const override {
    if (!initialized_) return fs::FsError::IoError;
    out_info = {};
    if (path.empty() || fs::guest_path_equal(path, "Data")) {
      out_info.is_directory = true;
      out_info.attributes = fs::FileAttributeDirectory;
      return fs::FsError::None;
    }
    const auto payload = payload_for(path);
    if (payload.empty() && !fs::guest_path_equal(path, "Data\\empty.bin")) {
      return fs::FsError::NotFound;
    }
    out_info.size = payload.size();
    out_info.allocation_size = payload.size();
    out_info.attributes = fs::FileAttributeNormal | fs::FileAttributeArchive;
    return fs::FsError::None;
  }

  [[nodiscard]] fs::FsError list(
      std::string_view path,
      std::vector<fs::DirectoryEntry>& out_entries) const override {
    if (!initialized_) return fs::FsError::IoError;
    out_entries.clear();
    if (path.empty()) {
      fs::DirectoryEntry data{};
      data.name = "Data";
      data.info.is_directory = true;
      data.info.attributes = fs::FileAttributeDirectory;
      out_entries.push_back(std::move(data));
      return fs::FsError::None;
    }
    if (!fs::guest_path_equal(path, "Data")) return fs::FsError::NotFound;
    for (const auto name : {"default.xex", "README", "plane.bin", "empty.bin"}) {
      fs::DirectoryEntry entry{};
      entry.name = name;
      const auto payload = payload_for(std::string("Data\\") + name);
      entry.info.size = payload.size();
      entry.info.allocation_size = payload.size();
      entry.info.attributes = fs::FileAttributeNormal | fs::FileAttributeArchive;
      out_entries.push_back(std::move(entry));
    }
    return fs::FsError::None;
  }

  [[nodiscard]] fs::FsError read_at(
      std::string_view path, std::uint64_t offset,
      std::span<std::byte> destination,
      std::size_t& bytes_read) const override {
    bytes_read = 0;
    if (!initialized_) return fs::FsError::IoError;
    const auto payload = payload_for(path);
    if (payload.empty() && !fs::guest_path_equal(path, "Data\\empty.bin")) {
      return fs::FsError::NotFound;
    }
    if (offset >= payload.size() || destination.empty()) return fs::FsError::None;
    const auto count = std::min<std::size_t>(
        destination.size(), payload.size() - static_cast<std::size_t>(offset));
    for (std::size_t i = 0; i < count; ++i) {
      destination[i] = static_cast<std::byte>(static_cast<unsigned char>(
          payload[static_cast<std::size_t>(offset) + i]));
    }
    bytes_read = count;
    return fs::FsError::None;
  }

  [[nodiscard]] fs::FsError disk_space(fs::DiskSpace& out_space) const override {
    if (!initialized_) return fs::FsError::IoError;
    out_space.capacity = 4'700'000'000ull;
    out_space.free = 123;
    out_space.available = 123;
    return fs::FsError::None;
  }

 private:
  [[nodiscard]] static std::string_view payload_for(std::string_view path) {
    if (fs::guest_path_equal(path, "Data\\default.xex")) return "XENON-XEX";
    if (fs::guest_path_equal(path, "Data\\README")) return "disc readme";
    if (fs::guest_path_equal(path, "Data\\plane.bin")) return "CFA-44";
    if (fs::guest_path_equal(path, "Data\\empty.bin")) return {};
    return {};
  }

  bool initialized_{};
};

void test_path_normalization() {
  std::string path;
  assert(fs::normalize_guest_path("game:/Data/./Maps/../plane.bin", path) ==
         fs::FsError::None);
  assert(path == "game:\\Data\\plane.bin");

  assert(fs::normalize_guest_path(
             "\\Device\\Harddisk0\\Partition1\\a\\..\\b", path, false) ==
         fs::FsError::None);
  assert(path == "\\Device\\Harddisk0\\Partition1\\b");

  assert(fs::normalize_guest_path("../../escape.bin", path) ==
         fs::FsError::InvalidPath);
  assert(fs::normalize_guest_path("game:\\..\\escape.bin", path) ==
         fs::FsError::InvalidPath);
  assert(fs::guest_path_equal("GAME:\\DATA", "game:\\data"));
  assert(fs::guest_path_has_prefix("\\Device\\Harddisk0\\Partition1\\foo",
                                   "\\device\\harddisk0\\partition1"));
}

void test_mount_links_and_relative_paths() {
  TempDirectory temp;
  std::filesystem::create_directories(temp.path() / "Content");
  {
    std::ofstream file(temp.path() / "Content" / "Example.BIN", std::ios::binary);
    file << "xenon";
  }

  fs::VirtualFileSystem vfs;
  mount_host(vfs, temp.path());

  fs::ResolvedPath resolved;
  assert(vfs.resolve("D:/content/example.bin", resolved) == fs::FsError::None);
  assert(resolved.relative_path == "content\\example.bin");
  assert(fs::guest_path_equal(
      resolved.canonical_path,
      "\\Device\\Harddisk0\\Partition1\\content\\example.bin"));

  fs::FileInfo info{};
  assert(vfs.stat("Content\\EXAMPLE.bin", info) == fs::FsError::None);
  assert(info.size == 5);
  assert(!info.is_directory);
}

void test_file_lifecycle() {
  TempDirectory temp;
  fs::VirtualFileSystem vfs;
  mount_host(vfs, temp.path());

  assert(vfs.create_directory("game:\\Saves\\Slot01", true) ==
         fs::FsError::None);

  std::unique_ptr<fs::FileHandle> file;
  fs::OpenOptions create{};
  create.access = fs::FileAccess::Read | fs::FileAccess::Write;
  create.disposition = fs::CreateDisposition::Create;
  assert(vfs.open("game:\\Saves\\Slot01\\save.bin", create, file) ==
         fs::FsError::None);

  const std::array<std::byte, 6> payload{
      std::byte{0x58}, std::byte{0x45}, std::byte{0x4E},
      std::byte{0x4F}, std::byte{0x4E}, std::byte{0x21}};
  std::size_t transferred = 0;
  assert(file->write(payload, transferred) == fs::FsError::None);
  assert(transferred == payload.size());
  assert(file->tell() == payload.size());
  assert(file->flush() == fs::FsError::None);

  std::array<std::byte, 6> readback{};
  assert(file->read_at(0, readback, transferred) == fs::FsError::None);
  assert(transferred == readback.size());
  assert(readback == payload);
  assert(file->tell() == payload.size());

  std::uint64_t position = 0;
  assert(file->seek(-1, fs::SeekOrigin::End, position) == fs::FsError::None);
  assert(position == payload.size() - 1);
  assert(file->resize(4) == fs::FsError::None);
  std::uint64_t size = 0;
  assert(file->size(size) == fs::FsError::None);
  assert(size == 4);
  file.reset();

  std::vector<fs::DirectoryEntry> entries;
  assert(vfs.list("game:\\saves\\slot01", entries) == fs::FsError::None);
  assert(entries.size() == 1);
  assert(fs::guest_path_equal(entries.front().name, "save.bin"));
  assert(entries.front().info.size == 4);

  assert(vfs.rename("game:\\Saves\\Slot01\\save.bin",
                    "game:\\Saves\\Slot01\\renamed.bin") ==
         fs::FsError::None);
  fs::FileInfo info{};
  assert(vfs.stat("game:\\saves\\slot01\\RENAMED.BIN", info) ==
         fs::FsError::None);
  assert(info.size == 4);

  assert(vfs.remove("game:\\Saves\\Slot01\\renamed.bin") ==
         fs::FsError::None);
  assert(vfs.remove("game:\\Saves\\Slot01") == fs::FsError::None);
  assert(vfs.stat("game:\\Saves\\Slot01", info) == fs::FsError::NotFound);
}

void test_dispositions() {
  TempDirectory temp;
  fs::VirtualFileSystem vfs;
  mount_host(vfs, temp.path());

  std::unique_ptr<fs::FileHandle> file;
  fs::OpenOptions options{};
  options.access = fs::FileAccess::Write;
  options.disposition = fs::CreateDisposition::Open;
  assert(vfs.open("game:\\missing.bin", options, file) == fs::FsError::NotFound);

  options.disposition = fs::CreateDisposition::OpenIf;
  assert(vfs.open("game:\\created.bin", options, file) == fs::FsError::None);
  file.reset();

  options.disposition = fs::CreateDisposition::Create;
  assert(vfs.open("game:\\created.bin", options, file) ==
         fs::FsError::AlreadyExists);

  options.disposition = fs::CreateDisposition::Overwrite;
  assert(vfs.open("game:\\created.bin", options, file) == fs::FsError::None);
}

void test_read_only_mount() {
  TempDirectory temp;
  {
    std::ofstream file(temp.path() / "default.dat", std::ios::binary);
    file << "readonly";
  }

  fs::VirtualFileSystem vfs;
  mount_host(vfs, temp.path(), true);

  std::unique_ptr<fs::FileHandle> file;
  fs::OpenOptions read{};
  assert(vfs.open("game:\\DEFAULT.dat", read, file) == fs::FsError::None);
  file.reset();
  read.disposition = fs::CreateDisposition::OpenIf;
  assert(vfs.open("game:\\default.dat", read, file) == fs::FsError::None);
  file.reset();
  assert(vfs.open("game:\\missing.dat", read, file) == fs::FsError::AccessDenied);

  fs::OpenOptions write{};
  write.access = fs::FileAccess::Write;
  assert(vfs.open("game:\\default.dat", write, file) == fs::FsError::ReadOnly);
  assert(vfs.create_directory("game:\\newdir") == fs::FsError::ReadOnly);
  assert(vfs.remove("game:\\default.dat") == fs::FsError::ReadOnly);
}

void test_longest_mount_wins() {
  TempDirectory root;
  TempDirectory partition;
  std::filesystem::create_directories(root.path() / "Partition1");
  {
    std::ofstream file(partition.path() / "selected.txt");
    file << "partition";
  }

  fs::VirtualFileSystem vfs;
  fs::HostPathDeviceOptions options{};
  options.read_only = false;
  auto broad = std::make_shared<fs::HostPathDevice>(
      "\\Device\\Harddisk0", root.path(), options);
  auto specific = std::make_shared<fs::HostPathDevice>(
      "\\Device\\Harddisk0\\Partition1", partition.path(), options);
  assert(vfs.register_device(broad) == fs::FsError::None);
  assert(vfs.register_device(specific) == fs::FsError::None);

  fs::FileInfo info{};
  assert(vfs.stat("\\Device\\Harddisk0\\Partition1\\selected.txt", info) ==
         fs::FsError::None);
  assert(info.size == 9);
}

void test_symbolic_link_loop_guard() {
  fs::VirtualFileSystem vfs;
  assert(vfs.register_symbolic_link("a:", "b:") == fs::FsError::None);
  assert(vfs.register_symbolic_link("b:", "a:") == fs::FsError::None);
  fs::ResolvedPath resolved;
  assert(vfs.resolve("a:\\loop.bin", resolved) == fs::FsError::TooManyLinks);
}


void test_host_symlink_escape_is_rejected_when_supported() {
  TempDirectory mounted;
  TempDirectory outside;
  {
    std::ofstream file(outside.path() / "secret.bin", std::ios::binary);
    file << "outside";
  }

  std::error_code ec;
  std::filesystem::create_directory_symlink(outside.path(), mounted.path() / "escape", ec);
  if (ec) {
    // Windows may require Developer Mode/elevation for symlink creation. The
    // traversal guard is still covered separately, so skip only this host-OS
    // capability check when links cannot be created.
    return;
  }

  fs::VirtualFileSystem vfs;
  mount_host(vfs, mounted.path());
  fs::FileInfo info{};
  assert(vfs.stat("game:\\escape\\secret.bin", info) == fs::FsError::AccessDenied);
}

void test_traversal_cannot_escape_mount() {
  TempDirectory temp;
  fs::VirtualFileSystem vfs;
  mount_host(vfs, temp.path());

  fs::ResolvedPath resolved;
  assert(vfs.resolve("game:\\..\\outside.bin", resolved) ==
         fs::FsError::InvalidPath);

  std::unique_ptr<fs::FileHandle> file;
  fs::OpenOptions options{};
  options.access = fs::FileAccess::Write;
  options.disposition = fs::CreateDisposition::OverwriteIf;
  assert(vfs.open("game:\\folder\\..\\..\\outside.bin", options, file) ==
         fs::FsError::InvalidPath);
}


void test_wildcard_directory_queries_and_metadata() {
  TempDirectory temp;
  std::filesystem::create_directories(temp.path() / "Data" / "SubDir");
  {
    std::ofstream(temp.path() / "Data" / "ALPHA.BIN", std::ios::binary) << "alpha";
    std::ofstream(temp.path() / "Data" / "beta.bin", std::ios::binary) << "beta";
    std::ofstream(temp.path() / "Data" / "notes.txt", std::ios::binary) << "notes";
  }

  fs::VirtualFileSystem vfs;
  mount_host(vfs, temp.path());

  fs::DirectoryQuery query{};
  query.pattern = "*.bin";
  query.include_directories = false;
  std::vector<fs::DirectoryEntry> entries;
  assert(vfs.query_directory("game:\\Data", query, entries) == fs::FsError::None);
  assert(entries.size() == 2);
  assert(fs::guest_path_equal(entries[0].name, "ALPHA.BIN"));
  assert(fs::guest_path_equal(entries[1].name, "beta.bin"));

  query.pattern = "?eta.*";
  query.max_entries = 1;
  assert(vfs.query_directory("game:\\Data", query, entries) == fs::FsError::None);
  assert(entries.size() == 1);
  assert(fs::guest_path_equal(entries.front().name, "beta.bin"));

  query.pattern = "*";
  query.max_entries = 0;
  query.include_files = false;
  query.include_directories = true;
  assert(vfs.query_directory("game:\\Data", query, entries) == fs::FsError::None);
  assert(entries.size() == 1);
  assert(entries.front().info.is_directory);
  assert((entries.front().info.attributes & fs::FileAttributeDirectory) != 0);

  fs::FileInfo info{};
  assert(vfs.stat("game:\\Data\\ALPHA.BIN", info) == fs::FsError::None);
  assert(info.size == 5);
  assert(info.allocation_size >= info.size);
  assert((info.attributes & fs::FileAttributeNormal) != 0);
}

void test_open_actions_and_share_modes() {
  TempDirectory temp;
  fs::VirtualFileSystem vfs;
  mount_host(vfs, temp.path());

  fs::OpenOptions options{};
  options.access = fs::FileAccess::Read | fs::FileAccess::Write;
  options.disposition = fs::CreateDisposition::OpenIf;
  fs::OpenAction action = fs::OpenAction::None;
  std::unique_ptr<fs::FileHandle> first;
  assert(vfs.open("game:\\shared.bin", options, first, &action) == fs::FsError::None);
  assert(action == fs::OpenAction::Created);
  first.reset();

  options.access = fs::FileAccess::Read;
  options.share = fs::ShareAccess::Read;
  assert(vfs.open("game:\\shared.bin", options, first, &action) == fs::FsError::None);
  assert(action == fs::OpenAction::Opened);

  fs::OpenOptions writer{};
  writer.access = fs::FileAccess::Write;
  writer.share = fs::ShareAccess::All;
  writer.disposition = fs::CreateDisposition::Open;
  std::unique_ptr<fs::FileHandle> second;
  assert(vfs.open("game:\\SHARED.bin", writer, second) ==
         fs::FsError::SharingViolation);
  assert(vfs.remove("game:\\shared.bin") == fs::FsError::SharingViolation);
  first.reset();

  assert(vfs.open("game:\\shared.bin", writer, second, &action) == fs::FsError::None);
  assert(action == fs::OpenAction::Opened);
  second.reset();

  writer.disposition = fs::CreateDisposition::Overwrite;
  assert(vfs.open("game:\\shared.bin", writer, second, &action) == fs::FsError::None);
  assert(action == fs::OpenAction::Overwritten);
  second.reset();

  writer.disposition = fs::CreateDisposition::Supersede;
  assert(vfs.open("game:\\shared.bin", writer, second, &action) == fs::FsError::None);
  assert(action == fs::OpenAction::Superseded);
  second.reset();
}

void test_mount_link_introspection_and_disk_space() {
  TempDirectory temp;
  fs::VirtualFileSystem vfs;
  auto device = mount_host(vfs, temp.path());

  const auto mounts = vfs.mounts();
  assert(mounts.size() == 1);
  assert(fs::guest_path_equal(mounts.front().mount_point, device->mount_point()));
  assert(!mounts.front().read_only);

  const auto links = vfs.symbolic_links();
  assert(links.size() == 2);

  fs::DiskSpace space{};
  assert(vfs.disk_space("game:", space) == fs::FsError::None);
  assert(space.capacity > 0);
  assert(space.capacity >= space.available);
}

void test_null_device() {
  fs::VirtualFileSystem vfs;
  auto null_device = std::make_shared<fs::NullDevice>("\\Device\\NullStorage");
  assert(vfs.register_device(null_device) == fs::FsError::None);
  assert(vfs.register_symbolic_link("cache:", null_device->mount_point()) ==
         fs::FsError::None);

  fs::FileInfo root_info{};
  assert(vfs.stat("cache:", root_info) == fs::FsError::None);
  assert(root_info.is_directory);
  assert(root_info.read_only);

  std::vector<fs::DirectoryEntry> entries;
  assert(vfs.list("cache:", entries) == fs::FsError::None);
  assert(entries.empty());

  fs::FileInfo missing{};
  assert(vfs.stat("cache:\\probe.dat", missing) == fs::FsError::NotFound);
  assert(vfs.create_directory("cache:\\foo") == fs::FsError::ReadOnly);
}

void test_directory_cursor_resume_and_restart() {
  TempDirectory temp;
  std::filesystem::create_directories(temp.path() / "Cursor");
  for (const auto name : {"a.bin", "b.bin", "c.bin", "d.bin", "skip.txt"}) {
    std::ofstream(temp.path() / "Cursor" / name, std::ios::binary) << name;
  }

  fs::VirtualFileSystem vfs;
  mount_host(vfs, temp.path());
  fs::DirectoryQuery query{};
  query.pattern = "*.bin";
  query.include_directories = false;
  query.max_entries = 1;  // One-shot limit must not truncate cursor contents.

  std::unique_ptr<fs::DirectoryCursor> cursor;
  assert(vfs.open_directory_cursor("game:\\Cursor", query, cursor) ==
         fs::FsError::None);
  assert(cursor);
  assert(cursor->size() == 4);

  std::vector<fs::DirectoryEntry> batch;
  bool at_end = false;
  assert(cursor->read(2, batch, at_end) == fs::FsError::None);
  assert(batch.size() == 2);
  assert(!at_end);
  assert(cursor->position() == 2);

  assert(cursor->read(2, batch, at_end) == fs::FsError::None);
  assert(batch.size() == 2);
  assert(at_end);
  assert(cursor->exhausted());

  assert(cursor->read(2, batch, at_end) == fs::FsError::None);
  assert(batch.empty());
  assert(at_end);

  cursor->restart();
  assert(cursor->position() == 0);
  assert(cursor->read(1, batch, at_end) == fs::FsError::None);
  assert(batch.size() == 1);
  assert(!at_end);
}

void test_dos_wildcard_semantics() {
  assert(fs::guest_wildcard_match("*.*", "README"));
  assert(fs::guest_wildcard_match("README.*", "README"));
  assert(fs::guest_wildcard_match("file>.bin", "file1.bin"));
  assert(fs::guest_wildcard_match("file>.bin", "file.bin"));
  assert(fs::guest_wildcard_match("plane<.bin", "plane_variant.bin"));
  assert(fs::guest_wildcard_match("README\"", "README"));
  assert(fs::guest_wildcard_match("README\"", "README."));
  assert(!fs::guest_wildcard_match("*.bin", "notes.txt"));
}

void test_host_metadata_updates() {
  TempDirectory temp;
  {
    std::ofstream(temp.path() / "metadata.bin", std::ios::binary) << "metadata";
  }
  fs::VirtualFileSystem vfs;
  mount_host(vfs, temp.path());

  fs::FileAttributeUpdate update{};
  update.mask = fs::FileAttributeReadOnly;
  update.value = fs::FileAttributeReadOnly;
  assert(vfs.set_attributes("game:\\metadata.bin", update) == fs::FsError::None);

  fs::FileInfo info{};
  assert(vfs.stat("game:\\metadata.bin", info) == fs::FsError::None);
  assert(info.read_only);
  assert((info.attributes & fs::FileAttributeReadOnly) != 0);

  update.value = fs::FileAttributeNone;
  assert(vfs.set_attributes("game:\\metadata.bin", update) == fs::FsError::None);
  assert(vfs.stat("game:\\metadata.bin", info) == fs::FsError::None);
  assert(!info.read_only);

  fs::FileAttributeUpdate unsupported{};
  unsupported.mask = fs::FileAttributeHidden;
  unsupported.value = fs::FileAttributeHidden;
  assert(vfs.set_attributes("game:\\metadata.bin", unsupported) ==
         fs::FsError::Unsupported);

  const auto target = std::filesystem::file_time_type::clock::now() -
                      std::chrono::hours(24);
  assert(vfs.set_last_write_time("game:\\metadata.bin", target) ==
         fs::FsError::None);
  assert(vfs.stat("game:\\metadata.bin", info) == fs::FsError::None);
  auto delta = info.last_write_time - target;
  if (delta < decltype(delta)::zero()) delta = -delta;
  assert(delta < std::chrono::seconds(2));
}

void test_read_only_content_device_boundary() {
  fs::VirtualFileSystem vfs;
  auto source = std::make_shared<TestContentSource>();
  auto device = std::make_shared<fs::ReadOnlyContentDevice>(
      "\\Device\\CdRom0", source);
  assert(vfs.register_device(device) == fs::FsError::None);
  assert(vfs.register_symbolic_link("d:", device->mount_point()) ==
         fs::FsError::None);
  assert(vfs.set_working_directory("d:") == fs::FsError::None);

  fs::FileInfo info{};
  assert(vfs.stat("d:\\Data\\DEFAULT.XEX", info) == fs::FsError::None);
  assert(info.size == 9);
  assert(info.read_only);
  assert((info.attributes & fs::FileAttributeReadOnly) != 0);

  std::unique_ptr<fs::FileHandle> file;
  fs::OpenOptions read{};
  read.access = fs::FileAccess::Read;
  assert(vfs.open("Data\\default.xex", read, file) == fs::FsError::None);
  std::array<std::byte, 16> data{};
  std::size_t bytes_read = 0;
  assert(file->read(data, bytes_read) == fs::FsError::None);
  assert(bytes_read == 9);
  assert(data[0] == std::byte{'X'});
  assert(data[8] == std::byte{'X'});

  fs::OpenOptions write{};
  write.access = fs::FileAccess::Write;
  assert(vfs.open("d:\\Data\\default.xex", write, file) == fs::FsError::ReadOnly);
  assert(vfs.remove("d:\\Data\\default.xex") == fs::FsError::ReadOnly);

  std::vector<fs::DirectoryEntry> entries;
  fs::DirectoryQuery query{};
  query.pattern = "*.*";
  query.include_directories = false;
  assert(vfs.query_directory("d:\\Data", query, entries) == fs::FsError::None);
  assert(entries.size() == 4);  // README is included by DOS-style *.* semantics.

  fs::DiskSpace space{};
  assert(vfs.disk_space("d:", space) == fs::FsError::None);
  assert(space.capacity == 4'700'000'000ull);
  assert(space.free == 0);
  assert(space.available == 0);
}

void test_gdfx_image_source_and_vfs() {
  constexpr std::uint32_t kTitleId = 0x4E4D07D1u;
  constexpr std::uint32_t kMediaId = 0xAABBCCDDu;
  TempDirectory temp;
  const auto image_path = temp.path() / "game.iso";
  write_bytes(image_path, make_test_gdfx(kTitleId, kMediaId, 0x0000FB20ull));

  auto source = std::make_shared<fs::GdfxImageSource>(image_path);
  assert(source->initialize() == fs::FsError::None);
  assert(source->info().game_partition_offset == 0x0000FB20ull);
  assert(source->info().root_sector == 40);

  fs::FileInfo info{};
  assert(source->stat("DEFAULT.XEX", info) == fs::FsError::None);
  assert(info.size == 0x80);
  assert(info.read_only);
  assert(!info.is_directory);

  // read_all() (the primitive the automatic game preparation pipeline uses
  // to pull a whole default.xex out of a mounted disc image with no
  // extraction to a temporary file - see xenon/recomp/artifact_cache.hpp and
  // tools/xenon_prepare/) must return exactly the file's full, correct
  // contents.
  {
    std::vector<std::byte> whole_file;
    assert(fs::read_all(*source, "DEFAULT.XEX", whole_file) == fs::FsError::None);
    assert(whole_file.size() == info.size);
    std::array<std::byte, 0x80> direct{};
    std::size_t direct_bytes_read = 0;
    assert(source->read_at("DEFAULT.XEX", 0, direct, direct_bytes_read) == fs::FsError::None);
    assert(direct_bytes_read == direct.size());
    assert(std::equal(whole_file.begin(), whole_file.end(), direct.begin()));
  }

  std::vector<fs::DirectoryEntry> root_entries;
  assert(source->list("", root_entries) == fs::FsError::None);
  assert(root_entries.size() == 2);
  assert(fs::guest_path_equal(root_entries[0].name, "default.xex"));
  assert(fs::guest_path_equal(root_entries[1].name, "Data"));

  std::array<std::byte, 6> plane{};
  std::size_t bytes_read = 0;
  assert(source->read_at("data\\PLANE.BIN", 0, plane, bytes_read) ==
         fs::FsError::None);
  assert(bytes_read == plane.size());
  assert(plane[0] == std::byte{'C'});
  assert(plane[5] == std::byte{'4'});

  fs::VirtualFileSystem vfs;
  auto device = std::make_shared<fs::ReadOnlyContentDevice>(
      "\\Device\\CdRom0", source);
  assert(vfs.register_device(device) == fs::FsError::None);
  assert(vfs.register_symbolic_link("game:", device->mount_point()) ==
         fs::FsError::None);
  assert(vfs.register_symbolic_link("d:", device->mount_point()) ==
         fs::FsError::None);

  std::unique_ptr<fs::FileHandle> file;
  fs::OpenOptions open{};
  assert(vfs.open("d:\\default.xex", open, file) == fs::FsError::None);
  std::array<std::byte, 4> magic{};
  assert(file->read(magic, bytes_read) == fs::FsError::None);
  assert(bytes_read == 4);
  assert(magic[0] == std::byte{'X'} && magic[3] == std::byte{'2'});

  fs::DiskSpace space{};
  assert(vfs.disk_space("d:", space) == fs::FsError::None);
  assert(space.capacity == source->info().image_size);
  assert(space.free == 0);

  auto corrupt = make_test_gdfx(kTitleId, kMediaId);
  constexpr std::size_t kRootOffset = 40 * 2048;
  // The second root record is ordinal 7. Point its left child back to itself
  // and ensure the parser rejects the directory-tree cycle.
  write_le16(corrupt, kRootOffset + 28, 7);
  const auto corrupt_path = temp.path() / "corrupt.iso";
  write_bytes(corrupt_path, corrupt);
  fs::GdfxImageSource corrupt_source(corrupt_path);
  assert(corrupt_source.initialize() == fs::FsError::InvalidArgument);
}

void test_stfs_package_source_and_materializer() {
  constexpr std::uint32_t kTitleId = 0x4E4D07D1u;
  constexpr std::uint32_t kMediaId = 0x11223344u;
  TempDirectory temp;
  const auto package_path = temp.path() / "addon.live";
  auto package = make_test_stfs(kTitleId, kMediaId);
  write_bytes(package_path, package);

  fs::StfsPackageMetadata metadata{};
  assert(fs::read_stfs_metadata(package_path, metadata) == fs::FsError::None);
  assert(metadata.package_type == fs::StfsPackageType::Live);
  assert(metadata.content_type == fs::XboxContentType::MarketplaceContent);
  assert(metadata.execution_info.title_id == kTitleId);
  assert(metadata.execution_info.media_id == kMediaId);
  assert(metadata.display_name == "Test DLC");
  assert(metadata.description == "Synthetic STFS package");
  assert(metadata.publisher == "Xenon Tests");
  assert(metadata.title_name == "Test Game");
  assert(metadata.content_id_hex ==
         "101112131415161718191A1B1C1D1E1F20212223");

  auto source = std::make_shared<fs::StfsPackageSource>(package_path);
  assert(source->initialize() == fs::FsError::None);

  std::vector<fs::DirectoryEntry> root;
  assert(source->list("", root) == fs::FsError::None);
  assert(root.size() == 1);
  assert(root[0].name == "Content");
  assert(root[0].info.is_directory);

  fs::FileInfo payload_info{};
  assert(source->stat("content\\DATA.BIN", payload_info) == fs::FsError::None);
  assert(!payload_info.is_directory);
  assert(payload_info.size == 5000);

  std::array<std::byte, 32> across_boundary{};
  std::size_t bytes_read = 0;
  assert(source->read_at("Content\\data.bin", 4088, across_boundary, bytes_read) ==
         fs::FsError::None);
  assert(bytes_read == across_boundary.size());
  for (std::size_t i = 0; i < across_boundary.size(); ++i) {
    const auto logical = 4088 + i;
    const auto expected = static_cast<std::byte>((logical * 37u + 11u) & 0xFFu);
    assert(across_boundary[i] == expected);
  }

  fs::VirtualFileSystem vfs;
  auto device = std::make_shared<fs::ReadOnlyContentDevice>(
      "\\\\Device\\\\Content0", source);
  assert(vfs.register_device(device) == fs::FsError::None);
  assert(vfs.register_symbolic_link("dlc:", device->mount_point()) ==
         fs::FsError::None);
  std::unique_ptr<fs::FileHandle> file;
  fs::OpenOptions open{};
  assert(vfs.open("dlc:\\Content\\data.bin", open, file) == fs::FsError::None);
  std::array<std::byte, 8> prefix{};
  assert(file->read(prefix, bytes_read) == fs::FsError::None);
  assert(bytes_read == prefix.size());

  const auto extracted = temp.path() / "materialized";
  assert(fs::materialize_content_source(*source, extracted) == fs::FsError::None);
  std::ifstream extracted_file(extracted / "Content" / "data.bin", std::ios::binary);
  assert(extracted_file);
  std::vector<unsigned char> materialized(5000);
  extracted_file.read(reinterpret_cast<char*>(materialized.data()),
                      static_cast<std::streamsize>(materialized.size()));
  assert(extracted_file.gcount() == static_cast<std::streamsize>(materialized.size()));
  for (std::size_t i = 0; i < materialized.size(); ++i) {
    assert(materialized[i] == static_cast<unsigned char>((i * 37u + 11u) & 0xFFu));
  }

  // Corrupt block 1's chain so it points to itself. The source must reject
  // the cycle while resolving the 5,000-byte payload.
  write_be32(package, 0xA000 + 0x18 + 0x14, 1);
  const auto corrupt_path = temp.path() / "corrupt.live";
  write_bytes(corrupt_path, package);
  fs::StfsPackageSource corrupt_source(corrupt_path);
  assert(corrupt_source.initialize() == fs::FsError::InvalidArgument);
}

// Disc and host names with characters outside the PC's code page used to throw
// out of the extractor and the host device.
void test_unusual_file_names() {
  for (unsigned value = 1; value < 256; ++value) {
    const std::string name(1, static_cast<char>(static_cast<unsigned char>(value)));
    const auto back = fs::guest_name_from_host(fs::host_name_from_guest(name));
    assert(back && *back == name);
  }

  // "pla<0x81><0xE9>.bin": the first byte has no Windows-1252 character.
  const std::string odd = "pla\x81\xE9.bin";
  TempDirectory temp;
  auto image = make_test_gdfx(0x4E4D07D1u, 0xAABBCCDDu);
  const std::string_view plain = "plane.bin";
  const auto name_at = std::search(
      image.begin(), image.end(), plain.begin(), plain.end(),
      [](std::byte lhs, char rhs) { return std::to_integer<char>(lhs) == rhs; });
  assert(name_at != image.end());
  const auto name_offset = static_cast<std::size_t>(name_at - image.begin());
  assert(odd.size() == plain.size());
  for (std::size_t i = 0; i < odd.size(); ++i) {
    image[name_offset + i] = static_cast<std::byte>(static_cast<unsigned char>(odd[i]));
  }
  write_bytes(temp.path() / "odd.iso", image);
  fs::GdfxImageSource source(temp.path() / "odd.iso");
  assert(source.initialize() == fs::FsError::None);

  // The device root's own folder name is outside every 8-bit code page.
  const auto root = temp.path() / std::filesystem::path(u8"\u6226\u95D8\u6A5F");
#ifdef _WIN32
  assert(fs::materialize_content_source(source, root) == fs::FsError::None);
#else
  // Some hosts only accept valid UTF-8 names; either way nothing may throw.
  if (fs::materialize_content_source(source, root) != fs::FsError::None) return;
#endif
  fs::VirtualFileSystem vfs;
  mount_host(vfs, root);
  std::vector<fs::DirectoryEntry> entries;
  assert(vfs.list("game:\\Data", entries) == fs::FsError::None);
  assert(entries.size() == 1 && entries[0].name == odd);
  std::unique_ptr<fs::FileHandle> file;
  assert(vfs.open("game:\\data\\" + odd, fs::OpenOptions{}, file) == fs::FsError::None);
  std::array<std::byte, 6> bytes{};
  std::size_t read = 0;
  assert(file->read(bytes, read) == fs::FsError::None);
  assert(read == bytes.size() && bytes[0] == std::byte{'C'});

#ifdef _WIN32
  // A host file no guest name can express is left out of the listing.
  std::ofstream(root / "Data" / std::filesystem::path(u8"\u6226.txt")) << "x";
  assert(vfs.list("game:\\Data", entries) == fs::FsError::None);
  assert(entries.size() == 1);
#endif

  // A ':' would write an alternate data stream instead of a file.
  image[name_offset] = std::byte{'a'};
  image[name_offset + 1] = std::byte{':'};
  write_bytes(temp.path() / "stream.iso", image);
  fs::GdfxImageSource stream(temp.path() / "stream.iso");
  assert(stream.initialize() == fs::FsError::InvalidArgument);
}

void test_content_probe_and_xex_metadata() {
  constexpr std::uint32_t kTitleId = 0x4E4D07D1u;
  constexpr std::uint32_t kMediaId = 0x11223344u;
  TempDirectory temp;
  write_bytes(temp.path() / "DeFaUlT.XeX", make_test_xex(kTitleId, kMediaId));

  fs::ContentProbe probe;
  const auto result = probe.probe(temp.path());
  assert(result.identified());
  assert(result.source_type == fs::ContentSourceType::Directory);
  assert(result.executable_path.filename() == "DeFaUlT.XeX");
  assert(result.xex.execution_info.has_value());
  const auto& execution = *result.xex.execution_info;
  assert(execution.title_id == kTitleId);
  assert(execution.media_id == kMediaId);
  assert(execution.version.major == 2);
  assert(execution.version.minor == 1);
  assert(execution.version.build == 12345);
  assert(execution.version.qfe == 7);
  assert(execution.disc_number == 1);
  assert(execution.disc_count == 2);
  assert(result.xex.original_pe_name == "default.exe");
  assert(fs::format_xbox_id(kTitleId) == "4E4D07D1");

  const auto direct = probe.probe(temp.path() / "DeFaUlT.XeX");
  assert(direct.identified());
  assert(direct.source_type == fs::ContentSourceType::Xex);

  {
    std::ofstream package(temp.path() / "truncated.stfs", std::ios::binary);
    package.write("LIVE", 4);
  }
  const auto truncated_stfs = probe.probe(temp.path() / "truncated.stfs");
  assert(truncated_stfs.status == fs::ContentProbeStatus::Invalid);
  assert(truncated_stfs.source_type == fs::ContentSourceType::StfsPackageCandidate);

  write_bytes(temp.path() / "addon.stfs", make_test_stfs(kTitleId, kMediaId));
  const auto stfs = probe.probe(temp.path() / "addon.stfs");
  assert(stfs.identified());
  assert(!stfs.has_game_identity());
  assert(stfs.source_type == fs::ContentSourceType::StfsPackage);
  assert(stfs.stfs.has_value());
  assert(stfs.stfs->execution_info.title_id == kTitleId);
  assert(stfs.stfs->execution_info.media_id == kMediaId);
  assert(stfs.stfs->display_name == "Test DLC");
  assert(stfs.stfs->publisher == "Xenon Tests");

  write_bytes(temp.path() / "disc.iso", make_test_gdfx(kTitleId, kMediaId));
  const auto image = probe.probe(temp.path() / "disc.iso");
  assert(image.identified());
  assert(image.source_type == fs::ContentSourceType::GdfxImage);
  assert(image.executable_path.empty());
  assert(fs::guest_path_equal(image.executable_guest_path, "d:\\default.xex"));
  assert(image.xex.execution_info->title_id == kTitleId);

  {
    std::ofstream descriptor(temp.path() / "disc.dvd");
    descriptor << "LayerBreak=1913760\n";
    descriptor << "disc.iso\n";
  }
  const auto descriptor = probe.probe(temp.path() / "disc.dvd");
  assert(descriptor.identified());
  assert(descriptor.source_type == fs::ContentSourceType::GdfxImage);
  assert(descriptor.resolved_source_path.filename() == "disc.iso");

  {
    std::ofstream bad_image(temp.path() / "bad.iso", std::ios::binary);
    bad_image.write("notgdfx", 7);
  }
  const auto bad_image = probe.probe(temp.path() / "bad.iso");
  assert(bad_image.status == fs::ContentProbeStatus::Invalid);
  assert(bad_image.source_type == fs::ContentSourceType::GdfxImageCandidate);

  TempDirectory invalid_dir;
  const auto invalid = probe.probe(invalid_dir.path());
  assert(invalid.status == fs::ContentProbeStatus::Invalid);
}

}  // namespace

int main() {
  test_path_normalization();
  test_mount_links_and_relative_paths();
  test_file_lifecycle();
  test_dispositions();
  test_read_only_mount();
  test_longest_mount_wins();
  test_symbolic_link_loop_guard();
  test_host_symlink_escape_is_rejected_when_supported();
  test_traversal_cannot_escape_mount();
  test_wildcard_directory_queries_and_metadata();
  test_open_actions_and_share_modes();
  test_mount_link_introspection_and_disk_space();
  test_null_device();
  test_directory_cursor_resume_and_restart();
  test_dos_wildcard_semantics();
  test_host_metadata_updates();
  test_read_only_content_device_boundary();
  test_gdfx_image_source_and_vfs();
  test_stfs_package_source_and_materializer();
  test_unusual_file_names();
  test_content_probe_and_xex_metadata();
  return 0;
}

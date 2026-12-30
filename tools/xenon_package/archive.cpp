#include "xenon_package/archive.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <map>
#include <stdexcept>
#include <system_error>

// Only miniz's own names; its zlib aliases would go unused.
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include <miniz/miniz.h>

#include "support/utf8_path.hpp"

namespace xenon::package {
namespace {

namespace fs = std::filesystem;
using tool_support::path_text;

constexpr std::array<char, 16> kTrailerMark{'X', 'E', 'N', 'O', 'N', '-', 'P', 'A',
                                            'C', 'K', 'A', 'G', 'E', '-', '0', '1'};
constexpr std::uint64_t kTrailerSize = 8 + 8 + kTrailerMark.size();

std::uint64_t size_of(const fs::path& file) {
  std::error_code ec;
  const auto size = fs::file_size(file, ec);
  if (ec) throw ArchiveError("cannot read " + path_text(file) + ": " + ec.message());
  return size;
}

std::string zip_error(mz_zip_archive& zip) {
  return mz_zip_get_error_string(mz_zip_get_last_error(&zip));
}

// An archive's bytes within a larger file.
struct ReadWindow {
  std::ifstream file;
  std::uint64_t start{};
};

std::size_t read_window(void* opaque, mz_uint64 offset, void* buffer, std::size_t size) {
  auto& window = *static_cast<ReadWindow*>(opaque);
  window.file.clear();
  window.file.seekg(static_cast<std::streamoff>(window.start + offset));
  window.file.read(static_cast<char*>(buffer), static_cast<std::streamsize>(size));
  return static_cast<std::size_t>(window.file.gcount());
}

struct WriteWindow {
  std::fstream file;
  std::uint64_t start{};
};

std::size_t write_window(void* opaque, mz_uint64 offset, const void* buffer, std::size_t size) {
  auto& window = *static_cast<WriteWindow*>(opaque);
  window.file.seekp(static_cast<std::streamoff>(window.start + offset));
  window.file.write(static_cast<const char*>(buffer), static_cast<std::streamsize>(size));
  return window.file ? size : 0;
}

std::size_t write_stream(void* opaque, mz_uint64 offset, const void* buffer, std::size_t size) {
  auto& out = *static_cast<std::ofstream*>(opaque);
  out.seekp(static_cast<std::streamoff>(offset));
  out.write(static_cast<const char*>(buffer), static_cast<std::streamsize>(size));
  return out ? size : 0;
}

struct TextSink {
  std::string text;
  std::size_t limit{};
};

// Refusing bytes past the limit ends the extraction there.
std::size_t write_text(void* opaque, mz_uint64 offset, const void* buffer, std::size_t size) {
  auto& sink = *static_cast<TextSink*>(opaque);
  if (offset != sink.text.size()) return 0;
  const auto kept = std::min(size, sink.limit - sink.text.size());
  sink.text.append(static_cast<const char*>(buffer), kept);
  return kept;
}

bool already_compressed(std::string_view name) {
  const auto dot = name.rfind('.');
  if (dot == std::string_view::npos) return false;
  std::string extension(name.substr(dot));
  for (auto& c : extension) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return extension == ".png" || extension == ".jpg" || extension == ".webp" || extension == ".zip";
}

mz_uint write_flags(std::string_view name) {
  return static_cast<mz_uint>(already_compressed(name) ? MZ_NO_COMPRESSION : MZ_BEST_COMPRESSION);
}

}  // namespace

bool is_safe_entry_name(std::string_view name) {
  if (name.empty() || name.size() > 240) return false;
  std::size_t begin = 0;
  while (begin <= name.size()) {
    const auto end = std::min(name.find('/', begin), name.size());
    const auto part = name.substr(begin, end - begin);
    if (part.empty() || part == "." || part == ".." || part.back() == '.' || part.back() == ' ') return false;
    for (const char c : part)
      if (static_cast<unsigned char>(c) < 0x20 || std::string_view("\\:*?\"<>|").find(c) != std::string_view::npos)
        return false;
    begin = end + 1;
  }
  return true;
}

struct ArchiveWriter::Impl {
  WriteWindow window;
  mz_zip_archive zip{};
  std::uint64_t size{};
};

ArchiveWriter::ArchiveWriter(const fs::path& file) : impl_(std::make_unique<Impl>()) {
  { std::ofstream create(file, std::ios::binary | std::ios::app); }
  impl_->window.start = size_of(file);
  impl_->window.file.open(file, std::ios::binary | std::ios::in | std::ios::out);
  if (!impl_->window.file) throw ArchiveError("cannot write " + path_text(file));
  impl_->zip.m_pWrite = write_window;
  impl_->zip.m_pIO_opaque = &impl_->window;
  if (!mz_zip_writer_init_v2(&impl_->zip, 0, 0))
    throw ArchiveError("cannot start the archive: " + zip_error(impl_->zip));
}

ArchiveWriter::~ArchiveWriter() { mz_zip_writer_end(&impl_->zip); }

void ArchiveWriter::add_file(std::string_view name, const fs::path& source) {
  if (!is_safe_entry_name(name)) throw ArchiveError("not a usable file name: " + std::string(name));
  ReadWindow input;
  input.file.open(source, std::ios::binary);
  if (!input.file) throw ArchiveError("cannot read " + path_text(source));
  const auto size = size_of(source);
  if (!mz_zip_writer_add_read_buf_callback(&impl_->zip, std::string(name).c_str(), read_window, &input, size,
                                           nullptr, nullptr, 0, write_flags(name), nullptr, 0, nullptr, 0))
    throw ArchiveError("cannot pack " + path_text(source) + ": " + zip_error(impl_->zip));
  if (size_of(source) != size) throw ArchiveError(path_text(source) + " changed while it was packed");
}

void ArchiveWriter::add_text(std::string_view name, std::string_view text) {
  if (!is_safe_entry_name(name)) throw ArchiveError("not a usable file name: " + std::string(name));
  if (!mz_zip_writer_add_mem(&impl_->zip, std::string(name).c_str(), text.data(), text.size(),
                             write_flags(name)))
    throw ArchiveError("cannot pack " + std::string(name) + ": " + zip_error(impl_->zip));
}

void ArchiveWriter::finish() {
  if (!mz_zip_writer_finalize_archive(&impl_->zip))
    throw ArchiveError("cannot finish the archive: " + zip_error(impl_->zip));
  impl_->size = impl_->zip.m_archive_size;
  impl_->window.file.close();
  if (impl_->window.file.fail()) throw ArchiveError("cannot finish the archive: the disk may be full");
}

std::uint64_t ArchiveWriter::start() const { return impl_->window.start; }
std::uint64_t ArchiveWriter::size() const { return impl_->size; }

struct ArchiveReader::Impl {
  ReadWindow window;
  mz_zip_archive zip{};
  std::vector<Entry> entries;
  std::map<std::string, mz_uint, std::less<>> index;

  mz_uint find(std::string_view name) const {
    const auto found = index.find(name);
    if (found == index.end()) throw ArchiveError("the package has no " + std::string(name));
    return found->second;
  }
};

ArchiveReader::ArchiveReader(const fs::path& file) : ArchiveReader(file, 0, size_of(file)) {}

ArchiveReader::ArchiveReader(const fs::path& file, std::uint64_t start, std::uint64_t size)
    : impl_(std::make_unique<Impl>()) {
  impl_->window.file.open(file, std::ios::binary);
  impl_->window.start = start;
  impl_->zip.m_pRead = read_window;
  impl_->zip.m_pIO_opaque = &impl_->window;
  if (!impl_->window.file || !mz_zip_reader_init(&impl_->zip, size, 0))
    throw ArchiveError(path_text(file) + " is not a readable zip archive");
  // A destructor does not run for an object whose constructor threw.
  struct Guard {
    mz_zip_archive* zip;
    ~Guard() { if (zip) mz_zip_reader_end(zip); }
  } guard{&impl_->zip};
  const auto count = mz_zip_reader_get_num_files(&impl_->zip);
  for (mz_uint i = 0; i < count; ++i) {
    mz_zip_archive_file_stat stat{};
    if (!mz_zip_reader_file_stat(&impl_->zip, i, &stat))
      throw ArchiveError(path_text(file) + " has a damaged directory");
    if (stat.m_is_directory) continue;
    const std::string name = stat.m_filename;
    if (!is_safe_entry_name(name)) throw ArchiveError("the package has an unsafe file name: " + name);
    if (!impl_->index.emplace(name, i).second) throw ArchiveError("the package has " + name + " twice");
    impl_->entries.push_back({name, stat.m_uncomp_size});
  }
  guard.zip = nullptr;
}

ArchiveReader::~ArchiveReader() { mz_zip_reader_end(&impl_->zip); }

const std::vector<ArchiveReader::Entry>& ArchiveReader::entries() const { return impl_->entries; }
bool ArchiveReader::contains(std::string_view name) const { return impl_->index.contains(name); }

std::string ArchiveReader::read_text(std::string_view name, std::uint64_t limit) const {
  const auto index = impl_->find(name);
  mz_zip_archive_file_stat stat{};
  if (!mz_zip_reader_file_stat(&impl_->zip, index, &stat) || stat.m_uncomp_size > limit)
    throw ArchiveError(std::string(name) + " is too large");
  TextSink sink{{}, static_cast<std::size_t>(limit)};
  if (!mz_zip_reader_extract_to_callback(&impl_->zip, index, write_text, &sink, 0))
    throw ArchiveError("cannot read " + std::string(name) + ": " + zip_error(impl_->zip));
  return std::move(sink.text);
}

std::string ArchiveReader::read_start(std::string_view name, std::size_t count) const {
  TextSink sink{{}, count};
  // Fails by design once the sink is full.
  mz_zip_reader_extract_to_callback(&impl_->zip, impl_->find(name), write_text, &sink, 0);
  mz_zip_clear_last_error(&impl_->zip);
  return std::move(sink.text);
}

void ArchiveReader::extract(std::string_view name, const fs::path& destination) const {
  const auto index = impl_->find(name);
  std::ofstream out(destination, std::ios::binary | std::ios::trunc);
  if (!out) throw ArchiveError("cannot write " + path_text(destination));
  const bool extracted = mz_zip_reader_extract_to_callback(&impl_->zip, index, write_stream, &out, 0) != 0;
  const auto reason = extracted ? std::string() : zip_error(impl_->zip);
  out.close();
  if (!extracted) throw ArchiveError("cannot unpack " + std::string(name) + ": " + reason);
  if (out.fail()) throw ArchiveError("cannot write " + path_text(destination) + ": the disk may be full");
}

void append_trailer(const fs::path& file, const AppendedArchive& archive) {
  std::array<char, kTrailerSize> bytes{};
  for (std::size_t i = 0; i < 8; ++i) {
    bytes[i] = static_cast<char>(archive.start >> (i * 8));
    bytes[8 + i] = static_cast<char>(archive.size >> (i * 8));
  }
  std::copy(kTrailerMark.begin(), kTrailerMark.end(), bytes.begin() + 16);
  std::ofstream out(file, std::ios::binary | std::ios::app);
  out.write(bytes.data(), bytes.size());
  out.close();
  if (out.fail()) throw ArchiveError("cannot write " + path_text(file));
}

bool find_appended_archive(const fs::path& file, AppendedArchive& archive) {
  const auto size = size_of(file);
  if (size < kTrailerSize) return false;
  std::ifstream in(file, std::ios::binary);
  in.seekg(static_cast<std::streamoff>(size - kTrailerSize));
  std::array<char, kTrailerSize> bytes{};
  if (!in.read(bytes.data(), bytes.size())) throw ArchiveError("cannot read " + path_text(file));
  if (!std::equal(kTrailerMark.begin(), kTrailerMark.end(), bytes.begin() + 16)) return false;
  archive = {};
  for (std::size_t i = 0; i < 8; ++i) {
    archive.start |= std::uint64_t(static_cast<unsigned char>(bytes[i])) << (i * 8);
    archive.size |= std::uint64_t(static_cast<unsigned char>(bytes[8 + i])) << (i * 8);
  }
  if (archive.size > size - kTrailerSize || archive.start != size - kTrailerSize - archive.size)
    throw ArchiveError(path_text(file) + " is damaged; download it again");
  return true;
}

}  // namespace xenon::package

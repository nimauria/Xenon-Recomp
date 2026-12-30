#pragma once

// A minimal XEX2 image that XEX Loader V2 parses whole and whose content is
// one chosen byte, so tests can tell executables, and an executable with a
// title update applied, apart by their hashes.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace xenon::test::identity {

inline void be32(std::vector<std::byte>& bytes, std::size_t offset, std::uint32_t value) {
  bytes[offset] = static_cast<std::byte>(value >> 24);
  bytes[offset + 1] = static_cast<std::byte>(value >> 16);
  bytes[offset + 2] = static_cast<std::byte>(value >> 8);
  bytes[offset + 3] = static_cast<std::byte>(value);
}

inline void le16(std::vector<std::byte>& bytes, std::size_t offset, std::uint16_t value) {
  bytes[offset] = static_cast<std::byte>(value);
  bytes[offset + 1] = static_cast<std::byte>(value >> 8);
}

inline void le32(std::vector<std::byte>& bytes, std::size_t offset, std::uint32_t value) {
  bytes[offset] = static_cast<std::byte>(value);
  bytes[offset + 1] = static_cast<std::byte>(value >> 8);
  bytes[offset + 2] = static_cast<std::byte>(value >> 16);
  bytes[offset + 3] = static_cast<std::byte>(value >> 24);
}

inline void write_str(std::vector<std::byte>& bytes, std::size_t offset, const char* text) {
  std::size_t i = 0;
  for (; text[i] != '\0'; ++i) bytes[offset + i] = static_cast<std::byte>(text[i]);
  bytes[offset + i] = std::byte{0};
}

constexpr std::uint32_t kLoadAddress = 0x80000000u;
constexpr std::uint32_t kTextRva = 0x10000u;
constexpr std::uint32_t kDataRva = 0x20000u;
struct ExecInfoSpec {
  std::uint32_t title_id;
  std::uint32_t media_id;
  std::uint32_t version;       // xbox::XexVersion::value
  std::uint32_t base_version;  // xbox::XexVersion::value
};

// Builds a minimal, structurally-valid, uncompressed/unencrypted XEX2 image
// with a real XEX_HEADER_EXECUTION_INFO optional header (so title/media/
// version identity is genuinely parsed, not left at the zero default) and a
// one-byte `content_marker` written into an otherwise-fixed .text section, so
// two images built from different (module_flags, exec, content_marker)
// values are byte-identical everywhere except that one marker - making the
// resulting effective_image hash differ if and only if the marker differs.
// Layout mirrors tests/core/guest_import_negative_tests.cpp's proven-working
// make_minimal_xex() (same header/security/PE offset scheme), minus the
// imports/TLS optional headers this file's tests do not need.
inline std::vector<std::byte> make_identity_xex(std::uint32_t module_flags, const ExecInfoSpec& exec,
                                         std::byte content_marker) {
  constexpr std::size_t header = 0x300;
  constexpr std::size_t security = 0x40;                  // fixed 0x184 bytes -> ends 0x1C4
  constexpr std::size_t execution_info_offset = 0x1D0;     // 0x18 bytes -> ends 0x1E8, clear of security
  constexpr std::size_t pe = 0x380;
  constexpr std::size_t coff = pe + 4;
  constexpr std::size_t optional = coff + 20;
  constexpr std::size_t section = optional + 0xE0;
  constexpr std::size_t text_raw = 0x600;
  constexpr std::size_t data_raw = kDataRva;
  constexpr std::size_t file_size = header + data_raw + 0x40;

  std::vector<std::byte> bytes(file_size, std::byte{0});
  bytes[0] = std::byte{'X'}; bytes[1] = std::byte{'E'};
  bytes[2] = std::byte{'X'}; bytes[3] = std::byte{'2'};
  be32(bytes, 4, module_flags);
  be32(bytes, 8, static_cast<std::uint32_t>(header));
  be32(bytes, 0x10, static_cast<std::uint32_t>(security));
  be32(bytes, 0x14, 1u);  // one optional header: execution info
  be32(bytes, 0x18, 0x00040006u);  // kHeaderExecutionInfo
  be32(bytes, 0x1C, static_cast<std::uint32_t>(execution_info_offset));

  be32(bytes, security + 0x000, 0x184u);
  be32(bytes, security + 0x004, static_cast<std::uint32_t>(bytes.size() - header));
  be32(bytes, security + 0x110, kLoadAddress);

  // xex2_opt_execution_info: media_id, version, base_version, title_id (all
  // BE32), then platform/executable_table/disc_number/disc_count bytes and
  // a savegame_id BE32 - all left zero, unused by these tests.
  be32(bytes, execution_info_offset + 0x00, exec.media_id);
  be32(bytes, execution_info_offset + 0x04, exec.version);
  be32(bytes, execution_info_offset + 0x08, exec.base_version);
  be32(bytes, execution_info_offset + 0x0C, exec.title_id);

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

  write_str(bytes, section, ".text");
  le32(bytes, section + 4, 0x10);
  le32(bytes, section + 0xC, kTextRva);
  le32(bytes, section + 0x10, 0x10);
  le32(bytes, section + 0x14, static_cast<std::uint32_t>(text_raw));
  le32(bytes, section + 0x24, 0x60000020);
  // docs/xbox/XEX_LOADER_V2.md: the loader reads every section's bytes by
  // RVA from the effective image, never by PE PointerToRawData (retained
  // only as metadata) - so both the (unreached) blr and, critically, the
  // content_marker the tests below actually read back through guest memory
  // must be written at the RVA-based file offset (header + kTextRva), not
  // at header + text_raw. Writing them at text_raw put the marker where
  // effective_image never looks, so mapped guest memory always read 0
  // regardless of content_marker's value.
  be32(bytes, header + kTextRva, 0x4E800020u);  // blr - never actually reached by these tests
  bytes[header + kTextRva + 4] = content_marker;

  const std::size_t data_section = section + 0x28;
  write_str(bytes, data_section, ".data");
  le32(bytes, data_section + 4, 0x40);
  le32(bytes, data_section + 0xC, kDataRva);
  le32(bytes, data_section + 0x10, 0x40);
  le32(bytes, data_section + 0x14, static_cast<std::uint32_t>(data_raw));
  le32(bytes, data_section + 0x24, 0xC0000040u);

  return bytes;
}

}  // namespace xenon::test::identity

#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "xenon/gpu/edram.hpp"
#include "xenon/gpu/ir.hpp"
#include "xenon/gpu/register_file.hpp"
#include "xenon/gpu/shader.hpp"

namespace xenon::gpu {

// Deterministic frontend capture of one PM4 submission. The active shaders are
// retained because a draw may reference instruction memory populated by an
// earlier submission rather than by an IM_LOAD inside this submission.
struct FrontendSubmissionCapture {
  enum class Source : std::uint8_t { Buffer, Ring };

  Source source{Source::Buffer};
  std::uint32_t physical_address{};
  std::uint32_t dword_count{};
  std::uint32_t capacity_dwords{};
  std::uint32_t read_index{};
  std::uint32_t write_index{};
  std::uint32_t resulting_read_index{};
  RegisterFile::Snapshot initial_registers{};
  RegisterFile::Snapshot final_registers{};
  std::optional<ShaderProgram> initial_vertex_program{};
  std::optional<ShaderProgram> initial_pixel_program{};
  std::vector<ir::Command> commands{};
};

enum class CaptureRangeUsage : std::uint32_t {
  None = 0,
  CommandStream = 1u << 0,
  IndirectBuffer = 1u << 1,
  ShaderSource = 1u << 2,
  VertexBuffer = 1u << 3,
  IndexBuffer = 1u << 4,
  Texture = 1u << 5,
  ResolveDestination = 1u << 6,
  MemoryExport = 1u << 7,
  FrontendSideEffect = 1u << 8,
};

[[nodiscard]] constexpr CaptureRangeUsage operator|(CaptureRangeUsage a,
                                                    CaptureRangeUsage b) noexcept {
  return static_cast<CaptureRangeUsage>(static_cast<std::uint32_t>(a) |
                                        static_cast<std::uint32_t>(b));
}
[[nodiscard]] constexpr CaptureRangeUsage operator&(CaptureRangeUsage a,
                                                    CaptureRangeUsage b) noexcept {
  return static_cast<CaptureRangeUsage>(static_cast<std::uint32_t>(a) &
                                        static_cast<std::uint32_t>(b));
}
inline CaptureRangeUsage& operator|=(CaptureRangeUsage& a,
                                    CaptureRangeUsage b) noexcept {
  a = a | b;
  return a;
}

struct CapturedPhysicalRange {
  std::uint32_t physical_address{};
  CaptureRangeUsage usage{CaptureRangeUsage::None};
  std::vector<std::byte> bytes{};
};

// Guest memory the CPU rewrote during a recording: `bytes` take effect at
// `physical_address` before the command at `command_index` is replayed.
struct CapturedMemoryUpdate {
  std::uint64_t command_index{};
  std::uint32_t physical_address{};
  std::vector<std::byte> bytes{};
};

// Follows the guest memory a recording's commands read, one 4 KiB page at a
// time, as the recording goes: what each page held when first read, and each
// later change. Without it a long recording replays its first frames with
// buffers and textures as the last frame left them.
class CaptureMemoryTimeline {
 public:
  static constexpr std::uint32_t kPageBytes = 4096u;

  // The page at `page_address` held `bytes` for the commands from
  // `command_index` on. Calls come in command order.
  void observe(std::uint64_t command_index, std::uint32_t page_address,
               std::span<const std::byte> bytes);
  // The GPU writes this memory: its contents come from replaying the work, so
  // no CPU update is recorded or applied for it.
  void exclude(std::uint32_t address, std::uint32_t size);
  [[nodiscard]] bool excluded(std::uint32_t page_address) const;

  // Sets every observed byte of `ranges` to its first-read value and returns
  // the later changes, in command order.
  [[nodiscard]] std::vector<CapturedMemoryUpdate> finish(
      std::vector<CapturedPhysicalRange>& ranges);

 private:
  struct Page {
    std::vector<std::byte> first{};
    std::vector<std::byte> current{};
  };
  std::unordered_map<std::uint32_t, Page> pages_{};
  std::unordered_set<std::uint32_t> excluded_{};
  std::vector<CapturedMemoryUpdate> updates_{};
};

// Portable capture schema v2 (v1 files, without memory updates, still load).
// The physical snapshots are post-frontend / pre-backend state, matching FrontendSubmissionCapture::commands.
// EDRAM is always the complete canonical 10 MiB store so backend replay has no
// hidden dependency on native render-target ownership from a previous frame.
struct PortableSubmissionCapture {
  static constexpr std::uint32_t kSchemaVersion = 2;

  std::uint32_t schema_version{kSchemaVersion};
  std::uint64_t memory_epoch{};
  FrontendSubmissionCapture frontend{};
  std::vector<CapturedPhysicalRange> physical_ranges{};
  std::vector<CapturedMemoryUpdate> memory_updates{};
  std::vector<std::byte> edram{};
  bool complete{true};
  std::vector<std::string> diagnostics{};

  [[nodiscard]] std::uint64_t physical_byte_count() const noexcept;
};

[[nodiscard]] bool save_portable_capture(
    const PortableSubmissionCapture& capture, const std::filesystem::path& path,
    std::string* error = nullptr);

[[nodiscard]] std::optional<PortableSubmissionCapture> load_portable_capture(
    const std::filesystem::path& path, std::string* error = nullptr);

}  // namespace xenon::gpu

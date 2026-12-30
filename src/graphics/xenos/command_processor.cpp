#include "xenon/gpu/command_processor.hpp"
#include "xenon/gpu/perf_stats.hpp"
#include "xenon/gpu/post_history.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>

#include "xenon/logging/activity_trace.hpp"
#include "xenon/logging/diagnostic_events.hpp"
#include "xenon/logging/probe_log.hpp"

namespace xenon::gpu {
namespace {

// The PM4 type-3 opcode's name, for the activity trace.
std::string type3_opcode_name(std::uint32_t opcode) {
  switch (opcode) {
    case 0x10: return "Nop";
    case 0x21: return "RegRmw";
    case 0x22: return "DrawIndx";
    case 0x23: return "VizQuery";
    case 0x25: return "SetState";
    case 0x26: return "WaitForIdle";
    case 0x27: return "ImLoad";
    case 0x2B: return "ImLoadImmediate";
    case 0x2C: return "ImStore";
    case 0x2D: return "SetConstant";
    case 0x2E: return "LoadConstantContext";
    case 0x2F: return "LoadAluConstant";
    case 0x34: return "DrawIndxBin";
    case 0x35: return "DrawIndx2Bin";
    case 0x36: return "DrawIndx2";
    case 0x37: return "IndirectBufferPfd";
    case 0x3B: return "InvalidateState";
    case 0x3C: return "WaitRegMem";
    case 0x3D: return "MemWrite";
    case 0x3E: return "RegToMem";
    case 0x3F: return "IndirectBuffer";
    case 0x44: return "CondExec";
    case 0x45: return "CondWrite";
    case 0x46: return "EventWrite";
    case 0x48: return "MeInit";
    case 0x4A: return "SetShaderBases";
    case 0x4B: return "SetBinBaseOffset";
    case 0x4F: return "MemWriteCounter";
    case 0x50: return "SetBinMask";
    case 0x51: return "SetBinSelect";
    case 0x52: return "WaitRegEq";
    case 0x53: return "WaitRegGte";
    case 0x54: return "Interrupt";
    case 0x55: return "SetConstant2";
    case 0x56: return "SetShaderConstants";
    case 0x58: return "EventWriteShaderDone";
    case 0x59: return "EventWriteCacheFlush";
    case 0x5A: return "EventWriteExtent";
    case 0x5B: return "EventWriteZPassDone";
    case 0x5C: return "WaitUntilRead";
    case 0x5D: return "WaitIndirectBufferPfdComplete";
    case 0x5E: return "ContextUpdate";
    case 0x60: return "SetBinMaskLow";
    case 0x61: return "SetBinMaskHigh";
    case 0x62: return "SetBinSelectLow";
    case 0x63: return "SetBinSelectHigh";
    default: {
      char text[24];
      std::snprintf(text, sizeof(text), "type3_0x%02X", opcode);
      return text;
    }
  }
}


[[nodiscard]] std::uint32_t load_be32(const std::byte* p) noexcept {
  std::uint32_t v{};
  std::memcpy(&v, p, sizeof(v));
  if constexpr (std::endian::native == std::endian::little) {
    v = ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
        ((v & 0x00FF0000u) >> 8) | ((v & 0xFF000000u) >> 24);
  }
  return v;
}

[[nodiscard]] std::array<std::byte, 4> encode_be32(
    std::uint32_t value) noexcept {
  return {static_cast<std::byte>(value >> 24),
          static_cast<std::byte>(value >> 16),
          static_cast<std::byte>(value >> 8),
          static_cast<std::byte>(value)};
}

[[nodiscard]] std::array<std::byte, 2> encode_be16(
    std::uint16_t value) noexcept {
  return {static_cast<std::byte>(value >> 8),
          static_cast<std::byte>(value)};
}

[[nodiscard]] std::array<std::byte, 4> encode_le32(
    std::uint32_t value) noexcept {
  if constexpr (std::endian::native == std::endian::big) {
    value = ((value & 0x000000FFu) << 24) |
            ((value & 0x0000FF00u) << 8) |
            ((value & 0x00FF0000u) >> 8) |
            ((value & 0xFF000000u) >> 24);
  }
  std::array<std::byte, 4> bytes{};
  std::memcpy(bytes.data(), &value, sizeof(value));
  return bytes;
}

[[nodiscard]] std::uint32_t load_le32(const std::byte* p) noexcept {
  std::uint32_t v{};
  std::memcpy(&v, p, sizeof(v));
  if constexpr (std::endian::native == std::endian::big) {
    v = ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
        ((v & 0x00FF0000u) >> 8) | ((v & 0xFF000000u) >> 24);
  }
  return v;
}

[[nodiscard]] bool is_draw_opcode(Type3Opcode opcode) noexcept {
  switch (opcode) {
    case Type3Opcode::DrawIndx:
    case Type3Opcode::DrawIndx2:
    case Type3Opcode::DrawIndxBin:
    case Type3Opcode::DrawIndx2Bin:
      return true;
    default:
      return false;
  }
}

[[nodiscard]] std::uint32_t constant_register_base(std::uint32_t type) {
  switch (type) {
    case 0: return 0x4000u;  // ALU constants.
    case 1: return 0x4800u;  // Fetch constants.
    case 2: return 0x4900u;  // Boolean constants.
    case 3: return 0x4908u;  // Loop constants.
    case 4: return 0x2000u;  // Ordinary context registers.
    default:
      throw std::runtime_error("unsupported Xenos SET_CONSTANT block type");
  }
}

// Xenos context registers written implicitly by DRAW_INDX packet fields.
// Keeping these writes in the frontend means every host backend observes the
// same register stream without needing to know the PM4 packet layout.
constexpr std::uint32_t kVgtDmaBase = 0x21FAu;
constexpr std::uint32_t kVgtDmaSize = 0x21FBu;
constexpr std::uint32_t kVgtDrawInitiator = 0x21FCu;
constexpr std::uint32_t kVgtEventInitiator = 0x21F9u;
constexpr std::uint32_t kPaScVizQueryStatus0 = 0x0C44u;
constexpr std::uint32_t kPaScVizQueryStatus1 = 0x0C45u;
constexpr std::uint32_t kTexture2DCubeMaxWidthHeight = 8192u;

struct DrawInitiatorFields {
  PrimitiveType primitive{PrimitiveType::None};
  DrawSource source{DrawSource::Reserved};
  MajorMode major_mode{MajorMode::Implicit};
  IndexFormat index_format{IndexFormat::UInt16};
  bool not_eop{};
  std::uint32_t index_count{};
};

[[nodiscard]] DrawInitiatorFields decode_draw_initiator(
    std::uint32_t value) noexcept {
  DrawInitiatorFields fields{};
  fields.primitive = static_cast<PrimitiveType>(value & 0x3Fu);
  fields.source = static_cast<DrawSource>((value >> 6) & 0x3u);
  fields.major_mode = static_cast<MajorMode>((value >> 8) & 0x3u);
  fields.index_format = static_cast<IndexFormat>((value >> 11) & 0x1u);
  fields.not_eop = ((value >> 12) & 0x1u) != 0;
  fields.index_count = value >> 16;
  return fields;
}

[[nodiscard]] std::uint32_t index_size_bytes(IndexFormat format) noexcept {
  return format == IndexFormat::UInt32 ? 4u : 2u;
}

void record_gpu_wait_event(logging::events::EventKind kind, std::uint32_t address,
                           std::uint32_t value) {
  if (!logging::events::enabled()) return;
  logging::events::Event event{};
  event.kind = kind;
  event.guest_address = address;
  event.value = value;
  event.source = "WAIT_REG_MEM";
  logging::events::record(event);
}

}  // namespace

class CommandProcessor::Reader {
 public:
  Reader(memory::AddressSpace& memory, std::uint32_t base,
         std::uint32_t capacity_dwords, std::uint32_t start_index,
         std::uint32_t available_dwords)
      : memory_(memory),
        base_(cpu_to_gpu_address(base)),
        capacity_(capacity_dwords),
        index_(capacity_dwords ? start_index % capacity_dwords : 0),
        remaining_(available_dwords) {
    if (!capacity_) throw std::invalid_argument("zero-sized GPU command buffer");
    const std::uint64_t bytes = std::uint64_t(capacity_) * 4u;
    if (std::uint64_t(base_) + bytes > memory::kPhysicalMemorySize) {
      throw std::out_of_range("GPU command buffer outside physical RAM");
    }
  }

  [[nodiscard]] std::uint32_t read() {
    if (!remaining_) throw std::runtime_error("truncated GPU command packet");
    const std::uint32_t address = base_ + index_ * 4u;
    std::array<std::byte, 4> snapshot{};
    if (!memory_.copy_physical_range(address, snapshot)) {
      throw std::runtime_error("GPU command read from invalid physical RAM");
    }
    const std::uint32_t value = load_be32(snapshot.data());
    index_ = (index_ + 1u) % capacity_;
    --remaining_;
    return value;
  }

  // `count` dwords, as count read() calls would return them, fetched with one
  // guest-memory copy per contiguous run (two at most: a payload may wrap the
  // ring) instead of one per dword.
  void read_dwords(std::uint32_t* out, std::uint32_t count) {
    if (count > remaining_) throw std::runtime_error("truncated GPU command packet");
    std::uint32_t done = 0;
    while (done < count) {
      const std::uint32_t run = (std::min)(count - done, capacity_ - index_);
      const std::span<std::byte> bytes(reinterpret_cast<std::byte*>(out + done),
                                       std::size_t{run} * 4u);
      if (!memory_.copy_physical_range(base_ + index_ * 4u, bytes)) {
        throw std::runtime_error("GPU command read from invalid physical RAM");
      }
      for (std::uint32_t i = 0; i < run; ++i)
        out[done + i] = load_be32(reinterpret_cast<const std::byte*>(out + done + i));
      done += run;
      index_ = (index_ + run) % capacity_;
    }
    remaining_ -= count;
  }

  // The next dword, without consuming it.
  [[nodiscard]] std::uint32_t peek() const {
    if (!remaining_) throw std::runtime_error("truncated GPU command packet");
    std::array<std::byte, 4> snapshot{};
    if (!memory_.copy_physical_range(base_ + index_ * 4u, snapshot)) {
      throw std::runtime_error("GPU command read from invalid physical RAM");
    }
    return load_be32(snapshot.data());
  }

  void skip(std::uint32_t dwords) {
    if (dwords > remaining_) {
      throw std::runtime_error("truncated PM4 conditional execution block");
    }
    index_ = (index_ + dwords) % capacity_;
    remaining_ -= dwords;
  }

  [[nodiscard]] std::uint32_t remaining() const noexcept { return remaining_; }
  [[nodiscard]] std::uint32_t index() const noexcept { return index_; }
  // Physical address of the dword `dwords` before the next one read.
  [[nodiscard]] std::uint32_t address_back(std::uint32_t dwords) const noexcept {
    return base_ + (index_ + capacity_ - dwords % capacity_) % capacity_ * 4u;
  }

 private:
  memory::AddressSpace& memory_;
  std::uint32_t base_{};
  std::uint32_t capacity_{};
  std::uint32_t index_{};
  std::uint32_t remaining_{};
};

CommandProcessor::CommandProcessor(memory::AddressSpace& memory,
                                   RegisterFile& registers, ir::Stream& stream)
    : memory_(memory), registers_(registers), stream_(stream) {}

void CommandProcessor::reset() {
  registers_.reset();
  last_wait_stall_ = {};
  wait_park_recorded_ = false;
  overdue_wait_reported_ = false;
  resume_waits();
  stream_.clear();
  stats_ = {};
  active_vertex_shader_ = {};
  active_pixel_shader_ = {};
  active_vertex_program_.reset();
  active_pixel_program_.reset();
  active_vertex_decoded_.reset();
  active_pixel_decoded_.reset();
  loaded_programs_.clear();
  command_memory_.clear();
  drain_reads_command_memory_ = false;
  shader_partition_ = {};
  bin_base_offset_ = 0;
  bin_mask_ = 0;
  bin_select_ = 0;
  active_viz_queries_ = 0;
  viz_query_draws_ = 0;
  std::atomic_ref<std::uint32_t>(swap_counter_).store(0u, std::memory_order_release);
  submission_dwords_ = 0;
  max_indirect_depth_ = 0;
  stall_frames_.clear();
  resume_frames_.clear();
  resume_pending_ = false;
  resuming_ = false;
}

void CommandProcessor::execute_buffer(std::uint32_t physical_address,
                                      std::uint32_t dword_count) {
  submission_dwords_ = 0;
  max_indirect_depth_ = 0;
  execute_buffer_internal(physical_address, dword_count, 0);
}

std::uint32_t CommandProcessor::execute_ring(std::uint32_t physical_address,
                                             std::uint32_t capacity_dwords,
                                             std::uint32_t read_index,
                                             std::uint32_t write_index) {
  if (!capacity_dwords) throw std::invalid_argument("zero-sized GPU ring");
  read_index %= capacity_dwords;
  write_index %= capacity_dwords;
  const std::uint32_t available = write_index >= read_index
                                      ? write_index - read_index
                                      : capacity_dwords - read_index + write_index;
  ++stats_.ring_drains;
  submission_dwords_ = 0;
  max_indirect_depth_ = 0;
  // The whole ring is command memory: the guest refills any of it the read
  // pointer has passed, not only this drain's words.
  drain_reads_command_memory_ = false;
  note_command_memory(physical_address, std::uint64_t{physical_address} + capacity_dwords * 4ull);

  // Resuming a suspended wait: only valid when the drain restarts at exactly the
  // packet that was suspended; anything else (the ring was reset, the guest
  // rewound it) discards the saved position.
  stall_frames_.clear();
  resuming_ = resume_pending_ && resume_ring_index_ == read_index;
  resume_cursor_ = 0;
  if (!resuming_) {
    resume_pending_ = false;
    resume_frames_.clear();
  }

  struct StallScope {
    bool& flag;
    explicit StallScope(bool& f) : flag(f) { flag = true; }
    ~StallScope() { flag = false; }
  } stall_scope{stall_on_unsatisfied_wait_};

  Reader reader(memory_, physical_address, capacity_dwords, read_index, available);
  while (reader.remaining()) {
    const std::uint32_t packet_start = reader.index();
    // The write pointer can sit inside a packet the guest is still writing.
    // The command processor then waits for the rest, as the hardware fetcher
    // does: everything before it is applied and the read position is the
    // packet's start. Failing the drain instead made the next drain replay
    // every packet before it (draws, memory writes, fences, interrupts).
    if (reader.remaining() < 1u + decode_packet_header(reader.peek()).count) {
      ++stats_.incomplete_ring_packets;
      resume_pending_ = false;
      resume_frames_.clear();
      resuming_ = false;
      return packet_start;
    }
    try {
      execute_packet(reader, 0);
    } catch (const WaitStalled&) {
      // A wait that is not satisfied yet. Everything before it has been applied.
      // Report the top-level packet holding the wait as the new read position and
      // remember where inside any indirect buffers it sits (innermost frame was
      // recorded first while the signal unwound), so the next drain re-enters
      // those buffers at the wait instead of replaying them from their start.
      ++stats_.wait_stalls;
      resume_frames_.assign(stall_frames_.rbegin(), stall_frames_.rend());
      stall_frames_.clear();
      resume_ring_index_ = packet_start;
      resume_pending_ = true;
      resuming_ = false;
      return packet_start;
    }
  }
  resume_pending_ = false;
  resume_frames_.clear();
  resuming_ = false;
  return reader.index();
}

void CommandProcessor::execute_buffer_internal(std::uint32_t physical_address,
                                               std::uint32_t dword_count,
                                               std::uint32_t depth,
                                               std::uint32_t start_offset) {
  if (depth > kMaximumIndirectDepth) {
    throw std::runtime_error("Xenos indirect-buffer recursion limit exceeded");
  }
  max_indirect_depth_ = std::max(max_indirect_depth_, depth);
  if (submission_dwords_ + dword_count > kMaximumDwordsPerSubmission) {
    throw std::runtime_error("Xenos command submission exceeds safety limit");
  }
  submission_dwords_ += dword_count;
  start_offset = std::min(start_offset, dword_count);
  Reader reader(memory_, physical_address, dword_count, start_offset,
                dword_count - start_offset);
  while (reader.remaining()) {
    const std::uint32_t packet_start = reader.index();
    try {
      execute_packet(reader, depth);
    } catch (const WaitStalled&) {
      if (depth > 0) {
        stall_frames_.push_back(ResumeFrame{physical_address, dword_count, packet_start});
      }
      throw;
    }
  }
}

void CommandProcessor::execute_packet(Reader& reader, std::uint32_t depth) {
  const auto header = decode_packet_header(reader.read());
  ++stats_.packets;
  switch (header.type) {
    case PacketType::Type0:
      ++stats_.type0_packets;
      execute_type0(reader, header);
      return;
    case PacketType::Type1:
      ++stats_.type1_packets;
      execute_type1(reader, header);
      return;
    case PacketType::Type2:
      ++stats_.type2_packets;
      return;
    case PacketType::Type3:
      ++stats_.type3_packets;
      execute_type3(reader, header, depth);
      return;
  }
  throw std::runtime_error("invalid Xenos packet type");
}

void CommandProcessor::execute_type0(Reader& reader, const PacketHeader& header) {
  for (std::uint32_t i = 0; i < header.count; ++i) {
    const std::uint32_t index = header.write_one_register
                                    ? header.register_index
                                    : std::uint32_t(header.register_index) + i;
    emit_register_write(index, reader.read());
  }
}

void CommandProcessor::execute_type1(Reader& reader, const PacketHeader& header) {
  emit_register_write(header.register_index_1, reader.read());
  emit_register_write(header.register_index_2, reader.read());
}

std::vector<std::uint32_t> CommandProcessor::read_payload(Reader& reader,
                                                          std::uint32_t count) {
  if (reader.remaining() < count) {
    throw std::runtime_error("truncated Xenos type-3 packet");
  }
  std::vector<std::uint32_t> payload(count);
  reader.read_dwords(payload.data(), count);
  return payload;
}

void CommandProcessor::emit_register_write(std::uint32_t index,
                                           std::uint32_t value) {
  apply_register_write(index, value);
  stream_.emit(ir::RegisterWrite{index, value});
}

void CommandProcessor::emit_register_run(Type3Opcode opcode, std::uint32_t first_index,
                                         std::span<const std::uint32_t> values) {
  ir::RegisterWriteRun run{};
  run.opcode = opcode;
  run.index = first_index;
  const auto flush = [&] {
    if (run.count == 0u) return;
    stream_.emit(run);
    run.index += run.count;
    run.count = 0u;
  };
  try {
    for (const std::uint32_t value : values) {
      apply_register_write(run.index + run.count, value);
      run.values[run.count++] = value;
      if (run.count == ir::RegisterWriteRun::kCapacity) flush();
    }
  } catch (...) {
    flush();
    throw;
  }
  flush();
}

void CommandProcessor::apply_register_write(std::uint32_t index,
                                            std::uint32_t value) {
  if (!registers_.write(index, value)) {
    ++stats_.unknown_register_writes;
    throw std::out_of_range("Xenos register index outside register file");
  }
  // Scratch registers SCRATCH_REG0..7 (0x578..0x57F) write through to memory at
  // SCRATCH_ADDR + n*4 when the matching SCRATCH_UMSK bit is set. Titles use this
  // as a GPU->memory fence: they write a register from the command stream and then
  // WAIT_REG_MEM on the memory word. Without the write-through that wait can never
  // be satisfied (Ace Combat 6 parked forever on SCRATCH_ADDR+4 == 1).
  if (index >= kScratchRegisterFirst && index <= kScratchRegisterLast) {
    const std::uint32_t scratch_reg = index - kScratchRegisterFirst;
    if ((registers_.read(kScratchUmskRegister) & (1u << scratch_reg)) != 0u) {
      const std::uint32_t destination =
          cpu_to_gpu_address(registers_.read(kScratchAddrRegister) + scratch_reg * 4u);
      if (std::uint64_t(destination) + 4u > memory::kPhysicalMemorySize) {
        throw std::out_of_range("Xenos scratch register write-back outside RAM");
      }
      // Stored as the guest sees it (big-endian), like the CPU-visible fence value.
      const std::array<std::byte, 4> bytes{
          static_cast<std::byte>(value >> 24), static_cast<std::byte>(value >> 16),
          static_cast<std::byte>(value >> 8), static_cast<std::byte>(value)};
      write_guest_effect(destination, bytes,
                         "Xenos scratch register write-back has no backing");
      ++stats_.scratch_writebacks;
    }
  }
  // Any write to COHER_STATUS_HOST arms a host-coherency request; the next
  // WAIT_REG_MEM on it performs the sync and clears it (see execute_wait_reg_mem).
  if (index == kCoherStatusHostRegister) {
    static_cast<void>(registers_.write(index, value | kCoherStatusPending));
  }
}

void CommandProcessor::write_physical_dword(std::uint32_t address_with_endian,
                                            std::uint32_t logical_value) {
  const Endian endian = static_cast<Endian>(address_with_endian & 0x3u);
  const std::uint32_t address = cpu_to_gpu_address(address_with_endian & ~0x3u);
  if (std::uint64_t(address) + 4u > memory::kPhysicalMemorySize) {
    throw std::out_of_range("Xenos physical write outside RAM");
  }
  const std::uint32_t stored = gpu_swap(logical_value, endian);
  // The Xenos memory path is little-endian before the packet-selected endian
  // transformation; CPU-visible big-endian access is supplied by MemoryPort.
  const auto bytes = encode_le32(stored);
  write_guest_effect(address, bytes, "Xenos physical write has no backing");
  stream_.emit(ir::PhysicalMemoryWrite{address, logical_value, endian});
  ++stats_.physical_writes;
}

const CommandProcessor::LoadedProgram& CommandProcessor::load_program(
    const std::array<std::uint32_t, 4>& key, ShaderStage stage, std::uint32_t start,
    std::span<const std::byte> bytes, bool big_endian) {
  auto found = loaded_programs_.find(key);
  if (found != loaded_programs_.end() && found->second.bytes.size() == bytes.size() &&
      std::memcmp(found->second.bytes.data(), bytes.data(), bytes.size()) == 0) {
    ++stats_.shader_load_cache_hits;
    perf::add(perf::Counter::ImLoadHits, 1u);
    return found->second;
  }
  ++stats_.shader_load_cache_misses;
  perf::add(perf::Counter::ImLoadMisses, 1u);
  const auto dwords = bytes.size() / 4u;
  std::vector<std::uint32_t> microcode;
  microcode.reserve(dwords);
  for (std::size_t i = 0; i < dwords; ++i) {
    microcode.push_back(big_endian ? load_be32(bytes.data() + i * 4u)
                                   : [&] {
                                       std::uint32_t word;
                                       std::memcpy(&word, bytes.data() + i * 4u, 4u);
                                       return word;
                                     }());
  }
  if (found == loaded_programs_.end()) {
    if (loaded_programs_.size() >= kLoadedProgramLimit) loaded_programs_.clear();
    found = loaded_programs_.try_emplace(key).first;
  }
  auto& entry = found->second;
  entry.bytes.assign(bytes.begin(), bytes.end());
  entry.program = ShaderProgram(stage, microcode, start);
  entry.decoded = decode_program(entry.program);
  return entry;
}

std::shared_ptr<const DecodedShader> CommandProcessor::decode_program(
    const ShaderProgram& program) {
  auto& slot = decoded_programs_[program.hash()];
  if (!slot) slot = std::make_shared<const DecodedShader>(ShaderDecoder::decode(program));
  return slot;
}

void CommandProcessor::note_command_memory(std::uint64_t begin, std::uint64_t end) {
  if (end <= begin) return;
  // Already known (the ring every drain; Direct3D's command buffer region
  // once its segments have merged): nothing changes.
  auto at = std::lower_bound(command_memory_.begin(), command_memory_.end(), begin,
                             [](const auto& range, std::uint64_t value) {
                               return range.second < value;
                             });
  if (at != command_memory_.end() && at->first <= begin && at->second >= end) return;
  // Merge every range it overlaps or touches.
  auto last = at;
  while (last != command_memory_.end() && last->first <= end) {
    begin = (std::min)(begin, last->first);
    end = (std::max)(end, last->second);
    ++last;
  }
  at = command_memory_.erase(at, last);
  command_memory_.insert(at, {begin, end});
  if (command_memory_.size() <= kCommandMemoryRanges) return;
  // Bounded: the two neighbours with the smallest gap merge. The set only
  // grows, so the check stays conservative - a read it flags at worst holds
  // a read pointer behind its drain's work, as before the early write-back.
  std::size_t closest = 0;
  for (std::size_t i = 1; i + 1 < command_memory_.size(); ++i) {
    if (command_memory_[i + 1].first - command_memory_[i].second <
        command_memory_[closest + 1].first - command_memory_[closest].second)
      closest = i;
  }
  command_memory_[closest].second = command_memory_[closest + 1].second;
  command_memory_.erase(command_memory_.begin() + static_cast<std::ptrdiff_t>(closest + 1));
}

bool CommandProcessor::overlaps_command_memory(std::uint64_t begin,
                                               std::uint64_t end) const noexcept {
  if (end <= begin) return false;
  const auto at = std::lower_bound(command_memory_.begin(), command_memory_.end(), begin,
                                   [](const auto& range, std::uint64_t value) {
                                     return range.second <= value;
                                   });
  return at != command_memory_.end() && at->first < end;
}

void CommandProcessor::note_draw_memory_reads(const ir::DrawPacket& draw) {
  if (drain_reads_command_memory_) return;  // decided for this drain
  if (draw.index_buffer.valid &&
      overlaps_command_memory(draw.index_buffer.physical_address,
                              std::uint64_t{draw.index_buffer.physical_address} +
                                  draw.index_buffer.length_bytes)) {
    drain_reads_command_memory_ = true;
    return;
  }
  // A vertex fetch constant (two dwords of a six-dword slot): type 3 is a
  // vertex buffer, dword 0 its dword-aligned address, dword 1 bits 2..25 its
  // size in dwords (ResourceStateTracker::vertex_buffer()).
  constexpr std::uint32_t kFetchConstantBase = 0x4800u;
  const auto reads_vertices = [&](std::uint32_t fetch_constant, std::uint32_t select) {
    if (fetch_constant >= 32u || select >= 3u) return false;
    const auto offset = kFetchConstantBase + fetch_constant * 6u + select * 2u;
    const auto w0 = registers_.read(offset);
    if ((w0 & 3u) != 3u) return false;
    const std::uint64_t address = w0 & ~3u;
    const std::uint64_t bytes = std::uint64_t{(registers_.read(offset + 1u) >> 2) & 0xFFFFFFu} * 4u;
    return overlaps_command_memory(address, address + bytes);
  };
  for (const auto* decoded : {active_vertex_decoded_.get(), active_pixel_decoded_.get()}) {
    if (!decoded) continue;
    for (const auto fetch : decoded->reflection.vertex_fetches) {
      if (reads_vertices(fetch / 3u, fetch % 3u)) {
        drain_reads_command_memory_ = true;
        return;
      }
    }
  }
  // A resolve (RB_MODECONTROL EDRAM mode 6, copy) reads its rectangle from
  // fetch constant 0 whatever the shaders fetch.
  constexpr std::uint32_t kRbModeControl = 0x2208u;
  if ((registers_.read(kRbModeControl) & 7u) == 6u && reads_vertices(0u, 0u))
    drain_reads_command_memory_ = true;
}

void CommandProcessor::write_guest_effect(std::uint32_t address,
                                          std::span<const std::byte> bytes,
                                          const char* failure) {
  if (guest_write_sink_) {
    guest_write_sink_(address, std::vector<std::byte>(bytes.begin(), bytes.end()), false);
    return;
  }
  before_guest_visible_effect();
  if (!memory_.write_physical(address, bytes)) throw std::runtime_error(failure);
}

std::uint32_t CommandProcessor::read_physical_dword(
    std::uint32_t address_with_endian) const {
  const Endian endian = static_cast<Endian>(address_with_endian & 0x3u);
  const std::uint32_t address =
      cpu_to_gpu_address(address_with_endian & ~0x3u);
  if (std::uint64_t(address) + 4u > memory::kPhysicalMemorySize) {
    throw std::out_of_range("Xenos physical read outside RAM");
  }
  before_guest_memory_read(address, 4u);
  std::array<std::byte, 4> snapshot{};
  if (!memory_.copy_physical_range(address, snapshot)) {
    throw std::runtime_error("Xenos physical read has no backing");
  }
  return gpu_swap(load_le32(snapshot.data()), endian);
}

bool CommandProcessor::wait_condition_matches(std::uint32_t wait_info,
                                              std::uint32_t value,
                                              std::uint32_t reference,
                                              std::uint32_t mask) noexcept {
  const std::uint32_t masked = value & mask;
  switch (wait_info & 0x7u) {
    case 0x0u: return false;
    case 0x1u: return masked < reference;
    case 0x2u: return masked <= reference;
    case 0x3u: return masked == reference;
    case 0x4u: return masked != reference;
    case 0x5u: return masked >= reference;
    case 0x6u: return masked > reference;
    case 0x7u: return true;
  }
  return false;
}

void CommandProcessor::execute_reg_rmw(
    std::span<const std::uint32_t> payload) {
  if (payload.size() != 3u) {
    throw std::runtime_error("PM4_REG_RMW requires exactly 3 dwords");
  }

  const std::uint32_t rmw_info = payload[0];
  const std::uint32_t target = rmw_info & 0x1FFFu;
  if (!registers_.valid(target)) {
    throw std::out_of_range("PM4_REG_RMW target register outside register file");
  }

  std::uint32_t value = registers_.read(target);
  if ((rmw_info & 0x80000000u) != 0u) {
    const std::uint32_t source = payload[1] & 0x1FFFu;
    if (!registers_.valid(source)) {
      throw std::out_of_range("PM4_REG_RMW AND register outside register file");
    }
    value &= registers_.read(source);
  } else {
    value &= payload[1];
  }

  if ((rmw_info & 0x40000000u) != 0u) {
    const std::uint32_t source = payload[2] & 0x1FFFu;
    if (!registers_.valid(source)) {
      throw std::out_of_range("PM4_REG_RMW OR register outside register file");
    }
    value |= registers_.read(source);
  } else {
    value |= payload[2];
  }

  emit_register_write(target, value);
  ++stats_.register_rmw_packets;
}

void CommandProcessor::execute_reg_to_mem(
    std::span<const std::uint32_t> payload) {
  if (payload.size() != 2u) {
    throw std::runtime_error("PM4_REG_TO_MEM requires exactly 2 dwords");
  }

  // A2xx/Xenos-family REG_TO_MEM packs the source register in bits 0..17
  // and a repeat count in bits 18..29. A zero count still transfers one
  // dword. The 64-byte and accumulate forms are distinct transfer modes and
  // are intentionally rejected until their Xenos-specific behavior is needed.
  const std::uint32_t source_info = payload[0];
  if ((source_info & 0xC0000000u) != 0u) {
    throw std::runtime_error(
        "PM4_REG_TO_MEM 64B/ACCUMULATE mode is not supported yet");
  }
  const std::uint32_t first_register = source_info & 0x3FFFFu;
  const std::uint32_t encoded_count = (source_info >> 18) & 0xFFFu;
  const std::uint32_t transfer_count = std::max(1u, encoded_count);
  if (!registers_.valid(first_register) ||
      std::uint64_t(first_register) + transfer_count >
          RegisterFile::kRegisterCount) {
    throw std::out_of_range(
        "PM4_REG_TO_MEM source range outside register file");
  }

  const std::uint32_t endian_bits = payload[1] & 0x3u;
  const std::uint32_t destination = payload[1] & ~0x3u;
  if (std::uint64_t(cpu_to_gpu_address(destination)) +
          std::uint64_t(transfer_count) * 4u >
      memory::kPhysicalMemorySize) {
    throw std::out_of_range("PM4_REG_TO_MEM destination outside physical RAM");
  }
  for (std::uint32_t i = 0; i < transfer_count; ++i) {
    write_physical_dword((destination + i * 4u) | endian_bits,
                         registers_.read(first_register + i));
  }
  ++stats_.register_to_memory_packets;
  stats_.register_to_memory_dwords += transfer_count;
}

void CommandProcessor::execute_cond_exec(
    Reader& reader, std::span<const std::uint32_t> payload) {
  if (payload.size() != 4u) {
    throw std::runtime_error("PM4_COND_EXEC requires exactly 4 dwords");
  }

  // The Xenos-era CP_COND_EXEC body stores two physical addresses in dword
  // units, followed by a signed reference and the number of subsequent command
  // dwords controlled by the condition. Execute when *ADDR0 != 0 and
  // int32(*ADDR1) < int32(REF).
  const auto decode_dword_address = [](std::uint32_t encoded) {
    const std::uint64_t byte_address = std::uint64_t(encoded) << 2u;
    if (byte_address > UINT32_MAX) {
      throw std::out_of_range("PM4_COND_EXEC address overflow");
    }
    return cpu_to_gpu_address(static_cast<std::uint32_t>(byte_address));
  };
  const std::uint32_t address0 = decode_dword_address(payload[0]);
  const std::uint32_t address1 = decode_dword_address(payload[1]);
  const std::uint32_t value0 = read_physical_dword(address0);
  const std::uint32_t value1 = read_physical_dword(address1);
  const bool execute =
      value0 != 0u &&
      static_cast<std::int32_t>(value1) <
          static_cast<std::int32_t>(payload[2]);

  ++stats_.conditional_exec_packets;
  if (execute) {
    ++stats_.conditional_exec_taken;
    return;
  }
  reader.skip(payload[3]);
  stats_.conditional_exec_dwords_skipped += payload[3];
  // Work left out of a frame belongs in the flash record of that frame.
  if (post_pass_history_enabled()) {
    char line[160];
    std::snprintf(line, sizeof(line),
                  "skipped cond_exec dwords=%u [%08X]=%08X [%08X]=%08X ref=%08X",
                  unsigned(payload[3]), unsigned(address0), unsigned(value0), unsigned(address1),
                  unsigned(value1), unsigned(payload[2]));
    post_pass_history().tally(line);
  }
}

void CommandProcessor::execute_cond_write(
    std::span<const std::uint32_t> payload) {
  if (payload.size() != 6u) {
    throw std::runtime_error("PM4_COND_WRITE requires exactly 6 dwords");
  }

  const std::uint32_t wait_info = payload[0];
  std::uint32_t value{};
  if ((wait_info & 0x10u) != 0u) {
    value = read_physical_dword(payload[1]);
  } else {
    if (!registers_.valid(payload[1])) {
      throw std::out_of_range("PM4_COND_WRITE poll register outside register file");
    }
    value = registers_.read(payload[1]);
  }

  ++stats_.conditional_write_packets;
  if (!wait_condition_matches(wait_info, value, payload[2], payload[3])) {
    return;
  }

  if ((wait_info & 0x100u) != 0u) {
    write_physical_dword(payload[4], payload[5]);
  } else {
    emit_register_write(payload[4], payload[5]);
  }
  ++stats_.conditional_writes_taken;
}

void CommandProcessor::before_wait(const BarrieredWait& wait) {
  struct Clear {
    std::optional<BarrieredWait>& slot;
    ~Clear() { slot.reset(); }
  } clear{barriered_wait_};
  barriered_wait_ = wait;
  before_guest_visible_effect(wait.memory ? BarrierKind::Wait : BarrierKind::WaitRegister);
}

std::optional<CommandProcessor::AwaitedValue> CommandProcessor::awaited_value() const {
  if (!barriered_wait_) return std::nullopt;
  const auto& wait = *barriered_wait_;
  AwaitedValue result{wait.memory, wait.source, false};
  std::uint32_t value = 0u;
  if (wait.memory) {
    const Endian endian = static_cast<Endian>(wait.source & 0x3u);
    result.address = cpu_to_gpu_address(wait.source & ~0x3u);
    std::array<std::byte, 4> bytes{};
    if (std::uint64_t(result.address) + 4u > memory::kPhysicalMemorySize ||
        !memory_.copy_physical_range(result.address, bytes))
      return std::nullopt;  // the wait itself reports this
    value = gpu_swap(load_le32(bytes.data()), endian);
  } else {
    if (!registers_.valid(wait.source)) return std::nullopt;
    value = registers_.read(wait.source);
  }
  result.satisfied = wait_condition_matches(wait.wait_info, value, wait.reference, wait.mask);
  return result;
}

void CommandProcessor::execute_wait_reg_mem(
    std::span<const std::uint32_t> payload) {
  if (payload.size() != 5u) {
    throw std::runtime_error("PM4_WAIT_REG_MEM requires exactly 5 dwords");
  }

  const std::uint32_t wait_info = payload[0];
  const bool memory_source = (wait_info & 0x10u) != 0u;
  if (!memory_source && !registers_.valid(payload[1])) {
    throw std::out_of_range("PM4_WAIT_REG_MEM poll register outside register file");
  }

  ++stats_.wait_reg_mem_packets;
  // What the wait polls may be written by the work before it (a resolve, a
  // memory export). COHER_STATUS_HOST is not: the command processor itself
  // completes the coherency request it reports (below), and nothing the GPU
  // wrote is observed through it. AC6 polls it after every resolve, so
  // treating it as a barrier waited for each resolve's readback.
  const bool coherency_poll = !memory_source && payload[1] == kCoherStatusHostRegister;
  if (!coherency_poll) before_wait({memory_source, payload[1], wait_info, payload[2], payload[3]});
  // Polling COHER_STATUS_HOST is how a title waits for a host-memory coherency
  // request it queued (texture/vertex cache invalidation over a range). The
  // command processor completes the request itself as part of the poll: the
  // STATUS (pending) bit clears, every other bit of the register is untouched.
  // The packet's own comparison is then evaluated against the register as it now
  // reads, exactly like any other register wait. When it holds (the AC6 case:
  // "STATUS bit == 0"), the wait is satisfied without a sync point: what the CPU
  // wrote before queueing the request was written before the ring work carrying
  // it was published, and the sync point that work started from already covers
  // it. The hardware completes the request microseconds after the preceding
  // sync point; taking "now" instead would expose writes the CPU made since,
  // which the hardware never sees. When it does not hold (a condition on bits
  // the request does not clear, or on a value the title never produced), the
  // wait is NOT reported as satisfied: it falls through to the ordinary poll /
  // park path below, so an unsatisfiable wait is as visible as on any register.
  if (coherency_poll) {
    const std::uint32_t status = registers_.read(kCoherStatusHostRegister);
    if ((status & kCoherStatusPending) != 0u) {
      static_cast<void>(
          registers_.write(kCoherStatusHostRegister, status & ~kCoherStatusPending));
      ++stats_.coherency_syncs;
    }
    const std::uint32_t completed = registers_.read(kCoherStatusHostRegister);
    ++stats_.wait_reg_mem_polls;
    if (!waits_cancelled() &&
        wait_condition_matches(wait_info, completed, payload[2], payload[3])) {
      note_wait_resumed(false, payload[1], completed);
      return;
    }
  }
  std::uint32_t last_value = 0u;
  const auto limit = wait_poll_limit();
  for (std::uint32_t poll = 0; poll < limit; ++poll) {
    // Cancelled (shutdown, a GPU that can no longer execute): never reported
    // satisfied, never spun on.
    if (waits_cancelled()) break;
    const std::uint32_t value =
        memory_source ? read_physical_dword(payload[1])
                      : registers_.read(payload[1]);
    last_value = value;
    ++stats_.wait_reg_mem_polls;
    if (wait_condition_matches(wait_info, value, payload[2], payload[3])) {
      note_wait_resumed(memory_source, payload[1], value);
      sync_point();
      return;
    }

    // WAIT_REG_MEM is a real hardware wait. Yield periodically so a concurrently
    // running recompiled CPU thread or asynchronous producer can satisfy a
    // memory condition, but retain an upper safety bound so corrupt captures do
    // not deadlock the host process forever.
    if ((poll & 0x3Fu) == 0x3Fu) std::this_thread::yield();
  }
  park_or_fail_wait("PM4_WAIT_REG_MEM", memory_source, payload[1], wait_info, payload[2],
                    payload[3], last_value);
}

void CommandProcessor::note_wait_resumed(bool memory, std::uint32_t address,
                                         std::uint32_t value) {
  if (!wait_park_recorded_ || last_wait_stall_.memory != memory ||
      last_wait_stall_.address != address)
    return;
  record_gpu_wait_event(logging::events::EventKind::GpuWaitResumed, address, value);
  wait_park_recorded_ = false;
  const auto parked = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() -
                                                           park_started_)
          .count());
  ++stats_.parks_resumed;
  stats_.parked_ns += parked;
  stats_.longest_park_ns = (std::max)(stats_.longest_park_ns, parked);
}

void CommandProcessor::park_or_fail_wait(const char* packet, bool memory, std::uint32_t address,
                                         std::uint32_t wait_info, std::uint32_t reference,
                                         std::uint32_t mask, std::uint32_t last_value) {
  const bool cancelled = waits_cancelled();
  if (stall_on_unsatisfied_wait_) {
    const WaitStallInfo stall{true, memory, address, wait_info, reference, mask, last_value};
    // Record the park once per fence, not on every retried drain of it.
    const bool same_fence = wait_park_recorded_ && last_wait_stall_.memory == stall.memory &&
                            last_wait_stall_.address == stall.address &&
                            last_wait_stall_.wait_info == stall.wait_info &&
                            last_wait_stall_.reference == stall.reference &&
                            last_wait_stall_.mask == stall.mask;
    if (!same_fence) {
      record_gpu_wait_event(logging::events::EventKind::GpuWaitParked, stall.address,
                            stall.reference);
      wait_park_recorded_ = true;
      park_started_ = std::chrono::steady_clock::now();
      overdue_wait_reported_ = false;
    }
    last_wait_stall_ = stall;
    throw WaitStalled{};
  }
  // Say exactly what never became true: a title stuck here is waiting on hardware
  // state (or a memory location) that nothing in the host model ever updates.
  char detail[224];
  std::snprintf(detail, sizeof(detail),
                "%s %s (%s 0x%08X, wait_info=0x%X, reference=0x%08X, mask=0x%08X, last value=0x%08X)",
                packet, cancelled ? "cancelled (shutdown or GPU fault)" : "exceeded host safety poll limit",
                memory ? "memory" : "register", address, wait_info, reference, mask, last_value);
  if (cancelled) throw WaitCancelled(detail);
  throw std::runtime_error(detail);
}

void CommandProcessor::execute_wait_register(
    std::span<const std::uint32_t> payload, bool greater_or_equal) {
  // The compact WAIT_REG_EQ / WAIT_REG_GTE packet family uses the same
  // four-dword body used by the contemporary A2xx command processor:
  // register, reference, mask, poll interval. Xenos shares these opcodes and
  // packet descriptions. The interval is a hardware scheduling hint; on the
  // host we periodically yield instead of attempting to model CP clock cycles.
  if (payload.size() != 4u) {
    throw std::runtime_error(
        "PM4_WAIT_REG_EQ/GTE requires exactly 4 dwords");
  }
  const std::uint32_t register_index = payload[0];
  // As WAIT_REG_MEM functions: EQ is "==" (3), GTE ">=" (5), on the masked value.
  const std::uint32_t wait_info = greater_or_equal ? 0x5u : 0x3u;
  before_wait({false, register_index, wait_info, payload[1], payload[2]});
  if (!registers_.valid(register_index)) {
    throw std::out_of_range("PM4 compact wait register outside register file");
  }

  ++stats_.wait_register_packets;
  std::uint32_t last_value = 0u;
  const auto limit = wait_poll_limit();
  for (std::uint32_t poll = 0; poll < limit; ++poll) {
    if (waits_cancelled()) break;
    const std::uint32_t value = registers_.read(register_index);
    last_value = value;
    ++stats_.wait_register_polls;
    if (wait_condition_matches(wait_info, value, payload[1], payload[2])) {
      note_wait_resumed(false, register_index, value);
      sync_point();
      return;
    }
    if ((poll & 0x3Fu) == 0x3Fu) std::this_thread::yield();
  }
  park_or_fail_wait(greater_or_equal ? "PM4_WAIT_REG_GTE" : "PM4_WAIT_REG_EQ", false,
                    register_index, wait_info, payload[1], payload[2], last_value);
}

void CommandProcessor::execute_load_alu_constant(
    std::span<const std::uint32_t> payload) {
  if (payload.size() != 3u) {
    throw std::runtime_error("PM4_LOAD_ALU_CONSTANT requires exactly 3 dwords");
  }

  const std::uint32_t address =
      cpu_to_gpu_address(payload[0] & 0x3FFFFFFFu);
  std::uint32_t index = (payload[1] & 0x7FFu) +
                        constant_register_base((payload[1] >> 16) & 0xFFu);
  const std::uint32_t size = payload[2] & 0xFFFu;
  if (std::uint64_t(address) + std::uint64_t(size) * 4u >
      memory::kPhysicalMemorySize) {
    throw std::out_of_range("PM4_LOAD_ALU_CONSTANT outside physical RAM");
  }

  std::vector<std::byte> snapshot(std::size_t(size) * 4u);
  before_guest_memory_read(address, size * 4u);
  if (!memory_.copy_physical_range(address, snapshot)) {
    throw std::runtime_error("PM4_LOAD_ALU_CONSTANT snapshot failed");
  }
  for (std::uint32_t i = 0; i < size; ++i) {
    emit_register_write(
        index++, load_be32(snapshot.data() + std::size_t(i) * 4u));
  }
  ++stats_.memory_constant_load_packets;
}

void CommandProcessor::execute_set_shader_bases(
    std::span<const std::uint32_t> payload) {
  if (payload.size() != 1u) {
    throw std::runtime_error("PM4_SET_SHADER_BASES requires exactly 1 dword");
  }
  const std::uint32_t raw = payload[0];
  shader_partition_.raw = raw;
  shader_partition_.instruction_store_size_code = (raw >> 29u) & 0x7u;
  shader_partition_.vertex_start = (raw >> 16u) & 0xFFFu;
  shader_partition_.pixel_start = raw & 0xFFFu;
  ++stats_.shader_base_packets;
}

bool CommandProcessor::execute_im_store(
    std::span<const std::uint32_t> payload) {
  if (payload.size() != 2u) {
    throw std::runtime_error("PM4_IM_STORE requires exactly 2 dwords");
  }
  const std::uint32_t stage_bits = payload[0] & 0x3u;
  // Public Xenos implementations expose vertex/pixel instruction stores. The
  // A2xx-family shared-store selector (2) isn't promoted to Xenos semantics
  // without title/hardware evidence, so retain such a packet losslessly.
  if (stage_bits > 1u) return false;

  const auto& program = stage_bits == 0u ? active_vertex_program_
                                          : active_pixel_program_;
  if (!program) {
    throw std::runtime_error("PM4_IM_STORE has no active shader program");
  }
  if (program->start_slot() > 0xFFFFu || program->dwords().size() > 0xFFFFu) {
    throw std::runtime_error("PM4_IM_STORE shader metadata overflow");
  }

  const std::uint32_t destination = cpu_to_gpu_address(payload[0] & ~0x3u);
  const std::uint64_t byte_count64 =
      std::uint64_t(program->dwords().size()) * 4u;
  if (byte_count64 > UINT32_MAX ||
      std::uint64_t(destination) + byte_count64 > memory::kPhysicalMemorySize) {
    throw std::out_of_range("PM4_IM_STORE destination outside physical RAM");
  }

  before_guest_visible_effect(BarrierKind::ShaderStore);
  if (byte_count64) {
    auto write = memory_.physical_write_span(
        destination, static_cast<std::uint32_t>(byte_count64));
    if (!write) throw std::runtime_error("PM4_IM_STORE has no destination backing");
    std::uint32_t offset = 0;
    for (const std::uint32_t dword : program->dwords()) {
      const auto encoded = encode_be32(dword);
      if (!write.write(offset, encoded)) {
        throw std::runtime_error("PM4_IM_STORE write span overflow");
      }
      offset += 4u;
    }
  }

  // IM_STORE also saves the instruction-store start/size descriptor into the
  // command/state shadow supplied by the second dword. This lets a later
  // IM_LOAD restore exactly the bank that was saved.
  const std::uint32_t metadata_address = cpu_to_gpu_address(payload[1]);
  const std::uint32_t start_size =
      (program->start_slot() << 16u) |
      static_cast<std::uint32_t>(program->dwords().size());
  const auto encoded_metadata = encode_be32(start_size);
  if (!memory_.write_physical(metadata_address, encoded_metadata)) {
    throw std::runtime_error("PM4_IM_STORE metadata write failed");
  }

  ++stats_.shader_store_packets;
  stats_.shader_store_dwords += program->dwords().size();
  stats_.physical_writes += program->dwords().size() + 1u;
  return true;
}

void CommandProcessor::execute_invalidate_state(
    std::span<const std::uint32_t> payload) {
  if (payload.size() != 1u) {
    throw std::runtime_error("PM4_INVALIDATE_STATE requires exactly 1 dword");
  }
  const std::uint32_t mask = payload[0];
  // The packet makes the hardware forget the state pointers it cached, so that
  // the next SET_STATE/IM_LOAD fetches again even from the same address. It
  // does not unload anything: the instruction store keeps its microcode and the
  // registers their values until something overwrites them. Xenon caches no
  // pointers (every load reads guest memory), so there is nothing to drop.
  //
  // Bits 0x100/0x200 (vertex/pixel instruction pointers) must not clear the
  // active shaders. Direct3D sends mask 0x7FFF each time it ends a command
  // segment, wherever the stream happens to be: draws after the break rely on
  // shaders loaded before it, and it does not load them again.
  if ((mask & 0x100u) != 0u) ++stats_.shader_invalidations;
  if ((mask & 0x200u) != 0u) ++stats_.shader_invalidations;
  ++stats_.invalidate_state_packets;
}

void CommandProcessor::execute_event_write(
    std::span<const std::uint32_t> payload) {
  if (payload.empty()) {
    throw std::runtime_error("PM4_EVENT_WRITE missing initiator");
  }
  // The one-dword form is the well-established event-initiator write. Longer
  // forms are retained in EventPacket IR, but their additional destination
  // semantics are not assigned without Xenos-specific evidence.
  emit_register_write(kVgtEventInitiator, payload[0] & 0x3Fu);
  ++stats_.event_packets;
}

void CommandProcessor::execute_event_write_shader_done(
    std::span<const std::uint32_t> payload) {
  if (payload.size() != 3u) {
    throw std::runtime_error(
        "PM4_EVENT_WRITE_SHD requires initiator, address and value");
  }

  const std::uint32_t initiator = payload[0];
  emit_register_write(kVgtEventInitiator, initiator & 0x3Fu);
  const bool write_progress_counter = (initiator & 0x80000000u) != 0u;
  const std::uint32_t value = write_progress_counter ? swap_counter() : payload[2];
  if ((payload[1] & ~0x3u) != 0u) {
    write_physical_dword(payload[1], value);
    ++stats_.event_memory_writes;
    if (write_progress_counter) ++stats_.event_counter_writes;
  }
  ++stats_.event_packets;
}

void CommandProcessor::execute_event_write_extent(
    std::span<const std::uint32_t> payload) {
  if (payload.size() != 2u) {
    throw std::runtime_error(
        "PM4_EVENT_WRITE_EXT requires initiator and address");
  }

  emit_register_write(kVgtEventInitiator, payload[0] & 0x3Fu);
  const Endian endian = static_cast<Endian>(payload[1] & 0x3u);
  if (endian != Endian::Swap8In16) {
    throw std::runtime_error(
        "PM4_EVENT_WRITE_EXT requires Xenos 8-in-16 destination endian");
  }
  const std::uint32_t address = cpu_to_gpu_address(payload[1] & ~0x3u);
  if (std::uint64_t(address) + 12u > memory::kPhysicalMemorySize) {
    throw std::out_of_range("PM4_EVENT_WRITE_EXT destination outside RAM");
  }

  // Until the backend exposes a real raster extent query, report the complete
  // architectural 2D range. This is intentionally conservative: it may
  // over-report affected pixels, but never hides work from the guest runtime.
  constexpr std::array<std::uint16_t, 6> extents = {
      0u, static_cast<std::uint16_t>(kTexture2DCubeMaxWidthHeight >> 3u),
      0u, static_cast<std::uint16_t>(kTexture2DCubeMaxWidthHeight >> 3u),
      0u, 1u};
  std::array<std::byte, 12> encoded{};
  for (std::size_t i = 0; i < extents.size(); ++i) {
    const auto value = encode_be16(extents[i]);
    encoded[i * 2u] = value[0];
    encoded[i * 2u + 1u] = value[1];
  }
  // Deferred (see set_guest_write_sink()): the sink compares when the work
  // before the packet has executed, and drops a write that changes nothing.
  if (guest_write_sink_) {
    ++stats_.extent_event_writes;
    ++stats_.event_packets;
    guest_write_sink_(address, std::vector<std::byte>(encoded.begin(), encoded.end()), true);
    return;
  }
  // A write that leaves memory as it is cannot be observed, so it needs no
  // ordering against the work before it. AC6 issues one after nearly every
  // draw, each to a location already holding these extents; making each one
  // a barrier executed the draws one at a time.
  std::array<std::byte, 12> current{};
  if (memory_.copy_physical_range(address, current) && current == encoded) {
    ++stats_.extent_event_writes;
    ++stats_.unchanged_event_writes;
    ++stats_.event_packets;
    return;
  }
  before_guest_visible_effect();
  if (!memory_.write_physical(address, encoded)) {
    throw std::runtime_error("PM4_EVENT_WRITE_EXT write failed");
  }
  stats_.physical_writes += 3u;
  ++stats_.event_memory_writes;
  ++stats_.extent_event_writes;
  ++stats_.event_packets;
}

void CommandProcessor::execute_viz_query(
    std::span<const std::uint32_t> payload) {
  if (payload.size() != 1u) {
    throw std::runtime_error("PM4_VIZ_QUERY requires exactly 1 dword");
  }
  const std::uint32_t id = payload[0] & 0x3Fu;
  const bool end = (payload[0] & 0x100u) != 0u;
  const std::uint64_t bit = UINT64_C(1) << id;
  const std::uint32_t status_register =
      id < 32u ? kPaScVizQueryStatus0 : kPaScVizQueryStatus1;
  const std::uint32_t status_bit = UINT32_C(1) << (id & 31u);

  if (!end) {
    active_viz_queries_ |= bit;
    viz_query_draws_ &= ~bit;
    emit_register_write(status_register,
                        registers_.read(status_register) & ~status_bit);
    emit_register_write(kVgtEventInitiator, 7u);  // VIZQUERY_START.
    ++stats_.viz_query_begins;
  } else {
    active_viz_queries_ &= ~bit;
    emit_register_write(kVgtEventInitiator, 8u);  // VIZQUERY_END.
    if ((viz_query_draws_ & bit) != 0u) {
      emit_register_write(status_register,
                          registers_.read(status_register) | status_bit);
      ++stats_.viz_query_visible_results;
    }
    viz_query_draws_ &= ~bit;
    ++stats_.viz_query_ends;
  }
  ++stats_.event_packets;
}

void CommandProcessor::execute_interrupt(
    std::span<const std::uint32_t> payload) {
  if (payload.size() != 1u) {
    throw std::runtime_error("PM4_INTERRUPT requires exactly 1 dword");
  }
  ++stats_.interrupt_packets;
  if (!interrupt_callback_) return;
  before_guest_visible_effect(BarrierKind::Interrupt);
  // Code the handler wakes may rewrite what the commands after the interrupt
  // read; the hardware reads it before that code can run.
  sync_point();
  for (std::uint32_t cpu = 0; cpu < 6u; ++cpu) {
    if ((payload[0] & (UINT32_C(1) << cpu)) == 0u) continue;
    interrupt_callback_(cpu);
    ++stats_.interrupt_dispatches;
  }
}

void CommandProcessor::execute_mem_write(std::span<const std::uint32_t> payload) {
  if (payload.empty()) throw std::runtime_error("PM4_MEM_WRITE missing address");
  if (payload.size() == 1u) return;

  const auto address_with_endian = payload[0];
  const Endian endian = static_cast<Endian>(address_with_endian & 0x3u);
  const auto physical_base =
      cpu_to_gpu_address(address_with_endian & ~0x3u);
  const auto word_count = payload.size() - 1u;
  const auto byte_count64 = std::uint64_t{word_count} * 4u;
  if (byte_count64 > std::numeric_limits<std::uint32_t>::max() ||
      std::uint64_t{physical_base} + byte_count64 > memory::kPhysicalMemorySize) {
    throw std::out_of_range("Xenos physical write outside RAM");
  }

  if (guest_write_sink_) {
    std::vector<std::byte> bytes(static_cast<std::size_t>(byte_count64));
    for (std::size_t i = 0; i < word_count; ++i) {
      const auto encoded = encode_le32(gpu_swap(payload[i + 1u], endian));
      std::copy(encoded.begin(), encoded.end(), bytes.begin() + std::ptrdiff_t(i * 4u));
    }
    guest_write_sink_(physical_base, std::move(bytes), false);
    for (std::size_t i = 0; i < word_count; ++i)
      stream_.emit(ir::PhysicalMemoryWrite{
          static_cast<std::uint32_t>(physical_base + i * 4u), payload[i + 1u], endian});
    stats_.physical_writes += word_count;
    return;
  }
  before_guest_visible_effect();
  auto write = memory_.physical_write_span(
      physical_base, static_cast<std::uint32_t>(byte_count64));
  if (!write) throw std::runtime_error("Xenos physical write has no backing");
  for (std::size_t i = 0; i < word_count; ++i) {
    const auto logical_value = payload[i + 1u];
    const auto stored = gpu_swap(logical_value, endian);
    const auto encoded = encode_le32(stored);
    if (!write.write(static_cast<std::uint32_t>(i * 4u), encoded)) {
      throw std::runtime_error("Xenos physical write span overflow");
    }
    stream_.emit(ir::PhysicalMemoryWrite{
        static_cast<std::uint32_t>(physical_base + i * 4u), logical_value, endian});
  }
  stats_.physical_writes += word_count;
}

void CommandProcessor::execute_draw(Type3Opcode opcode, bool predicate,
                                    std::uint32_t packet_address,
                                    std::vector<std::uint32_t> payload) {
  const bool has_viz_token =
      opcode == Type3Opcode::DrawIndx || opcode == Type3Opcode::DrawIndxBin;
  const bool binned =
      opcode == Type3Opcode::DrawIndxBin || opcode == Type3Opcode::DrawIndx2Bin;

  const std::size_t initiator_index = has_viz_token ? 1u : 0u;
  if (payload.size() <= initiator_index) {
    throw std::runtime_error("Xenos draw packet missing VGT_DRAW_INITIATOR");
  }

  const std::uint32_t initiator_value = payload[initiator_index];
  const auto initiator = decode_draw_initiator(initiator_value);

  // DRAW packets program these registers as part of packet execution. Emit the
  // implicit register write so backend shadow state remains hardware-faithful.
  emit_register_write(kVgtDrawInitiator, initiator_value);

  ir::DrawPacket draw{};
  draw.opcode = opcode;
  draw.predicate = predicate;
  draw.primitive_type = initiator.primitive;
  draw.source = initiator.source;
  draw.major_mode = initiator.major_mode;
  draw.explicit_major_mode =
      is_explicit_major_mode(initiator.major_mode, initiator.primitive);
  draw.index_format = initiator.index_format;
  draw.not_eop = initiator.not_eop;
  draw.binned = binned;
  draw.index_count = initiator.index_count;
  draw.viz_query_condition = has_viz_token ? payload[0] : 0u;
  draw.vertex_shader = active_vertex_shader_;
  draw.pixel_shader = active_pixel_shader_;

  std::size_t tail_index = initiator_index + 1u;

  // The binned variants insert BIN_BASE and BIN_SIZE immediately after the
  // draw initiator, before the ordinary source-specific index data. This is
  // the same packet layout documented by the AMD/Yamato A2xx command stream,
  // whose PM4 packet family shares these Xenos-era opcodes. The original GPU
  // uses the data for visibility/bin predication; a native full-target renderer
  // executes the normalized draw once and does not replay that tiling pass.
  if (binned) {
    if (payload.size() < tail_index + 2u) {
      throw std::runtime_error(
          "Xenos binned draw missing BIN_BASE/BIN_SIZE");
    }
    draw.binning.valid = true;
    draw.binning.base = payload[tail_index++];
    draw.binning.size = payload[tail_index++];
    draw.binning.base_offset = bin_base_offset_;
    draw.binning.effective_base =
        draw.binning.base + draw.binning.base_offset;
    draw.binning.mask = bin_mask_;
    draw.binning.select = bin_select_;
  }

  switch (initiator.source) {
    case DrawSource::Dma: {
      if (payload.size() < tail_index + 2u) {
        throw std::runtime_error(
            "Xenos DMA draw missing VGT_DMA_BASE/VGT_DMA_SIZE");
      }
      const std::uint32_t raw_base = payload[tail_index++];
      const std::uint32_t dma_size = payload[tail_index++];
      emit_register_write(kVgtDmaBase, raw_base);
      emit_register_write(kVgtDmaSize, dma_size);

      const std::uint32_t element_bytes = index_size_bytes(initiator.index_format);
      const std::uint32_t address =
          cpu_to_gpu_address(raw_base) & ~(element_bytes - 1u);
      const std::uint32_t num_words = dma_size & 0x00FFFFFFu;
      const std::uint64_t length64 =
          std::uint64_t(num_words) * std::uint64_t(element_bytes);
      if (length64 > UINT32_MAX) {
        throw std::out_of_range("Xenos index buffer length overflow");
      }
      const auto length = static_cast<std::uint32_t>(length64);
      if (std::uint64_t(address) + length > memory::kPhysicalMemorySize) {
        throw std::out_of_range("Xenos index buffer outside physical RAM");
      }

      draw.index_buffer.valid = true;
      draw.index_buffer.physical_address = address;
      draw.index_buffer.length_bytes = length;
      draw.index_buffer.index_count = initiator.index_count;
      draw.index_buffer.format = initiator.index_format;
      draw.index_buffer.endian =
          static_cast<Endian>((dma_size >> 30) & 0x3u);
      break;
    }

    case DrawSource::Immediate: {
      // Preserve immediate indices in their packet packing. The future
      // primitive conversion stage will unpack/convert them once, before any
      // Vulkan/D3D12 backend sees the draw. For binned packets, BIN_BASE and
      // BIN_SIZE have already been consumed above, so the remainder is the same
      // source-specific immediate payload as the non-binned form.
      if (tail_index < payload.size()) {
        draw.immediate_index_dwords.assign(
            payload.begin() + static_cast<std::ptrdiff_t>(tail_index),
            payload.end());
      }
      break;
    }

    case DrawSource::AutoIndex:
    case DrawSource::Reserved:
      break;
  }

  // Until backend sample-count feedback is wired into the common frontend,
  // treat any successfully decoded draw inside a visibility-query scope as
  // visible. Empty query scopes still report not-visible, which is less
  // destructive than unconditionally marking every query visible.
  viz_query_draws_ |= active_viz_queries_;

  draw.register_generation = registers_.generation();
  draw.raw_payload = std::move(payload);
  note_draw_memory_reads(draw);
  // Before the emit: the backend may finish the draw on its own thread.
  if (post_pass_history_enabled()) {
    post_pass_history().saw_draw({draw.register_generation, draw.vertex_shader,
                                  draw.pixel_shader, packet_address, initiator_value});
  }
  stream_.emit(std::move(draw));
  ++stats_.draws;
  if (draw_emitted_callback_) draw_emitted_callback_();
}

// Activity trace: each type-3 packet, timed (a WAIT_REG_MEM's time is how
// long the ring waited; an IB's includes the packets inside it).
static void begin_pm4_activity(std::optional<logging::ActivityScope>& activity,
                               const PacketHeader& header,
                               std::span<const std::uint32_t> payload) {
  if (!logging::activity_trace_enabled()) return;
  static std::array<std::atomic<std::uint32_t>, 128> keys{};
  const auto opcode = static_cast<std::uint32_t>(header.opcode) & 0x7Fu;
  auto key = keys[opcode].load(std::memory_order_relaxed);
  if (!key) {
    key = logging::intern_activity({"pm4", type3_opcode_name(opcode),
                                    {"dwords", "first", "second", ""}, false});
    keys[opcode].store(key, std::memory_order_relaxed);
  }
  activity.emplace(key, std::array<std::uint64_t, 4>{
                            header.count, payload.empty() ? 0u : payload[0],
                            payload.size() > 1 ? payload[1] : 0u, 0u});
}

std::uint64_t CommandProcessor::hash_command_memory(std::uint32_t address,
                                                    std::uint32_t dwords) const {
  std::array<std::byte, 4096> chunk;
  std::uint64_t hash = kCommandHashSeed;
  for (std::uint64_t left = std::uint64_t{dwords} * 4u; left != 0u;) {
    const auto bytes = std::span(chunk).first(
        static_cast<std::size_t>((std::min)(left, std::uint64_t{chunk.size()})));
    if (!memory_.copy_physical_range(address, bytes)) return 0u;
    hash = hash_command_bytes(bytes, hash);
    address += static_cast<std::uint32_t>(bytes.size());
    left -= bytes.size();
  }
  return hash;
}

void CommandProcessor::note_predicated_skip(const PacketHeader& header) const {
  if (!post_pass_history_enabled()) return;
  char line[128];
  std::snprintf(line, sizeof(line), "skipped predicated %s select=%016llX mask=%016llX",
                type3_opcode_name(static_cast<std::uint32_t>(header.opcode) & 0x7Fu).c_str(),
                static_cast<unsigned long long>(bin_select_),
                static_cast<unsigned long long>(bin_mask_));
  post_pass_history().tally(line);
}

void CommandProcessor::execute_constant_packet(Reader& reader, const PacketHeader& header) {
  if (reader.remaining() < header.count) {
    throw std::runtime_error("truncated Xenos type-3 packet");
  }
  constant_scratch_.resize(header.count);
  reader.read_dwords(constant_scratch_.data(), header.count);
  const std::span<const std::uint32_t> payload(constant_scratch_);

  std::optional<logging::ActivityScope> activity;
  begin_pm4_activity(activity, header, payload);

  // A failed predicate suppresses the whole packet, as for every type-3 packet.
  if (header.predicate && !predicate_passes()) {
    ++stats_.predicated_packets_skipped;
    note_predicated_skip(header);
    return;
  }
  if (payload.empty()) {
    throw std::runtime_error(header.opcode == Type3Opcode::SetConstant
                                 ? "PM4_SET_CONSTANT missing selector"
                                 : "constant packet missing selector");
  }
  // SetConstant and SetConstant2/SetShaderConstants differ only in how the
  // selector names the first register; the writes are recorded as register
  // runs carrying the packet's opcode.
  const std::uint32_t index =
      header.opcode == Type3Opcode::SetConstant
          ? (payload[0] & 0x7FFu) + constant_register_base((payload[0] >> 16) & 0xFFu)
          : payload[0] & 0xFFFFu;
  emit_register_run(header.opcode, index, payload.subspan(1));
}

void CommandProcessor::execute_type3(Reader& reader, const PacketHeader& header,
                                     std::uint32_t depth) {
  if (reader.remaining() < header.count) {
    static std::atomic<int> _trunc_diag_count{0};
    const int _n = _trunc_diag_count.fetch_add(1) + 1;
    if (_n <= 10) {
      xenon::logging::append_probe_log(
          "truncation_diag.log",
          "truncation #%d: opcode=%u raw=0x%08X requested_count=%u remaining=%u depth=%u predicate=%d\n",
          _n, static_cast<unsigned>(header.opcode), header.raw, header.count, reader.remaining(),
          depth, header.predicate ? 1 : 0);
    }
  }
  if (header.opcode == Type3Opcode::SetConstant ||
      header.opcode == Type3Opcode::SetConstant2 ||
      header.opcode == Type3Opcode::SetShaderConstants) {
    execute_constant_packet(reader, header);
    return;
  }
  auto payload = read_payload(reader, header.count);

  std::optional<logging::ActivityScope> activity;
  begin_pm4_activity(activity, header, payload);

  // Type-3 predication is command-processor state, not draw/backend state.
  // A failed predicate suppresses the complete packet after its payload has
  // been consumed from the ring, before it can mutate state or emit IR.
  if (header.predicate && !predicate_passes()) {
    ++stats_.predicated_packets_skipped;
    note_predicated_skip(header);
    return;
  }

  if (header.opcode == Type3Opcode::Nop) {
    if (const auto swap = decode_front_buffer_swap(payload)) {
      // The flip shows what the work before it rendered and resolved, so that
      // work executes first.
      before_guest_visible_effect(BarrierKind::Swap);
      advance_progress_counter();
      ++stats_.front_buffer_swaps;
      if (swap_callback_) swap_callback_(*swap);
      return;
    }
    // NOP payloads often carry debug strings/markers. Preserve them in the IR
    // rather than treating the bytes as semantic state.
    stream_.emit(ir::Type3Packet{header.opcode, header.predicate, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::IndirectBuffer ||
      header.opcode == Type3Opcode::IndirectBufferPfd) {
    if (payload.size() < 2) {
      throw std::runtime_error("PM4_INDIRECT_BUFFER requires address and length");
    }
    const std::uint32_t address = cpu_to_gpu_address(payload[0]);
    const std::uint32_t length = payload[1] & 0xFFFFFu;
    const bool prefetch = header.opcode == Type3Opcode::IndirectBufferPfd;
    // Re-entering a buffer whose wait was suspended: pick up at the saved packet
    // and do not announce the buffer a second time.
    std::uint32_t start_offset = 0;
    bool resumed_here = false;
    if (resuming_) {
      if (resume_cursor_ < resume_frames_.size() &&
          resume_frames_[resume_cursor_].address == address &&
          resume_frames_[resume_cursor_].length == length) {
        start_offset = resume_frames_[resume_cursor_].offset;
        resumed_here = true;
        if (++resume_cursor_ == resume_frames_.size()) resuming_ = false;
      } else {
        resuming_ = false;  // the buffer changed under us: start it afresh
      }
    }
    if (!resumed_here) {
      stream_.emit(ir::IndirectBuffer{address, length, prefetch});
      ++stats_.indirect_buffers;
    }
    note_command_memory(address, std::uint64_t{address} + std::uint64_t{length} * 4u);
    if (!length) return;
    const bool history = post_pass_history_enabled();
    if (history) {
      post_pass_history().begin_buffer(address, length, start_offset, resumed_here,
                                       hash_command_memory(address, length));
    }
    execute_buffer_internal(address, length, depth + 1u, start_offset);
    // Hashed again: a buffer the guest rewrote under the read shows as changed.
    if (history)
      post_pass_history().end_buffer(address, length, hash_command_memory(address, length));
    return;
  }

  if (header.opcode == Type3Opcode::MemWrite) {
    execute_mem_write(payload);
    return;
  }

  if (header.opcode == Type3Opcode::RegRmw) {
    execute_reg_rmw(payload);
    stream_.emit(ir::StatePacket{header.opcode, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::RegToMem) {
    execute_reg_to_mem(payload);
    return;
  }

  if (header.opcode == Type3Opcode::CondExec) {
    execute_cond_exec(reader, payload);
    stream_.emit(ir::StatePacket{header.opcode, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::CondWrite) {
    execute_cond_write(payload);
    stream_.emit(ir::StatePacket{header.opcode, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::WaitRegMem) {
    execute_wait_reg_mem(payload);
    stream_.emit(ir::SynchronizationPacket{header.opcode, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::WaitRegEq ||
      header.opcode == Type3Opcode::WaitRegGte) {
    execute_wait_register(payload, header.opcode == Type3Opcode::WaitRegGte);
    stream_.emit(ir::SynchronizationPacket{header.opcode, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::SetShaderBases) {
    execute_set_shader_bases(payload);
    stream_.emit(ir::ShaderPacket{header.opcode, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::InvalidateState) {
    execute_invalidate_state(payload);
    stream_.emit(ir::StatePacket{header.opcode, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::ImStore) {
    if (execute_im_store(payload)) {
      stream_.emit(ir::ShaderPacket{header.opcode, std::move(payload)});
      return;
    }
    // Unknown/shared instruction-store selectors were not executed.
    ++stats_.unexecuted_packets;
    stream_.emit(ir::Type3Packet{header.opcode, header.predicate, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::ImLoad) {
    if (payload.size() < 2) {
      throw std::runtime_error("PM4_IM_LOAD requires address/type and start/size");
    }
    const auto stage_bits = payload[0] & 0x3u;
    if (stage_bits > 1u) throw std::runtime_error("invalid Xenos shader stage");
    const auto stage = stage_bits == 0 ? ShaderStage::Vertex : ShaderStage::Pixel;
    const std::uint32_t address = cpu_to_gpu_address(payload[0] & ~0x3u);
    const std::uint32_t start = payload[1] >> 16;
    const std::uint32_t size = payload[1] & 0xFFFFu;
    if (std::uint64_t(address) + std::uint64_t(size) * 4u > memory::kPhysicalMemorySize) {
      throw std::out_of_range("PM4_IM_LOAD shader outside physical RAM");
    }
    // Reloading the microcode a title loaded before (AC6 every draw batch)
    // skips the byte swap, the hash and the decode: the guest bytes are
    // compared with the cached load's, so the result is identical.
    load_scratch_.resize(std::size_t(size) * 4u);
    before_guest_memory_read(address, size * 4u);
    if (!memory_.copy_physical_range(address, load_scratch_)) {
      throw std::runtime_error("PM4_IM_LOAD shader snapshot failed");
    }
    const auto& loaded = load_program({address, size, start, stage_bits}, stage, start,
                                      load_scratch_, true);
    const ir::ShaderReference reference{true, loaded.program.hash(), start};
    ShaderProgram program = loaded.program;
    auto decoded = loaded.decoded;
    if (stage == ShaderStage::Vertex) {
      active_vertex_shader_ = reference;
      active_vertex_program_ = program;
      active_vertex_decoded_ = decoded;
    } else {
      active_pixel_shader_ = reference;
      active_pixel_program_ = program;
      active_pixel_decoded_ = decoded;
    }
    stream_.emit(ir::ShaderLoad{header.opcode, false, address,
                                std::move(program), std::move(decoded), std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::ImLoadImmediate) {
    if (payload.size() < 2) {
      throw std::runtime_error("PM4_IM_LOAD_IMMEDIATE requires stage and start/size");
    }
    const auto stage_bits = payload[0] & 0x3u;
    if (stage_bits > 1u) throw std::runtime_error("invalid Xenos shader stage");
    const auto stage = stage_bits == 0 ? ShaderStage::Vertex : ShaderStage::Pixel;
    const std::uint32_t start = payload[1] >> 16;
    const std::uint32_t size = payload[1] & 0xFFFFu;
    if (payload.size() < std::size_t(2u + size)) {
      throw std::runtime_error("truncated PM4_IM_LOAD_IMMEDIATE microcode");
    }
    const std::span<const std::uint32_t> microcode(payload.data() + 2, size);
    const auto& loaded = load_program(
        {UINT32_MAX, size, start, stage_bits}, stage, start,
        std::as_bytes(microcode), false);
    const ir::ShaderReference reference{true, loaded.program.hash(), start};
    ShaderProgram program = loaded.program;
    auto decoded = loaded.decoded;
    if (stage == ShaderStage::Vertex) {
      active_vertex_shader_ = reference;
      active_vertex_program_ = program;
      active_vertex_decoded_ = decoded;
    } else {
      active_pixel_shader_ = reference;
      active_pixel_program_ = program;
      active_pixel_decoded_ = decoded;
    }
    stream_.emit(ir::ShaderLoad{header.opcode, true, 0,
                                std::move(program), std::move(decoded), std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::LoadConstantContext) {
    if (payload.size() < 3) {
      throw std::runtime_error("PM4_LOAD_CONSTANT_CONTEXT requires 3 dwords");
    }
    const std::uint32_t address = cpu_to_gpu_address(payload[0] & 0x3FFFFFFFu);
    std::uint32_t index = (payload[1] & 0x7FFu) +
                          constant_register_base((payload[1] >> 16) & 0xFFu);
    const std::uint32_t size = payload[2] & 0xFFFu;
    if (std::uint64_t(address) + std::uint64_t(size) * 4u > memory::kPhysicalMemorySize) {
      throw std::out_of_range("PM4_LOAD_CONSTANT_CONTEXT outside physical RAM");
    }
    std::vector<std::byte> constant_snapshot(std::size_t(size) * 4u);
    before_guest_memory_read(address, size * 4u);
    if (!memory_.copy_physical_range(address, constant_snapshot)) {
      throw std::runtime_error("PM4_LOAD_CONSTANT_CONTEXT snapshot failed");
    }
    for (std::uint32_t i = 0; i < size; ++i) {
      emit_register_write(
          index++,
          load_be32(constant_snapshot.data() + std::size_t(i) * 4u));
    }
    stream_.emit(ir::StatePacket{header.opcode, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::LoadAluConstant) {
    execute_load_alu_constant(payload);
    stream_.emit(ir::StatePacket{header.opcode, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::VizQuery) {
    execute_viz_query(payload);
    stream_.emit(ir::EventPacket{header.opcode, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::EventWrite) {
    execute_event_write(payload);
    stream_.emit(ir::EventPacket{header.opcode, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::EventWriteShaderDone) {
    execute_event_write_shader_done(payload);
    stream_.emit(ir::EventPacket{header.opcode, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::EventWriteExtent) {
    execute_event_write_extent(payload);
    stream_.emit(ir::EventPacket{header.opcode, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::Interrupt) {
    execute_interrupt(payload);
    stream_.emit(ir::EventPacket{header.opcode, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::SetBinBaseOffset) {
    if (payload.empty()) {
      throw std::runtime_error("PM4_SET_BIN_BASE_OFFSET missing value");
    }
    bin_base_offset_ = payload[0];
    stream_.emit(ir::StatePacket{header.opcode, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::SetBinMask ||
      header.opcode == Type3Opcode::SetBinSelect) {
    if (payload.empty()) {
      throw std::runtime_error("64-bit Xenos bin state packet missing value");
    }
    std::uint64_t value = payload[0];
    if (payload.size() > 1u) value |= std::uint64_t(payload[1]) << 32u;
    if (header.opcode == Type3Opcode::SetBinMask) {
      bin_mask_ = value;
    } else {
      bin_select_ = value;
    }
    stream_.emit(ir::StatePacket{header.opcode, std::move(payload)});
    return;
  }

  if (header.opcode == Type3Opcode::SetBinMaskLow ||
      header.opcode == Type3Opcode::SetBinMaskHigh ||
      header.opcode == Type3Opcode::SetBinSelectLow ||
      header.opcode == Type3Opcode::SetBinSelectHigh) {
    if (payload.empty()) {
      throw std::runtime_error("Xenos bin state half-write missing value");
    }
    const std::uint64_t low_mask = UINT64_C(0x00000000FFFFFFFF);
    const std::uint64_t high_mask = UINT64_C(0xFFFFFFFF00000000);
    switch (header.opcode) {
      case Type3Opcode::SetBinMaskLow:
        bin_mask_ = (bin_mask_ & high_mask) | payload[0];
        break;
      case Type3Opcode::SetBinMaskHigh:
        bin_mask_ = (bin_mask_ & low_mask) | (std::uint64_t(payload[0]) << 32u);
        break;
      case Type3Opcode::SetBinSelectLow:
        bin_select_ = (bin_select_ & high_mask) | payload[0];
        break;
      case Type3Opcode::SetBinSelectHigh:
        bin_select_ = (bin_select_ & low_mask) |
                      (std::uint64_t(payload[0]) << 32u);
        break;
      default:
        break;
    }
    stream_.emit(ir::StatePacket{header.opcode, std::move(payload)});
    return;
  }

  if (is_draw_opcode(header.opcode)) {
    execute_draw(header.opcode, header.predicate, reader.address_back(header.count + 1u),
                 std::move(payload));
    return;
  }

  // Everything above executed its packet before emitting it; the semantic IR
  // variants (ShaderPacket, SynchronizationPacket, EventPacket, StatePacket)
  // are records of work already done. A packet that reaches this point was
  // not executed, whether or not its opcode is recognized, so it is emitted
  // as an unlowered Type3Packet and counted: it must never look executed.
  // The payload is retained exactly so it can be diagnosed or implemented.
  ++stats_.unexecuted_packets;
  stream_.emit(ir::Type3Packet{header.opcode, header.predicate, std::move(payload)});
}

bool CommandProcessor::predicate_passes() const noexcept {
  return (bin_select_ & bin_mask_) != 0;
}

}  // namespace xenon::gpu

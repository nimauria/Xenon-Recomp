#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstddef>
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

#include "xenon/gpu/front_buffer_swap.hpp"
#include "xenon/gpu/ir.hpp"
#include "xenon/gpu/register_file.hpp"
#include "xenon/memory/address_space.hpp"

namespace xenon::gpu {

class CommandProcessor {
 public:
  struct ShaderPartitionState {
    std::uint32_t raw{};
    std::uint32_t instruction_store_size_code{};
    std::uint32_t vertex_start{};
    std::uint32_t pixel_start{};
  };

  struct Statistics {
    std::uint64_t packets{};
    std::uint64_t type0_packets{};
    std::uint64_t type1_packets{};
    std::uint64_t type2_packets{};
    std::uint64_t type3_packets{};
    std::uint64_t indirect_buffers{};
    std::uint64_t draws{};
    std::uint64_t physical_writes{};
    std::uint64_t predicated_packets_skipped{};
    std::uint64_t register_rmw_packets{};
    std::uint64_t register_to_memory_packets{};
    std::uint64_t register_to_memory_dwords{};
    std::uint64_t conditional_write_packets{};
    std::uint64_t conditional_writes_taken{};
    std::uint64_t conditional_exec_packets{};
    std::uint64_t conditional_exec_taken{};
    std::uint64_t conditional_exec_dwords_skipped{};
    std::uint64_t wait_reg_mem_packets{};
    std::uint64_t wait_reg_mem_polls{};
    std::uint64_t wait_register_packets{};
    std::uint64_t wait_register_polls{};
    // Ring-level waits that could not be satisfied yet and were suspended (the ring
    // read index stays at the wait packet and execution resumes there later).
    std::uint64_t wait_stalls{};
    // How long parked waits lasted, from the drain that parked to the one
    // that found the condition true (host steady-clock nanoseconds).
    std::uint64_t parks_resumed{};
    std::uint64_t parked_ns{};
    std::uint64_t longest_park_ns{};
    // COHER_STATUS_HOST requests completed by a WAIT_REG_MEM poll.
    std::uint64_t coherency_syncs{};
    // SCRATCH_REGn writes mirrored to memory at SCRATCH_ADDR + n*4.
    std::uint64_t scratch_writebacks{};
    std::uint64_t memory_constant_load_packets{};
    std::uint64_t shader_base_packets{};
    // IM_LOAD / IM_LOAD_IMMEDIATE reloads whose microcode matched the cached
    // load of the same (address, size, stage, start slot) byte for byte, so
    // the swap, hash and decode were skipped; and those that did them.
    std::uint64_t shader_load_cache_hits{};
    std::uint64_t shader_load_cache_misses{};
    std::uint64_t shader_store_packets{};
    std::uint64_t shader_store_dwords{};
    std::uint64_t invalidate_state_packets{};
    // Stages those packets named (mask bits 0x100 vertex, 0x200 pixel). The
    // loaded shaders stay active: only cached state pointers are dropped.
    std::uint64_t shader_invalidations{};
    std::uint64_t event_packets{};
    std::uint64_t event_memory_writes{};
    std::uint64_t event_counter_writes{};
    std::uint64_t extent_event_writes{};
    // EVENT_WRITE_EXT packets whose write left memory unchanged (no barrier).
    std::uint64_t unchanged_event_writes{};
    std::uint64_t viz_query_begins{};
    std::uint64_t viz_query_ends{};
    std::uint64_t viz_query_visible_results{};
    std::uint64_t interrupt_packets{};
    std::uint64_t interrupt_dispatches{};
    // VdSwap front-buffer flips executed in stream order.
    std::uint64_t front_buffer_swaps{};
    // GPU/CPU synchronisation points (set_sync_point_callback()).
    std::uint64_t sync_points{};
    // Type-3 packets with no executor (NOP excepted), emitted as unlowered
    // ir::Type3Packet. Nonzero is a real gap in the command processor.
    std::uint64_t unexecuted_packets{};
    // Ring drains that stopped before a packet extending past the write
    // pointer, to continue once the guest submits the rest.
    std::uint64_t incomplete_ring_packets{};
    // execute_ring() calls: how often the pump drained (or retried) the ring.
    std::uint64_t ring_drains{};
    // Part 7 of the AC6 Runtime Readiness pass ("GPU capability / silent
    // fallback audit"): a guest register write whose index is outside the
    // known register file. emit_register_write() still throws for this (a
    // deliberate, pre-existing hard-fail for corrupt/invalid command
    // streams - not something this pass changes), but the count is
    // incremented immediately beforehand so it is observable in a
    // capability report even when a caller only sees the resulting
    // exception, not this object.
    std::uint64_t unknown_register_writes{};
  };

  CommandProcessor(memory::AddressSpace& memory, RegisterFile& registers,
                   ir::Stream& stream);

  // Execute a contiguous PM4 buffer from physical RAM. The buffer words are
  // stored in Xbox/CPU big-endian byte order and are decoded into host logical
  // dwords before packet processing.
  void execute_buffer(std::uint32_t physical_address,
                      std::uint32_t dword_count);

  // Execute the unread portion of a circular primary ring. Indices are in
  // dwords, matching the hardware read/write pointers. Returns the new read
  // index (normally write_index).
  [[nodiscard]] std::uint32_t execute_ring(std::uint32_t physical_address,
                                           std::uint32_t capacity_dwords,
                                           std::uint32_t read_index,
                                           std::uint32_t write_index);

  void reset();
  // The GPU progress counter EVENT_WRITE_SHD writes instead of its literal
  // value when the initiator's bit 31 is set. It advances on every front
  // buffer swap and on every vblank (xenia's and rexglue's counter_,
  // incremented by the swap packet and by MarkVblank). The vblank thread
  // and the command-processor worker both advance it, hence the atomic
  // access.
  void notify_present() noexcept { advance_progress_counter(); }
  void notify_vblank() noexcept { advance_progress_counter(); }
  [[nodiscard]] std::uint32_t swap_counter() const noexcept {
    return std::atomic_ref<const std::uint32_t>(swap_counter_).load(std::memory_order_acquire);
  }
  void set_interrupt_callback(
      std::function<void(std::uint32_t cpu_index)> callback) {
    interrupt_callback_ = std::move(callback);
  }
  // A front-buffer flip VdSwap placed in the stream (front_buffer_swap.hpp),
  // run when the command processor reaches it, after the work queued before it.
  void set_swap_callback(std::function<void(const FrontBufferSwap&)> callback) {
    swap_callback_ = std::move(callback);
  }
  // Called before every effect of the command stream a guest can observe:
  // a write to guest memory (fences, MEM_WRITE, REG_TO_MEM, scratch
  // write-back, EVENT_WRITE_EXT, IM_STORE), an interrupt, and the evaluation
  // of a wait on memory or a register. On hardware those happen after the
  // commands before them have executed, so a renderer that executes graphics
  // IR after decoding installs a barrier that executes what is pending
  // (GraphicsSystem::submit_ring(Backend&, ...)). Empty: decode only.
  // What a guest-visible barrier is for (last_barrier_kind(), read by the
  // barrier callback): a CP interrupt, a front-buffer flip, a wait on memory
  // or a register, or a guest memory write or instruction store.
  // Wait polls memory; WaitRegister polls a register (WAIT_REG_MEM on a register,
  // WAIT_REG_EQ/GTE): counted apart so the report says which a title uses.
  enum class BarrierKind : std::uint8_t { Write, Wait, Interrupt, Swap, ShaderStore, WaitRegister };
  [[nodiscard]] BarrierKind last_barrier_kind() const noexcept { return barrier_kind_; }
  // The wait the barrier callback is holding for (nullopt for other effects and
  // outside the callback): what it polls, and whether that value satisfies it
  // as it stands now. Reads without the guest-read fence, so asking never waits
  // for pending writes; the caller says whether one touches the address.
  struct AwaitedValue {
    bool memory{};
    std::uint32_t address{};  // physical address, or register index
    bool satisfied{};
  };
  [[nodiscard]] std::optional<AwaitedValue> awaited_value() const;
  void set_guest_visible_barrier(std::function<void()> barrier) {
    guest_visible_barrier_ = std::move(barrier);
  }
  // Called where the command processor synchronises with the CPU: a wait is
  // satisfied (WAIT_REG_MEM, WAIT_REG_EQ/GTE), and an interrupt is about to run
  // the title's handler. What follows reads guest memory as it stands at that
  // point (gpu::Backend::sync_guest_reads()).
  void set_sync_point_callback(std::function<void()> callback) {
    sync_point_callback_ = std::move(callback);
  }
  // Called after each draw (a resolve is one) is emitted into the stream, so
  // a renderer executing IR on another thread can hand work over while the
  // drain continues (GraphicsSystem streams it to its backend thread).
  void set_draw_emitted_callback(std::function<void()> callback) {
    draw_emitted_callback_ = std::move(callback);
  }
  // GPU V3: with a sink installed, the guest memory writes the command
  // stream makes - fences (EVENT_WRITE_SHD), MEM_WRITE, REG_TO_MEM, scratch
  // write-back, EVENT_WRITE_EXT - are handed to it instead of performed here.
  // The sink performs each after the work before it, as the hardware does
  // when the GPU reaches the packet (GraphicsSystem: an ordered backend task),
  // so decoding does not wait for that work. `skip_if_unchanged`: the write
  // may be dropped when memory already holds the bytes (EVENT_WRITE_EXT; the
  // sink reports the outcome through note_deferred_extent_write()). Without a
  // sink, each write is made here after the guest-visible barrier.
  using GuestWriteSink = std::function<void(std::uint32_t physical_address,
                                            std::vector<std::byte> bytes,
                                            bool skip_if_unchanged)>;
  void set_guest_write_sink(GuestWriteSink sink) { guest_write_sink_ = std::move(sink); }
  // Called with the physical range the command processor is about to read
  // (COND_EXEC, COND_WRITE, memory waits, constant and microcode loads), so it
  // reads what the stream wrote there before. The command stream's own words
  // (ring, indirect buffers) are fetched without it, as the hardware's
  // prefetching command fetch does.
  void set_guest_read_fence(std::function<void(std::uint32_t address, std::uint32_t size)> fence) {
    guest_read_fence_ = std::move(fence);
  }
  // The outcome of a deferred EVENT_WRITE_EXT; callable from any thread.
  void note_deferred_extent_write(bool unchanged) noexcept {
    (unchanged ? deferred_extent_unchanged_ : deferred_extent_written_)
        .fetch_add(1u, std::memory_order_relaxed);
  }

  // The WAIT_REG_MEM the most recent stalled drain is parked on (diagnostics: a
  // title stuck at this point is waiting on state nothing in the host model sets).
  struct WaitStallInfo {
    bool valid{false};
    bool memory{false};          // polling memory (else a register)
    std::uint32_t address{};     // physical address (with endian bits) or register index
    std::uint32_t wait_info{};
    std::uint32_t reference{};
    std::uint32_t mask{};
    std::uint32_t last_value{};
  };
  [[nodiscard]] const WaitStallInfo& last_wait_stall() const noexcept { return last_wait_stall_; }
  // A ring drain is suspended at an unsatisfied wait and resumes there at
  // the next drain. What it waits for may be a guest CPU store, which raises
  // no notification, so the drainer polls while this holds.
  [[nodiscard]] bool parked_on_wait() const noexcept { return resume_pending_; }
  // How long the current park has lasted (zero when not parked): a title
  // whose GPU waits this long for state no one sets is hung, as on hardware.
  [[nodiscard]] std::chrono::nanoseconds parked_for(
      std::chrono::steady_clock::time_point now) const noexcept {
    return resume_pending_ && wait_park_recorded_ ? now - park_started_
                                                  : std::chrono::nanoseconds{0};
  }
  // The parked wait, once per park, when it has lasted at least `threshold`:
  // what a hung title is reported with while it is still hung.
  [[nodiscard]] std::optional<WaitStallInfo> take_overdue_wait(
      std::chrono::steady_clock::time_point now, std::chrono::nanoseconds threshold) noexcept {
    if (overdue_wait_reported_ || !parked_on_wait() || parked_for(now) < threshold)
      return std::nullopt;
    overdue_wait_reported_ = true;
    return last_wait_stall_;
  }

  // Cancels every pending and future wait until resume_waits(): a wait
  // polled at ring level stays parked (never satisfied, never spun on), and a
  // wait in a directly executed buffer (execute_buffer()) stops polling and
  // fails with WaitCancelled. For shutdown and for a GPU that can no longer
  // execute (device lost, publication fault): nothing may wait for it
  // forever, and nothing may report its waits satisfied. Any thread.
  void cancel_waits() noexcept { waits_cancelled_.store(true, std::memory_order_release); }
  void resume_waits() noexcept { waits_cancelled_.store(false, std::memory_order_release); }
  [[nodiscard]] bool waits_cancelled() const noexcept {
    return waits_cancelled_.load(std::memory_order_acquire);
  }
  // Thrown out of execute_buffer() by a wait cancelled while it polled.
  struct WaitCancelled final : std::runtime_error {
    using std::runtime_error::runtime_error;
  };

  // Counters so far. Deferred EVENT_WRITE_EXT outcomes are folded in.
  [[nodiscard]] Statistics statistics() const noexcept {
    auto result = stats_;
    const auto unchanged = deferred_extent_unchanged_.load(std::memory_order_relaxed);
    const auto written = deferred_extent_written_.load(std::memory_order_relaxed);
    result.unchanged_event_writes += unchanged;
    result.event_memory_writes += written;
    result.physical_writes += 3u * written;
    return result;
  }
  // Draws (resolves included) decoded so far: the cheap read of
  // statistics().draws for per-barrier checks.
  [[nodiscard]] std::uint64_t draw_count() const noexcept { return stats_.draws; }
  [[nodiscard]] std::uint32_t max_indirect_depth() const noexcept {
    return max_indirect_depth_;
  }
  [[nodiscard]] const ShaderPartitionState& shader_partition() const noexcept {
    return shader_partition_;
  }
  [[nodiscard]] const std::optional<ShaderProgram>& active_vertex_program() const noexcept {
    return active_vertex_program_;
  }
  [[nodiscard]] const std::optional<ShaderProgram>& active_pixel_program() const noexcept {
    return active_pixel_program_;
  }
  // Whether a draw the last execute_ring() decoded reads, by address, guest
  // memory commands have been fetched from - the ring itself or an indirect
  // buffer: Direct3D's BeginVertices/DrawPrimitiveUP data, and its resolve
  // rectangles, can live in its command buffers. The guest recycles command
  // memory as the read pointer passes it, so the read pointer of such a
  // drain must not reach the guest before its draws have read their data.
  // Checked: index buffers, the vertex fetches of both active shaders, and a
  // resolve's rectangle vertices (fetch constant 0).
  [[nodiscard]] bool drain_reads_command_memory() const noexcept {
    return drain_reads_command_memory_;
  }
  // The guest physical ranges commands have been fetched from, [begin, end),
  // sorted and disjoint (bounded: past kCommandMemoryRanges the closest
  // neighbours merge, which only widens the check).
  [[nodiscard]] const std::vector<std::pair<std::uint64_t, std::uint64_t>>& command_memory()
      const noexcept {
    return command_memory_;
  }
  static constexpr std::size_t kCommandMemoryRanges = 64;

 private:
  static constexpr std::uint32_t kMaximumIndirectDepth = 32;
  static constexpr std::uint32_t kMaximumWaitPollIterations = 1u << 20;
  // COHER_STATUS_HOST (xenia register_table.inc 0x0A31): bit 31 is the request-
  // pending flag the hardware sets when the register is written.
  static constexpr std::uint32_t kCoherStatusHostRegister = 0x0A31u;
  static constexpr std::uint32_t kCoherStatusPending = 0x80000000u;
  // Scratch write-through registers (xenia register_table.inc).
  static constexpr std::uint32_t kScratchUmskRegister = 0x01DCu;
  static constexpr std::uint32_t kScratchAddrRegister = 0x01DDu;
  static constexpr std::uint32_t kScratchRegisterFirst = 0x0578u;
  static constexpr std::uint32_t kScratchRegisterLast = 0x057Fu;
  // A wait at ring level that is still false after this many polls is suspended
  // instead of spun on: the hardware command processor never blocks the host
  // thread that also has to deliver vsync interrupts, and the value it waits for
  // is usually written by CPU code (a callback, another thread) that needs those
  // interrupts to run.
  static constexpr std::uint32_t kStallableWaitPollIterations = 256;
  // Control-flow signal from a WAIT packet to execute_ring(); never escapes it.
  struct WaitStalled final {};
  static constexpr std::uint64_t kMaximumDwordsPerSubmission = 16ull * 1024ull * 1024ull;

  class Reader;

  void execute_buffer_internal(std::uint32_t physical_address,
                               std::uint32_t dword_count,
                               std::uint32_t depth,
                               std::uint32_t start_offset = 0);
  void execute_packet(Reader& reader, std::uint32_t depth);
  void execute_type0(Reader& reader, const PacketHeader& header);
  void execute_type1(Reader& reader, const PacketHeader& header);
  void execute_type3(Reader& reader, const PacketHeader& header,
                     std::uint32_t depth);

  [[nodiscard]] std::vector<std::uint32_t> read_payload(
      Reader& reader, std::uint32_t count);
  void emit_register_write(std::uint32_t index, std::uint32_t value);
  // The register-file side of a register write (range check, scratch
  // write-through, COHER_STATUS_HOST arming), without the IR record.
  void apply_register_write(std::uint32_t index, std::uint32_t value);
  // Writes values to consecutive registers from first_index and records them
  // as RegisterWriteRun commands (kCapacity dwords each). If a write throws,
  // the writes before it are still recorded, as they would be one by one.
  void emit_register_run(Type3Opcode opcode, std::uint32_t first_index,
                         std::span<const std::uint32_t> values);
  // SET_CONSTANT / SET_CONSTANT2 / SET_SHADER_CONSTANTS: payload read into a
  // reused buffer, never a per-packet vector.
  void execute_constant_packet(Reader& reader, const PacketHeader& header);
  // Adds a packet its predicate left out to the flash record (post_history).
  void note_predicated_skip(const PacketHeader& header) const;
  // The contents of a command buffer as they are now (0: unreadable).
  [[nodiscard]] std::uint64_t hash_command_memory(std::uint32_t address,
                                                  std::uint32_t dwords) const;
  void execute_mem_write(std::span<const std::uint32_t> payload);
  void execute_reg_rmw(std::span<const std::uint32_t> payload);
  void execute_reg_to_mem(std::span<const std::uint32_t> payload);
  void execute_cond_exec(Reader& reader,
                         std::span<const std::uint32_t> payload);
  void execute_cond_write(std::span<const std::uint32_t> payload);
  void execute_wait_reg_mem(std::span<const std::uint32_t> payload);
  void execute_wait_register(std::span<const std::uint32_t> payload,
                             bool greater_or_equal);
  void execute_load_alu_constant(std::span<const std::uint32_t> payload);
  void execute_set_shader_bases(std::span<const std::uint32_t> payload);
  bool execute_im_store(std::span<const std::uint32_t> payload);
  void execute_invalidate_state(std::span<const std::uint32_t> payload);
  void execute_event_write(std::span<const std::uint32_t> payload);
  void execute_event_write_shader_done(
      std::span<const std::uint32_t> payload);
  void execute_event_write_extent(std::span<const std::uint32_t> payload);
  void execute_viz_query(std::span<const std::uint32_t> payload);
  void execute_interrupt(std::span<const std::uint32_t> payload);
  // `packet_address`: where the packet's header was read from, for the history.
  void execute_draw(Type3Opcode opcode, bool predicate, std::uint32_t packet_address,
                    std::vector<std::uint32_t> payload);
  void write_physical_dword(std::uint32_t address_with_endian,
                            std::uint32_t logical_value);
  [[nodiscard]] std::uint32_t read_physical_dword(
      std::uint32_t address_with_endian) const;
  [[nodiscard]] static bool wait_condition_matches(
      std::uint32_t wait_info, std::uint32_t value, std::uint32_t reference,
      std::uint32_t mask) noexcept;
  // A satisfied wait that had been parked: the resume event and park time.
  void note_wait_resumed(bool memory, std::uint32_t address, std::uint32_t value);
  // An unsatisfied wait after its polls: parks the ring drain (WaitStalled)
  // or, executing a buffer directly, fails with what never became true.
  [[noreturn]] void park_or_fail_wait(const char* packet, bool memory, std::uint32_t address,
                                      std::uint32_t wait_info, std::uint32_t reference,
                                      std::uint32_t mask, std::uint32_t last_value);
  // Polls before a wait parks (ring) or fails (buffer).
  [[nodiscard]] std::uint32_t wait_poll_limit() const noexcept {
    return stall_on_unsatisfied_wait_ ? kStallableWaitPollIterations : kMaximumWaitPollIterations;
  }
  [[nodiscard]] bool predicate_passes() const noexcept;

  memory::AddressSpace& memory_;
  RegisterFile& registers_;
  ir::Stream& stream_;
  Statistics stats_{};
  ir::ShaderReference active_vertex_shader_{};
  ir::ShaderReference active_pixel_shader_{};
  std::optional<ShaderProgram> active_vertex_program_{};
  std::optional<ShaderProgram> active_pixel_program_{};
  // Their decodes (the vertex fetches a draw makes).
  std::shared_ptr<const DecodedShader> active_vertex_decoded_{};
  std::shared_ptr<const DecodedShader> active_pixel_decoded_{};
  std::vector<std::pair<std::uint64_t, std::uint64_t>> command_memory_{};
  bool drain_reads_command_memory_{};
  void note_command_memory(std::uint64_t begin, std::uint64_t end);
  [[nodiscard]] bool overlaps_command_memory(std::uint64_t begin,
                                             std::uint64_t end) const noexcept;
  // Sets drain_reads_command_memory_ when `draw` reads command memory.
  void note_draw_memory_reads(const ir::DrawPacket& draw);
  // One decode per distinct program (ShaderProgram::hash() covers stage,
  // start slot and microcode); repeated loads share it.
  std::unordered_map<std::uint64_t, std::shared_ptr<const DecodedShader>> decoded_programs_{};  // Programs the last IM_LOAD of each (address, dwords, stage, start slot)
  // produced, with the guest bytes they came from: a reload whose bytes are
  // unchanged reuses the program, its hash and its decode.
  struct LoadedProgram {
    std::vector<std::byte> bytes{};
    ShaderProgram program{};
    std::shared_ptr<const DecodedShader> decoded{};
  };
  std::map<std::array<std::uint32_t, 4>, LoadedProgram> loaded_programs_{};
  std::vector<std::byte> load_scratch_{};
  // Finds or builds the program for `bytes` (big-endian microcode as the
  // guest wrote it, or host words for IM_LOAD_IMMEDIATE).
  [[nodiscard]] const LoadedProgram& load_program(
      const std::array<std::uint32_t, 4>& key, ShaderStage stage, std::uint32_t start,
      std::span<const std::byte> bytes, bool big_endian);
  static constexpr std::size_t kLoadedProgramLimit = 2048;

  [[nodiscard]] std::shared_ptr<const DecodedShader> decode_program(const ShaderProgram& program);
  ShaderPartitionState shader_partition_{};
  std::uint32_t bin_base_offset_{};
  std::uint64_t bin_mask_{};
  std::uint64_t bin_select_{};
  std::uint64_t active_viz_queries_{};
  std::uint64_t viz_query_draws_{};
  void advance_progress_counter() noexcept {
    std::atomic_ref<std::uint32_t>(swap_counter_).fetch_add(1u, std::memory_order_acq_rel);
  }
  alignas(std::atomic_ref<std::uint32_t>::required_alignment) std::uint32_t swap_counter_{};
  std::function<void(std::uint32_t cpu_index)> interrupt_callback_{};
  std::function<void(const FrontBufferSwap&)> swap_callback_{};
  std::function<void()> guest_visible_barrier_{};
  std::function<void()> sync_point_callback_{};
  std::function<void()> draw_emitted_callback_{};
  GuestWriteSink guest_write_sink_{};
  std::function<void(std::uint32_t, std::uint32_t)> guest_read_fence_{};
  std::atomic<std::uint64_t> deferred_extent_unchanged_{0};
  std::atomic<std::uint64_t> deferred_extent_written_{0};
  // A guest memory write the stream makes at this point: through the sink,
  // or here after the guest-visible barrier.
  void write_guest_effect(std::uint32_t address, std::span<const std::byte> bytes,
                          const char* failure);
  void before_guest_memory_read(std::uint32_t address, std::uint32_t size) const {
    if (guest_read_fence_) guest_read_fence_(address, size);
  }
  void before_guest_visible_effect(BarrierKind kind = BarrierKind::Write) {
    barrier_kind_ = kind;
    if (guest_visible_barrier_) guest_visible_barrier_();
  }
  BarrierKind barrier_kind_{BarrierKind::Write};
  // The comparison of the wait being barriered (awaited_value()).
  struct BarrieredWait {
    bool memory{};
    std::uint32_t source{};  // address with endian bits, or register index
    std::uint32_t wait_info{}, reference{}, mask{};
  };
  void before_wait(const BarrieredWait& wait);
  std::optional<BarrieredWait> barriered_wait_;
  void sync_point() {
    ++stats_.sync_points;
    if (sync_point_callback_) sync_point_callback_();
  }
  std::uint64_t submission_dwords_{};
  std::uint32_t max_indirect_depth_{};
  // True while execute_ring() runs: an unsatisfied wait then suspends the drain
  // (see kStallableWaitPollIterations) instead of spinning. execute_buffer()
  // callers (captures, tools) keep the blocking behaviour.
  bool stall_on_unsatisfied_wait_{false};
  std::atomic<bool> waits_cancelled_{false};
  WaitStallInfo last_wait_stall_{};
  // A GpuWaitParked event was recorded for last_wait_stall_ and no resume yet.
  bool wait_park_recorded_{false};
  std::chrono::steady_clock::time_point park_started_{};
  bool overdue_wait_reported_{false};  // take_overdue_wait() returned this park

  // Where a suspended wait sits inside nested indirect buffers, so the next drain
  // resumes AT the wait rather than replaying the buffer from its start.
  struct ResumeFrame {
    std::uint32_t address{};
    std::uint32_t length{};
    std::uint32_t offset{};  // dword offset of the packet being executed
  };
  std::vector<std::uint32_t> constant_scratch_{};  // constant packet payload, reused
  std::vector<ResumeFrame> stall_frames_{};   // collected innermost-first while unwinding
  std::vector<ResumeFrame> resume_frames_{};  // outermost-first, applied on the next drain
  std::uint32_t resume_ring_index_{};         // ring packet the suspended wait lives in
  std::size_t resume_cursor_{};
  bool resume_pending_{false};
  bool resuming_{false};
};

}  // namespace xenon::gpu

#include <algorithm>
#include <array>
#include <chrono>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include "xenon/gpu/command_processor.hpp"
#include "xenon/gpu/graphics_system.hpp"
#include "xenon/gpu/perf_stats.hpp"
#include "xenon/gpu/post_history.hpp"
#include "xenon/gpu/resource_ir.hpp"
#include "xenon/gpu/types.hpp"
#include "xenon/logging/diagnostic_events.hpp"
#include "xenon/memory/address_space.hpp"

using xenon::gpu::CommandProcessor;
using xenon::gpu::DrawSource;
using xenon::gpu::Endian;
using xenon::gpu::IndexFormat;
using xenon::gpu::MajorMode;
using xenon::gpu::PacketType;
using xenon::gpu::PrimitiveType;
using xenon::gpu::RegisterFile;
using xenon::gpu::Type3Opcode;
using xenon::gpu::decode_packet_header;
using xenon::gpu::make_packet_type0;
using xenon::gpu::make_packet_type1;
using xenon::gpu::make_packet_type2;
using xenon::gpu::make_packet_type3;
using xenon::memory::AddressSpace;

namespace {

void store_be32(AddressSpace& memory, std::uint32_t physical_address,
                std::uint32_t value) {
  const std::array<std::byte, 4> bytes = {
      static_cast<std::byte>(value >> 24),
      static_cast<std::byte>(value >> 16),
      static_cast<std::byte>(value >> 8),
      static_cast<std::byte>(value),
  };
  assert(memory.write_physical(physical_address, bytes));
}

void store_le32(AddressSpace& memory, std::uint32_t physical_address,
                std::uint32_t value) {
  const std::array<std::byte, 4> bytes = {
      static_cast<std::byte>(value),
      static_cast<std::byte>(value >> 8),
      static_cast<std::byte>(value >> 16),
      static_cast<std::byte>(value >> 24),
  };
  assert(memory.write_physical(physical_address, bytes));
}
std::uint32_t load_le32_physical(AddressSpace& memory, std::uint32_t physical_address) {
  std::array<std::byte, 4> bytes{};
  assert(memory.copy_physical_range(physical_address, bytes));
  return std::to_integer<std::uint32_t>(bytes[0]) |
         (std::to_integer<std::uint32_t>(bytes[1]) << 8u) |
         (std::to_integer<std::uint32_t>(bytes[2]) << 16u) |
         (std::to_integer<std::uint32_t>(bytes[3]) << 24u);
}


std::uint32_t load_physical_be32(AddressSpace& memory,
                                 std::uint32_t physical_address) {
  std::array<std::byte, 4> bytes{};
  assert(memory.copy_physical_range(physical_address, bytes));
  return (std::uint32_t(std::to_integer<std::uint8_t>(bytes[0])) << 24u) |
         (std::uint32_t(std::to_integer<std::uint8_t>(bytes[1])) << 16u) |
         (std::uint32_t(std::to_integer<std::uint8_t>(bytes[2])) << 8u) |
         std::uint32_t(std::to_integer<std::uint8_t>(bytes[3]));
}

std::uint16_t load_physical_be16(AddressSpace& memory,
                                 std::uint32_t physical_address) {
  std::array<std::byte, 2> bytes{};
  assert(memory.copy_physical_range(physical_address, bytes));
  return static_cast<std::uint16_t>(
      (std::uint16_t(std::to_integer<std::uint8_t>(bytes[0])) << 8u) |
      std::uint16_t(std::to_integer<std::uint8_t>(bytes[1])));
}

void write_words(AddressSpace& memory, std::uint32_t base,
                 std::initializer_list<std::uint32_t> words) {
  std::uint32_t address = base;
  for (auto word : words) {
    store_be32(memory, address, word);
    address += 4;
  }
}

void write_words(AddressSpace& memory, std::uint32_t base,
                 const std::vector<std::uint32_t>& words) {
  std::uint32_t address = base;
  for (auto word : words) {
    store_be32(memory, address, word);
    address += 4;
  }
}

constexpr std::uint32_t make_draw_initiator(
    PrimitiveType primitive, DrawSource source, std::uint32_t index_count,
    IndexFormat format = IndexFormat::UInt16,
    MajorMode major_mode = MajorMode::Implicit, bool not_eop = false) {
  return static_cast<std::uint32_t>(primitive) |
         (static_cast<std::uint32_t>(source) << 6) |
         (static_cast<std::uint32_t>(major_mode) << 8) |
         (static_cast<std::uint32_t>(format) << 11) |
         (static_cast<std::uint32_t>(not_eop) << 12) |
         (index_count << 16);
}

void test_headers() {
  {
    const auto h = decode_packet_header(make_packet_type0(0x1234, 3));
    assert(h.type == PacketType::Type0);
    assert(h.count == 3);
    assert(h.register_index == 0x1234);
    assert(!h.write_one_register);
  }
  {
    const auto h = decode_packet_header(make_packet_type0(0x1234, 2, true));
    assert(h.write_one_register);
  }
  {
    const auto h = decode_packet_header(make_packet_type1(0x123, 0x456));
    assert(h.type == PacketType::Type1);
    assert(h.count == 2);
    assert(h.register_index_1 == 0x123);
    assert(h.register_index_2 == 0x456);
  }
  assert(decode_packet_header(make_packet_type2()).type == PacketType::Type2);
  {
    const auto h = decode_packet_header(make_packet_type3(Type3Opcode::MemWrite, 4, true));
    assert(h.type == PacketType::Type3);
    assert(h.count == 4);
    assert(h.opcode == Type3Opcode::MemWrite);
    assert(h.predicate);
  }

  assert(!xenon::gpu::is_explicit_major_mode(
      MajorMode::Implicit, PrimitiveType::TriangleList));
  assert(xenon::gpu::is_explicit_major_mode(
      MajorMode::Explicit, PrimitiveType::TriangleList));
  assert(xenon::gpu::is_explicit_major_mode(
      MajorMode::Reserved2, PrimitiveType::TriangleList));
  assert(xenon::gpu::is_explicit_major_mode(
      MajorMode::Implicit, PrimitiveType::CopyRectList0));
}

void test_register_packets(AddressSpace& memory, CommandProcessor& cp,
                           RegisterFile& regs) {
  constexpr std::uint32_t base = 0x01000000;
  write_words(memory, base,
              {make_packet_type0(0x100, 3), 0x11111111, 0x22222222, 0x33333333,
               make_packet_type0(0x110, 2, true), 0xAAAA0001, 0xAAAA0002,
               make_packet_type1(0x120, 0x121), 0xABCDEF01, 0x10203040,
               make_packet_type2()});
  cp.execute_buffer(base, 11);
  assert(regs.read(0x100) == 0x11111111);
  assert(regs.read(0x101) == 0x22222222);
  assert(regs.read(0x102) == 0x33333333);
  assert(regs.read(0x110) == 0xAAAA0002);
  assert(regs.read(0x120) == 0xABCDEF01);
  assert(regs.read(0x121) == 0x10203040);
}

void test_constants(AddressSpace& memory, CommandProcessor& cp,
                    RegisterFile& regs) {
  constexpr std::uint32_t base = 0x01001000;
  write_words(memory, base,
              {make_packet_type3(Type3Opcode::SetConstant, 3),
               0x00000005, 0x11112222, 0x33334444,
               make_packet_type3(Type3Opcode::SetConstant2, 3),
               0x00002010, 0xA0A0A0A0, 0xB0B0B0B0,
               make_packet_type3(Type3Opcode::SetShaderConstants, 2),
               0x00004900, 0x01020304});
  cp.execute_buffer(base, 11);
  assert(regs.read(0x4005) == 0x11112222);
  assert(regs.read(0x4006) == 0x33334444);
  assert(regs.read(0x2010) == 0xA0A0A0A0);
  assert(regs.read(0x2011) == 0xB0B0B0B0);
  assert(regs.read(0x4900) == 0x01020304);
}

void test_type3_predication(AddressSpace& memory, CommandProcessor& cp,
                            RegisterFile& regs,
                            xenon::gpu::ir::Stream& stream) {
  constexpr std::uint32_t failed = 0x01001400;
  constexpr std::uint32_t passed = 0x01001500;
  constexpr std::uint32_t test_register = 0x2F00;
  constexpr std::uint32_t initiator = make_draw_initiator(
      PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);

  write_words(memory, failed,
              {make_packet_type3(Type3Opcode::SetBinMask, 2), 1u, 0u,
               make_packet_type3(Type3Opcode::SetBinSelect, 2), 0u, 0u,
               make_packet_type3(Type3Opcode::SetConstant2, 2, true),
               test_register, 0xDEADBEEFu,
               make_packet_type3(Type3Opcode::DrawIndx2, 1, true), initiator});
  const auto skipped_before = cp.statistics().predicated_packets_skipped;
  const auto draws_before = cp.statistics().draws;
  const auto stream_before = stream.size();
  cp.execute_buffer(failed, 11);
  assert(regs.read(test_register) == 0);
  assert(cp.statistics().draws == draws_before);
  assert(cp.statistics().predicated_packets_skipped == skipped_before + 2);
  // Only the two unpredicated bin-state packets are observable in IR.
  assert(stream.size() == stream_before + 2);

  write_words(memory, passed,
              {make_packet_type3(Type3Opcode::SetBinSelect, 2), 1u, 0u,
               make_packet_type3(Type3Opcode::SetConstant2, 2, true),
               test_register, 0xCAFEBABEu,
               make_packet_type3(Type3Opcode::DrawIndx2, 1, true), initiator});
  cp.execute_buffer(passed, 8);
  assert(regs.read(test_register) == 0xCAFEBABEu);
  assert(cp.statistics().draws == draws_before + 1);
  assert(cp.statistics().predicated_packets_skipped == skipped_before + 2);
  const auto& draw =
      std::get<xenon::gpu::ir::DrawPacket>(stream.commands().back());
  assert(draw.predicate);
}

void test_load_constant_context(AddressSpace& memory, CommandProcessor& cp,
                                RegisterFile& regs) {
  constexpr std::uint32_t constants = 0x01100000;
  constexpr std::uint32_t commands = 0x01002000;
  write_words(memory, constants, {0xDEADBEEF, 0x13579BDF, 0xCAFEBABE});
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::LoadConstantContext, 3),
               constants, (4u << 16) | 0x20u, 3});
  cp.execute_buffer(commands, 4);
  assert(regs.read(0x2020) == 0xDEADBEEF);
  assert(regs.read(0x2021) == 0x13579BDF);
  assert(regs.read(0x2022) == 0xCAFEBABE);
}

void test_pm4_reg_rmw(AddressSpace& memory, CommandProcessor& cp,
                      RegisterFile& regs) {
  constexpr std::uint32_t commands = 0x01002400;
  constexpr std::uint32_t target_immediate = 0x300u;
  constexpr std::uint32_t target_register = 0x301u;
  constexpr std::uint32_t and_register = 0x302u;
  constexpr std::uint32_t or_register = 0x303u;
  write_words(
      memory, commands,
      {make_packet_type0(target_immediate, 1), 0xF0F0FF00u,
       make_packet_type0(target_register, 1), 0xFFFF0000u,
       make_packet_type0(and_register, 1), 0x0F0FF0F0u,
       make_packet_type0(or_register, 1), 0x000000AAu,
       make_packet_type3(Type3Opcode::RegRmw, 3), target_immediate,
       0xFF00FFFFu, 0x00120034u,
       make_packet_type3(Type3Opcode::RegRmw, 3),
       0xC0000000u | target_register, and_register, or_register});
  const auto before = cp.statistics().register_rmw_packets;
  cp.execute_buffer(commands, 16);
  assert(regs.read(target_immediate) == 0xF012FF34u);
  assert(regs.read(target_register) == 0x0F0F00AAu);
  assert(cp.statistics().register_rmw_packets == before + 2u);
}

void test_pm4_reg_to_mem(AddressSpace& memory, CommandProcessor& cp,
                         RegisterFile& regs) {
  constexpr std::uint32_t commands = 0x01002600;
  constexpr std::uint32_t target = 0x01210000;
  constexpr std::uint32_t source_register = 0x310u;
  write_words(memory, commands,
              {make_packet_type0(source_register, 1), 0x11223344u,
               make_packet_type3(Type3Opcode::RegToMem, 2), source_register,
               target | static_cast<std::uint32_t>(Endian::Swap8In32)});
  const auto before_packets = cp.statistics().register_to_memory_packets;
  const auto before_writes = cp.statistics().physical_writes;
  cp.execute_buffer(commands, 5);
  assert(regs.read(source_register) == 0x11223344u);
  assert(memory.read32_be(xenon::memory::kPhysical64KBase + target) ==
         0x11223344u);
  assert(cp.statistics().register_to_memory_packets == before_packets + 1u);
  assert(cp.statistics().physical_writes == before_writes + 1u);
}

void test_pm4_reg_to_mem_loop(AddressSpace& memory, CommandProcessor& cp,
                              RegisterFile& regs) {
  constexpr std::uint32_t commands = 0x01002700;
  constexpr std::uint32_t target = 0x01210800;
  constexpr std::uint32_t first_register = 0x314u;
  write_words(memory, commands,
              {make_packet_type0(first_register, 3),
               0x11112222u, 0x33334444u, 0x55556666u,
               make_packet_type3(Type3Opcode::RegToMem, 2),
               first_register | (3u << 18u), target});
  const auto before_dwords = cp.statistics().register_to_memory_dwords;
  cp.execute_buffer(commands, 7);
  assert(regs.read(first_register + 0u) == 0x11112222u);
  assert(regs.read(first_register + 1u) == 0x33334444u);
  assert(regs.read(first_register + 2u) == 0x55556666u);
  assert(memory.read32_le(xenon::memory::kPhysical64KBase + target + 0u) ==
         0x11112222u);
  assert(memory.read32_le(xenon::memory::kPhysical64KBase + target + 4u) ==
         0x33334444u);
  assert(memory.read32_le(xenon::memory::kPhysical64KBase + target + 8u) ==
         0x55556666u);
  assert(cp.statistics().register_to_memory_dwords == before_dwords + 3u);
}

void test_pm4_cond_exec(AddressSpace& memory, CommandProcessor& cp,
                        RegisterFile& regs) {
  constexpr std::uint32_t condition0 = 0x01218000;
  constexpr std::uint32_t condition1 = 0x01218004;
  constexpr std::uint32_t false_commands = 0x01002D00;
  constexpr std::uint32_t true_commands = 0x01002E00;
  constexpr std::uint32_t skipped_register = 0x338u;
  constexpr std::uint32_t continued_register = 0x339u;
  constexpr std::uint32_t taken_register = 0x33Au;

  store_le32(memory, condition0, 0u);
  store_le32(memory, condition1, 5u);
  write_words(memory, false_commands,
              {make_packet_type3(Type3Opcode::CondExec, 4),
               condition0 >> 2u, condition1 >> 2u, 10u, 2u,
               make_packet_type0(skipped_register, 1), 0xAAAAAAAAu,
               make_packet_type0(continued_register, 1), 0xBBBBBBBBu});
  const auto before_packets = cp.statistics().conditional_exec_packets;
  const auto before_skipped = cp.statistics().conditional_exec_dwords_skipped;
  cp.execute_buffer(false_commands, 9);
  assert(regs.read(skipped_register) == 0u);
  assert(regs.read(continued_register) == 0xBBBBBBBBu);
  assert(cp.statistics().conditional_exec_packets == before_packets + 1u);
  assert(cp.statistics().conditional_exec_dwords_skipped == before_skipped + 2u);

  store_le32(memory, condition0, 1u);
  store_le32(memory, condition1, 5u);
  write_words(memory, true_commands,
              {make_packet_type3(Type3Opcode::CondExec, 4),
               condition0 >> 2u, condition1 >> 2u, 10u, 2u,
               make_packet_type0(taken_register, 1), 0xCCCCCCCCu});
  const auto before_taken = cp.statistics().conditional_exec_taken;
  cp.execute_buffer(true_commands, 7);
  assert(regs.read(taken_register) == 0xCCCCCCCCu);
  assert(cp.statistics().conditional_exec_taken == before_taken + 1u);
}

void test_pm4_cond_write(AddressSpace& memory, CommandProcessor& cp,
                         RegisterFile& regs) {
  constexpr std::uint32_t commands = 0x01002800;
  constexpr std::uint32_t poll_memory = 0x01211000;
  constexpr std::uint32_t write_memory = 0x01212000;
  constexpr std::uint32_t poll_register = 0x320u;
  constexpr std::uint32_t pass_register = 0x321u;
  constexpr std::uint32_t fail_register = 0x322u;
  store_be32(memory, poll_memory, 0xABCD1234u);
  write_words(
      memory, commands,
      {make_packet_type0(poll_register, 1), 5u,
       make_packet_type3(Type3Opcode::CondWrite, 6), 0x3u, poll_register, 5u,
       0xFFFFFFFFu, pass_register, 0xCAFEBABEu,
       make_packet_type3(Type3Opcode::CondWrite, 6), 0x3u, poll_register, 6u,
       0xFFFFFFFFu, fail_register, 0xDEADBEEFu,
       make_packet_type3(Type3Opcode::CondWrite, 6), 0x113u,
       poll_memory | static_cast<std::uint32_t>(Endian::Swap8In32),
       0xABCD1234u, 0xFFFFFFFFu,
       write_memory | static_cast<std::uint32_t>(Endian::Swap8In32),
       0x55667788u});
  const auto before_packets = cp.statistics().conditional_write_packets;
  const auto before_taken = cp.statistics().conditional_writes_taken;
  cp.execute_buffer(commands, 23);
  assert(regs.read(pass_register) == 0xCAFEBABEu);
  assert(regs.read(fail_register) == 0u);
  assert(memory.read32_be(xenon::memory::kPhysical64KBase + write_memory) ==
         0x55667788u);
  assert(cp.statistics().conditional_write_packets == before_packets + 3u);
  assert(cp.statistics().conditional_writes_taken == before_taken + 2u);
}

void test_pm4_wait_reg_mem(AddressSpace& memory, CommandProcessor& cp) {
  constexpr std::uint32_t commands = 0x01002A00;
  constexpr std::uint32_t poll_memory = 0x01213000;
  store_be32(memory, poll_memory, 0u);
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x13u,
               poll_memory | static_cast<std::uint32_t>(Endian::Swap8In32),
               0x12345678u, 0xFFFFFFFFu, 0u});

  std::atomic<bool> release_writer{false};
  std::thread writer([&] {
    while (!release_writer.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    store_be32(memory, poll_memory, 0x12345678u);
  });
  const auto before_packets = cp.statistics().wait_reg_mem_packets;
  const auto before_polls = cp.statistics().wait_reg_mem_polls;
  release_writer.store(true, std::memory_order_release);
  cp.execute_buffer(commands, 6);
  writer.join();
  assert(cp.statistics().wait_reg_mem_packets == before_packets + 1u);
  assert(cp.statistics().wait_reg_mem_polls > before_polls);
}

// A wait that polls memory and one that polls a register both hold the
// frontend behind the work before them, and say which they were (the report's
// "waits on registers" splits the barrier-wait total).
void test_wait_barriers_say_what_they_poll() {
  AddressSpace memory;
  assert(memory.initialize());
  RegisterFile regs;
  xenon::gpu::ir::Stream stream;
  CommandProcessor cp(memory, regs, stream);
  std::vector<CommandProcessor::BarrierKind> kinds;
  std::vector<CommandProcessor::AwaitedValue> awaited;
  constexpr std::uint32_t poll_later = 0x01214100;
  store_be32(memory, poll_later, 0u);
  cp.set_guest_visible_barrier([&] {
    kinds.push_back(cp.last_barrier_kind());
    const auto value = cp.awaited_value();
    assert(value);
    awaited.push_back(*value);
    // Stands in for queued work that satisfies the last wait only once run.
    if (value->memory && value->address == poll_later) store_be32(memory, poll_later, 9u);
  });
  constexpr std::uint32_t commands = 0x01002C00;
  constexpr std::uint32_t poll_memory = 0x01214000;
  store_be32(memory, poll_memory, 0x12345678u);
  assert(regs.write(0x330, 7u));
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x13u,
               poll_memory | static_cast<std::uint32_t>(Endian::Swap8In32),
               0x12345678u, 0xFFFFFFFFu, 0u,
               make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x03u, 0x330u, 7u, 0xFFFFFFFFu, 0u,
               make_packet_type3(Type3Opcode::WaitRegEq, 4), 0x330u, 7u, 0xFFFFFFFFu, 0u});
  cp.execute_buffer(commands, 17);
  assert((kinds == std::vector<CommandProcessor::BarrierKind>{
                       CommandProcessor::BarrierKind::Wait, CommandProcessor::BarrierKind::WaitRegister,
                       CommandProcessor::BarrierKind::WaitRegister}));
  // Each barrier can ask what is awaited and whether it already holds.
  assert(awaited.size() == 3u);
  assert(awaited[0].memory && awaited[0].address == poll_memory && awaited[0].satisfied);
  assert(!awaited[1].memory && awaited[1].address == 0x330u && awaited[1].satisfied);
  assert(!awaited[2].memory && awaited[2].satisfied);
  assert(!cp.awaited_value() && "nothing is awaited outside a wait's barrier");
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x13u,
               poll_later | static_cast<std::uint32_t>(Endian::Swap8In32), 9u, 0xFFFFFFFFu, 0u});
  cp.execute_buffer(commands, 6);
  assert(awaited.size() == 4u && !awaited[3].satisfied);
}

// With a backend thread, the report says how many waits already held before
// their barrier drained it - never counting one whose awaited word a pending
// deferred write is about to change.
void test_waits_already_met_are_counted() {
  AddressSpace memory;
  assert(memory.initialize());
  xenon::gpu::GraphicsSystem graphics(memory);
  struct SlowDrawBackend final : xenon::gpu::Backend {
    void begin_submission(AddressSpace&, xenon::gpu::Edram&) override {}
    void consume(const xenon::gpu::ir::Command& command) override {
      if (std::holds_alternative<xenon::gpu::ir::DrawPacket>(command))
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    void end_submission() override {}
    bool make_guest_memory_cpu_visible(std::uint32_t, std::uint32_t) override { return true; }
    bool make_edram_canonical() override { return true; }
    bool invalidate_edram_native_state() override { return true; }
    xenon::gpu::PresentStatus present(const xenon::gpu::PresentationFrame&) override {
      return xenon::gpu::PresentStatus::NotConfigured;
    }
    bool resize_presentation(std::uint32_t, std::uint32_t) override { return false; }
    bool presentation_ready() const noexcept override { return false; }
  } backend;
  constexpr std::uint32_t ring = 0x01011000;
  constexpr std::uint32_t idle_word = 0x01220000;
  constexpr std::uint32_t fence_word = 0x01220100;
  store_be32(memory, idle_word, 7u);
  store_be32(memory, fence_word, 1u);
  graphics.start_backend_thread();
  const auto initiator =
      make_draw_initiator(PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);
  const auto swapped = static_cast<std::uint32_t>(Endian::Swap8In32);
  std::vector<std::uint32_t> words;
  const auto draws = [&] {
    for (int i = 0; i < 16; ++i)
      words.insert(words.end(), {make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator});
  };
  // A word nothing writes, already as awaited: its drain was not needed.
  draws();
  words.insert(words.end(), {make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x13u,
                             idle_word | swapped, 7u, 0xFFFFFFFFu, 0u});
  // A word a deferred write is still on its way to: not counted, even though
  // it reads as awaited now.
  draws();
  words.insert(words.end(), {make_packet_type3(Type3Opcode::MemWrite, 2), fence_word | swapped, 1u,
                             make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x13u,
                             fence_word | swapped, 1u, 0xFFFFFFFFu, 0u});
  for (std::uint32_t i = 0; i < words.size(); ++i) store_be32(memory, ring + i * 4u, words[i]);
  const auto waits = xenon::gpu::perf::peek(xenon::gpu::perf::Counter::BarrierWaits);
  const auto met = xenon::gpu::perf::peek(xenon::gpu::perf::Counter::BarrierWaitsMet);
  const auto count = static_cast<std::uint32_t>(words.size());
  assert(graphics.submit_ring(backend, ring, 256, 0, count) == count);
  graphics.stop_backend_thread();
  assert(xenon::gpu::perf::peek(xenon::gpu::perf::Counter::BarrierWaits) - waits == 2u);
  assert(xenon::gpu::perf::peek(xenon::gpu::perf::Counter::BarrierWaitsMet) - met == 1u);
  assert(xenon::gpu::perf::peek(xenon::gpu::perf::Counter::BarrierWaitMetNs) > 0u);
}

void test_pm4_compact_register_waits(AddressSpace& memory,
                                     CommandProcessor& cp,
                                     RegisterFile& regs) {
  constexpr std::uint32_t commands = 0x01002B00;
  constexpr std::uint32_t poll_register = 0x330u;
  write_words(
      memory, commands,
      {make_packet_type0(poll_register, 1), 0x00001234u,
       make_packet_type3(Type3Opcode::WaitRegEq, 4), poll_register, 0x1234u,
       0x0000FFFFu, 0u,
       make_packet_type3(Type3Opcode::WaitRegGte, 4), poll_register, 0x1200u,
       0x0000FFFFu, 0u});
  const auto before_packets = cp.statistics().wait_register_packets;
  const auto before_polls = cp.statistics().wait_register_polls;
  cp.execute_buffer(commands, 12);
  assert(regs.read(poll_register) == 0x00001234u);
  assert(cp.statistics().wait_register_packets == before_packets + 2u);
  assert(cp.statistics().wait_register_polls == before_polls + 2u);
}

void test_load_alu_constant(AddressSpace& memory, CommandProcessor& cp,
                            RegisterFile& regs) {
  constexpr std::uint32_t constants = 0x01214000;
  constexpr std::uint32_t commands = 0x01002C00;
  write_words(memory, constants, {0x10203040u, 0x50607080u});
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::LoadAluConstant, 3), constants,
               (1u << 16) | 0x10u, 2u});
  const auto before = cp.statistics().memory_constant_load_packets;
  cp.execute_buffer(commands, 4);
  assert(regs.read(0x4810u) == 0x10203040u);
  assert(regs.read(0x4811u) == 0x50607080u);
  assert(cp.statistics().memory_constant_load_packets == before + 1u);
}

void test_event_write_and_fences(AddressSpace& memory, CommandProcessor& cp,
                                 RegisterFile& regs) {
  constexpr std::uint32_t commands = 0x01002D00;
  constexpr std::uint32_t literal_target = 0x01215000;
  constexpr std::uint32_t counter_target = 0x01215010;
  write_words(
      memory, commands,
      {make_packet_type3(Type3Opcode::EventWrite, 1), 0x0000002Au,
       make_packet_type3(Type3Opcode::EventWriteShaderDone, 3), 0x00000006u,
       literal_target | static_cast<std::uint32_t>(Endian::Swap8In32),
       0x11223344u,
       make_packet_type3(Type3Opcode::EventWriteShaderDone, 3), 0x80000005u,
       counter_target | static_cast<std::uint32_t>(Endian::Swap8In32),
       0xDEADBEEFu});

  // The counter EVENT_WRITE_SHD writes advances on vblanks as well as swaps
  // (xenia's and rexglue's counter_, bumped by MarkVblank and the swap).
  cp.notify_present();
  cp.notify_vblank();
  cp.notify_vblank();
  cp.notify_present();
  cp.notify_vblank();
  const auto before_events = cp.statistics().event_packets;
  const auto before_writes = cp.statistics().event_memory_writes;
  const auto before_counter = cp.statistics().event_counter_writes;
  cp.execute_buffer(commands, 10);

  assert(regs.read(0x21F9u) == 5u);
  assert(memory.read32_be(xenon::memory::kPhysical64KBase + literal_target) ==
         0x11223344u);
  assert(memory.read32_be(xenon::memory::kPhysical64KBase + counter_target) ==
         5u);
  assert(cp.swap_counter() == 5u);
  assert(cp.statistics().event_packets == before_events + 3u);
  assert(cp.statistics().event_memory_writes == before_writes + 2u);
  assert(cp.statistics().event_counter_writes == before_counter + 1u);
}

void test_event_extent(AddressSpace& memory, CommandProcessor& cp,
                       RegisterFile& regs) {
  constexpr std::uint32_t commands = 0x01002E00;
  constexpr std::uint32_t target = 0x01215100;
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::EventWriteExtent, 2), 0x09u,
               target | static_cast<std::uint32_t>(Endian::Swap8In16)});
  const auto before = cp.statistics().extent_event_writes;
  cp.execute_buffer(commands, 3);
  assert(regs.read(0x21F9u) == 9u);
  assert(load_physical_be16(memory, target + 0u) == 0u);
  assert(load_physical_be16(memory, target + 2u) == 1024u);
  assert(load_physical_be16(memory, target + 4u) == 0u);
  assert(load_physical_be16(memory, target + 6u) == 1024u);
  assert(load_physical_be16(memory, target + 8u) == 0u);
  assert(load_physical_be16(memory, target + 10u) == 1u);
  assert(cp.statistics().extent_event_writes == before + 1u);

  // Regression (AC6 ran its cutscene at about one frame a second): a write
  // that leaves the extents as they are is unobservable, so it is no barrier;
  // each was executing the draws before it, one at a time. A location the
  // title changed in between is written again behind a barrier.
  int barriers = 0;
  cp.set_guest_visible_barrier([&] { ++barriers; });
  const auto unchanged_before = cp.statistics().unchanged_event_writes;
  cp.execute_buffer(commands, 3);
  assert(barriers == 0);
  assert(cp.statistics().unchanged_event_writes == unchanged_before + 1u);
  assert(cp.statistics().extent_event_writes == before + 2u);
  assert(load_physical_be16(memory, target + 2u) == 1024u);
  const std::array<std::byte, 2> changed{std::byte{0x12}, std::byte{0x34}};
  const bool title_wrote = memory.write_physical(target, changed);
  assert(title_wrote);
  cp.execute_buffer(commands, 3);
  assert(barriers == 1);
  assert(load_physical_be16(memory, target + 0u) == 0u);
  assert(cp.statistics().unchanged_event_writes == unchanged_before + 1u);
  cp.set_guest_visible_barrier({});
}

void test_visibility_queries(AddressSpace& memory, CommandProcessor& cp,
                             RegisterFile& regs) {
  constexpr std::uint32_t commands = 0x01002F00;
  constexpr std::uint32_t initiator = make_draw_initiator(
      PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::VizQuery, 1), 3u,
               make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator,
               make_packet_type3(Type3Opcode::VizQuery, 1), 0x103u,
               make_packet_type3(Type3Opcode::VizQuery, 1), 4u,
               make_packet_type3(Type3Opcode::VizQuery, 1), 0x104u});
  const auto begin_before = cp.statistics().viz_query_begins;
  const auto end_before = cp.statistics().viz_query_ends;
  const auto visible_before = cp.statistics().viz_query_visible_results;
  cp.execute_buffer(commands, 10);
  assert((regs.read(0x0C44u) & (1u << 3u)) != 0u);
  assert((regs.read(0x0C44u) & (1u << 4u)) == 0u);
  assert(regs.read(0x21F9u) == 8u);
  assert(cp.statistics().viz_query_begins == begin_before + 2u);
  assert(cp.statistics().viz_query_ends == end_before + 2u);
  assert(cp.statistics().viz_query_visible_results == visible_before + 1u);
}

void test_interrupt_dispatch(AddressSpace& memory, CommandProcessor& cp) {
  constexpr std::uint32_t commands = 0x01002F80;
  std::vector<std::uint32_t> dispatched;
  cp.set_interrupt_callback(
      [&](std::uint32_t cpu) { dispatched.push_back(cpu); });
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::Interrupt, 1),
               (1u << 1u) | (1u << 4u)});
  const auto packets_before = cp.statistics().interrupt_packets;
  const auto dispatch_before = cp.statistics().interrupt_dispatches;
  cp.execute_buffer(commands, 2);
  assert((dispatched == std::vector<std::uint32_t>{1u, 4u}));
  assert(cp.statistics().interrupt_packets == packets_before + 1u);
  assert(cp.statistics().interrupt_dispatches == dispatch_before + 2u);
  cp.set_interrupt_callback({});
}

// Sync points mark where the command processor hands off with the CPU: a
// satisfied wait, and an interrupt before its handler runs (code the handler
// wakes may rewrite what the following commands read). A host-coherency
// request is not one: its CPU writes predate the ring work that carries it.
void test_sync_points_mark_cpu_handoffs(AddressSpace& memory, CommandProcessor& cp) {
  constexpr std::uint32_t commands = 0x01002E00;
  constexpr std::uint32_t flag = 0x01212000;
  constexpr std::uint32_t kCoherStatusHost = 0x0A31u;
  store_be32(memory, flag, 7u);
  std::vector<std::string> events;
  cp.set_sync_point_callback([&] { events.push_back("sync"); });
  cp.set_interrupt_callback([&](std::uint32_t) { events.push_back("interrupt"); });
  // Guest-visible barriers (which wait for queued resolve readbacks) come
  // before what the guest can observe: a memory poll and an interrupt. The
  // COHER_STATUS_HOST poll observes nothing the GPU wrote, so it is no
  // barrier; AC6 polls it after every resolve, and treating it as one waited
  // for each resolve's readback.
  cp.set_guest_visible_barrier([&] { events.push_back("barrier"); });
  const auto swap = static_cast<std::uint32_t>(Endian::Swap8In32);
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x13u, flag | swap, 7u,
               0xFFFFFFFFu, 0u,
               make_packet_type0(kCoherStatusHost, 1), 0u,
               make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x03u, kCoherStatusHost, 0u,
               0x80000000u, 0u,
               make_packet_type3(Type3Opcode::Interrupt, 1), 1u << 2u});
  const auto before = cp.statistics().sync_points;
  cp.execute_buffer(commands, 6 + 2 + 6 + 2);
  assert((events ==
          std::vector<std::string>{"barrier", "sync", "barrier", "sync", "interrupt"}));
  assert(cp.statistics().sync_points == before + 2u);
  cp.set_guest_visible_barrier({});
  cp.set_sync_point_callback({});
  cp.set_interrupt_callback({});
}

void test_mem_write(AddressSpace& memory, CommandProcessor& cp) {
  constexpr std::uint32_t commands = 0x01003000;
  constexpr std::uint32_t target = 0x01200000;
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::MemWrite, 3),
               target | static_cast<std::uint32_t>(Endian::Swap8In32),
               0x11223344, 0xA1B2C3D4});
  const auto before_write = memory.coherency().current_epoch();
  cp.execute_buffer(commands, 4);
  const auto after_write = memory.coherency().current_epoch();
  // A multi-dword MEM_WRITE is one physical range transaction, not one
  // reservation/coherency publication per dword.
  assert(after_write == before_write + 1u);
  // k8in32 produces CPU-big-endian bytes for normal CPU-visible dwords.
  assert(memory.read32_be(xenon::memory::kPhysical64KBase + target) == 0x11223344);
  assert(memory.read32_be(xenon::memory::kPhysical64KBase + target + 4) == 0xA1B2C3D4);
}

void test_indirect_buffer(AddressSpace& memory, CommandProcessor& cp,
                          RegisterFile& regs) {
  constexpr std::uint32_t primary = 0x01004000;
  constexpr std::uint32_t indirect = 0x01005000;
  write_words(memory, indirect,
              {make_packet_type0(0x321, 1), 0x55667788});
  write_words(memory, primary,
              {make_packet_type3(Type3Opcode::IndirectBuffer, 2), indirect, 2});
  cp.execute_buffer(primary, 3);
  assert(regs.read(0x321) == 0x55667788);
  assert(cp.statistics().indirect_buffers >= 1);
  assert(cp.max_indirect_depth() == 1);
}

void test_ring_wrap(AddressSpace& memory, CommandProcessor& cp,
                    RegisterFile& regs) {
  constexpr std::uint32_t ring = 0x01006000;
  constexpr std::uint32_t capacity = 8;
  // Unread range is slots [6,7,0,1].
  store_be32(memory, ring + 6 * 4, make_packet_type1(0x330, 0x331));
  store_be32(memory, ring + 7 * 4, 0x11110000);
  store_be32(memory, ring + 0 * 4, 0x22220000);
  store_be32(memory, ring + 1 * 4, make_packet_type2());
  const auto new_read = cp.execute_ring(ring, capacity, 6, 2);
  assert(new_read == 2);
  assert(regs.read(0x330) == 0x11110000);
  assert(regs.read(0x331) == 0x22220000);
}

// A packet's payload is fetched with one memory copy per contiguous run of the
// ring: it must read the same dwords as one fetch per dword did, across the
// wrap point, and the IR record must hold exactly the payload that was decoded
// (it is moved into the stream, not copied).
void test_payload_fetch_across_ring_wrap_and_ir_payload() {
  AddressSpace memory;
  assert(memory.initialize());
  RegisterFile regs;
  xenon::gpu::ir::Stream stream;
  CommandProcessor cp(memory, regs, stream);
  constexpr std::uint32_t ring = 0x01008000;
  constexpr std::uint32_t capacity = 8;
  // SET_CONSTANT with 5 payload dwords (selector + 4 values) starting at slot
  // 5: header 5, selector 6, values 7, 0, 1, 2 -> the payload wraps after slot 7.
  const std::uint32_t selector = 0x0010u;  // ALU constants, register 0x4010
  const std::array<std::uint32_t, 4> values{0xA0000001u, 0xB0000002u, 0xC0000003u, 0xD0000004u};
  store_be32(memory, ring + 5 * 4, make_packet_type3(Type3Opcode::SetConstant, 5));
  store_be32(memory, ring + 6 * 4, selector);
  store_be32(memory, ring + 7 * 4, values[0]);
  store_be32(memory, ring + 0 * 4, values[1]);
  store_be32(memory, ring + 1 * 4, values[2]);
  store_be32(memory, ring + 2 * 4, values[3]);
  assert(cp.execute_ring(ring, capacity, 5, 3) == 3);
  for (std::uint32_t i = 0; i < 4; ++i) assert(regs.read(0x4010u + i) == values[i]);
  // The packet is one register run holding the four values in order: no
  // separate payload record.
  const auto& commands = stream.commands();
  assert(commands.size() == 1u);
  const auto* run = std::get_if<xenon::gpu::ir::RegisterWriteRun>(&commands.back());
  assert(run && run->opcode == Type3Opcode::SetConstant);
  assert(run->index == 0x4010u && run->count == 4u);
  for (std::uint32_t i = 0; i < 4; ++i) {
    assert(run->values[i] == values[i]);
    assert(run->write(i).index == 0x4010u + i && run->write(i).value == values[i]);
  }
}

// Constant packets are recorded as register runs of at most kCapacity dwords.
// A long packet splits into consecutive runs; replaying the runs into a state
// tracker gives exactly the state (and write generations) that replaying the
// same writes one by one does; SET_CONSTANT2 and SET_SHADER_CONSTANTS keep
// their opcode; a predicated-off packet records nothing.
void test_constant_packets_record_register_runs() {
  namespace gir = xenon::gpu::ir;
  AddressSpace memory;
  assert(memory.initialize());
  RegisterFile regs;
  gir::Stream stream;
  CommandProcessor cp(memory, regs, stream);
  constexpr std::uint32_t ring = 0x01009000;
  constexpr std::uint32_t capacity = 128;
  constexpr std::uint32_t value_count = 2u * gir::RegisterWriteRun::kCapacity + 5u;
  std::vector<std::uint32_t> words{make_packet_type3(Type3Opcode::SetConstant2, value_count + 1u),
                                   0x2000u};
  for (std::uint32_t i = 0; i < value_count; ++i) words.push_back(0xC0DE0000u + i);
  words.push_back(make_packet_type3(Type3Opcode::SetShaderConstants, 3));
  words.push_back(0x4908u);
  words.push_back(0x11111111u);
  words.push_back(0x22222222u);
  for (std::uint32_t i = 0; i < words.size(); ++i) store_be32(memory, ring + i * 4u, words[i]);
  const auto count = static_cast<std::uint32_t>(words.size());
  assert(cp.execute_ring(ring, capacity, 0, count) == count);

  std::vector<std::uint32_t> expected_indices;
  std::vector<std::uint32_t> expected_values;
  const auto& commands = stream.commands();
  assert(commands.size() == 4u);  // 16 + 16 + 5, then the 2-dword packet
  std::uint32_t next = 0x2000u;
  for (std::size_t c = 0; c < commands.size(); ++c) {
    const auto* run = std::get_if<gir::RegisterWriteRun>(&commands[c]);
    assert(run && run->count > 0u && run->count <= gir::RegisterWriteRun::kCapacity);
    assert(run->opcode == (c < 3 ? Type3Opcode::SetConstant2 : Type3Opcode::SetShaderConstants));
    assert(run->index == next);
    if (c < 2) assert(run->count == gir::RegisterWriteRun::kCapacity);
    next += run->count;
    if (c == 2) next = 0x4908u;
    for (std::uint32_t i = 0; i < run->count; ++i) {
      expected_indices.push_back(run->write(i).index);
      expected_values.push_back(run->write(i).value);
      assert(regs.read(run->write(i).index) == run->write(i).value);
    }
  }
  assert(expected_indices.size() == value_count + 2u);
  assert(expected_values.front() == 0xC0DE0000u && expected_values.back() == 0x22222222u);

  xenon::gpu::ResourceStateTracker by_run;
  xenon::gpu::ResourceStateTracker by_write;
  for (const auto& command : commands) by_run.apply(std::get<gir::RegisterWriteRun>(command));
  for (std::size_t i = 0; i < expected_indices.size(); ++i)
    by_write.apply(gir::RegisterWrite{expected_indices[i], expected_values[i]});
  assert(by_run.generation() == by_write.generation() && by_run.generation() == expected_indices.size());

  // A predicated-off constant packet leaves no record and no state.
  stream.clear();
  const auto skipped_before = cp.statistics().predicated_packets_skipped;
  store_be32(memory, ring, make_packet_type3(Type3Opcode::SetBinMask, 2));
  store_be32(memory, ring + 4, 1u);
  store_be32(memory, ring + 8, 0u);
  store_be32(memory, ring + 12, make_packet_type3(Type3Opcode::SetBinSelect, 2));
  store_be32(memory, ring + 16, 0u);
  store_be32(memory, ring + 20, 0u);
  store_be32(memory, ring + 24, make_packet_type3(Type3Opcode::SetConstant2, 2, true));
  store_be32(memory, ring + 28, 0x2F20u);
  store_be32(memory, ring + 32, 0xFEEDF00Du);
  assert(cp.execute_ring(ring, capacity, 0, 9) == 9u);
  assert(cp.statistics().predicated_packets_skipped == skipped_before + 1u);
  assert(regs.read(0x2F20u) == 0u);
  for (const auto& command : stream.commands())
    assert(!std::holds_alternative<gir::RegisterWriteRun>(command));
}

// A constant packet running off the register file records the writes made
// before the failing one, as per-dword writes did, then throws.
void test_constant_packet_out_of_range_keeps_prefix() {
  namespace gir = xenon::gpu::ir;
  AddressSpace memory;
  assert(memory.initialize());
  RegisterFile regs;
  gir::Stream stream;
  CommandProcessor cp(memory, regs, stream);
  constexpr std::uint32_t ring = 0x0100A800;
  const std::uint32_t last = static_cast<std::uint32_t>(RegisterFile::kRegisterCount) - 2u;
  std::vector<std::uint32_t> words{make_packet_type3(Type3Opcode::SetConstant2, 5), last,
                                   1u, 2u, 3u, 4u};
  for (std::uint32_t i = 0; i < words.size(); ++i) store_be32(memory, ring + i * 4u, words[i]);
  bool threw = false;
  try {
    cp.execute_buffer(ring, static_cast<std::uint32_t>(words.size()));
  } catch (const std::out_of_range&) {
    threw = true;
  }
  assert(threw);
  assert(regs.read(last) == 1u && regs.read(last + 1u) == 2u);
  assert(stream.size() == 1u);
  const auto& run = std::get<gir::RegisterWriteRun>(stream.commands().front());
  assert(run.index == last && run.count == 2u && run.values[0] == 1u && run.values[1] == 2u);
}

// Static microbenchmark (not an assertion): frontend decode of a stream of
// SET_CONSTANT packets, as a title's draws are made of. Prints ns per packet.
void bench_frontend_set_constant_decode() {
  AddressSpace memory;
  assert(memory.initialize());
  RegisterFile regs;
  xenon::gpu::ir::Stream stream;
  CommandProcessor cp(memory, regs, stream);
  constexpr std::uint32_t ring = 0x01010000;
  constexpr std::uint32_t packets = 2048, per_packet = 18;  // header + selector + 16 dwords
  constexpr std::uint32_t used = packets * per_packet, capacity = used + 64;
  for (std::uint32_t p = 0; p < packets; ++p) {
    const auto at = ring + p * per_packet * 4u;
    store_be32(memory, at, make_packet_type3(Type3Opcode::SetConstant, per_packet - 1));
    store_be32(memory, at + 4, 0x0000u + (p & 0x3Fu) * 16u);
    for (std::uint32_t i = 0; i < 16; ++i) store_be32(memory, at + 8 + i * 4u, p * 16u + i);
  }
  using Clock = std::chrono::steady_clock;
  double best = 1e30;
  for (int round = 0; round < 12; ++round) {
    stream.clear();
    const auto start = Clock::now();
    assert(cp.execute_ring(ring, capacity, 0, used) == used);
    const auto ns = std::chrono::duration<double, std::nano>(Clock::now() - start).count();
    best = (std::min)(best, ns / packets);
  }
  std::cout << "bench: frontend SET_CONSTANT decode (16 dwords) " << best << " ns/packet (best of 12)\n";
}

// The command processor reports a drain whose draws read, by address, guest
// memory commands were fetched from - the ring (all of it: the guest refills
// whatever the read pointer passed) or an indirect buffer: the pump then holds
// that drain's read pointer behind its work, since the draws read the data
// only when they execute (Direct3D's DrawPrimitiveUP / BeginVertices data).
void test_drains_reading_command_memory(AddressSpace& memory, CommandProcessor& cp) {
  constexpr std::uint32_t ring = 0x01030000;
  constexpr std::uint32_t capacity = 512;
  constexpr std::uint32_t indirect = 0x01040000;
  constexpr std::uint32_t heap = 0x01050000;
  const auto auto_draw = make_draw_initiator(PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);
  const auto dma_draw = make_draw_initiator(PrimitiveType::TriangleList, DrawSource::Dma, 3);
  std::uint32_t at = 0;
  const auto drain = [&](const std::vector<std::uint32_t>& words) {
    for (std::uint32_t i = 0; i < words.size(); ++i)
      store_be32(memory, ring + (at + i) * 4u, words[i]);
    const auto end = at + static_cast<std::uint32_t>(words.size());
    assert(cp.execute_ring(ring, capacity, at, end) == end);
    at = end;
    return cp.drain_reads_command_memory();
  };
  const auto dma = [&](std::uint32_t indices) {
    return std::vector<std::uint32_t>{make_packet_type3(Type3Opcode::DrawIndx, 4), 0u, dma_draw,
                                      indices, 3u};
  };
  const auto with = [](std::vector<std::uint32_t> a, const std::vector<std::uint32_t>& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
  };
  const std::vector<std::uint32_t> plain{make_packet_type3(Type3Opcode::DrawIndx2, 1), auto_draw};

  // An auto-indexed draw reads nothing by address.
  assert(!drain(plain));
  // Indices in the heap: no; in the ring's free space, past this drain: yes.
  assert(!drain(dma(heap)));
  assert(drain(with(plain, dma(ring + 400u * 4u))));
  // Each drain is judged afresh.
  assert(!drain(plain));

  // An indirect buffer is command memory from then on.
  write_words(memory, indirect, {make_packet_type3(Type3Opcode::DrawIndx2, 1), auto_draw});
  assert(!drain({make_packet_type3(Type3Opcode::IndirectBuffer, 2), indirect, 2u}));
  assert(drain(dma(indirect + 4u)));
  assert(!drain(dma(indirect + 8u)));  // just past it

  // A resolve (RB_MODECONTROL copy) reads its rectangle from fetch constant
  // 0, whatever the shaders fetch: in the ring, flagged; in the heap, not.
  const auto fetch0 = [](std::uint32_t address) {
    return std::vector<std::uint32_t>{make_packet_type0(0x4800, 2), address | 3u, 6u << 2};
  };
  const std::vector<std::uint32_t> copy_mode{make_packet_type0(0x2208, 1), 6u};
  const std::vector<std::uint32_t> color_mode{make_packet_type0(0x2208, 1), 4u};
  assert(drain(with(with(copy_mode, fetch0(ring + 450u * 4u)), plain)));
  assert(!drain(with(with(copy_mode, fetch0(heap)), plain)));
  // Not a resolve, and no shader fetches it: not read.
  assert(!drain(with(with(color_mode, fetch0(ring + 450u * 4u)), plain)));

  // Bounded: many scattered indirect buffers merge into at most
  // kCommandMemoryRanges ranges, every one of them still covered.
  constexpr std::uint32_t kBuffers = 100;
  constexpr std::uint32_t scattered = 0x01100000;
  std::vector<std::uint32_t> calls;
  for (std::uint32_t i = 0; i < kBuffers; ++i) {
    store_be32(memory, scattered + i * 0x1000u, make_packet_type2());
    calls.insert(calls.end(),
                 {make_packet_type3(Type3Opcode::IndirectBuffer, 2), scattered + i * 0x1000u, 1u});
  }
  const std::uint32_t calls_at = 0x01200000;
  for (std::uint32_t i = 0; i < calls.size(); ++i) store_be32(memory, calls_at + i * 4u, calls[i]);
  cp.execute_buffer(calls_at, static_cast<std::uint32_t>(calls.size()));
  const auto& ranges = cp.command_memory();
  assert(ranges.size() <= CommandProcessor::kCommandMemoryRanges);
  for (std::size_t i = 1; i < ranges.size(); ++i)
    assert(ranges[i - 1].second < ranges[i].first && "sorted, disjoint, not touching");
  for (std::uint32_t i = 0; i < kBuffers; ++i) {
    const std::uint64_t address = scattered + i * 0x1000u;
    assert(std::any_of(ranges.begin(), ranges.end(), [&](const auto& range) {
      return range.first <= address && address + 4u <= range.second;
    }));
  }
}

// Executes graphics IR and records, for each draw, the guest-visible state at
// the moment the draw executes.
class OrderRecordingBackend final : public xenon::gpu::Backend {
 public:
  OrderRecordingBackend(AddressSpace& memory, std::uint32_t fence) : memory_(memory), fence_(fence) {}
  void begin_submission(AddressSpace&, xenon::gpu::Edram&) override {}
  void consume(const xenon::gpu::ir::Command& command) override {
    if (!std::holds_alternative<xenon::gpu::ir::DrawPacket>(command)) return;
    ++draws_executed;
    fence_when_drawn.push_back(load_physical_be32(memory_, fence_));
  }
  void end_submission() override {}
  bool make_guest_memory_cpu_visible(std::uint32_t, std::uint32_t) override { return true; }
  bool make_edram_canonical() override { return true; }
  bool invalidate_edram_native_state() override { return true; }
  xenon::gpu::PresentStatus present(const xenon::gpu::PresentationFrame&) override {
    return xenon::gpu::PresentStatus::NotConfigured;
  }
  bool resize_presentation(std::uint32_t, std::uint32_t) override { return false; }
  bool presentation_ready() const noexcept override { return false; }

  int draws_executed = 0;
  std::vector<std::uint32_t> fence_when_drawn;

 private:
  AddressSpace& memory_;
  std::uint32_t fence_;
};

// Regression: the command processor wrote fences and dispatched interrupts as
// it decoded the ring, and the draws before them executed only afterwards, so
// a guest could see a fence pass (and reuse what the draw read, or read a
// resolve's destination) before the draw had run. With a backend bound, the
// work before each guest-visible effect executes first.
void test_ring_effects_follow_the_work_before_them(bool backend_thread) {
  AddressSpace memory;
  assert(memory.initialize());
  xenon::gpu::GraphicsSystem graphics(memory);
  if (backend_thread) graphics.start_backend_thread();
  constexpr std::uint32_t ring = 0x01009000;
  constexpr std::uint32_t fence = 0x01219000;
  constexpr std::uint32_t mem_write_target = 0x01219010;
  store_be32(memory, fence, 0u);
  store_be32(memory, mem_write_target, 0u);
  OrderRecordingBackend backend(memory, fence);
  std::vector<int> draws_at_interrupt;
  graphics.set_interrupt_callback([&](std::uint32_t) {
    draws_at_interrupt.push_back(backend.draws_executed);
  });
  constexpr std::uint32_t initiator =
      make_draw_initiator(PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);
  const auto swap = static_cast<std::uint32_t>(Endian::Swap8In32);
  write_words(memory, ring,
              {make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator,
               make_packet_type3(Type3Opcode::EventWriteShaderDone, 3), 0x00000006u, fence | swap,
               1u,
               make_packet_type3(Type3Opcode::Interrupt, 1), 1u << 2u,
               make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator,
               make_packet_type3(Type3Opcode::MemWrite, 2), mem_write_target | swap, 0x77u,
               make_packet_type3(Type3Opcode::EventWriteShaderDone, 3), 0x00000006u, fence | swap,
               2u,
               make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator});
  constexpr std::uint32_t words = 2 + 4 + 2 + 2 + 3 + 4 + 2;
  const auto next = graphics.submit_ring(backend, ring, 64, 0, words);
  assert(next == words);
  // The last draw has no effect after it to wait for; let it finish.
  graphics.stop_backend_thread();
  // Each draw ran before the fence that follows it was written.
  assert(backend.draws_executed == 3);
  assert((backend.fence_when_drawn == std::vector<std::uint32_t>{0u, 1u, 2u}));
  // The interrupt after the first fence saw the first draw executed.
  assert((draws_at_interrupt == std::vector<int>{1}));
  assert(load_physical_be32(memory, fence) == 2u);
  assert(load_physical_be32(memory, mem_write_target) == 0x77u);
  // Nothing is left pending: the read index returned is safe to write back.
  assert(graphics.stream().commands().empty());
}

// Regression (Ace Combat 6 intro movie presented repeated and stale frames):
// the front-buffer flip took effect when VdSwap was called, ahead of the
// frame's queued draws and resolve. A swap record in the stream flips only when
// the command processor reaches it, after the work before it has executed, and
// advances the swap counter EVENT_WRITE_SHD reports; any other NOP stays a NOP.
void test_front_buffer_swap_follows_the_work_before_it(bool backend_thread) {
  AddressSpace memory;
  assert(memory.initialize());
  xenon::gpu::GraphicsSystem graphics(memory);
  if (backend_thread) graphics.start_backend_thread();
  constexpr std::uint32_t ring = 0x0100A000;
  constexpr std::uint32_t fence = 0x0121A000;
  store_be32(memory, fence, 0u);
  OrderRecordingBackend backend(memory, fence);
  std::vector<int> draws_at_swap;
  std::vector<xenon::gpu::FrontBufferSwap> swaps;
  graphics.set_swap_callback([&](const xenon::gpu::FrontBufferSwap& swap) {
    draws_at_swap.push_back(backend.draws_executed);
    swaps.push_back(swap);
  });
  xenon::gpu::FrontBufferSwap flip{};
  flip.base_address = 0x1F000000u;
  flip.width = 1280u;
  flip.height = 720u;
  flip.pitch = 1280u * 4u;
  flip.format = 6u;
  flip.has_fetch_constant = true;
  flip.fetch_constant = {0x8A000002u, 0x1F000086u, 0x059E04FFu, 0u, 0u, 0x200u};
  constexpr std::uint32_t initiator =
      make_draw_initiator(PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);
  std::vector<std::uint32_t> words{make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator};
  for (const auto word : xenon::gpu::encode_front_buffer_swap(flip)) words.push_back(word);
  words.insert(words.end(), {make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator,
                             make_packet_type3(Type3Opcode::Nop, 2), 0x44424721u, 0u});
  for (std::uint32_t i = 0; i < words.size(); ++i) store_be32(memory, ring + i * 4u, words[i]);
  const auto counter_before = graphics.command_processor().swap_counter();
  const auto words_count = static_cast<std::uint32_t>(words.size());
  assert(graphics.submit_ring(backend, ring, 64, 0, words_count) == words_count);
  graphics.stop_backend_thread();
  assert((draws_at_swap == std::vector<int>{1}));
  assert(swaps.size() == 1u && swaps[0] == flip);
  assert(graphics.command_processor().swap_counter() == counter_before + 1u);
  assert(graphics.command_processor().statistics().front_buffer_swaps == 1u);
  assert(backend.draws_executed == 2);
  graphics.set_swap_callback({});
}

// Live frame capture (deterministic replay of a running title's frames):
// armed, the recording starts with the next drain - the registers, shaders
// and canonical EDRAM as they stand then - takes every command played across
// drains, and ends with the drain that decodes the requested swap. The file
// it writes loads and replays the same work.
void test_live_frame_capture_records_whole_frames(bool backend_thread) {
  AddressSpace memory;
  assert(memory.initialize());
  xenon::gpu::GraphicsSystem graphics(memory);
  if (backend_thread) graphics.start_backend_thread();
  constexpr std::uint32_t ring = 0x0100B000;
  constexpr std::uint32_t fence = 0x0121B000;
  store_be32(memory, fence, 0u);
  OrderRecordingBackend backend(memory, fence);
  constexpr std::uint32_t initiator =
      make_draw_initiator(PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);
  const std::vector<std::uint32_t> draw{make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator};
  std::uint32_t at = 0;
  const auto drain = [&](std::vector<std::uint32_t> words) {
    for (std::uint32_t i = 0; i < words.size(); ++i) store_be32(memory, ring + (at + i) * 4u, words[i]);
    const auto end = at + static_cast<std::uint32_t>(words.size());
    assert(graphics.submit_ring(backend, ring, 1024, at, end) == end);
    at = end;
  };
  const auto with = [](std::vector<std::uint32_t> a, const std::vector<std::uint32_t>& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
  };

  // State from before the recording: a register and EDRAM contents.
  drain(with({make_packet_type0(0x321, 1), 0x1234u}, draw));
  std::array<std::byte, 64> pattern{};
  for (std::size_t i = 0; i < pattern.size(); ++i) pattern[i] = static_cast<std::byte>(i * 7u + 1u);
  graphics.edram().write(4096u, pattern);

  const auto path = std::filesystem::temp_directory_path() /
                    (std::string("xenon_live_capture_test_") + (backend_thread ? "1" : "0") + ".xgc");
  std::filesystem::remove(path);
  graphics.arm_frame_capture(path, 1);
  assert(graphics.frame_capture_armed());
  // The frame: two drains, the swap in the second.
  drain(with(with({make_packet_type0(0x321, 1), 0x5678u}, draw), draw));
  assert(graphics.frame_capture_armed() && "no swap decoded yet");
  xenon::gpu::FrontBufferSwap flip{};
  flip.base_address = 0x1F000000u;
  flip.width = 1280u;
  flip.height = 720u;
  flip.pitch = 1280u * 4u;
  flip.format = 6u;
  flip.has_fetch_constant = true;
  flip.fetch_constant = {0x8A000002u, 0x1F000086u, 0x059E04FFu, 0u, 0u, 0x200u};
  auto second = with(draw, draw);
  for (const auto word : xenon::gpu::encode_front_buffer_swap(flip)) second.push_back(word);
  drain(second);
  // Recorded and written: a drain after the swap is not part of it.
  assert(!graphics.frame_capture_armed());
  drain(draw);
  graphics.stop_backend_thread();

  const auto result = graphics.take_frame_capture_result();
  assert(result && result->ok && result->path == path);
  assert(result->drains == 2u && result->draws == 4u);
  assert(!graphics.take_frame_capture_result() && "reported once");

  std::string error;
  const auto capture = xenon::gpu::load_portable_capture(path, &error);
  assert(capture && error.empty());
  assert(capture->frontend.initial_registers.values[0x321] == 0x1234u &&
         "registers as the recording started");
  assert(capture->frontend.final_registers.values[0x321] == 0x5678u);
  const auto draws = std::count_if(
      capture->frontend.commands.begin(), capture->frontend.commands.end(),
      [](const xenon::gpu::ir::Command& c) { return std::holds_alternative<xenon::gpu::ir::DrawPacket>(c); });
  assert(draws == 4);
  assert(std::equal(pattern.begin(), pattern.end(), capture->edram.begin() + 4096) &&
         "EDRAM as the recording started");
  assert(!capture->complete && !capture->diagnostics.empty() &&
         "a live recording is marked as recorded live");

  // It replays the same four draws, elsewhere.
  AddressSpace replay_memory;
  assert(replay_memory.initialize());
  xenon::gpu::GraphicsSystem replay(replay_memory);
  OrderRecordingBackend replayed(replay_memory, fence);
  xenon::gpu::GraphicsSystem::ReplayTiming timing{};
  assert(replay.replay_portable_capture(replayed, *capture, &error, &timing));
  assert(replayed.draws_executed == 4);
  assert(timing.consume_ns > 0u);
  std::filesystem::remove(path);
}

// Regression: a recording saved guest memory once, when it ended, so a long
// one replayed its first frames with the buffers of its last (AC6: garbled
// text, stripes and blocks that were never on screen). Each draw replays with
// the bytes it read, and memory the CPU left alone is stored once.
void test_live_frame_capture_follows_memory_rewrites(bool backend_thread) {
  AddressSpace memory;
  assert(memory.initialize());
  xenon::gpu::GraphicsSystem graphics(memory);
  if (backend_thread) graphics.start_backend_thread();
  constexpr std::uint32_t ring = 0x0100B000;
  constexpr std::uint32_t indices = 0x01400000;
  constexpr std::uint32_t initiator = make_draw_initiator(
      PrimitiveType::TriangleStrip, DrawSource::Dma, 12, IndexFormat::UInt32,
      MajorMode::Explicit, true);
  constexpr std::uint32_t dma_size =
      (static_cast<std::uint32_t>(Endian::Swap8In32) << 30) | 12u;
  std::vector<std::uint32_t> draw{make_packet_type3(Type3Opcode::DrawIndx, 4), 0u,
                                  initiator, indices, dma_size};
  std::uint32_t at = 0;
  const auto drain = [&](OrderRecordingBackend& backend, std::vector<std::uint32_t> words) {
    for (std::uint32_t i = 0; i < words.size(); ++i) store_be32(memory, ring + (at + i) * 4u, words[i]);
    const auto end = at + static_cast<std::uint32_t>(words.size());
    assert(graphics.submit_ring(backend, ring, 1024, at, end) == end);
    at = end;
  };
  OrderRecordingBackend backend(memory, indices);
  const auto path = std::filesystem::temp_directory_path() /
                    (std::string("xenon_capture_rewrite_test_") + (backend_thread ? "1" : "0") + ".xgc");
  std::filesystem::remove(path);
  graphics.arm_frame_capture(path, 1);
  store_be32(memory, indices, 0x11111111u);
  drain(backend, draw);
  store_be32(memory, indices, 0x22222222u);
  drain(backend, draw);
  drain(backend, draw);  // unchanged: no further update
  xenon::gpu::FrontBufferSwap flip{};
  flip.base_address = 0x1F000000u;
  flip.width = 1280u;
  flip.height = 720u;
  flip.pitch = 1280u * 4u;
  flip.format = 6u;
  flip.has_fetch_constant = true;
  flip.fetch_constant = {0x8A000002u, 0x1F000086u, 0x059E04FFu, 0u, 0u, 0x200u};
  auto last = draw;
  for (const auto word : xenon::gpu::encode_front_buffer_swap(flip)) last.push_back(word);
  store_be32(memory, indices, 0x33333333u);
  drain(backend, last);
  graphics.stop_backend_thread();
  const auto result = graphics.take_frame_capture_result();
  assert(result && result->ok);

  std::string error;
  const auto capture = xenon::gpu::load_portable_capture(path, &error);
  assert(capture && error.empty());
  assert(capture->memory_updates.size() == 2u);

  AddressSpace replay_memory;
  assert(replay_memory.initialize());
  xenon::gpu::GraphicsSystem replay(replay_memory);
  OrderRecordingBackend replayed(replay_memory, indices);
  // Twice: each replay starts again from the first bytes.
  for (int i = 0; i < 2; ++i)
    assert(replay.replay_portable_capture(replayed, *capture, &error));
  assert(replayed.draws_executed == 8);
  assert(replayed.fence_when_drawn == backend.fence_when_drawn ||
         (replayed.fence_when_drawn.size() == 8u &&
          std::equal(backend.fence_when_drawn.begin(), backend.fence_when_drawn.end(),
                     replayed.fence_when_drawn.begin()) &&
          std::equal(backend.fence_when_drawn.begin(), backend.fence_when_drawn.end(),
                     replayed.fence_when_drawn.begin() + 4)));
  assert(replayed.fence_when_drawn[0] != replayed.fence_when_drawn[1]);
  std::filesystem::remove(path);
}

// The temporal analyzer sees the work execute_ir() runs and closes a frame at
// the swap that shows it: the draw before the swap belongs to that frame, the
// draw after it to the next, and the session's swap callback still runs.
void test_temporal_frames_end_at_the_front_buffer_swap(bool backend_thread) {
  AddressSpace memory;
  assert(memory.initialize());
  xenon::gpu::GraphicsSystem graphics(memory);
  if (backend_thread) graphics.start_backend_thread();
  constexpr std::uint32_t ring = 0x0100A000;
  constexpr std::uint32_t fence = 0x0121A000;
  store_be32(memory, fence, 0u);
  OrderRecordingBackend backend(memory, fence);
  std::vector<std::uint32_t> draws_in_closed_frames;
  graphics.temporal().set_discovery(true);
  graphics.temporal().set_frame_callback(
      [&](const xenon::gpu::TemporalFrameReport& report) {
        draws_in_closed_frames.push_back(report.draws);
      });
  int swaps = 0;
  graphics.set_swap_callback([&](const xenon::gpu::FrontBufferSwap&) {
    // The frame is closed before the session hears about the swap.
    assert(graphics.temporal().frames() == static_cast<std::uint64_t>(swaps) + 1u);
    ++swaps;
  });
  xenon::gpu::FrontBufferSwap flip{};
  flip.base_address = 0x1F000000u;
  flip.width = 1280u;
  flip.height = 720u;
  flip.pitch = 1280u * 4u;
  flip.format = 6u;
  constexpr std::uint32_t initiator =
      make_draw_initiator(PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);
  std::vector<std::uint32_t> words{make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator};
  for (const auto word : xenon::gpu::encode_front_buffer_swap(flip)) words.push_back(word);
  words.insert(words.end(), {make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator,
                             make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator});
  for (const auto word : xenon::gpu::encode_front_buffer_swap(flip)) words.push_back(word);
  for (std::uint32_t i = 0; i < words.size(); ++i) store_be32(memory, ring + i * 4u, words[i]);
  const auto words_count = static_cast<std::uint32_t>(words.size());
  assert(graphics.submit_ring(backend, ring, 128, 0, words_count) == words_count);
  graphics.stop_backend_thread();
  assert(swaps == 2);
  assert((draws_in_closed_frames == std::vector<std::uint32_t>{1u, 2u}));
  assert(graphics.temporal().last_frame().frame == 1u);
  assert(graphics.temporal().last_frame().pass_draws[static_cast<std::size_t>(
             xenon::gpu::TemporalPass::Unclassified)] == 2u);
  graphics.set_swap_callback({});
}

// Records, in order, every backend operation that affects what the guest or
// the GPU sees, with the fence value guest memory held when it ran, and
// fails if two operations ever overlap (gpu::Backend is not thread-safe).
class EventRecordingBackend final : public xenon::gpu::Backend {
 public:
  EventRecordingBackend(AddressSpace& memory, std::uint32_t fence) : memory_(memory), fence_(fence) {}
  void begin_submission(AddressSpace&, xenon::gpu::Edram&) override { Scope scope(*this); }
  void consume(const xenon::gpu::ir::Command& command) override {
    Scope scope(*this);
    if (const auto* draw = std::get_if<xenon::gpu::ir::DrawPacket>(&command))
      record("draw " + std::to_string(draw->index_count) + " fence " +
             std::to_string(load_physical_be32(memory_, fence_)));
    if (const auto* write = std::get_if<xenon::gpu::ir::RegisterWrite>(&command))
      if (write->index == 0x100u) record("reg " + std::to_string(write->value));
  }
  void end_submission() override {
    Scope scope(*this);
    record("submit");
  }
  void end_submission_deferred() override { Scope scope(*this); }
  void sync_guest_reads() override {
    Scope scope(*this);
    record("sync");
  }
  void end_guest_read_sync() override {
    Scope scope(*this);
    record("end sync");
  }
  bool publish_gpu_writes(bool wait) override {
    Scope scope(*this);
    if (wait) record("publish wait");
    return true;
  }
  bool make_guest_memory_cpu_visible(std::uint32_t, std::uint32_t) override { return true; }
  bool make_edram_canonical() override { return true; }
  bool invalidate_edram_native_state() override { return true; }
  xenon::gpu::PresentStatus present(const xenon::gpu::PresentationFrame&) override {
    Scope scope(*this);
    record("present");
    return xenon::gpu::PresentStatus::Success;
  }
  bool resize_presentation(std::uint32_t, std::uint32_t) override { return false; }
  bool presentation_ready() const noexcept override { return true; }

  std::vector<std::string> events;
  std::atomic<int> overlaps{0};
  std::atomic<int> consumed_off_caller{0};
  std::thread::id caller{std::this_thread::get_id()};

 private:
  struct Scope {
    explicit Scope(EventRecordingBackend& backend) : backend(backend) {
      if (backend.active.fetch_add(1) != 0) ++backend.overlaps;
      if (std::this_thread::get_id() != backend.caller) ++backend.consumed_off_caller;
    }
    ~Scope() { backend.active.fetch_sub(1); }
    EventRecordingBackend& backend;
  };
  void record(std::string event) { events.push_back(std::move(event)); }
  std::atomic<int> active{0};
  AddressSpace& memory_;
  std::uint32_t fence_;
};

// GPU publication fault injection. Each draw "queues a resolve" whose bytes
// land in guest memory only when publish_gpu_writes() succeeds; the injected
// fault makes that fail the way a real backend can: a readback that fails, a
// queue submission that fails (the device is lost with readbacks queued), a
// publication that throws on the backend thread, or a non-waiting publication
// at the end of a drain that fails.
enum class PublicationFault { None, ReadbackWait, ReadbackNoWait, QueueSubmission, PublishThrows };

class FaultInjectingBackend final : public xenon::gpu::Backend {
 public:
  FaultInjectingBackend(AddressSpace& memory, std::uint32_t resolve_target, PublicationFault fault)
      : memory_(memory), resolve_target_(resolve_target), fault_(fault) {}
  void begin_submission(AddressSpace&, xenon::gpu::Edram&) override {}
  void consume(const xenon::gpu::ir::Command& command) override {
    if (!std::holds_alternative<xenon::gpu::ir::DrawPacket>(command)) return;
    ++draws;
    pending_resolve_ = draws;
  }
  void end_submission() override { flush(); }
  void end_submission_deferred() override { flush(); }
  bool publish_gpu_writes(bool wait) override {
    if (pending_resolve_ == 0u) return true;  // nothing queued: a valid no-op
    switch (fault_) {
      case PublicationFault::None: break;
      case PublicationFault::ReadbackWait:
        if (wait) return fail("injected resolve readback failure");
        return true;  // still in flight; nothing finished to write out
      case PublicationFault::ReadbackNoWait:
        return fail("injected readback map failure");
      case PublicationFault::QueueSubmission:
        if (lost_) return fail("injected queue submission failure (device lost)");
        break;
      case PublicationFault::PublishThrows:
        throw std::runtime_error("injected exception while publishing");
    }
    store_be32(memory_, resolve_target_, pending_resolve_);
    pending_resolve_ = 0u;
    return true;
  }
  bool make_guest_memory_cpu_visible(std::uint32_t, std::uint32_t) override { return true; }
  bool make_edram_canonical() override { return true; }
  bool invalidate_edram_native_state() override { return true; }
  xenon::gpu::PresentStatus present(const xenon::gpu::PresentationFrame&) override {
    return xenon::gpu::PresentStatus::NotConfigured;
  }
  bool resize_presentation(std::uint32_t, std::uint32_t) override { return false; }
  bool presentation_ready() const noexcept override { return false; }
  std::string last_error() const override { return error_; }

  std::atomic<std::uint32_t> draws{0};

 private:
  void flush() {
    if (fault_ == PublicationFault::QueueSubmission && pending_resolve_ != 0u) lost_ = true;
  }
  bool fail(const char* message) {
    error_ = message;
    return false;
  }
  AddressSpace& memory_;
  std::uint32_t resolve_target_;
  PublicationFault fault_;
  std::uint32_t pending_resolve_{0};
  bool lost_{false};
  std::string error_{};
};

// Acceptance: no guest-visible completion may imply GPU memory publication
// that did not happen. Draws (each queuing a resolve) are followed by a fence
// write, an interrupt, more draws and a second fence. When publication fails,
// the fence that follows must never become visible, the interrupt must not be
// raised, the read pointer must not advance past the fault, the fault must be
// reported, and later drains must consume nothing.
void test_gpu_publication_fault(bool backend_thread, PublicationFault fault,
                                std::uint32_t draws_before_fence) {
  AddressSpace memory;
  assert(memory.initialize());
  xenon::gpu::GraphicsSystem graphics(memory);
  constexpr std::uint32_t ring = 0x0100C000;
  constexpr std::uint32_t fence = 0x0121C000;
  constexpr std::uint32_t resolved = 0x0121C010;
  store_be32(memory, fence, 0u);
  store_be32(memory, resolved, 0u);
  FaultInjectingBackend backend(memory, resolved, fault);
  int interrupts = 0;
  bool fence_without_resolve = false;
  graphics.set_interrupt_callback([&](std::uint32_t) {
    ++interrupts;
    if (load_physical_be32(memory, fence) != 0u && load_physical_be32(memory, resolved) == 0u)
      fence_without_resolve = true;
  });
  if (backend_thread) graphics.start_backend_thread();

  const auto swap = static_cast<std::uint32_t>(Endian::Swap8In32);
  std::vector<std::uint32_t> words;
  const auto draw = [&] {
    words.insert(words.end(), {make_packet_type3(Type3Opcode::DrawIndx2, 1),
                               make_draw_initiator(PrimitiveType::TriangleList,
                                                   DrawSource::AutoIndex, 3)});
  };
  const auto fence_write = [&](std::uint32_t value) {
    words.insert(words.end(), {make_packet_type3(Type3Opcode::EventWriteShaderDone, 3),
                               0x00000006u, fence | swap, value});
  };
  for (std::uint32_t i = 0; i < draws_before_fence; ++i) draw();
  if (fault != PublicationFault::ReadbackNoWait) {
    fence_write(1u);
    words.insert(words.end(), {make_packet_type3(Type3Opcode::Interrupt, 1), 1u << 2u});
    draw();
    fence_write(2u);
  }
  write_words(memory, ring, words);
  const auto count = static_cast<std::uint32_t>(words.size());
  const auto next = graphics.submit_ring(backend, ring, 1024, 0, count);
  // Whatever was left running has finished (and published, or faulted).
  graphics.run_backend_task([] {});

  if (fault == PublicationFault::None) {
    assert(next == count);
    assert(!graphics.gpu_faulted() && graphics.gpu_fault().empty());
    assert(load_physical_be32(memory, fence) == 2u);
    assert(load_physical_be32(memory, resolved) == draws_before_fence + 1u);
    assert(interrupts == 1 && !fence_without_resolve);
    graphics.stop_backend_thread();
    return;
  }

  assert(graphics.gpu_faulted() && "the publication failure is reported");
  assert(!graphics.gpu_fault().empty());
  assert(!fence_without_resolve);
  if (fault == PublicationFault::ReadbackNoWait) {
    // The drain itself had no effect to withhold; the fault surfaces at its
    // end and the next drain - a fence behind further work - consumes nothing.
    assert(next == count);
    std::vector<std::uint32_t> more;
    more.insert(more.end(), {make_packet_type3(Type3Opcode::DrawIndx2, 1),
                             make_draw_initiator(PrimitiveType::TriangleList,
                                                 DrawSource::AutoIndex, 3),
                             make_packet_type3(Type3Opcode::EventWriteShaderDone, 3),
                             0x00000006u, fence | swap, 9u});
    write_words(memory, ring + count * 4u, more);
    const auto draws_before = backend.draws.load();
    const auto end = count + static_cast<std::uint32_t>(more.size());
    assert(graphics.submit_ring(backend, ring, 1024, count, end) == count);
    graphics.run_backend_task([] {});
    assert(backend.draws.load() == draws_before && "a faulted GPU consumes nothing");
    assert(load_physical_be32(memory, fence) == 0u);
    graphics.stop_backend_thread();
    return;
  }
  // The fence after the failed publication never reached the guest; neither
  // did the interrupt, the second fence, or anything decoded after the fault.
  assert(load_physical_be32(memory, fence) == 0u);
  assert(load_physical_be32(memory, resolved) == 0u);
  assert(interrupts == 0);
  assert(next == 0u && "the read pointer stays at the fault");
  // Retrying the drain consumes nothing more and still withholds the fence.
  const auto draws_before = backend.draws.load();
  assert(graphics.submit_ring(backend, ring, 1024, 0, count) == 0u);
  graphics.run_backend_task([] {});
  assert(backend.draws.load() == draws_before);
  assert(load_physical_be32(memory, fence) == 0u && interrupts == 0);
  graphics.stop_backend_thread();
  // A reset (new session state) clears the fault.
  graphics.reset();
  assert(!graphics.gpu_faulted());
}

void test_gpu_publication_faults_withhold_completion() {
  for (const bool backend_thread : {false, true}) {
    // 1 draw: the drain stays inline (barrier path); 12: it streams to the
    // backend thread and the fence becomes a deferred write.
    for (const std::uint32_t draws : {1u, 12u}) {
      for (const auto fault : {PublicationFault::None, PublicationFault::ReadbackWait,
                               PublicationFault::ReadbackNoWait, PublicationFault::QueueSubmission,
                               PublicationFault::PublishThrows}) {
        test_gpu_publication_fault(backend_thread, fault, draws);
      }
    }
  }
  std::cout << "  [ok] GPU publication faults withhold guest-visible completion\n";
}

std::vector<std::uint32_t> ordering_ring(std::uint32_t fence, std::uint32_t poll) {
  const auto swap = static_cast<std::uint32_t>(Endian::Swap8In32);
  std::vector<std::uint32_t> words;
  const auto draw = [&](std::uint32_t count) {
    words.insert(words.end(), {make_packet_type3(Type3Opcode::DrawIndx2, 1),
                               make_draw_initiator(PrimitiveType::TriangleList,
                                                   DrawSource::AutoIndex, count)});
  };
  const auto reg = [&](std::uint32_t value) {
    words.insert(words.end(), {make_packet_type0(0x100u, 1), value});
  };
  const auto fence_write = [&](std::uint32_t value) {
    words.insert(words.end(), {make_packet_type3(Type3Opcode::EventWriteShaderDone, 3),
                               0x00000006u, fence | swap, value});
  };
  // Draws streaming past several hand-offs, register writes between them,
  // fences, an interrupt (a barrier and a sync point), a satisfied memory
  // wait (another pair) and trailing work after the last effect.
  for (std::uint32_t i = 1; i <= 40; ++i) {
    reg(i);
    draw(3 * i);
    if (i % 10 == 0) fence_write(i / 10);
    if (i == 20) words.insert(words.end(), {make_packet_type3(Type3Opcode::Interrupt, 1), 1u << 2u});
    if (i == 30) {
      // WAIT_REG_MEM: memory at `poll` == 0x5A (already true).
      words.insert(words.end(), {make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x13u,
                                 poll | swap, 0x5Au, 0xFFFFFFFFu, 0u});
    }
  }
  draw(999);
  reg(77);
  return words;
}

std::vector<std::string> run_ordering_ring(bool backend_thread, int* overlaps,
                                           int* off_caller) {
  AddressSpace memory;
  assert(memory.initialize());
  xenon::gpu::GraphicsSystem graphics(memory);
  constexpr std::uint32_t ring = 0x0100B000;
  constexpr std::uint32_t fence = 0x0121B000;
  constexpr std::uint32_t poll = 0x0121B010;
  store_be32(memory, fence, 0u);
  store_be32(memory, poll, 0x5Au);
  EventRecordingBackend backend(memory, fence);
  graphics.set_interrupt_callback([&](std::uint32_t) {
    // The handler runs on the frontend after the work before it executed.
    backend.events.push_back("interrupt");
  });
  if (backend_thread) graphics.start_backend_thread();
  const auto words = ordering_ring(fence, poll);
  for (std::uint32_t i = 0; i < words.size(); ++i) store_be32(memory, ring + i * 4u, words[i]);
  const auto count = static_cast<std::uint32_t>(words.size());
  assert(graphics.submit_ring(backend, ring, 1024, 0, count) == count);
  graphics.stop_backend_thread();
  assert(graphics.stream().commands().empty());
  assert(load_physical_be32(memory, fence) == 4u);
  *overlaps = backend.overlaps.load();
  *off_caller = backend.consumed_off_caller.load();
  return backend.events;
}

// GPU V3: with IR played on the backend thread, the backend sees exactly the
// operations it saw when one thread decoded and played the ring - every
// draw before the fence that follows it, every capture of guest memory at
// its sync point, every readback wait before the effect it guards - and no
// two of them overlap.
void test_backend_thread_matches_inline_execution(bool backend_thread) {
  int overlaps = -1;
  int off_caller = -1;
  const auto inline_events = run_ordering_ring(false, &overlaps, &off_caller);
  assert(overlaps == 0 && off_caller == 0);
  const auto events = run_ordering_ring(backend_thread, &overlaps, &off_caller);
  assert(overlaps == 0);
  if (!backend_thread) assert(off_caller == 0);
  assert(events == inline_events);
  // Spot checks of the expected order itself.
  const auto find = [&](const std::string& event) {
    const auto it = std::find(events.begin(), events.end(), event);
    assert(it != events.end());
    return it - events.begin();
  };
  assert(find("sync") == 0);
  assert(find("draw 30 fence 0") < find("publish wait"));
  assert(find("draw 33 fence 1") > find("draw 30 fence 0"));
  assert(find("draw 60 fence 1") < find("interrupt"));
  assert(find("draw 999 fence 4") < find("submit"));
  assert(find("reg 77") < find("submit"));
  assert(events.back() == "end sync");
}

// The backend consumes draws while the frontend is still decoding: with a
// ring of draws and no guest-visible effect, draws reach a backend slowed
// down per draw in groups as they are decoded, and it consumes every draw
// exactly once, in order, on its own thread.
void test_backend_thread_streams_draws_while_decoding() {
  AddressSpace memory;
  assert(memory.initialize());
  xenon::gpu::GraphicsSystem graphics(memory);
  constexpr std::uint32_t ring = 0x0100C000;
  constexpr std::uint32_t read_pointer = 0x0121C000;
  store_le32(memory, read_pointer, 0u);
  struct SlowBackend final : xenon::gpu::Backend {
    explicit SlowBackend(AddressSpace& memory) : memory(memory) {}
    void begin_submission(AddressSpace&, xenon::gpu::Edram&) override {}
    void consume(const xenon::gpu::ir::Command& command) override {
      const auto* draw = std::get_if<xenon::gpu::ir::DrawPacket>(&command);
      if (!draw) return;
      if (load_le32_physical(memory, read_pointer) != 0u) ++after_publish;
      if (std::this_thread::get_id() != caller) ++on_backend_thread;
      counts.push_back(draw->index_count);
      std::this_thread::sleep_for(std::chrono::microseconds(200));
      consumed.fetch_add(1);
    }
    void end_submission() override {}
    bool make_guest_memory_cpu_visible(std::uint32_t, std::uint32_t) override { return true; }
    bool make_edram_canonical() override { return true; }
    bool invalidate_edram_native_state() override { return true; }
    xenon::gpu::PresentStatus present(const xenon::gpu::PresentationFrame&) override {
      return xenon::gpu::PresentStatus::NotConfigured;
    }
    bool resize_presentation(std::uint32_t, std::uint32_t) override { return false; }
    bool presentation_ready() const noexcept override { return false; }
    AddressSpace& memory;
    std::thread::id caller{std::this_thread::get_id()};
    std::atomic<int> consumed{0};
    int on_backend_thread{0};
    int after_publish{0};
    std::vector<std::uint32_t> counts;
  } backend(memory);
  std::vector<std::uint32_t> words;
  constexpr std::uint32_t kDraws = 200;
  for (std::uint32_t i = 1; i <= kDraws; ++i)
    words.insert(words.end(), {make_packet_type3(Type3Opcode::DrawIndx2, 1),
                               make_draw_initiator(PrimitiveType::TriangleList,
                                                   DrawSource::AutoIndex, i)});
  for (std::uint32_t i = 0; i < words.size(); ++i) store_be32(memory, ring + i * 4u, words[i]);
  graphics.start_backend_thread();
  const auto count = static_cast<std::uint32_t>(words.size());
  assert(graphics.submit_ring(backend, ring, 1024, 0, count) == count);
  // The read pointer the caller writes back must not release ring words (or
  // data placed among them) a draw still being recorded reads: a pipelined
  // drain may return before its last draws execute, and the read pointer
  // goes back behind them.
  graphics.write_guest_after_work(read_pointer,
                                  {std::byte{1}, std::byte{0}, std::byte{0}, std::byte{0}});
  graphics.run_backend_task([] {});
  assert(backend.consumed.load() == static_cast<int>(kDraws));
  assert(backend.after_publish == 0);
  assert(load_le32_physical(memory, read_pointer) == 1u);
  const auto stats = graphics.backend_executor().statistics();
  graphics.stop_backend_thread();
  assert(backend.counts.size() == kDraws);
  for (std::uint32_t i = 0; i < kDraws; ++i) assert(backend.counts[i] == i + 1u);
  assert(backend.on_backend_thread == static_cast<int>(kDraws));
  // Handed over in groups while decoding went on (the first draw at once,
  // to the idle backend; then one group per 16 decoded while it was busy),
  // not as one batch when the drain's decode had finished.
  assert(stats.posted >= kDraws / 16u);
}

// GPU V3: a short drain - AC6 runs hundreds a second, a few draws each -
// executes on the frontend thread even with a backend thread running: handing
// it over would cost more than it saves. A long drain streams.
void test_short_drains_execute_without_a_hand_off() {
  AddressSpace memory;
  assert(memory.initialize());
  xenon::gpu::GraphicsSystem graphics(memory);
  constexpr std::uint32_t ring = 0x0100E000;
  constexpr std::uint32_t fence = 0x0121E000;
  store_be32(memory, fence, 0u);
  EventRecordingBackend backend(memory, fence);
  graphics.start_backend_thread();
  const auto swap = static_cast<std::uint32_t>(Endian::Swap8In32);
  const auto initiator =
      make_draw_initiator(PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);
  const auto drain = [&](std::uint32_t draws, std::uint32_t fence_value) {
    std::vector<std::uint32_t> words;
    for (std::uint32_t i = 0; i < draws; ++i)
      words.insert(words.end(), {make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator,
                                 make_packet_type3(Type3Opcode::EventWriteShaderDone, 3),
                                 0x00000006u, fence | swap, fence_value});
    for (std::uint32_t i = 0; i < words.size(); ++i) store_be32(memory, ring + i * 4u, words[i]);
    const auto count = static_cast<std::uint32_t>(words.size());
    assert(graphics.submit_ring(backend, ring, 1024, 0, count) == count);
  };
  drain(3, 1u);
  assert(backend.consumed_off_caller.load() == 0);
  assert(graphics.backend_executor().statistics().posted == 0u);
  assert(load_physical_be32(memory, fence) == 1u);
  drain(40, 2u);
  // A long drain is pipelined: it may return before the backend thread has
  // started on what it handed over, and its last fence lands behind that.
  graphics.run_backend_task([] {});
  assert(backend.consumed_off_caller.load() > 0);
  assert(graphics.backend_executor().statistics().posted > 0u);
  assert(load_physical_be32(memory, fence) == 2u);
  assert(backend.overlaps.load() == 0);
  graphics.stop_backend_thread();
}

// GPU V3: guest memory writes the stream makes are deferred behind the work
// before them, and the frontend's own reads of guest memory still see them.
// The drain streams (it has more than kStreamAfterDraws draws) and the
// backend is slow per draw, so the MEM_WRITE is still queued behind the
// draws when COND_EXEC decodes: it must wait for it and take the branch.
// A repeated EVENT_WRITE_EXT is still recognised as changing nothing.
void test_deferred_writes_reach_frontend_reads(bool backend_thread) {
  AddressSpace memory;
  assert(memory.initialize());
  xenon::gpu::GraphicsSystem graphics(memory);
  struct SlowDrawBackend final : xenon::gpu::Backend {
    explicit SlowDrawBackend(AddressSpace& memory, std::uint32_t watched)
        : memory(memory), watched(watched) {}
    void begin_submission(AddressSpace&, xenon::gpu::Edram&) override {}
    void consume(const xenon::gpu::ir::Command& command) override {
      if (!std::holds_alternative<xenon::gpu::ir::DrawPacket>(command)) return;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
      condition_when_drawn.push_back(load_le32_physical(memory, watched));
    }
    void end_submission() override {}
    bool make_guest_memory_cpu_visible(std::uint32_t, std::uint32_t) override { return true; }
    bool make_edram_canonical() override { return true; }
    bool invalidate_edram_native_state() override { return true; }
    xenon::gpu::PresentStatus present(const xenon::gpu::PresentationFrame&) override {
      return xenon::gpu::PresentStatus::NotConfigured;
    }
    bool resize_presentation(std::uint32_t, std::uint32_t) override { return false; }
    bool presentation_ready() const noexcept override { return false; }
    AddressSpace& memory;
    std::uint32_t watched;
    std::vector<std::uint32_t> condition_when_drawn;
  };
  constexpr std::uint32_t ring = 0x0100D000;
  constexpr std::uint32_t condition0 = 0x0121D000;
  constexpr std::uint32_t condition1 = 0x0121D004;
  constexpr std::uint32_t extent = 0x0121D100;
  constexpr std::uint32_t taken_register = 0x33Au;
  store_le32(memory, condition0, 0u);
  store_le32(memory, condition1, 5u);
  SlowDrawBackend backend(memory, condition0);
  if (backend_thread) graphics.start_backend_thread();
  const auto initiator =
      make_draw_initiator(PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);
  const auto extent_address = extent | static_cast<std::uint32_t>(Endian::Swap8In16);
  constexpr std::uint32_t kLeadingDraws = 12;
  std::vector<std::uint32_t> words;
  for (std::uint32_t i = 0; i < kLeadingDraws; ++i)
    words.insert(words.end(), {make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator});
  constexpr std::uint32_t unrelated_constants = 0x0121D200;
  write_words(memory, unrelated_constants, {0x11223344u, 0x55667788u});
  words.insert(words.end(), {
      make_packet_type3(Type3Opcode::MemWrite, 2), condition0, 1u,
      // A constant load from memory no pending write touches: no wait.
      make_packet_type3(Type3Opcode::LoadAluConstant, 3), unrelated_constants,
      (1u << 16) | 0x10u, 2u,
      make_packet_type3(Type3Opcode::CondExec, 4), condition0 >> 2u, condition1 >> 2u, 10u, 2u,
      make_packet_type0(taken_register, 1), 0xCCCCCCCCu,
      make_packet_type3(Type3Opcode::EventWriteExtent, 2), 0x09u, extent_address,
      make_packet_type3(Type3Opcode::EventWriteExtent, 2), 0x09u, extent_address,
      make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator});
  for (std::uint32_t i = 0; i < words.size(); ++i) store_be32(memory, ring + i * 4u, words[i]);
  const auto before = graphics.command_processor().statistics();
  const auto holds_before = xenon::gpu::perf::peek(xenon::gpu::perf::Counter::HoldsRead);
  const auto count = static_cast<std::uint32_t>(words.size());
  assert(graphics.submit_ring(backend, ring, 128, 0, count) == count);
  graphics.stop_backend_thread();
  // COND_EXEC read the condition the MEM_WRITE before it set.
  assert(graphics.registers().read(taken_register) == 0xCCCCCCCCu);
  assert(graphics.registers().read(0x4810u) == 0x11223344u);
  assert(graphics.registers().read(0x4811u) == 0x55667788u);
  // Only the read of the written condition waited for the backend; the
  // constant load from other memory went straight on.
  const auto holds = xenon::gpu::perf::peek(xenon::gpu::perf::Counter::HoldsRead) - holds_before;
  assert(holds == (backend_thread ? 1u : 0u));
  // Each draw saw guest memory as the stream had written it at that point.
  std::vector<std::uint32_t> expected(kLeadingDraws, 0u);
  expected.push_back(1u);
  assert(backend.condition_when_drawn == expected);
  assert(load_le32_physical(memory, condition0) == 1u);
  assert(load_physical_be16(memory, extent + 2u) == 1024u);
  assert(load_physical_be16(memory, extent + 10u) == 1u);
  const auto after = graphics.command_processor().statistics();
  assert(after.extent_event_writes == before.extent_event_writes + 2u);
  assert(after.event_memory_writes == before.event_memory_writes + 1u);
  assert(after.unchanged_event_writes == before.unchanged_event_writes + 1u);
  assert(after.conditional_exec_taken == before.conditional_exec_taken + 1u);
}

// GPU V3 pipelined drains: a drain that streamed returns without waiting for
// its last work, so the next one decodes beside it - and nothing the guest
// observes gets ahead of that work. The read pointer written back after the
// drain (write_guest_after_work()) lands only once every draw before it has
// executed, and a later drain's writes stay ordered after the earlier
// drain's: regression, an unchanged-extent check made against guest memory
// an earlier drain's still-pending MEM_WRITE was about to change skipped the
// extent, and the MEM_WRITE then left the wrong value behind.
void test_pipelined_drains_publish_after_their_work() {
  AddressSpace memory;
  assert(memory.initialize());
  xenon::gpu::GraphicsSystem graphics(memory);
  struct SlowDrawBackend final : xenon::gpu::Backend {
    explicit SlowDrawBackend(AddressSpace& memory, std::uint32_t read_pointer)
        : memory(memory), read_pointer(read_pointer) {}
    void begin_submission(AddressSpace&, xenon::gpu::Edram&) override {}
    void consume(const xenon::gpu::ir::Command& command) override {
      if (!std::holds_alternative<xenon::gpu::ir::DrawPacket>(command)) return;
      std::this_thread::sleep_for(std::chrono::milliseconds(4));
      if (load_le32_physical(memory, read_pointer) != 0u) ++drawn_after_publish;
      ++drawn;
    }
    void end_submission() override {}
    bool make_guest_memory_cpu_visible(std::uint32_t, std::uint32_t) override { return true; }
    bool make_edram_canonical() override { return true; }
    bool invalidate_edram_native_state() override { return true; }
    xenon::gpu::PresentStatus present(const xenon::gpu::PresentationFrame&) override {
      return xenon::gpu::PresentStatus::NotConfigured;
    }
    bool resize_presentation(std::uint32_t, std::uint32_t) override { return false; }
    bool presentation_ready() const noexcept override { return false; }
    AddressSpace& memory;
    std::uint32_t read_pointer;
    std::atomic<int> drawn{0};
    int drawn_after_publish{0};
  };
  constexpr std::uint32_t ring = 0x0100F000;
  constexpr std::uint32_t read_pointer = 0x0121F000;
  constexpr std::uint32_t extent = 0x0121F100;
  store_le32(memory, read_pointer, 0u);
  SlowDrawBackend backend(memory, read_pointer);
  graphics.start_backend_thread();
  assert(graphics.pipelined_drains());
  const auto extent_address = extent | static_cast<std::uint32_t>(Endian::Swap8In16);
  const auto initiator =
      make_draw_initiator(PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);
  std::uint32_t at = 0;
  const auto drain = [&](const std::vector<std::uint32_t>& words) {
    for (std::uint32_t i = 0; i < words.size(); ++i)
      store_be32(memory, ring + (at + i) * 4u, words[i]);
    const auto end = at + static_cast<std::uint32_t>(words.size());
    assert(graphics.submit_ring(backend, ring, 1024, at, end) == end);
    at = end;
  };

  // The extent as the stream writes it, with the backend idle.
  drain({make_packet_type3(Type3Opcode::EventWriteExtent, 2), 0x09u, extent_address});
  assert(load_physical_be16(memory, extent + 2u) == 1024u);

  // A drain that streams: its draws, then a MEM_WRITE clearing the extent,
  // both still executing when it returns.
  constexpr std::uint32_t kDraws = 16;
  std::vector<std::uint32_t> words;
  for (std::uint32_t i = 0; i < kDraws; ++i)
    words.insert(words.end(), {make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator});
  words.insert(words.end(), {make_packet_type3(Type3Opcode::MemWrite, 2), extent, 0u});
  const auto drain_holds = xenon::gpu::perf::peek(xenon::gpu::perf::Counter::HoldsDrain);
  drain(words);
  assert(xenon::gpu::perf::peek(xenon::gpu::perf::Counter::HoldsDrain) == drain_holds &&
         "a pipelined drain does not wait for its last work");
  // The read pointer goes back behind that work.
  graphics.write_guest_after_work(read_pointer, {std::byte{1}, std::byte{0}, std::byte{0},
                                                 std::byte{0}});
  // The next drain writes the extent again while the MEM_WRITE is pending.
  drain({make_packet_type3(Type3Opcode::EventWriteExtent, 2), 0x09u, extent_address});
  graphics.stop_backend_thread();

  assert(backend.drawn.load() == static_cast<int>(kDraws));
  assert(backend.drawn_after_publish == 0 &&
         "the guest's read pointer moved past draws still executing");
  assert(load_le32_physical(memory, read_pointer) == 1u);
  // MEM_WRITE, then the extent: the extent is what memory holds.
  assert(load_physical_be16(memory, extent + 2u) == 1024u);
}

// Regression (Ace Combat 6 logged "truncated Xenos type-3 packet" on every
// drain at startup): the write pointer can sit inside a packet the guest is
// still writing. The drain must stop before that packet, with everything
// before it applied exactly once, and continue it when the rest arrives. A
// failed drain made the next one replay the earlier packets.
void test_ring_waits_for_a_packet_past_the_write_pointer(AddressSpace& memory,
                                                         CommandProcessor& cp,
                                                         RegisterFile& regs) {
  constexpr std::uint32_t ring = 0x01006200;
  constexpr std::uint32_t capacity = 16;
  constexpr std::uint32_t counter = 0x01216000;
  store_be32(memory, counter, 0u);
  // MEM_WRITE of 1 to `counter`, then SET_CONSTANT2 of two registers.
  write_words(memory, ring,
              {make_packet_type3(Type3Opcode::MemWrite, 2),
               counter | static_cast<std::uint32_t>(Endian::Swap8In32), 1u,
               make_packet_type3(Type3Opcode::SetConstant2, 3), 0x2F10u, 0xAAAA0000u,
               0xBBBB0000u});
  const auto writes_before = cp.statistics().physical_writes;
  const auto incomplete_before = cp.statistics().incomplete_ring_packets;

  // Only the header and first value of SET_CONSTANT2 are submitted.
  const auto first = cp.execute_ring(ring, capacity, 0, 5);
  assert(first == 3u && "the read position stays at the incomplete packet");
  assert(cp.statistics().incomplete_ring_packets == incomplete_before + 1u);
  assert(cp.statistics().physical_writes == writes_before + 1u);
  assert(regs.read(0x2F10u) != 0xAAAA0000u && "an incomplete packet is not executed");

  const auto second = cp.execute_ring(ring, capacity, first, 7);
  assert(second == 7u);
  assert(regs.read(0x2F10u) == 0xAAAA0000u && regs.read(0x2F11u) == 0xBBBB0000u);
  assert(cp.statistics().physical_writes == writes_before + 1u &&
         "packets before the incomplete one are not replayed");
}

// Regression (Ace Combat 6): a WAIT_REG_MEM in the ring whose memory value is
// produced by CPU code used to spin the one host thread that also delivers vsync
// interrupts, so the CPU code that would satisfy it never ran. At ring level an
// unsatisfied wait must SUSPEND: earlier packets stay applied, the read position
// is the wait packet, and a later drain resumes exactly there without replaying.
void test_ring_wait_stall_resumes(AddressSpace& memory, CommandProcessor& cp,
                                  RegisterFile& regs) {
  constexpr std::uint32_t ring = 0x01006800;
  constexpr std::uint32_t capacity = 16;
  constexpr std::uint32_t poll_memory = 0x01213100;
  store_be32(memory, poll_memory, 0u);
  regs.write(0x340, 0u);
  regs.write(0x342, 0u);
  write_words(memory, ring,
              {make_packet_type1(0x340, 0x341), 0xAAAA0001u, 0xAAAA0002u,
               make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x13u,
               poll_memory | static_cast<std::uint32_t>(Endian::Swap8In32),
               0x12345678u, 0xFFFFFFFFu, 0u,
               make_packet_type1(0x342, 0x343), 0xBBBB0001u, 0xBBBB0002u});

  namespace events = xenon::logging::events;
  events::set_enabled(true);
  events::clear();
  const auto stalls_before = cp.statistics().wait_stalls;
  const auto read = cp.execute_ring(ring, capacity, 0, 12);
  assert(read == 3 && "the ring must stop AT the unsatisfied wait packet");
  assert(cp.statistics().wait_stalls == stalls_before + 1u);
  assert(regs.read(0x340) == 0xAAAA0001u && regs.read(0x341) == 0xAAAA0002u &&
         "packets before the wait are applied");
  assert(regs.read(0x342) == 0u && "packets after the wait must not run yet");

  // Still not satisfied: a second drain stalls at the same place, cheaply.
  assert(cp.execute_ring(ring, capacity, read, 12) == 3);
  // The park is recorded once for the fence, not once per drain.
  const auto polled = poll_memory | static_cast<std::uint32_t>(Endian::Swap8In32);
  {
    const auto recorded = events::snapshot();
    assert(recorded.size() == 1 && recorded[0].kind == events::EventKind::GpuWaitParked);
    assert(recorded[0].guest_address == polled && recorded[0].value == 0x12345678u);
    const auto parked = events::parked_gpu_wait(recorded);
    assert(parked && parked->guest_address == polled);
  }

  // The CPU produces the value; the next drain resumes at the wait and finishes.
  store_be32(memory, poll_memory, 0x12345678u);
  regs.write(0x340, 0u);  // would be rewritten if earlier packets were replayed
  const auto finished = cp.execute_ring(ring, capacity, read, 12);
  assert(finished == 12);
  {
    const auto recorded = events::snapshot();
    assert(recorded.size() == 2 && recorded[1].kind == events::EventKind::GpuWaitResumed);
    assert(recorded[1].guest_address == polled && recorded[1].value == 0x12345678u);
    assert(!events::parked_gpu_wait(recorded));
  }
  events::set_enabled(false);
  events::clear();
  assert(regs.read(0x340) == 0u && "earlier packets are not replayed on resume");
  assert(regs.read(0x342) == 0xBBBB0001u && regs.read(0x343) == 0xBBBB0002u);
}

// Cancelled waits (shutdown, a GPU that can no longer execute) are never
// reported satisfied and never spun on: at ring level the drain stays parked
// even when the condition holds, and a directly executed wait fails as
// cancelled. resume_waits() lets the same packets complete.
void test_cancelled_waits_are_never_satisfied(AddressSpace& memory, CommandProcessor& cp,
                                              RegisterFile& regs) {
  constexpr std::uint32_t ring = 0x01006900;
  constexpr std::uint32_t capacity = 16;
  constexpr std::uint32_t poll_memory = 0x01213200;
  constexpr std::uint32_t poll_register = 0x344;
  const auto swapped = poll_memory | static_cast<std::uint32_t>(Endian::Swap8In32);
  store_be32(memory, poll_memory, 7u);
  regs.write(poll_register, 7u);
  const std::vector<std::vector<std::uint32_t>> waits = {
      {make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x13u, swapped, 7u, 0xFFFFFFFFu, 0u},
      {make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x03u, poll_register, 7u, 0xFFFFFFFFu, 0u},
      {make_packet_type3(Type3Opcode::WaitRegEq, 4), poll_register, 7u, 0xFFFFFFFFu, 0u},
      {make_packet_type3(Type3Opcode::WaitRegGte, 4), poll_register, 7u, 0xFFFFFFFFu, 0u}};
  for (const auto& wait : waits) {
    std::vector<std::uint32_t> words = wait;
    words.insert(words.end(), {make_packet_type1(0x346, 0x347), 0xFEED0001u, 0xFEED0002u});
    const auto count = static_cast<std::uint32_t>(words.size());
    write_words(memory, ring, words);
    regs.write(0x346, 0u);

    cp.cancel_waits();
    assert(cp.waits_cancelled());
    const auto satisfied_before = cp.statistics().parks_resumed;
    assert(cp.execute_ring(ring, capacity, 0, count) == 0u);
    assert(cp.execute_ring(ring, capacity, 0, count) == 0u);
    assert(cp.parked_on_wait() && regs.read(0x346) == 0u);
    assert(cp.statistics().parks_resumed == satisfied_before);
    bool cancelled = false;
    try {
      cp.execute_buffer(ring, count);
    } catch (const CommandProcessor::WaitCancelled&) {
      cancelled = true;
    }
    assert(cancelled && regs.read(0x346) == 0u);

    cp.resume_waits();
    assert(cp.execute_ring(ring, capacity, 0, count) == count);
    assert(!cp.parked_on_wait() && regs.read(0x346) == 0xFEED0001u);
  }

  // A cancel from another thread ends a wait that is polling.
  store_be32(memory, poll_memory, 0u);
  write_words(memory, ring, waits.front());
  std::thread canceller([&] {
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    cp.cancel_waits();
  });
  bool cancelled = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (!cancelled && std::chrono::steady_clock::now() < deadline) {
    try {
      cp.execute_buffer(ring, static_cast<std::uint32_t>(waits.front().size()));
      assert(false && "the polled value is never written");
    } catch (const CommandProcessor::WaitCancelled&) {
      cancelled = true;
    } catch (const std::runtime_error&) {
      // The poll reached its safety limit before the cancel arrived.
    }
  }
  canceller.join();
  assert(cancelled);
  cp.resume_waits();
}

// A park that lasts is reported once while it is still parked, so a hung title
// is named before anyone stops it.
void test_overdue_wait_is_reported_once_per_park(AddressSpace& memory, CommandProcessor& cp) {
  using namespace std::chrono_literals;
  constexpr std::uint32_t ring = 0x01006A00;
  constexpr std::uint32_t capacity = 16;
  constexpr std::uint32_t poll_memory = 0x01213300;
  const auto swapped = poll_memory | static_cast<std::uint32_t>(Endian::Swap8In32);
  const auto write_wait = [&](std::uint32_t reference) {
    write_words(memory, ring,
                {make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x13u, swapped, reference,
                 0xFFFFFFFFu, 0u});
  };
  store_be32(memory, poll_memory, 0u);
  assert(!cp.take_overdue_wait(std::chrono::steady_clock::now() + 1h, 5s));
  for (const std::uint32_t reference : {1u, 2u}) {
    write_wait(reference);
    assert(cp.execute_ring(ring, capacity, 0, 6) == 0u);
    const auto now = std::chrono::steady_clock::now();
    assert(!cp.take_overdue_wait(now, 5s) && "not yet overdue");
    const auto overdue = cp.take_overdue_wait(now + 6s, 5s);
    assert(overdue && overdue->memory && overdue->address == swapped &&
           overdue->reference == reference && overdue->last_value == reference - 1u);
    assert(!cp.take_overdue_wait(now + 60s, 5s) && "once per park");
    assert(cp.execute_ring(ring, capacity, 0, 6) == 0u);
    assert(!cp.take_overdue_wait(now + 60s, 5s) && "a retried drain is the same park");
    store_be32(memory, poll_memory, reference);
    assert(cp.execute_ring(ring, capacity, 0, 6) == 6u);
    assert(!cp.take_overdue_wait(now + 60s, 5s) && "nothing is parked");
  }
}

// Regression (Ace Combat 6 rendered nothing): before its first draw the title queues
// a host-memory coherency request by writing COHER_STATUS_HOST (0x0A31) and then
// WAIT_REG_MEMs for the pending bit (0x80000000) to read 0. The command processor
// must arm the bit on the write and complete the request when it is polled; with
// nothing clearing it the whole frame stayed parked behind that wait.
void test_coher_status_host_wait_completes(AddressSpace& memory, CommandProcessor& cp,
                                           RegisterFile& regs) {
  constexpr std::uint32_t commands = 0x01006E00;
  // Type-0: write COHER_SIZE_HOST, COHER_BASE_HOST, COHER_STATUS_HOST (0xA2F..0xA31).
  write_words(memory, commands,
              {make_packet_type0(0x0A2F, 3), 0x00200000u, 0x19535000u, 0x03000000u,
               make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x3u, 0x0A31u, 0x0u,
               0x80000000u, 0x8u,
               make_packet_type1(0x360, 0x361), 0xC0DE0001u, 0xC0DE0002u});
  regs.write(0x360, 0u);
  const auto syncs_before = cp.statistics().coherency_syncs;
  cp.execute_buffer(commands, 13);  // must not spin to the safety limit and throw
  assert((regs.read(0x0A31) & 0x80000000u) == 0u && "the request is complete");
  assert(cp.statistics().coherency_syncs == syncs_before + 1u);
  assert(regs.read(0x0A2F) == 0x00200000u && regs.read(0x0A30) == 0x19535000u);
  assert(regs.read(0x360) == 0xC0DE0001u && "execution continues past the wait");

  // Polling with no request pending is simply satisfied, and counts nothing.
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x3u, 0x0A31u, 0x0u,
               0x80000000u, 0x8u});
  cp.execute_buffer(commands, 6);
  assert(cp.statistics().coherency_syncs == syncs_before + 1u);
}

// WAIT_REG_MEM on COHER_STATUS_HOST completes the pending request (STATUS bit only)
// and then evaluates the packet's own function / reference / mask against the
// register as it now reads. A condition that does not hold must never be reported
// as satisfied (it used to be: the poll returned without looking at the packet).
void test_coher_status_host_wait_evaluates_condition(AddressSpace& memory,
                                                     CommandProcessor& cp,
                                                     RegisterFile& regs) {
  constexpr std::uint32_t commands = 0x01006F00;
  constexpr std::uint32_t kStatus = 0x0A31u;
  constexpr std::uint32_t kMarker = 0x361u;
  struct Outcome {
    bool satisfied;
    bool pending_cleared;
    std::uint64_t syncs;
    std::uint32_t register_after;
  };
  // arm: write `value` (hardware arms STATUS on every write); otherwise leave idle.
  const auto run = [&](bool arm, std::uint32_t value, std::uint32_t function,
                       std::uint32_t reference, std::uint32_t mask) {
    regs.write(kStatus, arm ? 0u : value);
    regs.write(kMarker, 0u);
    std::vector<std::uint32_t> words;
    if (arm) words.insert(words.end(), {make_packet_type0(kStatus, 1), value});
    words.insert(words.end(), {make_packet_type3(Type3Opcode::WaitRegMem, 5), function,
                               kStatus, reference, mask, 0x8u,
                               make_packet_type1(kMarker, kMarker), 0xAA55AA55u, 0xAA55AA55u});
    write_words(memory, commands, words);
    const auto syncs_before = cp.statistics().coherency_syncs;
    Outcome outcome{};
    try {
      cp.execute_buffer(commands, static_cast<std::uint32_t>(words.size()));
      outcome.satisfied = regs.read(kMarker) == 0xAA55AA55u;
    } catch (const std::runtime_error&) {
      outcome.satisfied = false;  // safety poll limit: the wait never became true
      assert(regs.read(kMarker) == 0u && "nothing past an unsatisfied wait executed");
    }
    outcome.register_after = regs.read(kStatus);
    outcome.pending_cleared = (outcome.register_after & 0x80000000u) == 0u;
    outcome.syncs = cp.statistics().coherency_syncs - syncs_before;
    return outcome;
  };

  // AC6's wait: function EQUAL, reference 0, mask STATUS. Armed -> completes, one sync.
  auto o = run(true, 0x03000000u, 0x3u, 0u, 0x80000000u);
  assert(o.satisfied && o.pending_cleared && o.syncs == 1u);
  assert(o.register_after == 0x03000000u && "only the STATUS bit is cleared");
  // Nothing pending: satisfied by the idle value, no coherency sync counted.
  o = run(false, 0x00000001u, 0x3u, 0u, 0x80000000u);
  assert(o.satisfied && o.syncs == 0u);

  // Waiting for STATUS to be SET can never hold once the request is serviced.
  o = run(true, 0u, 0x3u, 0x80000000u, 0x80000000u);
  assert(!o.satisfied && o.pending_cleared && o.syncs == 1u);
  o = run(false, 0u, 0x3u, 0x80000000u, 0x80000000u);
  assert(!o.satisfied && o.syncs == 0u);

  // Every comparison function against the completed register value 0x00000005.
  // function: 0 never, 1 <, 2 <=, 3 ==, 4 !=, 5 >=, 6 >, 7 always (masked value
  // compared with the reference). Reference 5 / 4 / 6 probe each side.
  struct Case {
    std::uint32_t function, reference, mask;
    bool expect;
  };
  const Case cases[] = {
      {0u, 5u, 0xFFu, false}, {0u, 0u, 0u, false},
      {1u, 6u, 0xFFu, true},  {1u, 5u, 0xFFu, false}, {1u, 4u, 0xFFu, false},
      {2u, 5u, 0xFFu, true},  {2u, 6u, 0xFFu, true},  {2u, 4u, 0xFFu, false},
      {3u, 5u, 0xFFu, true},  {3u, 4u, 0xFFu, false},
      {4u, 4u, 0xFFu, true},  {4u, 5u, 0xFFu, false},
      {5u, 5u, 0xFFu, true},  {5u, 4u, 0xFFu, true},  {5u, 6u, 0xFFu, false},
      {6u, 4u, 0xFFu, true},  {6u, 5u, 0xFFu, false}, {6u, 6u, 0xFFu, false},
      {7u, 0xFFFFu, 0xFFu, true},
      // Masks: 0x5 & 0x4 = 4, & 0x1 = 1, & 0 = 0.
      {3u, 4u, 0x4u, true},   {3u, 5u, 0x4u, false},  {3u, 1u, 0x1u, true},
      {3u, 0u, 0x2u, true},   {3u, 1u, 0x2u, false},
      {5u, 1u, 0x1u, true},   {1u, 1u, 0x0u, true},   {1u, 0u, 0x0u, false},
      {1u, 1u, 0x2u, true},
  };
  for (const bool arm : {true, false}) {
    for (const Case& c : cases) {
      o = run(arm, 0x5u, c.function, c.reference, c.mask);
      assert(o.satisfied == c.expect && "WAIT_REG_MEM comparison on COHER_STATUS_HOST");
      assert(o.pending_cleared && o.register_after == 0x5u);
      assert(o.syncs == (arm ? 1u : 0u));
    }
  }
  // The 31-bit-set reference value with the STATUS mask: reference compared AFTER
  // masking, so a reference with bits outside the mask can never match.
  o = run(true, 0u, 0x3u, 0x80000001u, 0x80000000u);
  assert(!o.satisfied);
  regs.write(kStatus, 0u);
}

// Regression (Ace Combat 6): the title writes SCRATCH_REG1 from the command stream and
// WAIT_REG_MEMs for SCRATCH_ADDR+4 to equal it. Xenos mirrors enabled scratch
// registers into memory; without that the fence never resolves.
void test_scratch_register_writeback_satisfies_memory_wait(AddressSpace& memory,
                                                          CommandProcessor& cp,
                                                          RegisterFile& regs) {
  constexpr std::uint32_t commands = 0x01007E00;
  constexpr std::uint32_t scratch_base = 0x01214000;
  store_be32(memory, scratch_base, 0u);
  store_be32(memory, scratch_base + 4u, 0u);
  store_be32(memory, scratch_base + 8u, 0u);
  write_words(memory, commands,
              {make_packet_type0(0x01DC, 2), 0x00000006u /* regs 1 and 2 enabled */, scratch_base,
               make_packet_type0(0x0578, 1), 4u,   // SCRATCH_REG0: NOT enabled
               make_packet_type0(0x0579, 1), 1u,   // SCRATCH_REG1: enabled
               make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x13u,
               (scratch_base + 4u) | static_cast<std::uint32_t>(Endian::Swap8In32), 1u,
               0xFFFFFFFFu, 0x100u,
               make_packet_type0(0x057A, 1), 0xABCD1234u});  // SCRATCH_REG2: enabled
  const auto before = cp.statistics().scratch_writebacks;
  try {
    cp.execute_buffer(commands, 15);  // the wait must be satisfied by the write-through
  } catch (const std::exception& error) {
    std::cerr << "scratch write-back test: " << error.what() << "\n";
    assert(false && "the memory wait must be satisfied by the scratch write-through");
  }
  assert(memory.read32_be(xenon::memory::kPhysical64KBase + scratch_base + 4u) == 1u);
  assert(memory.read32_be(xenon::memory::kPhysical64KBase + scratch_base) == 0u &&
         "a scratch register whose UMSK bit is clear is not mirrored");
  assert(memory.read32_be(xenon::memory::kPhysical64KBase + scratch_base + 8u) == 0xABCD1234u);
  assert(regs.read(0x0578) == 4u && "the register itself still latches");
  assert(cp.statistics().scratch_writebacks == before + 2u);
}

// The same, with the wait inside an indirect buffer - how real D3D command streams
// place their fences. The drain must resume INSIDE the buffer at the wait, not at
// its start, and must not announce the buffer to the IR stream a second time.
void test_ring_wait_stall_inside_indirect_buffer_resumes(AddressSpace& memory,
                                                        CommandProcessor& cp,
                                                        RegisterFile& regs,
                                                        xenon::gpu::ir::Stream& stream) {
  constexpr std::uint32_t ring = 0x01006A00;
  constexpr std::uint32_t capacity = 16;
  constexpr std::uint32_t indirect = 0x01006C00;
  constexpr std::uint32_t poll_memory = 0x01213200;
  store_be32(memory, poll_memory, 0u);
  regs.write(0x350, 0u);
  regs.write(0x352, 0u);
  regs.write(0x354, 0u);
  // Indirect buffer: set regs, wait, set more regs (13 dwords).
  write_words(memory, indirect,
              {make_packet_type1(0x350, 0x351), 0x11110001u, 0x11110002u,
               make_packet_type3(Type3Opcode::WaitRegMem, 5), 0x13u,
               poll_memory | static_cast<std::uint32_t>(Endian::Swap8In32),
               0x0BADF00Du, 0xFFFFFFFFu, 0u,
               make_packet_type1(0x352, 0x353), 0x22220001u, 0x22220002u});
  // Ring: an indirect-buffer packet (3 dwords), then a register write after it.
  write_words(memory, ring,
              {make_packet_type3(Type3Opcode::IndirectBuffer, 2), indirect, 12,
               make_packet_type1(0x354, 0x355), 0x33330001u, 0x33330002u});

  const auto buffers_before = cp.statistics().indirect_buffers;
  const auto stalls_before = cp.statistics().wait_stalls;
  const auto read = cp.execute_ring(ring, capacity, 0, 6);
  assert(read == 0 && "suspended at the ring packet that holds the indirect buffer");
  assert(cp.statistics().wait_stalls == stalls_before + 1u);
  assert(regs.read(0x350) == 0x11110001u && "buffer packets before the wait ran");
  assert(regs.read(0x352) == 0u && regs.read(0x354) == 0u);

  store_be32(memory, poll_memory, 0x0BADF00Du);
  regs.write(0x350, 0u);  // would be rewritten if the buffer restarted from its top
  const auto buffers_mid = cp.statistics().indirect_buffers;
  const auto ir_before = stream.size();
  assert(cp.execute_ring(ring, capacity, read, 6) == 6);
  assert(regs.read(0x350) == 0u && "the indirect buffer must resume, not restart");
  assert(regs.read(0x352) == 0x22220001u && regs.read(0x353) == 0x22220002u);
  assert(regs.read(0x354) == 0x33330001u && "the ring continues after the buffer");
  assert(cp.statistics().indirect_buffers == buffers_mid &&
         "a resumed buffer is not counted or announced again");
  assert(buffers_mid == buffers_before + 1u);
  (void)ir_before;
}

void test_draw_ir(AddressSpace& memory, CommandProcessor& cp,
                  RegisterFile& regs, xenon::gpu::ir::Stream& stream) {
  constexpr std::uint32_t base = 0x01007000;
  constexpr std::uint32_t initiator = make_draw_initiator(
      PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);
  write_words(memory, base,
              {make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator});
  const auto before = stream.size();
  cp.execute_buffer(base, 2);
  assert(cp.statistics().draws >= 1);
  // DRAW_INDX_2 implicitly writes VGT_DRAW_INITIATOR before the normalized draw.
  assert(stream.size() == before + 2);
  const auto& command = stream.commands().back();
  assert(std::holds_alternative<xenon::gpu::ir::DrawPacket>(command));
  const auto& draw = std::get<xenon::gpu::ir::DrawPacket>(command);
  assert(draw.opcode == Type3Opcode::DrawIndx2);
  assert(draw.primitive_type == PrimitiveType::TriangleList);
  assert(draw.source == DrawSource::AutoIndex);
  assert(draw.index_count == 3);
  assert(!draw.index_buffer.valid);
  assert(draw.raw_payload.size() == 1);
  assert(draw.raw_payload[0] == initiator);
  assert(regs.read(0x21FC) == initiator);
}

void test_dma_draw_ir(AddressSpace& memory, CommandProcessor& cp,
                      RegisterFile& regs, xenon::gpu::ir::Stream& stream) {
  constexpr std::uint32_t base = 0x01007400;
  constexpr std::uint32_t index_base = 0x01400000;
  constexpr std::uint32_t initiator = make_draw_initiator(
      PrimitiveType::TriangleStrip, DrawSource::Dma, 12, IndexFormat::UInt32,
      MajorMode::Explicit, true);
  constexpr std::uint32_t dma_size =
      (static_cast<std::uint32_t>(Endian::Swap8In32) << 30) | 12u;
  constexpr std::uint32_t viz_query = 0xA5A50001u;
  write_words(memory, base,
              {make_packet_type3(Type3Opcode::DrawIndx, 4), viz_query,
               initiator, index_base, dma_size});
  const auto before = stream.size();
  cp.execute_buffer(base, 5);
  // Initiator + DMA base + DMA size register writes, then the draw.
  assert(stream.size() == before + 4);
  const auto& draw =
      std::get<xenon::gpu::ir::DrawPacket>(stream.commands().back());
  assert(draw.primitive_type == PrimitiveType::TriangleStrip);
  assert(draw.source == DrawSource::Dma);
  assert(draw.explicit_major_mode);
  assert(draw.not_eop);
  assert(draw.index_format == IndexFormat::UInt32);
  assert(draw.index_count == 12);
  assert(draw.viz_query_condition == viz_query);
  assert(draw.index_buffer.valid);
  assert(draw.index_buffer.physical_address == index_base);
  assert(draw.index_buffer.length_bytes == 48);
  assert(draw.index_buffer.index_count == 12);
  assert(draw.index_buffer.format == IndexFormat::UInt32);
  assert(draw.index_buffer.endian == Endian::Swap8In32);
  assert(regs.read(0x21FA) == index_base);
  assert(regs.read(0x21FB) == dma_size);
  assert(regs.read(0x21FC) == initiator);
}



void test_binned_draw_ir(AddressSpace& memory, CommandProcessor& cp,
                         RegisterFile& regs, xenon::gpu::ir::Stream& stream) {
  constexpr std::uint32_t base = 0x01007800;
  constexpr std::uint32_t index_base = 0x01410000;
  constexpr std::uint32_t initiator = make_draw_initiator(
      PrimitiveType::TriangleList, DrawSource::Dma, 6, IndexFormat::UInt16);
  constexpr std::uint32_t dma_size =
      (static_cast<std::uint32_t>(Endian::Swap16In32) << 30) | 6u;
  constexpr std::uint32_t bin_offset = 0x20u;
  constexpr std::uint32_t bin_base = 0x120u;
  constexpr std::uint32_t bin_size = 6u;
  constexpr std::uint64_t bin_mask = UINT64_C(0x89ABCDEF01234567);
  constexpr std::uint64_t bin_select = UINT64_C(0x76543210FEDCBA98);
  constexpr std::uint32_t viz_query = 0xABCD0001u;

  write_words(memory, base,
              {make_packet_type3(Type3Opcode::SetBinBaseOffset, 1), bin_offset,
               make_packet_type3(Type3Opcode::SetBinMask, 2),
               static_cast<std::uint32_t>(bin_mask),
               static_cast<std::uint32_t>(bin_mask >> 32),
               make_packet_type3(Type3Opcode::SetBinSelect, 2),
               static_cast<std::uint32_t>(bin_select),
               static_cast<std::uint32_t>(bin_select >> 32),
               make_packet_type3(Type3Opcode::DrawIndxBin, 6), viz_query,
               initiator, bin_base, bin_size, index_base, dma_size});

  const auto before = stream.size();
  cp.execute_buffer(base, 15);
  // Three bin-state packets + initiator/DMA implicit writes + normalized draw.
  assert(stream.size() == before + 7);
  const auto& draw =
      std::get<xenon::gpu::ir::DrawPacket>(stream.commands().back());
  assert(draw.binned);
  assert(draw.opcode == Type3Opcode::DrawIndxBin);
  assert(draw.viz_query_condition == viz_query);
  assert(draw.binning.valid);
  assert(draw.binning.base == bin_base);
  assert(draw.binning.size == bin_size);
  assert(draw.binning.base_offset == bin_offset);
  assert(draw.binning.effective_base == bin_base + bin_offset);
  assert(draw.binning.mask == bin_mask);
  assert(draw.binning.select == bin_select);
  assert(draw.index_buffer.valid);
  assert(draw.index_buffer.physical_address == index_base);
  assert(draw.index_buffer.length_bytes == 12u);
  assert(draw.index_buffer.endian == Endian::Swap16In32);
  assert(regs.read(0x21FA) == index_base);
  assert(regs.read(0x21FB) == dma_size);
  assert(regs.read(0x21FC) == initiator);

  constexpr std::uint32_t base2 = 0x01007C00;
  constexpr std::uint32_t immediate_initiator = make_draw_initiator(
      PrimitiveType::LineList, DrawSource::Immediate, 4, IndexFormat::UInt16);
  write_words(memory, base2,
              {make_packet_type3(Type3Opcode::DrawIndx2Bin, 5),
               immediate_initiator, 0x200u, 4u,
               0x00010000u, 0x00030002u});
  cp.execute_buffer(base2, 6);
  const auto& immediate_draw =
      std::get<xenon::gpu::ir::DrawPacket>(stream.commands().back());
  assert(immediate_draw.binned);
  assert(immediate_draw.binning.valid);
  assert(immediate_draw.binning.base == 0x200u);
  assert(immediate_draw.binning.size == 4u);
  assert(immediate_draw.binning.base_offset == bin_offset);
  assert(immediate_draw.immediate_index_dwords.size() == 2u);
  assert(immediate_draw.immediate_index_dwords[0] == 0x00010000u);
  assert(immediate_draw.immediate_index_dwords[1] == 0x00030002u);
}

void test_shader_loads(AddressSpace& memory, CommandProcessor& cp,
                       xenon::gpu::ir::Stream& stream) {
  constexpr std::uint32_t shader_addr = 0x01300000;
  constexpr std::uint32_t pointer_cmd = 0x01009000;
  constexpr std::uint32_t immediate_cmd = 0x0100A000;
  const std::uint32_t code[6] = {
      0x01020304, 0x11121314, 0x21222324,
      0x31323334, 0x41424344, 0x51525354,
  };
  for (std::uint32_t i = 0; i < 6; ++i) store_be32(memory, shader_addr + i * 4, code[i]);

  write_words(memory, pointer_cmd,
              {make_packet_type3(Type3Opcode::ImLoad, 2),
               shader_addr | 0u, 6u});
  const auto before_pointer = stream.size();
  cp.execute_buffer(pointer_cmd, 3);
  assert(stream.size() == before_pointer + 1);
  assert(std::holds_alternative<xenon::gpu::ir::ShaderLoad>(stream.commands().back()));
  const auto pointer_load = std::get<xenon::gpu::ir::ShaderLoad>(stream.commands().back());
  assert(!pointer_load.immediate);
  assert(pointer_load.physical_address == shader_addr);
  assert(pointer_load.program.stage() == xenon::gpu::ShaderStage::Vertex);
  assert(pointer_load.program.instruction_count() == 2);
  assert(pointer_load.program.instruction(1).words[2] == 0x51525354);

  write_words(memory, immediate_cmd,
              {make_packet_type3(Type3Opcode::ImLoadImmediate, 8),
               0u, 6u,
               code[0], code[1], code[2], code[3], code[4], code[5]});
  const auto before_immediate = stream.size();
  cp.execute_buffer(immediate_cmd, 9);
  assert(stream.size() == before_immediate + 1);
  assert(std::holds_alternative<xenon::gpu::ir::ShaderLoad>(stream.commands().back()));
  const auto immediate_load = std::get<xenon::gpu::ir::ShaderLoad>(stream.commands().back());
  assert(immediate_load.immediate);
  assert(immediate_load.program.hash() == pointer_load.program.hash());
  assert(immediate_load.program.dwords().size() == 6);

  // The same program is decoded once: titles reload the same microcode many
  // times a frame (AC6 every draw batch), and re-decoding each load kept the
  // command thread saturated at 2-4 fps.
  assert(pointer_load.decoded && immediate_load.decoded);
  assert(immediate_load.decoded.get() == pointer_load.decoded.get());
  assert(pointer_load.decoded->stage == xenon::gpu::ShaderStage::Vertex);

  // A different start slot is a different program, with its own decode.
  write_words(memory, immediate_cmd,
              {make_packet_type3(Type3Opcode::ImLoadImmediate, 8),
               0u, (1u << 16) | 6u,
               code[0], code[1], code[2], code[3], code[4], code[5]});
  cp.execute_buffer(immediate_cmd, 9);
  const auto shifted_load = std::get<xenon::gpu::ir::ShaderLoad>(stream.commands().back());
  assert(shifted_load.program.hash() != pointer_load.program.hash());
  assert(shifted_load.decoded && shifted_load.decoded.get() != pointer_load.decoded.get());
  assert(shifted_load.decoded->start_slot == 1u);

  // Reloading unchanged microcode (an IM_LOAD of the same address and size,
  // or the same immediate payload) is served from the load cache: no byte
  // swap, hash or decode, and the same program and decode as before.
  {
    const auto hits = cp.statistics().shader_load_cache_hits;
    const auto misses = cp.statistics().shader_load_cache_misses;
    cp.execute_buffer(pointer_cmd, 3);
    const auto reload = std::get<xenon::gpu::ir::ShaderLoad>(stream.commands().back());
    assert(cp.statistics().shader_load_cache_hits == hits + 1u);
    assert(cp.statistics().shader_load_cache_misses == misses);
    assert(reload.program.hash() == pointer_load.program.hash());
    assert(reload.program.dwords().size() == 6u && reload.program.dwords()[2] == 0x21222324u);
    assert(reload.decoded.get() == pointer_load.decoded.get());
    assert(cp.active_vertex_program() && cp.active_vertex_program()->hash() == reload.program.hash());

    write_words(memory, immediate_cmd,
                {make_packet_type3(Type3Opcode::ImLoadImmediate, 8),
                 0u, 6u,
                 code[0], code[1], code[2], code[3], code[4], code[5]});
    cp.execute_buffer(immediate_cmd, 9);
    assert(cp.statistics().shader_load_cache_hits == hits + 2u);
    const auto again = std::get<xenon::gpu::ir::ShaderLoad>(stream.commands().back());
    assert(again.program.hash() == pointer_load.program.hash());

    // One changed microcode word: a miss with a new hash, program and decode.
    store_be32(memory, shader_addr + 8u, 0xDEADBEEFu);
    cp.execute_buffer(pointer_cmd, 3);
    const auto changed = std::get<xenon::gpu::ir::ShaderLoad>(stream.commands().back());
    assert(cp.statistics().shader_load_cache_misses == misses + 1u);
    assert(changed.program.hash() != pointer_load.program.hash());
    assert(changed.program.dwords()[2] == 0xDEADBEEFu);
    assert(changed.decoded.get() != pointer_load.decoded.get());
    assert(cp.active_vertex_program()->hash() == changed.program.hash());
    // The hash is exactly what a fresh program over the same words produces.
    const std::array<std::uint32_t, 6> changed_code = {
        0x01020304, 0x11121314, 0xDEADBEEFu, 0x31323334, 0x41424344, 0x51525354};
    assert(changed.program.hash() ==
           xenon::gpu::ShaderProgram(xenon::gpu::ShaderStage::Vertex, changed_code, 0).hash());
    // Putting the word back finds the original program again (rebuilt: the
    // cached entry held the changed bytes), with the original hash.
    store_be32(memory, shader_addr + 8u, code[2]);
    cp.execute_buffer(pointer_cmd, 3);
    const auto restored = std::get<xenon::gpu::ir::ShaderLoad>(stream.commands().back());
    assert(restored.program.hash() == pointer_load.program.hash());
    assert(restored.decoded.get() == pointer_load.decoded.get());
    // A different size at the same address is a different load.
    write_words(memory, pointer_cmd,
                {make_packet_type3(Type3Opcode::ImLoad, 2), shader_addr | 0u, 3u});
    cp.execute_buffer(pointer_cmd, 3);
    const auto shorter = std::get<xenon::gpu::ir::ShaderLoad>(stream.commands().back());
    assert(shorter.program.dwords().size() == 3u);
    assert(shorter.program.hash() != pointer_load.program.hash());
  }
}


void test_shader_partition_state(AddressSpace& memory, CommandProcessor& cp) {
  constexpr std::uint32_t commands = 0x0100A800;
  constexpr std::uint32_t raw = (5u << 29u) | (0x345u << 16u) | 0x123u;
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::SetShaderBases, 1), raw});
  const auto before = cp.statistics().shader_base_packets;
  cp.execute_buffer(commands, 2);
  const auto& state = cp.shader_partition();
  assert(state.raw == raw);
  assert(state.instruction_store_size_code == 5u);
  assert(state.vertex_start == 0x345u);
  assert(state.pixel_start == 0x123u);
  assert(cp.statistics().shader_base_packets == before + 1u);
}

void test_im_store_round_trip(AddressSpace& memory, CommandProcessor& cp,
                              xenon::gpu::ir::Stream& stream) {
  constexpr std::uint32_t commands = 0x0100AA00;
  constexpr std::uint32_t restore_commands = 0x0100AB00;
  constexpr std::uint32_t shader_shadow = 0x01310000;
  constexpr std::uint32_t metadata = 0x01311000;
  constexpr std::uint32_t start_slot = 7u;
  const std::array<std::uint32_t, 6> code = {
      0x01020304u, 0x11121314u, 0x21222324u,
      0x31323334u, 0x41424344u, 0x51525354u,
  };
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::ImLoadImmediate, 8),
               0u, (start_slot << 16u) | 6u,
               code[0], code[1], code[2], code[3], code[4], code[5],
               make_packet_type3(Type3Opcode::ImStore, 2),
               shader_shadow | 0u, metadata});
  const auto before_packets = cp.statistics().shader_store_packets;
  const auto before_dwords = cp.statistics().shader_store_dwords;
  cp.execute_buffer(commands, 12);
  for (std::uint32_t i = 0; i < code.size(); ++i) {
    assert(load_physical_be32(memory, shader_shadow + i * 4u) == code[i]);
  }
  assert(load_physical_be32(memory, metadata) ==
         ((start_slot << 16u) | 6u));
  assert(cp.statistics().shader_store_packets == before_packets + 1u);
  assert(cp.statistics().shader_store_dwords == before_dwords + 6u);

  write_words(memory, restore_commands,
              {make_packet_type3(Type3Opcode::ImLoad, 2),
               shader_shadow | 0u, (start_slot << 16u) | 6u});
  const auto before_restore = stream.size();
  cp.execute_buffer(restore_commands, 3);
  assert(stream.size() == before_restore + 1u);
  const auto& restore =
      std::get<xenon::gpu::ir::ShaderLoad>(stream.commands().back());
  assert(restore.program.stage() == xenon::gpu::ShaderStage::Vertex);
  assert(restore.program.start_slot() == start_slot);
  assert(restore.program.dwords().size() == code.size());
  for (std::uint32_t i = 0; i < code.size(); ++i) {
    assert(restore.program.dwords()[i] == code[i]);
  }
}

// INVALIDATE_STATE makes the GPU forget cached state pointers; it unloads no
// shader. Every draw after one runs with the shaders loaded before it.
void test_invalidate_state_keeps_shaders(AddressSpace& memory, CommandProcessor& cp,
                                         xenon::gpu::ir::Stream& stream) {
  constexpr std::uint32_t commands = 0x0100AC00;
  constexpr std::uint32_t initiator = make_draw_initiator(
      PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);
  const auto last_draw = [&]() -> const xenon::gpu::ir::DrawPacket& {
    return std::get<xenon::gpu::ir::DrawPacket>(stream.commands().back());
  };
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::ImLoadImmediate, 5),
               0u, 3u, 0x01020304u, 0x11121314u, 0x21222324u,
               make_packet_type3(Type3Opcode::ImLoadImmediate, 5),
               1u, 3u, 0x31323334u, 0x41424344u, 0x51525354u,
               make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator});
  cp.execute_buffer(commands, 14);
  const auto vertex = last_draw().vertex_shader;
  const auto pixel = last_draw().pixel_shader;
  assert(vertex.valid && pixel.valid);

  // Bits 0x100 and 0x200 name the vertex and pixel instruction pointers;
  // 0x7FFF is what Direct3D sends.
  const std::array<std::array<std::uint32_t, 2>, 5> masks{
      {{0x100u, 1u}, {0x200u, 1u}, {0x300u, 2u}, {0x7FFFu, 2u}, {0x0FFu, 0u}}};
  for (const auto& [mask, stages] : masks) {
    const auto before = cp.statistics();
    write_words(memory, commands,
                {make_packet_type3(Type3Opcode::InvalidateState, 1), mask,
                 make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator});
    cp.execute_buffer(commands, 4);
    assert(last_draw().vertex_shader.valid && last_draw().vertex_shader.hash == vertex.hash);
    assert(last_draw().pixel_shader.valid && last_draw().pixel_shader.hash == pixel.hash);
    assert(cp.statistics().invalidate_state_packets == before.invalidate_state_packets + 1u);
    assert(cp.statistics().shader_invalidations == before.shader_invalidations + stages);
  }

  // A load after the packet replaces its own stage only, as at any other time.
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::InvalidateState, 1), 0x7FFFu,
               make_packet_type3(Type3Opcode::ImLoadImmediate, 5),
               1u, 3u, 0x61626364u, 0x71727374u, 0x01828384u,
               make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator});
  cp.execute_buffer(commands, 10);
  assert(last_draw().vertex_shader.valid && last_draw().vertex_shader.hash == vertex.hash);
  assert(last_draw().pixel_shader.valid && last_draw().pixel_shader.hash != pixel.hash);

  // The instruction store still holds the microcode, so it can be saved.
  constexpr std::uint32_t shadow = 0x0100AE00;
  constexpr std::uint32_t metadata = 0x0100AE40;
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::InvalidateState, 1), 0x7FFFu,
               make_packet_type3(Type3Opcode::ImStore, 2), shadow | 0u, metadata});
  const auto stores = cp.statistics().shader_store_packets;
  cp.execute_buffer(commands, 5);
  assert(cp.statistics().shader_store_packets == stores + 1u);
  assert(load_physical_be32(memory, shadow) == 0x01020304u);
}

// Direct3D ends a command segment wherever the stream happens to be: it sends
// INVALIDATE_STATE 0x7FFF and its fences, and the draws carry on in the next
// buffer without loading the shaders again. Ace Combat 6's scene downscale and
// glow chain lost their draws there, and the frame came out as blocks or white.
void test_segment_break_between_shader_load_and_draws() {
  AddressSpace memory;
  assert(memory.initialize());
  RegisterFile regs;
  xenon::gpu::ir::Stream stream;
  CommandProcessor cp(memory, regs, stream);
  constexpr std::uint32_t ring = 0x01000000, first = 0x01010000, second = 0x01020000;
  constexpr std::uint32_t fence = 0x01030000;
  const auto swap = static_cast<std::uint32_t>(Endian::Swap8In32);
  constexpr std::uint32_t initiator = make_draw_initiator(
      PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);
  write_words(memory, first,
              {make_packet_type3(Type3Opcode::ImLoadImmediate, 5),
               1u, 3u, 0x31323334u, 0x41424344u, 0x51525354u,
               make_packet_type3(Type3Opcode::ImLoadImmediate, 5),
               0u, 3u, 0x01020304u, 0x11121314u, 0x21222324u,
               make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator,
               make_packet_type3(Type3Opcode::InvalidateState, 1), 0x7FFFu,
               make_packet_type3(Type3Opcode::EventWriteShaderDone, 3), 0x6u, fence | swap, 1u,
               make_packet_type3(Type3Opcode::EventWriteShaderDone, 3), 0x6u, (fence + 4u) | swap,
               1u});
  write_words(memory, second,
              {make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator,
               make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator,
               make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator});
  write_words(memory, ring,
              {make_packet_type3(Type3Opcode::IndirectBuffer, 2), first, 24u,
               make_packet_type3(Type3Opcode::IndirectBuffer, 2), second, 6u});
  assert(cp.execute_ring(ring, 64, 0, 6) == 6u);
  std::vector<xenon::gpu::ir::DrawPacket> draws;
  for (const auto& command : stream.commands())
    if (const auto* draw = std::get_if<xenon::gpu::ir::DrawPacket>(&command))
      draws.push_back(*draw);
  assert(draws.size() == 4u);
  for (const auto& draw : draws) {
    assert(draw.vertex_shader.valid && draw.vertex_shader.hash == draws[0].vertex_shader.hash);
    assert(draw.pixel_shader.valid && draw.pixel_shader.hash == draws[0].pixel_shader.hash);
  }
}

// With the frame history on, each draw and buffer the command processor reads
// is on record, and one the backend leaves out is named with its reason.
void test_history_names_draws_the_backend_left_out() {
  auto& history = xenon::gpu::post_pass_history();
  const bool was_enabled = xenon::gpu::post_pass_history_enabled();
  history.clear();
  AddressSpace memory;
  assert(memory.initialize());
  RegisterFile regs;
  xenon::gpu::ir::Stream stream;
  CommandProcessor cp(memory, regs, stream);
  constexpr std::uint32_t ring = 0x01000000, buffer = 0x01010000;
  constexpr std::uint32_t initiator = make_draw_initiator(
      PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);
  write_words(memory, buffer,
              {make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator,
               make_packet_type3(Type3Opcode::ImLoadImmediate, 5),
               0u, 3u, 0x01020304u, 0x11121314u, 0x21222324u,
               make_packet_type3(Type3Opcode::ImLoadImmediate, 5),
               1u, 3u, 0x31323334u, 0x41424344u, 0x51525354u,
               make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator});
  write_words(memory, ring, {make_packet_type3(Type3Opcode::IndirectBuffer, 2), buffer, 16u});

  // Off: nothing is kept.
  xenon::gpu::set_post_pass_history_enabled(false);
  assert(cp.execute_ring(ring, 64, 0, 3) == 3u);
  assert(history.report().size() == 1u);

  xenon::gpu::set_post_pass_history_enabled(true);
  stream.clear();
  cp.reset();
  assert(cp.execute_ring(ring, 64, 0, 3) == 3u);
  // The backend's side: ids are the draws' register generations.
  std::size_t draws = 0;
  for (const auto& command : stream.commands()) {
    const auto* draw = std::get_if<xenon::gpu::ir::DrawPacket>(&command);
    if (!draw) continue;
    ++draws;
    history.finished_draw(draw->register_generation,
                          draw->vertex_shader.valid ? "" : "no shader");
  }
  assert(draws == 2u);
  history.end_frame();
  const auto lines = history.report();
  xenon::gpu::set_post_pass_history_enabled(was_enabled);
  history.clear();
  const auto count = [&](const char* part) {
    return std::count_if(lines.begin(), lines.end(), [&](const std::string& line) {
      return line.find(part) != std::string::npos;
    });
  };
  assert(lines[1].find("1 draw(s) the command processor saw were NOT DRAWN") == 0u);
  assert(lines[2].find("not drawn [f0 x1] vs=none ps=none") == 0u);
  assert(lines[2].find("at=01010000: no shader") != std::string::npos);
  assert(lines[3] == "commands f0: 1 buffer(s), 2 draw(s): 1 drawn, 1 not drawn");
  assert(count("f0 buffer 01010000 dwords=16 hash=") == 1);
  // The second draw's packet starts 14 dwords in.
  assert(count("f0 draw 01010038 ") == 1);
  assert(count("CHANGED") == 0 && count("not read to its end") == 0);
}

void test_draw_shader_bindings(AddressSpace& memory, CommandProcessor& cp,
                               xenon::gpu::ir::Stream& stream) {
  constexpr std::uint32_t base = 0x0100C000;
  constexpr std::uint32_t vs0 = 0x01020304u;
  constexpr std::uint32_t vs1 = 0x11121314u;
  constexpr std::uint32_t vs2 = 0x21222324u;
  constexpr std::uint32_t ps0 = 0x31323334u;
  constexpr std::uint32_t ps1 = 0x41424344u;
  constexpr std::uint32_t ps2 = 0x51525354u;
  constexpr std::uint32_t initiator = make_draw_initiator(
      PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);

  write_words(memory, base,
              {make_packet_type3(Type3Opcode::ImLoadImmediate, 5),
               0u, 3u, vs0, vs1, vs2,
               make_packet_type3(Type3Opcode::ImLoadImmediate, 5),
               1u, 3u, ps0, ps1, ps2,
               make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator});

  const auto before = stream.size();
  cp.execute_buffer(base, 14);
  assert(stream.size() == before + 4);
  const auto& vs_load =
      std::get<xenon::gpu::ir::ShaderLoad>(stream.commands()[before]);
  const auto& ps_load =
      std::get<xenon::gpu::ir::ShaderLoad>(stream.commands()[before + 1]);
  const auto& draw =
      std::get<xenon::gpu::ir::DrawPacket>(stream.commands().back());
  assert(vs_load.program.stage() == xenon::gpu::ShaderStage::Vertex);
  assert(ps_load.program.stage() == xenon::gpu::ShaderStage::Pixel);
  assert(draw.vertex_shader.valid);
  assert(draw.pixel_shader.valid);
  assert(draw.vertex_shader.hash == vs_load.program.hash());
  assert(draw.pixel_shader.hash == ps_load.program.hash());
  assert(draw.vertex_shader.start_slot == 0);
  assert(draw.pixel_shader.start_slot == 0);
}

void test_immediate_draw_ir(AddressSpace& memory, CommandProcessor& cp,
                            xenon::gpu::ir::Stream& stream) {
  constexpr std::uint32_t base = 0x0100D000;
  constexpr std::uint32_t initiator = make_draw_initiator(
      PrimitiveType::LineList, DrawSource::Immediate, 4, IndexFormat::UInt16);
  write_words(memory, base,
              {make_packet_type3(Type3Opcode::DrawIndx2, 3), initiator,
               0x00010000u, 0x00030002u});
  const auto before = stream.size();
  cp.execute_buffer(base, 4);
  assert(stream.size() == before + 2);
  const auto& draw =
      std::get<xenon::gpu::ir::DrawPacket>(stream.commands().back());
  assert(draw.source == DrawSource::Immediate);
  assert(draw.index_count == 4);
  assert(draw.immediate_index_dwords.size() == 2);
  assert(draw.immediate_index_dwords[0] == 0x00010000u);
  assert(draw.immediate_index_dwords[1] == 0x00030002u);
}

void test_shader_control_flow_unpack() {
  const std::uint32_t a0 = 0x123u | (5u << 12) | (1u << 15) | (0xABCu << 16);
  const std::uint16_t a1 = static_cast<std::uint16_t>(
      (1u << 11) | (static_cast<std::uint16_t>(xenon::gpu::ControlFlowOpcode::Exec) << 12));
  const std::uint32_t b0 = 0x456u | (3u << 12) | (0x135u << 16);
  const std::uint16_t b1 = static_cast<std::uint16_t>(
      static_cast<std::uint16_t>(xenon::gpu::ControlFlowOpcode::ExecEnd) << 12);
  const std::uint32_t packed[3] = {
      a0,
      std::uint32_t(a1) | ((b0 & 0xFFFFu) << 16),
      (b0 >> 16) | (std::uint32_t(b1) << 16),
  };
  xenon::gpu::ShaderProgram program(xenon::gpu::ShaderStage::Vertex, packed);
  const auto pair = program.control_flow_pair(0);
  const auto& a = pair.instructions[0];
  const auto& b = pair.instructions[1];
  assert(a.opcode == xenon::gpu::ControlFlowOpcode::Exec);
  assert(a.exec_address() == 0x123);
  assert(a.exec_count() == 5);
  assert(a.exec_yield());
  assert(a.exec_sequence() == 0xABC);
  assert(a.absolute_addressing());
  assert(b.opcode == xenon::gpu::ControlFlowOpcode::ExecEnd);
  assert(b.exec_address() == 0x456);
  assert(b.exec_count() == 3);
  assert(b.exec_sequence() == 0x135);
  assert(!b.absolute_addressing());
}

void test_edram() {
  xenon::gpu::Edram edram;
  assert(edram.bytes().size() == 10u * 1024u * 1024u);
  assert(edram.tile_address(xenon::gpu::Edram::kTileCount) == 0);
  const std::byte data[4] = {std::byte{0x11}, std::byte{0x22},
                             std::byte{0x33}, std::byte{0x44}};
  edram.write(xenon::gpu::Edram::kSize - 2u, data);
  assert(edram.read8(xenon::gpu::Edram::kSize - 2u) == 0x11);
  assert(edram.read8(xenon::gpu::Edram::kSize - 1u) == 0x22);
  assert(edram.read8(0) == 0x33);
  assert(edram.read8(1) == 0x44);
  edram.clear(xenon::gpu::Edram::kSize - 1u, 3u, 0xAA);
  assert(edram.read8(xenon::gpu::Edram::kSize - 1u) == 0xAA);
  assert(edram.read8(0) == 0xAA);
  assert(edram.read8(1) == 0xAA);
}

void test_graphics_system_backend(AddressSpace& memory) {
  xenon::gpu::GraphicsSystem graphics(memory);
  constexpr std::uint32_t base = 0x0100B000;
  constexpr std::uint32_t initiator = make_draw_initiator(
      PrimitiveType::TriangleStrip, DrawSource::AutoIndex, 6);
  write_words(memory, base,
              {make_packet_type0(0x44, 1), 0x12345678,
               make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator});
  graphics.submit_buffer(base, 4);
  xenon::gpu::NullBackend backend;
  const auto pending = graphics.stream().size();
  graphics.execute_ir(backend);
  assert(backend.command_count() == pending);
  assert(backend.command_count() == 3);
  const auto counters = backend.performance_counters();
  assert(counters.submissions == 1);
  assert(counters.commands == 3);
  assert(counters.draws == 1);
  assert(graphics.stream().size() == 0);
  assert(graphics.registers().read(0x44) == 0x12345678);
  // Part 7 of the AC6 Runtime Readiness pass: the Backend base class default
  // (NullBackend does not override it) must report a real, honest zero -
  // not because a title triggered nothing unsupported, but because a
  // backend with no telemetry of its own must never fabricate a nonzero-
  // looking-clean total either.
  const auto unsupported = backend.unsupported_counters();
  assert(unsupported.total() == 0u);
  // Part 9: same honest-default requirement for shader coverage.
  const auto coverage = backend.shader_coverage();
  assert(coverage.shaders_discovered == 0u);
  assert(coverage.translation_failures == 0u);
  assert(coverage.cache_hits == 0u && coverage.cache_misses == 0u);
}

void test_frontend_capture_replay(AddressSpace& memory) {
  xenon::gpu::GraphicsSystem graphics(memory);
  constexpr std::uint32_t base = 0x0100B800;
  constexpr std::uint32_t initiator = make_draw_initiator(
      PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);
  write_words(memory, base,
              {make_packet_type0(0x50, 1), 0xCAFED00Du,
               make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator});

  const auto stream_before = graphics.stream().size();
  const auto capture = graphics.capture_buffer(base, 4);
  assert(capture.source ==
         xenon::gpu::FrontendSubmissionCapture::Source::Buffer);
  assert(capture.physical_address == base);
  assert(capture.dword_count == 4u);
  assert(capture.initial_registers.values[0x50] == 0u);
  assert(capture.final_registers.values[0x50] == 0xCAFED00Du);
  assert(capture.commands.size() == 3u);
  assert(graphics.stream().size() == stream_before + capture.commands.size());

  xenon::gpu::NullBackend replay_backend;
  graphics.replay_capture(replay_backend, capture);
  assert(replay_backend.command_count() ==
         RegisterFile::kRegisterCount + capture.commands.size());
  // Replay is a backend/debug operation and must not consume the live pending
  // stream that will still be executed normally by the runtime.
  assert(graphics.stream().size() == stream_before + capture.commands.size());
}


void test_portable_capture_round_trip(AddressSpace& memory) {
  xenon::gpu::GraphicsSystem graphics(memory);
  xenon::gpu::NullBackend backend;
  constexpr std::uint32_t shader_cmd = 0x0100C000;
  constexpr std::uint32_t capture_cmd = 0x0100C100;
  constexpr std::uint32_t side_effect = 0x01420000;
  constexpr std::uint32_t vertex_data = 0x01421000;
  constexpr std::uint32_t fetch_register =
      xenon::gpu::ResourceStateTracker::kFetchConstantBase + 3u * 6u + 2u * 2u;
  const std::uint32_t shader_code[3] = {0x01020304u, 0x11121314u, 0x21222324u};

  write_words(memory, shader_cmd,
              {make_packet_type3(Type3Opcode::ImLoadImmediate, 5),
               0u, 3u, shader_code[0], shader_code[1], shader_code[2]});
  graphics.submit_buffer(shader_cmd, 6u);

  constexpr std::uint32_t initiator = make_draw_initiator(
      PrimitiveType::TriangleList, DrawSource::AutoIndex, 3);
  std::array<std::byte, 64u * 4u> vertex_bytes{};
  for (std::size_t i = 0; i < vertex_bytes.size(); ++i)
    vertex_bytes[i] = static_cast<std::byte>(i & 0xFFu);
  assert(memory.write_physical(vertex_data, vertex_bytes));
  write_words(memory, capture_cmd,
              {make_packet_type3(Type3Opcode::MemWrite, 2),
               side_effect, 0xA1B2C3D4u,
               make_packet_type0(fetch_register, 2),
               3u | vertex_data, 64u << 2u,
               make_packet_type3(Type3Opcode::DrawIndx2, 1), initiator});
  graphics.edram().write8(0x1234u, 0x5Au);

  xenon::gpu::PortableSubmissionCapture capture;
  std::string error;
  assert(graphics.capture_portable_buffer(backend, capture_cmd, 8u, capture, &error));
  assert(error.empty());
  assert(capture.complete);
  assert(capture.frontend.initial_vertex_program.has_value());
  assert(capture.frontend.initial_vertex_program->hash() != 0u);
  assert(capture.edram.size() == xenon::gpu::Edram::kSize);
  assert(capture.edram[0x1234u] == std::byte{0x5A});
  assert(load_le32_physical(memory, side_effect) == 0xA1B2C3D4u);

  bool found_side_effect = false;
  bool found_command_stream = false;
  bool found_vertex_data = false;
  for (const auto& range : capture.physical_ranges) {
    const auto begin = range.physical_address;
    const auto end = std::uint64_t(begin) + range.bytes.size();
    if (side_effect >= begin && std::uint64_t(side_effect) + 4u <= end)
      found_side_effect = true;
    if (capture_cmd >= begin && std::uint64_t(capture_cmd) + 32u <= end)
      found_command_stream = true;
    if (vertex_data >= begin &&
        std::uint64_t(vertex_data) + vertex_bytes.size() <= end)
      found_vertex_data = true;
  }
  assert(found_side_effect);
  assert(found_command_stream);
  assert(found_vertex_data);

  const auto path = std::filesystem::temp_directory_path() /
                    "xenon_gpu_portable_capture_test.xgcap";
  std::error_code cleanup_error;  // a scanner may briefly hold the file
  std::filesystem::remove(path, cleanup_error);
  assert(xenon::gpu::save_portable_capture(capture, path, &error));
  assert(error.empty());
  const auto loaded = xenon::gpu::load_portable_capture(path, &error);
  assert(loaded.has_value());
  assert(error.empty());
  assert(loaded->frontend.initial_vertex_program.has_value());
  assert(loaded->frontend.initial_vertex_program->hash() ==
         capture.frontend.initial_vertex_program->hash());
  assert(loaded->physical_byte_count() == capture.physical_byte_count());
  assert(loaded->edram == capture.edram);

  store_le32(memory, side_effect, 0u);
  graphics.edram().write8(0x1234u, 0u);
  xenon::gpu::NullBackend replay_backend;
  assert(graphics.replay_portable_capture(replay_backend, *loaded, &error));
  assert(error.empty());
  assert(load_le32_physical(memory, side_effect) == 0xA1B2C3D4u);
  assert(graphics.edram().read8(0x1234u) == 0x5Au);
  assert(replay_backend.command_count() ==
         RegisterFile::kRegisterCount + loaded->frontend.commands.size() + 1u);
  std::filesystem::remove(path, cleanup_error);
}

void test_frontend_ring_capture(AddressSpace& memory) {
  xenon::gpu::GraphicsSystem graphics(memory);
  constexpr std::uint32_t ring = 0x0100BC00;
  constexpr std::uint32_t capacity = 8;
  store_be32(memory, ring + 6u * 4u, make_packet_type1(0x60, 0x61));
  store_be32(memory, ring + 7u * 4u, 0x11112222u);
  store_be32(memory, ring + 0u * 4u, 0x33334444u);
  store_be32(memory, ring + 1u * 4u, make_packet_type2());

  const auto capture = graphics.capture_ring(ring, capacity, 6u, 2u);
  assert(capture.source ==
         xenon::gpu::FrontendSubmissionCapture::Source::Ring);
  assert(capture.capacity_dwords == capacity);
  assert(capture.read_index == 6u);
  assert(capture.write_index == 2u);
  assert(capture.resulting_read_index == 2u);
  assert(capture.final_registers.values[0x60] == 0x11112222u);
  assert(capture.final_registers.values[0x61] == 0x33334444u);
  assert(capture.commands.size() == 2u);
}

void test_gpu_unsupported_counters_total() {
  xenon::gpu::GpuUnsupportedCounters counters{};
  counters.unknown_packets = 1;
  counters.unknown_registers = 2;
  counters.unsupported_fetch_formats = 3;
  counters.unsupported_texture_formats = 4;
  counters.unsupported_sampler_behaviors = 5;
  counters.unsupported_shader_instructions = 6;
  counters.unsupported_shader_features = 7;
  counters.unhandled_resolve_modes = 8;
  counters.unhandled_depth_stencil_paths = 9;
  counters.unexpected_ownership_transitions = 10;
  counters.failed_resource_barriers = 11;
  counters.fallback_shader_uses = 12;
  counters.unsupported_blend_states = 13;
  assert(counters.total() == 91u);  // 1+2+...+13
}

void test_truncation_fault(AddressSpace& memory, CommandProcessor& cp) {
  constexpr std::uint32_t base = 0x01008000;
  store_be32(memory, base, make_packet_type0(0x100, 2));
  bool threw = false;
  try {
    cp.execute_buffer(base, 1);
  } catch (const std::runtime_error&) {
    threw = true;
  }
  assert(threw);
}

// Part 7 of the AC6 Runtime Readiness pass ("GPU capability / silent
// fallback audit"): a register index outside RegisterFile::kRegisterCount
// must be observable in Statistics::unknown_register_writes even though
// emit_register_write() still throws for it (a deliberate, pre-existing
// hard-fail this pass does not change - see command_processor.cpp).
void test_unknown_register_write_is_counted(AddressSpace& memory, CommandProcessor& cp) {
  constexpr std::uint32_t base = 0x01009000;
  constexpr std::uint32_t out_of_range_register = RegisterFile::kRegisterCount;
  write_words(memory, base,
             {make_packet_type0(out_of_range_register, 1), 0xDEADBEEFu});
  const auto before = cp.statistics().unknown_register_writes;
  bool threw = false;
  try {
    cp.execute_buffer(base, 2);
  } catch (const std::out_of_range&) {
    threw = true;
  }
  assert(threw && "an out-of-range register index must still fail loudly");
  assert(cp.statistics().unknown_register_writes == before + 1u);
}

// Regression (AC6 logs were full of "unhandled GPU command variant"): the
// semantic IR variants are records of packets the command processor already
// executed, so the backend has nothing left to do for them. Recognized
// packets the command processor never executed used to be emitted with the
// same variants, so the two could not be told apart. They now arrive as an
// unlowered Type3Packet and are counted.
void test_unexecuted_packets_are_unlowered(AddressSpace& memory, CommandProcessor& cp,
                                           xenon::gpu::ir::Stream& stream) {
  constexpr std::uint32_t commands = 0x0100A000;
  write_words(memory, commands,
              {make_packet_type3(Type3Opcode::EventWrite, 1), 0x00000016u,
               make_packet_type3(Type3Opcode::Nop, 1), 0x12345678u,
               make_packet_type3(Type3Opcode::WaitForIdle, 1), 0u,
               make_packet_type3(Type3Opcode::EventWriteZPassDone, 1), 0u,
               make_packet_type3(Type3Opcode::ContextUpdate, 1), 0u});
  const auto before = cp.statistics().unexecuted_packets;
  const auto first = stream.size();
  cp.execute_buffer(commands, 10);
  assert(cp.statistics().unexecuted_packets == before + 3u);

  std::vector<const xenon::gpu::ir::Command*> emitted;
  for (std::size_t i = first; i < stream.size(); ++i) {
    const auto& command = stream.commands()[i];
    if (!std::holds_alternative<xenon::gpu::ir::RegisterWrite>(command)) emitted.push_back(&command);
  }
  assert(emitted.size() == 5u);
  const auto* event = std::get_if<xenon::gpu::ir::EventPacket>(emitted[0]);
  assert(event && event->opcode == Type3Opcode::EventWrite && "an executed packet keeps its record");
  const Type3Opcode unlowered[] = {Type3Opcode::Nop, Type3Opcode::WaitForIdle,
                                   Type3Opcode::EventWriteZPassDone, Type3Opcode::ContextUpdate};
  for (std::size_t i = 0; i < 4u; ++i) {
    const auto* packet = std::get_if<xenon::gpu::ir::Type3Packet>(emitted[i + 1u]);
    assert(packet && packet->opcode == unlowered[i] && packet->payload.size() == 1u);
  }
}

}  // namespace

// Command batches handed to the backend come back to a pool, and the next
// batch reuses that storage instead of growing a vector from empty.
void test_command_buffers_are_reused() {
  namespace gir = xenon::gpu::ir;
  gir::CommandBufferPool pool;
  assert(pool.acquire().capacity() == 0u);
  gir::Stream stream;
  for (std::uint32_t i = 0; i < 100u; ++i) stream.emit(gir::RegisterWrite{i, i});
  auto batch = stream.take(pool.acquire());
  assert(batch.size() == 100u && stream.size() == 0u);
  const auto* storage = batch.data();
  const auto capacity = batch.capacity();
  pool.release(std::move(batch));
  assert(pool.kept() == 1u);
  // The next batch is filled into the same storage, emptied.
  for (std::uint32_t i = 0; i < 3u; ++i) stream.emit(gir::RegisterWrite{i, i});
  auto first = stream.take(pool.acquire());
  assert(first.size() == 3u && pool.kept() == 0u);
  assert(stream.commands().data() == storage && stream.commands().capacity() == capacity &&
         stream.size() == 0u);
  // A bounded number of buffers is kept; empty vectors are not.
  for (int i = 0; i < 8; ++i) {
    std::vector<gir::Command> spare;
    spare.reserve(4);
    pool.release(std::move(spare));
  }
  pool.release(std::vector<gir::Command>{});
  assert(pool.kept() == 8u);
  // Regression: as many batches as the backend queue holds in AC6 flight (16,
  // plus one being filled and one being consumed) all get their storage back;
  // the pool kept 4, so the rest grew new vectors.
  gir::CommandBufferPool deep;
  std::vector<std::vector<gir::Command>> in_flight(18);
  for (auto& commands : in_flight) commands.reserve(4);
  for (auto& commands : in_flight) deep.release(std::move(commands));
  for (std::size_t i = 0; i < in_flight.size(); ++i) assert(deep.acquire().capacity() >= 4u);
  // The number kept stays bounded.
  for (std::size_t i = 0; i < gir::CommandBufferPool::kKept + 8u; ++i) {
    std::vector<gir::Command> spare;
    spare.reserve(4);
    deep.release(std::move(spare));
  }
  assert(deep.kept() == gir::CommandBufferPool::kKept);
  std::cout << "  [ok] command batches reuse their storage\n";
}

int main() {
  test_headers();
  test_command_buffers_are_reused();
  test_gpu_unsupported_counters_total();

  AddressSpace memory;
  assert(memory.initialize());
  RegisterFile regs;
  xenon::gpu::ir::Stream stream;
  CommandProcessor cp(memory, regs, stream);

  test_register_packets(memory, cp, regs);
  test_constants(memory, cp, regs);
  test_type3_predication(memory, cp, regs, stream);
  test_load_constant_context(memory, cp, regs);
  test_pm4_reg_rmw(memory, cp, regs);
  test_pm4_reg_to_mem(memory, cp, regs);
  test_pm4_reg_to_mem_loop(memory, cp, regs);
  test_pm4_cond_exec(memory, cp, regs);
  test_pm4_cond_write(memory, cp, regs);
  test_pm4_wait_reg_mem(memory, cp);
  test_wait_barriers_say_what_they_poll();
  test_waits_already_met_are_counted();
  test_pm4_compact_register_waits(memory, cp, regs);
  test_load_alu_constant(memory, cp, regs);
  test_event_write_and_fences(memory, cp, regs);
  test_event_extent(memory, cp, regs);
  test_visibility_queries(memory, cp, regs);
  test_interrupt_dispatch(memory, cp);
  test_sync_points_mark_cpu_handoffs(memory, cp);
  test_mem_write(memory, cp);
  test_unexecuted_packets_are_unlowered(memory, cp, stream);
  test_indirect_buffer(memory, cp, regs);
  test_ring_wrap(memory, cp, regs);
  test_payload_fetch_across_ring_wrap_and_ir_payload();
  test_constant_packets_record_register_runs();
  test_constant_packet_out_of_range_keeps_prefix();
  bench_frontend_set_constant_decode();
  test_drains_reading_command_memory(memory, cp);
  for (const bool backend_thread : {false, true}) {
    test_ring_effects_follow_the_work_before_them(backend_thread);
    test_front_buffer_swap_follows_the_work_before_it(backend_thread);
    test_live_frame_capture_records_whole_frames(backend_thread);
    test_live_frame_capture_follows_memory_rewrites(backend_thread);
    test_temporal_frames_end_at_the_front_buffer_swap(backend_thread);
    test_backend_thread_matches_inline_execution(backend_thread);
    test_deferred_writes_reach_frontend_reads(backend_thread);
  }
  test_backend_thread_streams_draws_while_decoding();
  test_gpu_publication_faults_withhold_completion();
  test_short_drains_execute_without_a_hand_off();
  test_pipelined_drains_publish_after_their_work();
  test_ring_waits_for_a_packet_past_the_write_pointer(memory, cp, regs);
  test_ring_wait_stall_resumes(memory, cp, regs);
  test_cancelled_waits_are_never_satisfied(memory, cp, regs);
  test_overdue_wait_is_reported_once_per_park(memory, cp);
  test_coher_status_host_wait_completes(memory, cp, regs);
  test_coher_status_host_wait_evaluates_condition(memory, cp, regs);
  test_scratch_register_writeback_satisfies_memory_wait(memory, cp, regs);
  test_ring_wait_stall_inside_indirect_buffer_resumes(memory, cp, regs, stream);
  test_draw_ir(memory, cp, regs, stream);
  test_dma_draw_ir(memory, cp, regs, stream);
  test_binned_draw_ir(memory, cp, regs, stream);
  test_shader_loads(memory, cp, stream);
  test_shader_partition_state(memory, cp);
  test_im_store_round_trip(memory, cp, stream);
  test_invalidate_state_keeps_shaders(memory, cp, stream);
  test_segment_break_between_shader_load_and_draws();
  test_history_names_draws_the_backend_left_out();
  test_draw_shader_bindings(memory, cp, stream);
  test_immediate_draw_ir(memory, cp, stream);
  test_shader_control_flow_unpack();
  test_edram();
  test_graphics_system_backend(memory);
  test_frontend_capture_replay(memory);
  test_portable_capture_round_trip(memory);
  test_frontend_ring_capture(memory);
  test_truncation_fault(memory, cp);
  test_unknown_register_write_is_counted(memory, cp);

  std::cout << "xenon_gpu_frontend_tests: ok (PM4 + shared memory + graphics IR)\n";
  return 0;
}

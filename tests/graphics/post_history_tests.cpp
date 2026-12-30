// The post-pass history: identical passes are reported once with the frames
// they were in, only the newest frames are kept, and a pass's line carries the
// values that set its brightness.

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "xenon/gpu/post_history.hpp"

using xenon::gpu::PostPassHistory;

namespace {

bool has(const std::string& line, const char* part) { return line.find(part) != std::string::npos; }

void test_report_groups_repeats() {
  PostPassHistory history;
  for (int frame = 0; frame < 5; ++frame) {
    history.add("bloom");
    history.add("tone");
    history.add("tone");
    if (frame == 3) history.add("bright");
    history.end_frame();
  }
  const auto lines = history.report();
  assert(lines.size() == 4u);
  assert(has(lines[0], "5 frame(s) kept") && has(lines[0], "3 distinct"));
  assert(lines[1] == "[f-4..f0 x5] bloom");
  assert(lines[2] == "[f-4..f0 x10] tone");
  // The one frame that differed stands out.
  assert(lines[3] == "[f-1 x1] bright");

  // A frame still being drawn is reported too, as the newest.
  history.add("half");
  const auto open = history.report();
  assert(has(open[0], "still being drawn") && open.back() == "[f0 x1] half");
  assert(open[1] == "[f-5..f-1 x5] bloom");
  history.clear();
  assert(history.report().size() == 1u);
}

void test_report_is_bounded() {
  PostPassHistory history;
  for (std::size_t frame = 0; frame < PostPassHistory::kFrames + 10u; ++frame) {
    history.add("pass " + std::to_string(frame));
    history.end_frame();
  }
  const auto lines = history.report();
  assert(lines.size() == PostPassHistory::kFrames + 1u);
  assert(has(lines[1], "pass 10"));  // the ten oldest frames are gone
  history.clear();
  for (std::size_t i = 0; i < PostPassHistory::kPassesPerFrame + 3u; ++i) history.add("same");
  history.end_frame();
  assert(has(history.report()[0], "3 pass(es) over the per-frame limit"));
}

// Skipped commands come hundreds to a frame: they are counted per frame and
// must not push the passes drawn after them out of it.
void test_tallies_do_not_crowd_out_passes() {
  PostPassHistory history;
  for (std::size_t i = 0; i < PostPassHistory::kPassesPerFrame * 2u; ++i) history.tally("skip");
  history.add("composite");
  const auto open = history.report();
  assert(open.size() == 3u && has(open[0], "still being drawn"));
  history.end_frame();
  const auto lines = history.report();
  assert(lines[1] == "[f0 x1] composite");
  assert(lines[2] == "[f0 x1] skip (" + std::to_string(PostPassHistory::kPassesPerFrame * 2u) +
                         " times)");
  assert(!has(lines[0], "left out"));
}

xenon::gpu::CommandDraw command_draw(std::uint64_t id, std::uint64_t shader) {
  xenon::gpu::CommandDraw draw;
  draw.id = id;
  if (shader != 0u) draw.vertex_shader = draw.pixel_shader = {true, shader, 0u};
  draw.packet_address = 0x1000u + static_cast<std::uint32_t>(id) * 8u;
  draw.initiator = 0x00030088u;
  return draw;
}

std::ptrdiff_t count(const std::vector<std::string>& lines, const char* part) {
  return std::count_if(lines.begin(), lines.end(),
                       [&](const std::string& line) { return has(line, part); });
}

// What every frame skips is listed after what only the broken frame lost.
void test_draws_not_drawn_are_named() {
  PostPassHistory history;
  std::uint64_t id = 0;
  for (int frame = 0; frame < 6; ++frame) {
    history.add("pass");
    history.saw_draw(command_draw(++id, 0xA));
    history.finished_draw(id, "");
    history.saw_draw(command_draw(++id, 0xB));
    history.finished_draw(id, "both faces culled");
    history.saw_draw(command_draw(++id, frame == 4 ? 0u : 0xCu));
    history.finished_draw(id, frame == 4 ? "no vertex or pixel shader loaded" : "");
    history.end_frame();
  }
  const auto lines = history.report();
  assert(has(lines[0], "6 frame(s) kept"));
  assert(lines[1] == "7 draw(s) the command processor saw were NOT DRAWN, 2 kind(s):");
  assert(has(lines[2], "not drawn [f-1 x1] vs=none ps=none init=00030088 n=3 at="));
  assert(has(lines[2], ": no vertex or pixel shader loaded"));
  assert(has(lines[3], "not drawn [f-5..f0 x6] vs=000000000000000b") &&
         has(lines[3], ": both faces culled"));
  assert(lines[4] == "commands f-5: 0 buffer(s), 3 draw(s): 2 drawn, 1 not drawn");
  assert(lines[8] == "commands f-1: 0 buffer(s), 3 draw(s): 1 drawn, 2 not drawn");
  assert(lines[10] == "[f-5..f0 x6] pass");
  // Every draw of the newest frames only.
  assert(count(lines, "f-3 draw ") == 3 && count(lines, "f-4 draw ") == 0);
  assert(lines.size() == 11u + PostPassHistory::kDetailedFrames * 3u);
}

// The frontend runs ahead of the backend: a draw it has not reached is not
// lost, one it went past is - in a frame that ended meanwhile as well.
void test_draws_the_backend_passed_over_are_lost() {
  PostPassHistory history;
  for (std::uint64_t id = 1; id <= 3; ++id) history.saw_draw(command_draw(id, 0xA));
  history.end_frame();
  history.saw_draw(command_draw(4, 0xA));
  history.saw_draw(command_draw(5, 0xA));
  history.finished_draw(1, "");
  auto lines = history.report();
  assert(count(lines, "NOT DRAWN") == 0);
  assert(lines[1] == "commands f-1: 0 buffer(s), 3 draw(s): 1 drawn, 0 not drawn, 2 not executed yet");
  assert(count(lines, " not executed yet") == 2 + 4);

  history.finished_draw(4, "");
  lines = history.report();
  assert(has(lines[1], "2 draw(s) the command processor saw were NOT DRAWN"));
  assert(has(lines[2], "[f-1 x2]") && has(lines[2], ": not executed by the backend"));
  // An id the command processor never recorded changes nothing.
  history.finished_draw(99, "unknown");
  assert(history.report() == lines);
}

void test_command_records_are_bounded() {
  PostPassHistory history;
  const auto draws = PostPassHistory::kDrawsPerFrame + 5u;
  for (std::uint64_t id = 1; id <= draws; ++id) {
    history.saw_draw(command_draw(id, 0xA));
    history.finished_draw(id, "");
  }
  for (std::size_t i = 0; i < PostPassHistory::kBuffersPerFrame + 2u; ++i) {
    history.begin_buffer(0x2000, 4, 0, false, 1);
    history.end_buffer(0x2000, 4, 1);
  }
  history.end_frame();
  const auto lines = history.report();
  assert(lines[1] == "commands f0: " + std::to_string(PostPassHistory::kBuffersPerFrame + 2u) +
                         " buffer(s), " + std::to_string(draws) + " draw(s): " +
                         std::to_string(PostPassHistory::kDrawsPerFrame) +
                         " drawn, 0 not drawn, 5 over the per-frame limit not followed");
  assert(lines.size() ==
         2u + PostPassHistory::kDrawsPerFrame + PostPassHistory::kBuffersPerFrame);
  // Distinct reasons are bounded too, and still counted as not drawn.
  history.clear();
  for (std::uint64_t id = 1; id <= 1100; ++id) {
    history.saw_draw(command_draw(id, id));
    history.finished_draw(id, "reason " + std::to_string(id));
  }
  const auto many = history.report();
  assert(has(many[1], "1100 draw(s)") && count(many, "another reason") > 0);
  assert(count(many, "not drawn [") ==
         static_cast<std::ptrdiff_t>(PostPassHistory::kNotDrawnLines));
  assert(count(many, "more kind(s) left out") == 1);
}

void test_buffers_say_what_was_read() {
  using xenon::gpu::hash_command_bytes;
  std::vector<std::byte> words(16, std::byte{1});
  const auto before = hash_command_bytes(words);
  assert(hash_command_bytes(words) == before);
  // Reading in pieces is the same hash; any changed or moved dword is not.
  const std::span<const std::byte> all(words);
  assert(hash_command_bytes(all.subspan(8), hash_command_bytes(all.first(8))) == before);
  words[13] = std::byte{2};
  const auto after = hash_command_bytes(words);
  assert(after != before);
  std::rotate(words.begin(), words.begin() + 4, words.end());
  assert(hash_command_bytes(words) != after);

  PostPassHistory history;
  history.begin_buffer(0x1000, 64, 0, false, before);
  history.saw_draw(command_draw(1, 0xA));
  history.end_buffer(0x1000, 64, before);
  history.begin_buffer(0x2000, 64, 0, false, before);
  history.end_buffer(0x2000, 64, after);
  // Suspended by a wait, then taken up again after the guest changed it. The
  // frame ends inside the buffer.
  history.begin_buffer(0x3000, 64, 0, false, before);
  history.begin_buffer(0x3000, 64, 20, true, after);
  history.end_frame();
  history.end_buffer(0x3000, 64, after);
  history.begin_buffer(0x4000, 64, 0, false, before);
  const auto lines = history.report();
  const auto line = [&](const char* start) {
    std::vector<std::string> found;
    for (const auto& entry : lines)
      if (entry.starts_with(start)) found.push_back(entry);
    return found;
  };
  const auto whole = line("f-1 buffer 00001000 dwords=64 hash=");
  assert(whole.size() == 1u && !has(whole[0], "CHANGED") && !has(whole[0], "not read"));
  assert(has(line("f-1 buffer 00002000")[0], "CHANGED while it was being read"));
  const auto parked = line("f-1 buffer 00003000");
  assert(parked.size() == 2u && has(parked[0], "CHANGED"));
  assert(has(parked[1], "resumed at dword 20") && !has(parked[1], "CHANGED") &&
         !has(parked[1], "not read"));
  assert(has(line("f0 buffer 00004000")[0], "not read to its end"));
}

void test_descriptions() {
  using namespace xenon::gpu;
  ir::DrawPacket draw{};
  draw.pixel_shader.valid = true;
  draw.pixel_shader.hash = 0xABCD;
  draw.index_count = 3;
  DrawResourceState state{};
  assert(!is_post_pass(draw, state));  // no color target
  state.color_targets[0].enabled = true;
  state.color_targets[0].write_mask = 0xF;
  state.color_targets[0].exponent_bias = -2;
  assert(is_post_pass(draw, state));
  draw.index_count = 300;
  assert(!is_post_pass(draw, state));  // geometry
  draw.index_count = 3;

  TextureDescriptor small{};
  small.base_address = 0x1000;
  small.width = small.height = 8;
  state.textures[2] = small;

  const std::vector<std::uint16_t> used{5};
  PostPassSources sources;
  sources.pixel_constants = &used;
  // Pixel c5 is registers 0x4414..0x4417.
  sources.register_value = [](std::uint32_t index) {
    return index >= 0x4414u && index < 0x4418u
               ? std::bit_cast<std::uint32_t>(static_cast<float>(index - 0x4413u))
               : 0u;
  };
  sources.read_guest = [](std::uint32_t address, std::span<std::byte> out) {
    assert(address == 0x1000);
    for (auto& byte : out) byte = std::byte{0x3F};
    return true;
  };
  const auto line = describe_post_pass(draw, state, sources);
  assert(has(line, "ps=000000000000abcd") && has(line, "bias=-2"));
  assert(has(line, "t2=00001000/8x8") && has(line, "{3f3f3f3f3f3f3f3f}"));
  assert(has(line, "c5=(1,2,3,4)"));

  state.copy.destination_base = 0x1ABC0000;
  state.copy.destination_exponent_bias = 3;
  const auto resolve = describe_post_resolve(state);
  assert(has(resolve, "to=1ABC0000") && has(resolve, "bias=3") && has(resolve, "bias=-2"));
}

}  // namespace

int main() {
  test_report_groups_repeats();
  test_report_is_bounded();
  test_tallies_do_not_crowd_out_passes();
  test_draws_not_drawn_are_named();
  test_draws_the_backend_passed_over_are_lost();
  test_command_records_are_bounded();
  test_buffers_say_what_was_read();
  test_descriptions();
  return 0;
}

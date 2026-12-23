// The post-pass history: identical passes are reported once with the frames
// they were in, only the newest frames are kept, and a pass's line carries the
// values that set its brightness.

#include <bit>
#include <cassert>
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
  test_descriptions();
  return 0;
}

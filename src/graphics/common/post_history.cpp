#include "xenon/gpu/post_history.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <unordered_map>

namespace xenon::gpu {
namespace {

// Shaders reading more float constants than this are geometry, not passes.
constexpr std::size_t kConstantsPerStage = 32;

template <typename... Args>
void append(std::string& line, const char* format, Args... args) {
  char text[192];
  std::snprintf(text, sizeof(text), format, args...);
  line += text;
}

void append_constants(std::string& line, const char* stage, std::uint32_t first_register,
                      const std::vector<std::uint16_t>* used, const PostPassSources& sources) {
  if (!used || !sources.register_value) return;
  const auto count = (std::min)(used->size(), kConstantsPerStage);
  for (std::size_t i = 0; i < count; ++i) {
    const auto index = static_cast<std::uint32_t>((*used)[i] & 255u);
    std::array<float, 4> value{};
    for (std::uint32_t c = 0; c < 4u; ++c)
      value[c] =
          std::bit_cast<float>(sources.register_value(first_register + index * 4u + c));
    append(line, " %s%u=(%.6g,%.6g,%.6g,%.6g)", stage, index, value[0], value[1], value[2],
           value[3]);
  }
  if (used->size() > count) append(line, " %s+%zu more", stage, used->size() - count);
}

// "f-31..f-5,f0": frame numbers in ascending order, runs joined.
std::string frame_list(const std::vector<int>& frames) {
  std::string text;
  for (std::size_t i = 0; i < frames.size();) {
    std::size_t last = i;
    while (last + 1 < frames.size() && frames[last + 1] == frames[last] + 1) ++last;
    if (!text.empty()) text += ',';
    append(text, "f%d", frames[i]);
    if (last != i) append(text, "..f%d", frames[last]);
    i = last + 1;
  }
  return text;
}

}  // namespace

void PostPassHistory::add(std::string pass) {
  std::scoped_lock lock(mutex_);
  if (current_.passes.size() >= kPassesPerFrame) {
    ++current_.left_out;
    return;
  }
  current_.passes.push_back(std::move(pass));
}

void PostPassHistory::tally(std::string line) {
  std::scoped_lock lock(mutex_);
  ++current_.tallies[std::move(line)];
}

PostPassHistory::Frame PostPassHistory::closed(Frame frame) {
  for (const auto& [line, count] : frame.tallies)
    frame.passes.push_back(line + " (" + std::to_string(count) + " times)");
  frame.tallies.clear();
  return frame;
}

void PostPassHistory::end_frame() {
  std::scoped_lock lock(mutex_);
  frames_.push_back(closed(std::move(current_)));
  current_ = {};
  while (frames_.size() > kFrames) frames_.pop_front();
}

std::vector<std::string> PostPassHistory::report() const {
  std::scoped_lock lock(mutex_);
  struct Seen {
    std::string_view pass;
    std::vector<int> frames;
    std::size_t times{};
  };
  std::vector<Seen> seen;
  std::unordered_map<std::string_view, std::size_t> at;
  std::size_t left_out = 0;
  const bool open = !current_.passes.empty() || !current_.tallies.empty();
  const Frame drawing = closed(current_);
  const auto total = frames_.size() + (open ? 1u : 0u);
  for (std::size_t n = 0; n < total; ++n) {
    const Frame& frame = n < frames_.size() ? frames_[n] : drawing;
    const int number = static_cast<int>(n) - static_cast<int>(total) + 1;
    left_out += frame.left_out;
    for (const auto& pass : frame.passes) {
      const auto [found, added] = at.try_emplace(pass, seen.size());
      if (added) seen.push_back({pass, {}, 0});
      auto& entry = seen[found->second];
      if (entry.frames.empty() || entry.frames.back() != number) entry.frames.push_back(number);
      ++entry.times;
    }
  }
  std::vector<std::string> lines;
  lines.reserve(seen.size() + 1u);
  std::string header;
  append(header, "%zu frame(s) kept, f0 newest%s; %zu distinct pass(es)", total,
         open ? " (still being drawn)" : "", seen.size());
  if (left_out) append(header, "; %zu pass(es) over the per-frame limit left out", left_out);
  lines.push_back(std::move(header));
  for (const auto& entry : seen) {
    std::string line = "[" + frame_list(entry.frames);
    append(line, " x%zu] ", entry.times);
    line += entry.pass;
    lines.push_back(std::move(line));
  }
  return lines;
}

void PostPassHistory::clear() {
  std::scoped_lock lock(mutex_);
  frames_.clear();
  current_ = {};
}

PostPassHistory& post_pass_history() {
  static PostPassHistory history;
  return history;
}

bool post_pass_history_enabled() noexcept {
  static const bool enabled = [] {
    for (const char* name : {"XENON_FRAME_ANOMALY", "XENON_ANOMALY_CAPTURE"}) {
      const char* value = std::getenv(name);
      if (value && *value && std::string_view(value) != "0") return true;
    }
    return false;
  }();
  return enabled;
}

bool is_post_pass(const ir::DrawPacket& draw, const DrawResourceState& state) noexcept {
  if (!draw.pixel_shader.valid || draw.index_count == 0u || draw.index_count > 6u) return false;
  return std::any_of(state.color_targets.begin(), state.color_targets.end(),
                     [](const auto& target) { return target.enabled && target.write_mask != 0; });
}

std::string describe_post_pass(const ir::DrawPacket& draw, const DrawResourceState& state,
                               const PostPassSources& sources) {
  std::string line;
  const auto& color = state.color_targets[0];
  append(line, "draw vs=%016llx ps=%016llx n=%u rt=%u fmt=%u bias=%d mask=%u",
         static_cast<unsigned long long>(draw.vertex_shader.hash),
         static_cast<unsigned long long>(draw.pixel_shader.hash), unsigned(draw.index_count),
         unsigned(color.base_tile), unsigned(color.format), int(color.exponent_bias),
         unsigned(color.write_mask));
  append(line, " pitch=%u to=(%d,%d)", unsigned(state.raster.surface_pitch),
         state.raster.scissor_right, state.raster.scissor_bottom);
  if (color.blend.enabled && sources.register_value)
    append(line, " blend=%08x factor=(%.6g,%.6g,%.6g,%.6g)",
           unsigned(sources.register_value(0x2201u)), state.blend_constant[0],
           state.blend_constant[1], state.blend_constant[2], state.blend_constant[3]);
  for (std::size_t slot = 0; slot < state.textures.size(); ++slot) {
    const auto& texture = state.textures[slot];
    if (!texture) continue;
    append(line, " t%zu=%08X/%ux%u/fmt%u/exp%d", slot, unsigned(texture->base_address),
           unsigned(texture->width), unsigned(texture->height), unsigned(texture->format),
           int(texture->exp_adjust));
    if (texture->width > 16u || texture->height > 16u || !sources.read_guest) continue;
    std::array<std::byte, 8> bytes{};
    if (!sources.read_guest(texture->base_address, bytes)) continue;
    line += '{';
    for (const auto byte : bytes) append(line, "%02x", std::to_integer<unsigned>(byte));
    line += '}';
  }
  // Pixel-shader c[n] is ALU constant 256 + n (registers 0x4400 + 4n);
  // vertex-shader c[n] is ALU constant n (0x4000 + 4n).
  append_constants(line, "c", 0x4400u, sources.pixel_constants, sources);
  append_constants(line, "v", 0x4000u, sources.vertex_constants, sources);
  return line;
}

std::string describe_post_resolve(const DrawResourceState& state) {
  const auto& copy = state.copy;
  const auto& color = state.color_targets[copy.source_select & 3u];
  std::string line;
  append(line, "resolve from=%u fmt=%u bias=%d to=%08X %ux%u fmt=%u bias=%d command=%u",
         unsigned(copy.copies_depth() ? state.depth_target.base_tile : color.base_tile),
         unsigned(copy.copies_depth() ? state.depth_target.format : color.format),
         copy.copies_depth() ? 0 : int(color.exponent_bias), unsigned(copy.destination_base),
         unsigned(copy.destination_pitch), unsigned(copy.destination_height),
         unsigned(copy.destination_format), int(copy.destination_exponent_bias),
         unsigned(copy.command));
  if (copy.color_clear_enabled)
    append(line, " clear=%08X%08X", unsigned(copy.color_clear[0]), unsigned(copy.color_clear[1]));
  return line;
}

}  // namespace xenon::gpu

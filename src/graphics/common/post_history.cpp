#include "xenon/gpu/post_history.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <tuple>
#include <unordered_map>

#include "xenon/logging/probe_log.hpp"

namespace xenon::gpu {
namespace {

// Shaders reading more float constants than this are geometry, not passes.
constexpr std::size_t kConstantsPerStage = 32;

// post_history.log holds up to 40 reports of a megabyte or two. At the default
// 4 MiB the last report of a run - the one with the broken frame - was cut off.
constexpr std::uint64_t kHistoryLogBytes = std::uint64_t{128} << 20;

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

std::string shader_name(const ir::ShaderReference& shader) {
  if (!shader.valid) return "none";
  std::string text;
  append(text, "%016llx", static_cast<unsigned long long>(shader.hash));
  return text;
}

std::string describe_draw(const CommandDraw& draw) {
  std::string line = "vs=" + shader_name(draw.vertex_shader);
  line += " ps=" + shader_name(draw.pixel_shader);
  append(line, " init=%08X n=%u", unsigned(draw.initiator), unsigned(draw.initiator >> 16u));
  return line;
}

std::atomic<bool>& enabled_flag() noexcept {
  static std::atomic<bool> flag{[] {
    for (const char* name : {"XENON_FRAME_ANOMALY", "XENON_ANOMALY_CAPTURE"}) {
      const char* value = std::getenv(name);
      if (value && *value && std::string_view(value) != "0") {
        logging::set_probe_log_limit("post_history.log", kHistoryLogBytes);
        return true;
      }
    }
    return false;
  }()};
  return flag;
}

}  // namespace

std::uint64_t hash_command_bytes(std::span<const std::byte> bytes, std::uint64_t hash) noexcept {
  for (std::size_t at = 0; at + 4u <= bytes.size(); at += 4u) {
    std::uint32_t word = 0;
    std::memcpy(&word, bytes.data() + at, sizeof(word));
    // Rotated: FNV over whole words alone never moves high bits down.
    hash = std::rotl((hash ^ word) * 0x100000001B3ull, 23);
  }
  return hash;
}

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

PostPassHistory::SeenBuffer* PostPassHistory::open_buffer(std::uint32_t address,
                                                          std::uint32_t dwords) {
  const auto newest = [&](Frame& frame) -> SeenBuffer* {
    for (auto at = frame.buffers.rbegin(); at != frame.buffers.rend(); ++at)
      if (at->address == address && at->dwords == dwords && !at->ended) return &*at;
    return nullptr;
  };
  if (auto* buffer = newest(current_)) return buffer;
  // The swap that ended the last frame can sit inside the buffer.
  return frames_.empty() ? nullptr : newest(frames_.back());
}

void PostPassHistory::begin_buffer(std::uint32_t address, std::uint32_t dwords,
                                   std::uint32_t start_offset, bool resumed,
                                   std::uint64_t hash) {
  std::scoped_lock lock(mutex_);
  if (resumed) {
    // The rest of the suspended read: its first part ends here.
    if (auto* first = open_buffer(address, dwords)) {
      first->ended = true;
      first->changed = first->hash != hash;
    }
  }
  if (current_.buffers.size() >= kBuffersPerFrame) {
    ++current_.buffers_left_out;
    return;
  }
  current_.buffers.push_back({address, dwords, start_offset, hash, current_.draws.size(),
                              resumed, false, false});
}

void PostPassHistory::end_buffer(std::uint32_t address, std::uint32_t dwords,
                                 std::uint64_t hash) {
  std::scoped_lock lock(mutex_);
  if (auto* buffer = open_buffer(address, dwords)) {
    buffer->ended = true;
    buffer->changed = buffer->hash != hash;
  }
}

void PostPassHistory::saw_draw(const CommandDraw& draw) {
  std::scoped_lock lock(mutex_);
  if (current_.draws.size() >= kDrawsPerFrame) {
    ++current_.draws_left_out;
    return;
  }
  current_.draws.push_back({draw, kPending});
}

void PostPassHistory::finished_draw(std::uint64_t id, std::string_view not_drawn) {
  std::scoped_lock lock(mutex_);
  Outcome outcome = kDrawn;
  if (!not_drawn.empty()) {
    if (const auto known = outcome_ids_.find(not_drawn); known != outcome_ids_.end()) {
      outcome = known->second;
    } else if (outcomes_.size() < kMaxOutcomes) {
      outcome = static_cast<Outcome>(outcomes_.size());
      outcomes_.emplace_back(not_drawn);
      outcome_ids_.emplace(not_drawn, outcome);
    } else {
      outcome = kOther;
    }
  }
  const auto finish = [&](Frame& frame) {
    for (std::size_t at = frame.next_outcome; at < frame.draws.size(); ++at) {
      if (frame.draws[at].draw.id != id) continue;
      frame.draws[at].outcome = outcome;
      frame.next_outcome = at + 1u;
      return true;
    }
    return false;
  };
  // Usually the next one: draws finish in order, so whatever an older frame
  // still waits for once a newer draw finished was passed over.
  for (std::size_t n = 0; n <= frames_.size(); ++n) {
    if (!finish(n < frames_.size() ? frames_[n] : current_)) continue;
    for (std::size_t older = 0; older < n; ++older)
      frames_[older].next_outcome = frames_[older].draws.size();
    return;
  }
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
  const bool open = !current_.passes.empty() || !current_.tallies.empty() ||
                    !current_.draws.empty() || !current_.buffers.empty();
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
  std::vector<const Frame*> frames;
  frames.reserve(total);
  for (const auto& frame : frames_) frames.push_back(&frame);
  if (open) frames.push_back(&drawing);
  // Before the passes: a report cut short must still name the lost draws.
  report_draws(frames, lines);
  for (const auto& entry : seen) {
    std::string line = "[" + frame_list(entry.frames);
    append(line, " x%zu] ", entry.times);
    line += entry.pass;
    lines.push_back(std::move(line));
  }
  report_commands(frames, lines);
  return lines;
}

void PostPassHistory::report_draws(std::span<const Frame* const> frames,
                                   std::vector<std::string>& lines) const {
  struct Kind {
    const SeenDraw* newest{};
    std::vector<int> frames;
    std::size_t times{};
  };
  using Key = std::tuple<Outcome, bool, std::uint64_t, bool, std::uint64_t, std::uint32_t>;
  std::map<Key, Kind> kinds;
  std::vector<std::string> totals;
  std::size_t not_drawn = 0;
  for (std::size_t n = 0; n < frames.size(); ++n) {
    const Frame& frame = *frames[n];
    const int number = static_cast<int>(n) - static_cast<int>(frames.size()) + 1;
    if (frame.draws.empty() && frame.buffers.empty()) continue;
    std::size_t drawn = 0;
    std::size_t missed = 0;
    std::size_t waiting = 0;
    for (std::size_t at = 0; at < frame.draws.size(); ++at) {
      const auto& seen = frame.draws[at];
      if (seen.outcome == kDrawn) {
        ++drawn;
        continue;
      }
      // Past the last finished draw the backend may simply not be there yet.
      if (seen.outcome == kPending && at >= frame.next_outcome) {
        ++waiting;
        continue;
      }
      ++missed;
      const auto& [id, vertex, pixel, address, initiator] = seen.draw;
      auto& kind = kinds[{seen.outcome, vertex.valid, vertex.hash, pixel.valid, pixel.hash,
                          initiator}];
      kind.newest = &seen;
      if (kind.frames.empty() || kind.frames.back() != number) kind.frames.push_back(number);
      ++kind.times;
    }
    not_drawn += missed;
    std::string line;
    append(line, "commands f%d: %zu buffer(s), %zu draw(s): %zu drawn, %zu not drawn", number,
           frame.buffers.size() + frame.buffers_left_out,
           frame.draws.size() + frame.draws_left_out, drawn, missed);
    if (waiting) append(line, ", %zu not executed yet", waiting);
    if (frame.draws_left_out)
      append(line, ", %zu over the per-frame limit not followed", frame.draws_left_out);
    totals.push_back(std::move(line));
  }
  if (not_drawn) {
    std::vector<const std::pair<const Key, Kind>*> order;
    order.reserve(kinds.size());
    for (const auto& kind : kinds) order.push_back(&kind);
    // What every frame skips is normal; what one frame skipped is the find.
    std::stable_sort(order.begin(), order.end(), [](const auto* a, const auto* b) {
      if (a->second.frames.size() != b->second.frames.size())
        return a->second.frames.size() < b->second.frames.size();
      return a->second.frames.back() > b->second.frames.back();
    });
    std::string line;
    append(line, "%zu draw(s) the command processor saw were NOT DRAWN, %zu kind(s):", not_drawn,
           order.size());
    lines.push_back(std::move(line));
    for (std::size_t i = 0; i < order.size() && i < kNotDrawnLines; ++i) {
      const auto& kind = order[i]->second;
      std::string entry = "not drawn [" + frame_list(kind.frames);
      append(entry, " x%zu] ", kind.times);
      entry += describe_draw(kind.newest->draw);
      append(entry, " at=%08X: ", unsigned(kind.newest->draw.packet_address));
      entry += outcomes_[kind.newest->outcome];
      lines.push_back(std::move(entry));
    }
    if (order.size() > kNotDrawnLines)
      lines.push_back("not drawn: " + std::to_string(order.size() - kNotDrawnLines) +
                      " more kind(s) left out");
  }
  lines.insert(lines.end(), std::make_move_iterator(totals.begin()),
               std::make_move_iterator(totals.end()));
}

void PostPassHistory::report_commands(std::span<const Frame* const> frames,
                                      std::vector<std::string>& lines) const {
  const auto first = frames.size() - (std::min)(frames.size(), kDetailedFrames);
  for (std::size_t n = first; n < frames.size(); ++n) {
    const Frame& frame = *frames[n];
    const int number = static_cast<int>(n) - static_cast<int>(frames.size()) + 1;
    std::size_t next_buffer = 0;
    for (std::size_t at = 0; at <= frame.draws.size(); ++at) {
      for (; next_buffer < frame.buffers.size() && frame.buffers[next_buffer].first_draw <= at;
           ++next_buffer) {
        const auto& buffer = frame.buffers[next_buffer];
        std::string line;
        append(line, "f%d buffer %08X dwords=%u hash=%016llx", number, unsigned(buffer.address),
               unsigned(buffer.dwords), static_cast<unsigned long long>(buffer.hash));
        if (buffer.resumed) append(line, " resumed at dword %u", unsigned(buffer.start_offset));
        if (buffer.changed) line += " CHANGED while it was being read";
        if (!buffer.ended) line += " not read to its end";
        lines.push_back(std::move(line));
      }
      if (at == frame.draws.size()) break;
      const auto& seen = frame.draws[at];
      std::string line;
      append(line, "f%d draw %08X ", number, unsigned(seen.draw.packet_address));
      line += describe_draw(seen.draw) + " " +
              (seen.outcome == kPending && at >= frame.next_outcome ? "not executed yet"
                                                                    : outcomes_[seen.outcome]);
      lines.push_back(std::move(line));
    }
  }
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
  return enabled_flag().load(std::memory_order_relaxed);
}

void set_post_pass_history_enabled(bool enabled) noexcept {
  enabled_flag().store(enabled, std::memory_order_relaxed);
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

#pragma once

// The settings behind the brightness and glow of the last few frames: every
// screen-wide pass (post-processing is drawn as a handful of vertices) and
// every resolve, kept in memory and written out only when the frame-anomaly
// watch sees the picture change suddenly or turn white. Nothing is written while the picture is
// normal, and nothing is kept unless that watch is on.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "xenon/gpu/ir.hpp"
#include "xenon/gpu/resource_ir.hpp"

namespace xenon::gpu {

class PostPassHistory {
 public:
  static constexpr std::size_t kFrames = 32;
  // A frame with more passes than this keeps the first ones and counts the rest.
  static constexpr std::size_t kPassesPerFrame = 2048;

  void add(std::string pass);
  // Something that happens many times a frame (a skipped command): each
  // distinct line is kept once per frame with its count, outside the pass limit.
  void tally(std::string line);
  // The frame shown by a swap ends here.
  void end_frame();
  // One line for each distinct pass among the kept frames, in the order first
  // seen, after the frames it was in. Frame 0 is the newest; a pass seen only
  // in the frame that went wrong stands out by its frame list.
  [[nodiscard]] std::vector<std::string> report() const;
  void clear();

 private:
  struct Frame {
    std::vector<std::string> passes;
    std::size_t left_out{};
    std::map<std::string, std::size_t> tallies;
  };

  // `frame` with its tallies written out as lines.
  [[nodiscard]] static Frame closed(Frame frame);

  mutable std::mutex mutex_;
  std::deque<Frame> frames_;
  Frame current_;
};

// The process's history, fed by the backend and read by the session.
[[nodiscard]] PostPassHistory& post_pass_history();
// On with XENON_FRAME_ANOMALY or XENON_ANOMALY_CAPTURE (read once).
[[nodiscard]] bool post_pass_history_enabled() noexcept;

// A draw of a few vertices with a pixel shader and a color target: a full
// screen pass, or a HUD quad.
[[nodiscard]] bool is_post_pass(const ir::DrawPacket& draw, const DrawResourceState& state) noexcept;

struct PostPassSources {
  // The float constants each shader reads; null when the shader is unknown.
  const std::vector<std::uint16_t>* vertex_constants{};
  const std::vector<std::uint16_t>* pixel_constants{};
  std::function<std::uint32_t(std::uint32_t)> register_value;
  // Guest physical memory; used for the first bytes of very small textures
  // (the exposure chain), which the title's CPU may read.
  std::function<bool(std::uint32_t, std::span<std::byte>)> read_guest;
};

[[nodiscard]] std::string describe_post_pass(const ir::DrawPacket& draw,
                                             const DrawResourceState& state,
                                             const PostPassSources& sources);
[[nodiscard]] std::string describe_post_resolve(const DrawResourceState& state);

}  // namespace xenon::gpu

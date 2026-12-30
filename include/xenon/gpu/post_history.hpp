#pragma once

// The settings behind the brightness and glow of the last few frames: every
// screen-wide pass (post-processing is drawn as a handful of vertices) and
// every resolve, kept in memory and written out only when the frame-anomaly
// watch sees the picture change suddenly or turn white. Nothing is written while the picture is
// normal, and nothing is kept unless that watch is on.
//
// The same frames' command streams are kept beside the passes: every draw the
// command processor read and every indirect buffer it read them from. The
// backend reports what became of each draw, so the report can name the draws
// that were read but never drawn, and why.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "xenon/gpu/ir.hpp"
#include "xenon/gpu/resource_ir.hpp"

namespace xenon::gpu {

// A draw packet as the command processor executed it.
struct CommandDraw {
  // ir::DrawPacket::register_generation: unique among the draws of a run.
  std::uint64_t id{};
  ir::ShaderReference vertex_shader{};
  ir::ShaderReference pixel_shader{};
  std::uint32_t packet_address{};  // Physical address of the packet header.
  std::uint32_t initiator{};       // VGT_DRAW_INITIATOR.
};

inline constexpr std::uint64_t kCommandHashSeed = 0xCBF29CE484222325ull;
// Continues `hash` over command-buffer bytes (whole dwords), for telling
// whether a buffer's contents changed; not a persistent identity.
[[nodiscard]] std::uint64_t hash_command_bytes(std::span<const std::byte> bytes,
                                               std::uint64_t hash = kCommandHashSeed) noexcept;

class PostPassHistory {
 public:
  static constexpr std::size_t kFrames = 32;
  // A frame with more passes than this keeps the first ones and counts the rest.
  static constexpr std::size_t kPassesPerFrame = 2048;
  static constexpr std::size_t kDrawsPerFrame = 8192;
  static constexpr std::size_t kBuffersPerFrame = 1024;
  // The newest frames whose draws and buffers the report lists one by one.
  static constexpr std::size_t kDetailedFrames = 4;
  // Distinct kinds of draw the report lists as not drawn.
  static constexpr std::size_t kNotDrawnLines = 256;

  void add(std::string pass);
  // Something that happens many times a frame (a skipped command): each
  // distinct line is kept once per frame with its count, outside the pass limit.
  void tally(std::string line);

  // Command processor: an indirect buffer is about to be read from dword
  // `start_offset`; `resumed` when a wait inside it had suspended the read.
  void begin_buffer(std::uint32_t address, std::uint32_t dwords, std::uint32_t start_offset,
                    bool resumed, std::uint64_t hash);
  // The buffer was read to its end; `hash` is of its contents now.
  void end_buffer(std::uint32_t address, std::uint32_t dwords, std::uint64_t hash);
  // Command processor: a draw, before it is handed to the backend.
  void saw_draw(const CommandDraw& draw);
  // Backend: what became of a draw (or a resolve). `not_drawn` is why it had no
  // effect, empty when it was drawn. Draws finish in the order they were seen.
  void finished_draw(std::uint64_t id, std::string_view not_drawn);

  // The frame shown by a swap ends here.
  void end_frame();
  // After a header: the draws the command processor saw that were not drawn,
  // with the reason, those of the fewest frames first; each frame's draw and
  // buffer totals; one line for each distinct pass among the kept frames, in
  // the order first seen, after the frames it was in; and every draw and buffer
  // of the newest frames. Frame 0 is the newest; a pass seen only in the frame
  // that went wrong stands out by its frame list.
  [[nodiscard]] std::vector<std::string> report() const;
  void clear();

 private:
  // An index into outcomes_: not reported yet, drawn, or a reason.
  using Outcome = std::uint16_t;
  static constexpr Outcome kPending = 0;
  static constexpr Outcome kDrawn = 1;
  static constexpr Outcome kOther = 2;
  static constexpr std::size_t kMaxOutcomes = 1024;

  struct SeenDraw {
    CommandDraw draw;
    Outcome outcome{kPending};
  };
  struct SeenBuffer {
    std::uint32_t address{};
    std::uint32_t dwords{};
    std::uint32_t start_offset{};
    std::uint64_t hash{};
    std::size_t first_draw{};  // Draws of the frame before the buffer.
    bool resumed{};
    bool ended{};
    bool changed{};
  };
  struct Frame {
    std::vector<std::string> passes;
    std::size_t left_out{};
    std::map<std::string, std::size_t> tallies;
    std::vector<SeenDraw> draws;
    std::vector<SeenBuffer> buffers;
    std::size_t draws_left_out{};
    std::size_t buffers_left_out{};
    std::size_t next_outcome{};  // Draws before it finished or were passed over.
  };

  // `frame` with its tallies written out as lines.
  [[nodiscard]] static Frame closed(Frame frame);
  // The report's sections about the command stream; `frames` oldest first.
  void report_draws(std::span<const Frame* const> frames, std::vector<std::string>& lines) const;
  void report_commands(std::span<const Frame* const> frames,
                       std::vector<std::string>& lines) const;
  // The newest read of a buffer that has not ended; null when there is none.
  [[nodiscard]] SeenBuffer* open_buffer(std::uint32_t address, std::uint32_t dwords);

  mutable std::mutex mutex_;
  std::deque<Frame> frames_;
  Frame current_;
  std::vector<std::string> outcomes_{"not executed by the backend", "drawn", "another reason"};
  std::map<std::string, Outcome, std::less<>> outcome_ids_;
};

// The process's history, fed by the backend and read by the session.
[[nodiscard]] PostPassHistory& post_pass_history();
// On with XENON_FRAME_ANOMALY or XENON_ANOMALY_CAPTURE (read once), or as set.
[[nodiscard]] bool post_pass_history_enabled() noexcept;
void set_post_pass_history_enabled(bool enabled) noexcept;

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

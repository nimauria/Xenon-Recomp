// Session-side effects of the host runtime menu ("Xenon Guide"): input capture,
// system-UI state, the overlay hand-off, screenshots and GPU captures, and the
// module-facing runtime actions table.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>

#include "core/session/session_internal.hpp"
#include "xenon/core/frame_dump.hpp"
#include "xenon/gpu/texture.hpp"
#include "xenon/logging/logger.hpp"
#include "xenon/xam/notification_manager.hpp"
#if defined(XENON_HAS_AUDIO)
#include "xenon/audio/system.hpp"
#endif

namespace xenon::core {

namespace {

// ---- PNG (stored deflate: no compressor dependency, files are large but a
// screenshot is taken on request, not per frame) ----

std::uint32_t crc32(const std::uint8_t* data, std::size_t size, std::uint32_t crc = 0u) {
  static const auto table = [] {
    std::array<std::uint32_t, 256> t{};
    for (std::uint32_t n = 0; n < 256u; ++n) {
      std::uint32_t c = n;
      for (int k = 0; k < 8; ++k) c = (c & 1u) ? 0xEDB88320u ^ (c >> 1u) : c >> 1u;
      t[n] = c;
    }
    return t;
  }();
  crc = ~crc;
  for (std::size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8u);
  return ~crc;
}

void put_u32_be(std::vector<std::uint8_t>& out, std::uint32_t v) {
  for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<std::uint8_t>(v >> shift));
}

void put_chunk(std::vector<std::uint8_t>& out, const char type[4],
               const std::vector<std::uint8_t>& body) {
  put_u32_be(out, static_cast<std::uint32_t>(body.size()));
  const auto start = out.size();
  out.insert(out.end(), type, type + 4);
  out.insert(out.end(), body.begin(), body.end());
  put_u32_be(out, crc32(out.data() + start, out.size() - start));
}

}  // namespace

std::vector<std::uint8_t> encode_png_rgba8(const std::uint8_t* rgba, std::uint32_t width,
                                           std::uint32_t height, std::uint32_t row_pitch) {
  std::vector<std::uint8_t> raw;
  raw.reserve(std::size_t(width) * height * 4u + height);
  for (std::uint32_t y = 0; y < height; ++y) {
    raw.push_back(0);  // filter: none
    const auto* row = rgba + std::size_t(y) * row_pitch;
    for (std::uint32_t x = 0; x < width; ++x) {
      raw.push_back(row[x * 4u + 0u]);
      raw.push_back(row[x * 4u + 1u]);
      raw.push_back(row[x * 4u + 2u]);
      raw.push_back(255u);  // a presented frame is opaque
    }
  }
  std::vector<std::uint8_t> zlib{0x78, 0x01};
  std::uint32_t a = 1u, b = 0u;
  for (const auto byte : raw) {
    a = (a + byte) % 65521u;
    b = (b + a) % 65521u;
  }
  for (std::size_t offset = 0; offset < raw.size() || offset == 0;) {
    const std::size_t count = (std::min<std::size_t>)(65535u, raw.size() - offset);
    const bool last = offset + count >= raw.size();
    zlib.push_back(last ? 1 : 0);
    zlib.push_back(static_cast<std::uint8_t>(count & 0xFFu));
    zlib.push_back(static_cast<std::uint8_t>(count >> 8u));
    zlib.push_back(static_cast<std::uint8_t>(~count & 0xFFu));
    zlib.push_back(static_cast<std::uint8_t>((~count >> 8u) & 0xFFu));
    zlib.insert(zlib.end(), raw.begin() + static_cast<std::ptrdiff_t>(offset),
                raw.begin() + static_cast<std::ptrdiff_t>(offset + count));
    offset += count;
    if (last) break;
  }
  put_u32_be(zlib, (b << 16u) | a);

  std::vector<std::uint8_t> png{0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  std::vector<std::uint8_t> header;
  put_u32_be(header, width);
  put_u32_be(header, height);
  header.insert(header.end(), {8, 6, 0, 0, 0});  // 8-bit RGBA, no interlace
  put_chunk(png, "IHDR", header);
  put_chunk(png, "IDAT", zlib);
  put_chunk(png, "IEND", {});
  return png;
}

bool write_png_rgba8(const std::filesystem::path& path, const gpu::PreparedPresentationFrame& frame) {
  if (!frame.valid || frame.width == 0u || frame.height == 0u) return false;
  const auto pitch = frame.row_pitch ? frame.row_pitch : frame.width * 4u;
  const auto png = encode_png_rgba8(reinterpret_cast<const std::uint8_t*>(frame.rgba8.data()), frame.width, frame.height, pitch);
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  if (!file) return false;
  file.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
  return static_cast<bool>(file);
}

namespace {

bool presentation_frame_from(const kernel::KernelProcess::GpuFrontBufferState& front_buffer,
                             gpu::PresentationFrame& frame) {
  if (front_buffer.base_address == 0u || !front_buffer.has_fetch_constant) return false;
  const auto texture = gpu::decode_texture_fetch_constant(front_buffer.fetch_constant);
  if (!texture) return false;
  frame = {};
  frame.texture = *texture;
  frame.visible_width = front_buffer.width ? front_buffer.width : texture->width;
  frame.visible_height = front_buffer.height ? front_buffer.height : texture->height;
  return true;
}

}  // namespace

void XenonSession::set_host_input_capture(bool captured) {
  // Keyboard first: keys held now must not survive into the guest's state.
  if (captured) release_host_keyboard();
  if (input_) input_->set_host_capture(captured);
}

void XenonSession::release_host_keyboard() {
  if (keyboard_mouse_) keyboard_mouse_->clear_input();
}

bool XenonSession::poll_host_pad(std::uint32_t user_index, input::GamepadState& out) {
  if (!input_) return false;
  return input_->poll_host_state(user_index, out) == input::Result::Success;
}

void XenonSession::set_system_ui_active(bool active) {
  if (system_ui_active_.exchange(active) == active) return;
  if (xam_) xam_->notifications().broadcast(xam::notification::kSystemUi, active ? 1u : 0u);
}

void XenonSession::set_overlay(std::shared_ptr<const gpu::OverlayFrame> frame) {
  if (!gpu_) return;
  gpu_->set_overlay(std::move(frame));
  gpu_wake_.notify(kGpuWakeHostRequest);
}

bool XenonSession::set_audio_volume(float volume) {
  volume = std::clamp(volume, 0.0f, 1.0f);
  audio_volume_.store(volume);
#if defined(XENON_HAS_AUDIO)
  if (audio_) {
    audio_->set_master_volume(volume);
    return true;
  }
#endif
  return false;
}

std::size_t XenonSession::open_title_content_count() {
  return xam_ ? xam_->content().open_title_content_count() : 0u;
}

bool XenonSession::request_screenshot(const std::filesystem::path& directory) {
  if (!gpu_ || !graphics_system_) return false;
  int expected = 0;
  {
    std::scoped_lock lock(host_request_mutex_);
    if (!host_request_kind_.compare_exchange_strong(expected, 1)) return false;
    host_request_directory_ = directory;
  }
  gpu_wake_.notify(kGpuWakeHostRequest);
  return true;
}

bool XenonSession::request_gpu_capture(const std::filesystem::path& directory,
                                       std::uint32_t frames) {
  if (!gpu_ || !graphics_system_) return false;
  int expected = 0;
  {
    std::scoped_lock lock(host_request_mutex_);
    if (!host_request_kind_.compare_exchange_strong(expected, 2)) return false;
    host_request_directory_ = directory;
    host_request_frames_ = std::clamp<std::uint32_t>(frames, 1u, 600u);
  }
  gpu_wake_.notify(kGpuWakeHostRequest);
  return true;
}

std::optional<XenonSession::HostRequestResult> XenonSession::take_host_request_result() {
  std::scoped_lock lock(host_request_mutex_);
  auto result = std::move(host_request_result_);
  host_request_result_.reset();
  return result;
}

// GPU worker thread.
void XenonSession::service_host_requests() {
  if (!graphics_system_ || !gpu_ || !kernel_process_) return;
  const auto finish = [this](HostRequestResult result) {
    std::scoped_lock lock(host_request_mutex_);
    host_request_result_ = std::move(result);
  };
  // A GPU capture armed earlier ends here.
  if (gpu_capture_pending_) {
    if (auto result = graphics_system_->take_frame_capture_result()) {
      gpu_capture_pending_ = false;
      finish({"gpu capture", result->ok,
              result->ok ? result->path.string() : result->path.string() + ": " + result->error});
    }
  }
  const int kind = host_request_kind_.load();
  if (kind == 0) return;
  std::filesystem::path directory;
  std::uint32_t frames = 0;
  {
    std::scoped_lock lock(host_request_mutex_);
    directory = host_request_directory_;
    frames = host_request_frames_;
  }
  std::error_code error;
  if (!directory.empty()) std::filesystem::create_directories(directory, error);
  const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
  if (kind == 1) {
    gpu::PresentationFrame frame{};
    if (!presentation_frame_from(kernel_process_->gpu_front_buffer(), frame)) {
      finish({"screenshot", false, "no frame has been presented yet"});
    } else {
      const auto path = directory / ("xenon_screenshot_" + std::to_string(stamp) + ".png");
      gpu::PreparedPresentationFrame image{};
      bool captured = false;
      graphics_system_->run_backend_task([&] {
        captured =
            gpu_->capture_scanout(frame, frame.visible_width, frame.visible_height, image);
      });
      if (!captured || !write_png_rgba8(path, image)) {
        finish({"screenshot", false,
                captured ? "could not write " + path.string() : gpu_->last_error()});
      } else {
        finish({"screenshot", true, path.string()});
      }
    }
  } else {
    if (graphics_system_->frame_capture_armed()) {
      finish({"gpu capture", false, "a capture is already running"});
    } else {
      graphics_system_->arm_frame_capture(
          directory / ("gpu_capture_" + std::to_string(stamp) + ".xgc"), frames);
      gpu_capture_pending_ = true;
    }
  }
  host_request_kind_.store(0);
}

// Re-presents the last front buffer so a changed overlay reaches the screen
// while the guest is not presenting. Not a game frame: no perf frame, hitch
// tracking, frame dump or present counter (invariant I7).
void XenonSession::present_overlay_refresh() {
  if (!graphics_system_ || !gpu_ || !kernel_process_) return;
  gpu::PresentationFrame frame{};
  if (!presentation_frame_from(kernel_process_->gpu_front_buffer(), frame)) return;
  graphics_system_->run_backend_task([&] {
    const auto status = graphics_system_->present(*gpu_, frame);
    if (status == gpu::PresentStatus::Error || status == gpu::PresentStatus::SurfaceLost) {
      logging::Logger::instance().record(logging::Level::Error, "gpu",
                                         "overlay refresh present failed: " + gpu_->last_error());
    }
  });
  overlay_refreshes_.fetch_add(1u, std::memory_order_relaxed);
}

// ---- Module-facing runtime actions table ----

namespace {

XenonSession* session_of(void* context) { return static_cast<XenonSession*>(context); }

int32_t code(InvokeResult result) { return static_cast<int32_t>(result); }

void fill_state(const ActionState& state, XenonActionStateV1* out) {
  const auto capacity = out->struct_size;
  XenonActionStateV1 value{};
  value.struct_size = sizeof(XenonActionStateV1);
  value.availability = static_cast<std::uint8_t>(state.availability);
  value.enabled = state.enabled ? 1u : 0u;
  value.value = state.value;
  value.min = state.min;
  value.max = state.max;
  std::memcpy(out, &value, (std::min<std::size_t>)(capacity ? capacity : sizeof(value), sizeof(value)));
}

}  // namespace

void XenonSession::attach_module_runtime_actions() {
  detach_module_runtime_actions();
  if (!native_extension_handle_) return;
  auto* symbol = resolve_native_export("Xenon_AttachRuntimeActionsV1");
  if (!symbol) return;  // a module without the export loads unchanged
  module_attach_fn_ = reinterpret_cast<AttachRuntimeActionsFn>(symbol);

  module_actions_table_ = {};
  module_actions_table_.abi_version = XENON_RUNTIME_ACTIONS_ABI;
  module_actions_table_.struct_size = sizeof(XenonRuntimeActionsV1);
  module_actions_table_.context = this;
  module_actions_table_.invoke = [](void* ctx, const char* id, int64_t arg) -> int32_t {
    if (!ctx || !id) return code(InvokeResult::BadArgument);
    return code(session_of(ctx)->runtime_actions().post(id, arg));
  };
  module_actions_table_.query = [](void* ctx, const char* id, XenonActionStateV1* out) -> int32_t {
    if (!ctx || !id || !out) return code(InvokeResult::BadArgument);
    const auto view = session_of(ctx)->runtime_actions().find(id);
    if (!view) return code(InvokeResult::UnknownId);
    fill_state(view->state, out);
    return code(InvokeResult::Ok);
  };
  module_actions_table_.get_string = [](void* ctx, const char* key, char* buffer,
                                        uint32_t capacity, uint32_t* needed) -> int32_t {
    if (!ctx || !key) return code(InvokeResult::BadArgument);
    std::string text;
    if (!session_of(ctx)->runtime_actions().get_string(key, text)) {
      return code(InvokeResult::UnknownId);
    }
    if (needed) *needed = static_cast<uint32_t>(text.size() + 1u);
    if (!buffer || capacity < text.size() + 1u) return code(InvokeResult::BufferTooSmall);
    std::memcpy(buffer, text.c_str(), text.size() + 1u);
    return code(InvokeResult::Ok);
  };
  module_actions_table_.title_language = [](void* ctx) -> uint32_t {
    auto* xam = ctx ? session_of(ctx)->xam() : nullptr;
    return xam ? static_cast<uint32_t>(xam->locale().language()) : 1u;
  };
  module_actions_table_.open_overlay = [](void* ctx, const char* page) -> int32_t {
    if (!ctx || !page) return code(InvokeResult::BadArgument);
    return code(session_of(ctx)->runtime_actions().request_overlay_page(page));
  };
  module_actions_table_.register_item = [](void* ctx, const XenonMenuItemV1* item) -> int32_t {
    if (!ctx || !item || item->struct_size < sizeof(XenonMenuItemV1) || !item->id ||
        !item->query || !item->invoke || item->kind > XENON_KIND_CHOICE) {
      return code(InvokeResult::BadArgument);
    }
    ActionDescriptor descriptor{};
    descriptor.id = item->id;
    descriptor.label_key = item->label_key ? item->label_key : "";
    descriptor.fallback_label = item->fallback_label_utf8 ? item->fallback_label_utf8 : "";
    descriptor.kind = static_cast<ActionKind>(item->kind);
    descriptor.order = item->order;
    void* user = item->user;
    auto query_fn = item->query;
    auto invoke_fn = item->invoke;
    const bool added = session_of(ctx)->runtime_actions().register_module_action(
        std::move(descriptor),
        [user, query_fn]() {
          XenonActionStateV1 raw{};
          raw.struct_size = sizeof(raw);
          ActionState state{};
          if (query_fn(user, &raw) != XENON_ACTION_OK) {
            state.availability = Availability::Unavailable;
            return state;
          }
          state.availability = raw.availability == XENON_HIDDEN        ? Availability::Hidden
                               : raw.availability == XENON_UNAVAILABLE ? Availability::Unavailable
                                                                       : Availability::Available;
          state.enabled = raw.enabled != 0u;
          state.value = raw.value;
          state.min = raw.min;
          state.max = raw.max;
          return state;
        },
        [user, invoke_fn](std::int64_t arg) {
          return static_cast<InvokeResult>(invoke_fn(user, arg));
        });
    return added ? code(InvokeResult::Ok) : code(InvokeResult::BadArgument);
  };
  module_actions_table_.alloc_guest = [](void* ctx, uint32_t size, uint32_t alignment,
                                         uint32_t* out) -> int32_t {
    if (!ctx || !out || size == 0u) return code(InvokeResult::BadArgument);
    return session_of(ctx)->allocate_module_guest_memory(size, alignment, *out)
               ? code(InvokeResult::Ok)
               : code(InvokeResult::Unavailable);
  };

  runtime_actions_.begin_module_attach();
  module_attach_fn_(&module_actions_table_);
  runtime_actions_.end_module_attach();
  module_actions_attached_ = true;
  if (config_.enable_logging) {
    std::scoped_lock console_log_lock(console_log_mutex());
    std::cout << "[XenonSession] Module runtime actions attached ("
              << runtime_actions_.snapshot().size() << " actions registered)" << std::endl;
  }
}

bool XenonSession::allocate_module_guest_memory(std::uint32_t size, std::uint32_t alignment,
                                                std::uint32_t& out) {
  if (!memory_) return false;
  memory::GuestAddress address = 0;
  if (!memory_->allocate(size, alignment ? alignment : 16u, memory::kReadWrite,
                         /*top_down=*/true, address)) {
    return false;
  }
  {
    std::scoped_lock lock(host_request_mutex_);
    module_guest_allocations_.push_back(address);
  }
  out = address;
  return true;
}

void XenonSession::detach_module_runtime_actions() noexcept {
  if (!module_actions_attached_) return;
  module_actions_attached_ = false;
  if (module_attach_fn_) module_attach_fn_(nullptr);
  module_attach_fn_ = nullptr;
  runtime_actions_.remove_module_actions();
  std::vector<memory::GuestAddress> allocations;
  {
    std::scoped_lock lock(host_request_mutex_);
    allocations.swap(module_guest_allocations_);
  }
  if (memory_) {
    for (const auto address : allocations) static_cast<void>(memory_->release(address));
  }
}

}  // namespace xenon::core

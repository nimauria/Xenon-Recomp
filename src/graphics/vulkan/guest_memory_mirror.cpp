#include "xenon/gpu/vulkan/guest_memory_mirror.hpp"

#include <algorithm>
#include <cstring>
#include <span>
#include <vector>

#include "xenon/gpu/perf_stats.hpp"

namespace xenon::gpu::vulkan {

GuestMemoryMirror::~GuestMemoryMirror() { reset(); }

bool GuestMemoryMirror::initialize(VkPhysicalDevice physical_device,
                                   VkDevice device, CommandQueue& queue,
                                   memory::AddressSpace& memory) {
  reset();
  error_.clear();
  if (physical_device) limits_ = query_guest_memory_limits(physical_device);
  if (!mirror_.initialize(physical_device, device, memory::kPhysicalMemorySize,
                          VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                              VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                              VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                              VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                              VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) ||
      !upload_.initialize(physical_device, device, kTransferSize,
                          VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                              VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) ||
      !readback_.initialize(physical_device, device, kReadbackSize,
                            VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                            Buffer::kCpuReadback)) {
    error_ = "failed to allocate Vulkan Xbox physical-memory mirror transfers";
    reset();
    return false;
  }
  memory_ = &memory;
  queue_ = &queue;
  physical_device_ = physical_device;
  device_ = device;
  // Staged uploads are recorded ahead of whatever ordered work comes next.
  queue.set_pending_work_flush([this] { (void)flush_pending_uploads(); });
  coherency_.reset(memory::kPhysicalMemorySize, false);
  upload_ring_.reset(kTransferSize);
  readback_ring_.reset(kReadbackSize);
  std::span<std::byte> readback_bytes;
  if (!readback_.map(readback_bytes)) {
    error_ = "failed to map Vulkan guest-memory readback buffer";
    reset();
    return false;
  }
  publisher_.start(memory, coherency_, readback_bytes, kTransferSize,
                   [&queue](std::uint64_t value, std::uint32_t timeout_ms) {
                     return queue.wait_completed_concurrent(value, timeout_ms);
                   });
  return true;
}

void GuestMemoryMirror::reset() noexcept {
  // The publisher reads readback_ and coherency_; it stops first.
  publisher_.stop();
  if (queue_) queue_->set_pending_work_flush({});
  memory_ = nullptr;
  queue_ = nullptr;
  readback_.reset();
  snapshot_.reset();
  physical_device_ = VK_NULL_HANDLE;
  device_ = VK_NULL_HANDLE;
  upload_.reset();
  mirror_.reset();
  pending_.clear();
  coherency_.clear();
  upload_ring_.reset(0);
  readback_ring_.reset(0);
  shader_read_state_ = false;
  shader_write_state_ = false;
}

bool GuestMemoryMirror::synchronize() {
  return synchronize_range(0u, memory::kPhysicalMemorySize,
                           memory::GpuRangeUsage::Unrestricted);
}

bool GuestMemoryMirror::synchronize_range(
    std::uint32_t address, std::uint32_t width,
    memory::GpuRangeUsage usage, std::uint64_t read_epoch) {
  if (!memory_ || !queue_) {
    error_ = "Vulkan guest-memory mirror is not initialized";
    return false;
  }
  const auto plan = coherency_.plan_upload(memory_->coherency(), address, width,
                                            kTransferSize, usage, read_epoch);
  if (plan.ranges.empty()) return true;

  std::span<std::byte> upload_bytes;
  if (!upload_.map(upload_bytes)) {
    error_ = "failed to map Vulkan upload buffer";
    return false;
  }

  // Each range is staged in its own region of the upload ring and copied in
  // queue order, ahead of the work that reads it; the CPU waits only when the
  // ring wraps onto a region the GPU has not copied yet.
  const auto wait = [&](std::uint64_t value) {
    return queue_->flush() && queue_->wait_for_completion(value);
  };
  for (const auto& range : plan.ranges) {
    const auto chunk_address = range.address;
    const auto chunk_size = range.size;
    // Staged-but-unrecorded regions are not in the ring's in-flight list yet,
    // so a reservation that wraps onto them would overwrite them: record
    // them (they retire with this batch) before taking the next region.
    if (!pending_.empty() && upload_ring_.would_wrap(chunk_size) && !flush_pending_uploads())
      return false;
    const auto offset = upload_ring_.reserve(chunk_size, queue_->completed_value(), wait);
    if (!offset) {
      error_ = queue_->error().empty() ? "Vulkan upload ring reservation failed"
                                       : queue_->error();
      return false;
    }
    coherency_.commit_cpu_upload(chunk_address, chunk_size);
    bool copied = false;
    {
      const perf::ScopedTime timed(perf::Counter::MirrorSnapshotNs);
      copied = memory_->copy_physical_range(chunk_address,
                                            upload_bytes.subspan(*offset, chunk_size));
    }
    if (!copied) {
      coherency_.rollback_cpu_upload(chunk_address, chunk_size);
      error_ = "failed to snapshot Xbox physical memory";
      return false;
    }
    perf::add(perf::Counter::MirrorBytes, chunk_size);
    pending_.push_back({chunk_address, chunk_size, *offset});
  }
  return true;
}

bool GuestMemoryMirror::flush_pending_uploads() {
  if (pending_.empty()) return true;
  if (!queue_) return false;
  // Taken before recording: the queue's ordered-work hook may call back here
  // while the copy is being recorded, and must find nothing pending.
  auto group = std::move(pending_);
  pending_.clear();
  if (!queue_->execute_async([&](VkCommandBuffer command, std::uint32_t, std::uint32_t) {
        // Earlier work in this batch or a previous one may still read or write
        // the ranges: one dependency covers them all, then every copy, then
        // one dependency making them visible to every later read.
        std::vector<VkBufferMemoryBarrier2> barriers(group.size());
        std::vector<VkBufferCopy> copies(group.size());
        for (std::size_t i = 0; i < group.size(); ++i) {
          auto& before = barriers[i];
          before = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
          before.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
          before.srcAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
          before.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
          before.dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
          before.buffer = mirror_.buffer();
          before.offset = group[i].address;
          before.size = group[i].size;
          copies[i] = {group[i].offset, group[i].address, group[i].size};
        }
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.bufferMemoryBarrierCount = static_cast<std::uint32_t>(barriers.size());
        dependency.pBufferMemoryBarriers = barriers.data();
        vkCmdPipelineBarrier2(command, &dependency);
        vkCmdCopyBuffer(command, upload_.buffer(), mirror_.buffer(),
                        static_cast<std::uint32_t>(copies.size()), copies.data());
        for (auto& after : barriers) {
          after.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
          after.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
          after.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
          after.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
        }
        vkCmdPipelineBarrier2(command, &dependency);
      })) {
    for (const auto& upload : group) coherency_.rollback_cpu_upload(upload.address, upload.size);
    error_ = queue_->error();
    return false;
  }
  const auto retirement = queue_->retirement_value();
  for (const auto& upload : group) upload_ring_.commit(upload.offset, upload.size, retirement);
  shader_read_state_ = true;
  shader_write_state_ = false;
  ++upload_batches_;
  upload_ranges_ += group.size();
  perf::add(perf::Counter::MirrorBatches, 1u);
  perf::add(perf::Counter::MirrorRanges, group.size());
  return true;
}

void GuestMemoryMirror::mark_gpu_write(std::uint32_t address,
                                       std::uint32_t width) {
  if (memory_) {
    coherency_.mark_gpu_write(memory_->coherency(), address, width);
  } else {
    coherency_.mark_gpu_write(address, width);
  }
}

bool GuestMemoryMirror::has_gpu_dirty(std::uint32_t address,
                                      std::uint32_t width) const {
  return coherency_.has_gpu_dirty(address, width);
}

bool GuestMemoryMirror::make_cpu_visible(
    std::uint32_t address, std::uint32_t width,
    memory::GpuRangeUsage usage) {
  // Bytes the GPU never wrote are already current in guest RAM: no readback,
  // and no wait for readbacks of other ranges (a range with one in flight
  // stays GPU-dirty until it commits). Every indexed draw asks for its index
  // buffer, and waiting here cost a GPU round trip after every resolve.
  if (!coherency_.has_gpu_dirty(address, width)) return true;
  // Queued readbacks first, so this one is not planned and copied twice.
  return complete_cpu_visibility(true) && queue_cpu_visibility(address, width, usage) &&
         complete_cpu_visibility(true);
}

bool GuestMemoryMirror::queue_cpu_visibility(
    std::uint32_t address, std::uint32_t width,
    memory::GpuRangeUsage usage) {
  if (!memory_ || !queue_) {
    error_ = "Vulkan guest-memory mirror is not initialized";
    return false;
  }
  if (!flush_pending_uploads()) return false;
  const auto plan = coherency_.plan_readback(memory_->coherency(), address, width,
                                             kTransferSize, usage);
  for (const auto& range : plan.ranges) {
    // A region is free again once the publisher has written its readback
    // into guest memory, which it does only after the GPU finished the copy.
    const auto consumed =
        (std::min)(publisher_.published_through(), queue_->completed_value());
    const auto offset = readback_ring_.reserve(
        range.size, consumed, [&](std::uint64_t value) { return wait_readbacks(value); });
    if (!offset) {
      if (error_.empty())
        error_ = queue_->error().empty() ? "Vulkan readback ring reservation failed"
                                         : queue_->error();
      return false;
    }
    const bool read_state = shader_read_state_;
    const bool write_state = shader_write_state_;
    if (!queue_->execute_async([&](VkCommandBuffer command, std::uint32_t, std::uint32_t) {
          // Earlier shader or copy work in this batch or a previous one
          // wrote the range (a resolve, a memory export).
          VkBufferMemoryBarrier2 before{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
          before.srcStageMask = (read_state || write_state) ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT
                                                            : VK_PIPELINE_STAGE_2_NONE;
          before.srcAccessMask = (read_state ? VK_ACCESS_2_MEMORY_READ_BIT : 0) |
                                 (write_state ? VK_ACCESS_2_MEMORY_WRITE_BIT : 0);
          before.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
          before.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
          before.buffer = mirror_.buffer();
          before.offset = range.address;
          before.size = range.size;
          VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
          dependency.bufferMemoryBarrierCount = 1;
          dependency.pBufferMemoryBarriers = &before;
          vkCmdPipelineBarrier2(command, &dependency);
          VkBufferCopy copy{range.address, *offset, range.size};
          vkCmdCopyBuffer(command, mirror_.buffer(), readback_.buffer(), 1, &copy);
          VkBufferMemoryBarrier2 host{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
          host.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
          host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
          host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
          host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
          host.buffer = readback_.buffer();
          host.offset = *offset;
          host.size = range.size;
          dependency.pBufferMemoryBarriers = &host;
          vkCmdPipelineBarrier2(command, &dependency);
        })) {
      error_ = queue_->error();
      return false;
    }
    // The copy reads the mirror: later writes must wait for it.
    shader_read_state_ = true;
    const auto value = queue_->retirement_value();
    readback_ring_.commit(*offset, range.size, value);
    publisher_.push(range, *offset, value);
  }
  return true;
}

bool GuestMemoryMirror::record_snapshot(std::uint32_t address, std::uint32_t size,
                                        std::uint64_t offset, std::uint64_t capacity) {
  if (!memory_ || !queue_ || !size || offset + size > capacity ||
      std::uint64_t(address) + size > memory::kPhysicalMemorySize) {
    error_ = "Vulkan resolve snapshot range is invalid";
    return false;
  }
  if (!snapshot_.buffer() &&
      !snapshot_.initialize(physical_device_, device_, capacity,
                            VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                                VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                            Buffer::kCpuReadback)) {
    error_ = "failed to allocate the Vulkan resolve snapshot buffer";
    return false;
  }
  if (!flush_pending_uploads()) return false;
  if (!queue_->execute_async([&](VkCommandBuffer command, std::uint32_t, std::uint32_t) {
        VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
        barrier.buffer = mirror_.buffer();
        barrier.offset = address;
        barrier.size = size;
        VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        dependency.bufferMemoryBarrierCount = 1;
        dependency.pBufferMemoryBarriers = &barrier;
        vkCmdPipelineBarrier2(command, &dependency);
        const VkBufferCopy copy{address, offset, size};
        vkCmdCopyBuffer(command, mirror_.buffer(), snapshot_.buffer(), 1, &copy);
        barrier.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
        barrier.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barrier.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        barrier.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
        barrier.buffer = snapshot_.buffer();
        barrier.offset = offset;
        vkCmdPipelineBarrier2(command, &dependency);
      })) {
    error_ = queue_->error();
    return false;
  }
  // The copy reads the mirror: later writes must wait for it.
  shader_read_state_ = true;
  return true;
}

std::span<const std::byte> GuestMemoryMirror::snapshot_bytes() {
  std::span<std::byte> bytes;
  if (!snapshot_.buffer() || !snapshot_.map(bytes)) return {};
  return bytes;
}

bool GuestMemoryMirror::wait_readbacks(std::uint64_t value) {
  if (!queue_->flush()) {
    error_ = queue_->error();
    return false;
  }
  if (!publisher_.wait_published(value)) {
    error_ = "Vulkan guest-memory readback failed: " + publisher_.error();
    return false;
  }
  return true;
}

bool GuestMemoryMirror::complete_cpu_visibility(bool wait) {
  if (!memory_ || !queue_) {
    if (!publisher_.pending()) return true;
    error_ = "Vulkan guest-memory mirror is not initialized";
    return false;
  }
  // The publisher writes each readback into guest memory as soon as the GPU
  // finishes it; waiting means submitting the open batch and letting it
  // catch up with everything queued so far.
  if (wait && publisher_.pending() && !wait_readbacks(publisher_.last_value())) return false;
  if (const auto failure = publisher_.error(); !failure.empty()) {
    error_ = "Vulkan guest-memory readback failed: " + failure;
    return false;
  }
  return true;
}

void GuestMemoryMirror::prepare_shader_access(VkCommandBuffer command,
                                               bool writable) {
  if (!command || !mirror_.buffer()) return;

  VkBufferMemoryBarrier2 barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
  barrier.srcStageMask = (shader_read_state_ || shader_write_state_)
                             ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT
                             : VK_PIPELINE_STAGE_2_NONE;
  barrier.srcAccessMask =
      (shader_read_state_ ? VK_ACCESS_2_MEMORY_READ_BIT : 0) |
      (shader_write_state_ ? VK_ACCESS_2_MEMORY_WRITE_BIT : 0);
  // GPU resolves write the mirror from compute.
  barrier.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT |
                         VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT |
                         VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
  barrier.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT |
                          (writable ? VK_ACCESS_2_SHADER_WRITE_BIT : 0);
  barrier.buffer = mirror_.buffer();
  barrier.offset = 0;
  barrier.size = VK_WHOLE_SIZE;

  // Only a hazard needs a barrier: earlier shader writes (a resolve, a memory
  // export) before any access, or earlier reads before this write. Uploads
  // already make their copies visible to every later read (see
  // synchronize_range()), so a read after reads needs none - a barrier on
  // every draw serialized the GPU between draws. Consecutive memexport draws
  // still get one: the earlier one's writes are pending.
  if (needs_shader_access_barrier(writable)) {
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.bufferMemoryBarrierCount = 1;
    dependency.pBufferMemoryBarriers = &barrier;
    vkCmdPipelineBarrier2(command, &dependency);
  }
  shader_read_state_ = true;
  shader_write_state_ = writable;
}

}  // namespace xenon::gpu::vulkan

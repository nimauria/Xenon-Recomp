#pragma once

#include <cstdint>

namespace xenon::gpu {

// What a host GPU queue can say about one of its timeline values.
//
//   Complete  the work up to the value has finished on the GPU, and what it
//             wrote may be read.
//   Pending   not finished yet (it may not even be submitted yet).
//   Failed    it never will finish: the device was lost (removed, hung, reset)
//             or the submission carrying the value failed. Nothing that work
//             was to write may be read as if it had been written.
//
// A lost D3D12 device reports every fence value as complete (UINT64_MAX), and
// a failed submission leaves its value unsignalled forever: a caller that only
// asked "complete?" either read buffers the GPU never wrote or waited forever.
enum class GpuCompletion : std::uint8_t { Complete, Pending, Failed };

}  // namespace xenon::gpu

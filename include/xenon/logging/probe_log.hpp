#pragma once

// Investigation probes: append-only diagnostic files written to the process
// working directory (for example `vsync_cb_diag.log`). They were added while
// tracing Ace Combat 6 runtime stalls and are kept as evidence for that
// investigation. High-volume paths record bounded events instead
// (xenon/logging/diagnostic_events.hpp).
//
// Probes are off unless XENON_PROBE_LOGS=1 is set in the environment (or
// set_probe_logs_enabled(true) is called). Files go to the working directory
// unless set_probe_log_directory() names another (the runtime host uses its
// run folder, beside that run's error logs). Each file is truncated by its
// first record in a process and holds at most kProbeLogByteLimit bytes per
// run; the last line then says the log was truncated.

#include <cstddef>
#include <cstdint>
#include <string>

#if defined(__GNUC__) || defined(__clang__)
#define XENON_PROBE_LOG_FORMAT(format_index, args_index) \
  __attribute__((format(printf, format_index, args_index)))
#else
#define XENON_PROBE_LOG_FORMAT(format_index, args_index)
#endif

namespace xenon::logging {

// The default per-file cap. A file whose volume is high by design (the
// per-frame timeline: ~400 bytes a frame is 4 MiB in under three minutes at
// 60 fps) raises its own with set_probe_log_limit().
inline constexpr std::uint64_t kProbeLogByteLimit = std::uint64_t{4} << 20;

// Sets the byte cap of one file (instead of kProbeLogByteLimit), before or
// after its first record; a file already truncated stays truncated. Zero
// restores the default.
void set_probe_log_limit(const char* file_name, std::uint64_t bytes);
[[nodiscard]] std::uint64_t probe_log_limit(const char* file_name);

// A cap in MiB from an environment value ("256"): `default_mib` when the text
// is absent, not a plain number or zero; larger values are held to 64 GiB.
// Returns bytes.
[[nodiscard]] std::uint64_t byte_limit_from_megabytes_text(const char* text,
                                                           std::uint64_t default_mib) noexcept;

[[nodiscard]] bool probe_logs_enabled() noexcept;
void set_probe_logs_enabled(bool enabled) noexcept;
// Probes that copy and hash whole front buffers (every full-screen resolve,
// every dumped frame) cost enough to distort the run they are measuring: they
// need XENON_PROBE_FRONTBUFFER_HASH=1 (or set_frontbuffer_hash_probes(true))
// as well as probe logs.
[[nodiscard]] bool frontbuffer_hash_probes_enabled() noexcept;
void set_frontbuffer_hash_probes(bool enabled) noexcept;

// Where probe files are written; empty means the working directory. A file
// written before the change is truncated again by its first record after it.
void set_probe_log_directory(const std::string& directory);
[[nodiscard]] std::string probe_log_directory();

// Writes one printf-formatted record (at most 1 KiB) to `file_name`. A no-op
// while probes are off or once the file reached its limit; a file that cannot
// be opened is skipped.
void append_probe_log(const char* file_name, const char* format, ...)
    XENON_PROBE_LOG_FORMAT(2, 3);

// The same, written whether or not probes are on: for low-volume run records
// every run keeps (perf_frame.log, one line a second), in the same directory
// and under the same per-file limit.
void append_run_log(const char* file_name, const char* format, ...)
    XENON_PROBE_LOG_FORMAT(2, 3);

}  // namespace xenon::logging

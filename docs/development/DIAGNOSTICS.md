# Diagnostics and developer switches

Environment variables and tools for developers. Most are diagnostic: they cost time, memory or disk space and are meant for investigating a run, not for play. A few restore an older code path so that it can be compared with the current one.

[Back to the README](../../README.md) · [Architecture overview](../architecture/OVERVIEW.md) · [Testing](TESTING.md)

A switch that takes no value is turned on with `1` and is off by default. In the runtime host, logs go to `<session>/errors/<stamp>/probes`. Outside the host, probe logs go to the working directory.

- **Run records** (`perf_frame.log`, `hitches.log`, `slow_events.log`, `gpu_capture.log` and similar) are written whether or not probes are on.
- **Probe logs** (the `*_diag.log` files and `audio_trace_*.log`) are written only with `XENON_PROBE_LOGS=1` or the launch configuration's `probeLogs`. Each is capped at 4 MiB per run unless stated.

## Logging and recording

| Variable | Effect | Default | Writes |
| --- | --- | --- | --- |
| `XENON_PROBE_LOGS` | Turns the investigation probe logs on | off | `*_diag.log` |
| `XENON_PROBE_FRONTBUFFER_HASH` | Also hashes whole front buffers in the probes (every full-screen resolve and dumped frame). Costly | off | `frontbuffer_diag.log` |
| `XENON_DIAG_EVENTS` | Records wait, signal and lock events in a ring of 65,536 entries, reported when a session stops (launch configuration: `diagnosticEvents`) | off | console log |
| `XENON_ACTIVITY_TRACE` | Records every kernel/XAM call, draw, resolve, present, vsync and audio callback | off | `activity_trace.log`, `activity_summary.txt` |

## Performance and profiling

| Variable | Effect | Default | Writes |
| --- | --- | --- | --- |
| `XENON_HOST_PROFILE` | Host sampling profiler that names generated code by guest function. `1` samples every 1 ms; a larger number is the interval in microseconds (minimum 100). Also turns on the wait profile and frame timeline | off | `host_profile.log` |
| `XENON_HOST_PROFILE_CALLERS=<n>` | Number of caller functions the host profiler reports (up to 200) | profiler default | `host_profile.log` |
| `XENON_GUEST_PROFILE` | Samples guest threads; rewritten every 30 s. Takes `1` or a file path. Also prints an audio callback rate line every 5 s | off | `guest_profile.log`, or the path given |
| `XENON_WAIT_PROFILE` | Attributes every blocking guest wait to thread, object and releasing signal | off | `wait_profile.log`, `blocked_callers.log` |
| `XENON_FRAME_TIMELINE` | One line per presented frame | off | `frame_timeline.log`, `av_sync.log` |
| `XENON_FRAME_TIMELINE_LOG_MB` | Size cap of the frame timeline | 512 | |
| `XENON_FRAME_TIMELINE_LUMA=0` | Drops the luminance column from the timeline | on | |
| `XENON_AV_SYNC_LOG` | Audio against picture, one line per presented frame | off (on with the timeline) | `av_sync.log` |
| `XENON_AV_SYNC_LOG_MB` | Size cap of the A/V log | 128 | |
| `XENON_HITCH_LOG=0` | Turns off the hitch watch, which reports frames well over the recent median | on | `hitches.log`, `slow_events.log` |

At the end of a session `bottlenecks.log` ranks where the run's time went. `perf_frame.log` is written once a second.

## Frames, captures and dumps

| Variable | Effect | Default | Writes |
| --- | --- | --- | --- |
| `XENON_FRAME_DUMP=<dir>` | Saves presented frames at 640x360 as BMP | off | `frame_<ms>_<index>.bmp` |
| `XENON_FRAME_DUMP_EVERY=<n>` | Saves every n-th frame | 10 | |
| `XENON_FRAME_ANOMALY` | With `XENON_FRAME_DUMP`, saves black, white, green or sudden-brightness frames, and writes the last 32 frames' screen-wide passes, the draws that were read but not drawn (with the reason), and every draw and command buffer of the newest 4 frames, at a sudden change. Reads every frame back | off | `anomaly_*.bmp`, `anomalies.log`, `post_history.log` |
| `XENON_ANOMALY_CAPTURE` | Also arms a GPU capture at an anomaly | off | `gpu_capture_anomaly_*.xgc` |
| `XENON_ANOMALY_CAPTURE_COUNT` | Captures per run | 12 | |
| `XENON_ANOMALY_CAPTURE_COOLDOWN_MS` | Minimum gap between captures | 2000 | |
| `XENON_ANOMALY_CAPTURE_MAX_MB` | Byte budget for images and captures | 4096 | |
| `XENON_ANOMALY_CAPTURE_FRAMES` | Frames each anomaly capture records (1 to 600) | 2 | |
| `XENON_RESOLVE_SNAPSHOTS` | With the anomaly watch, keeps each resolve's destination for the last 8 frames and writes them at a sudden change, at most 6 times a run. Costs GPU time and 192 MiB of memory | off | `resolves_<time>_<frame>/` |
| `XENON_GPU_CAPTURE` | Allows live GPU capture: a file named `capture.signal` in the probe directory, or a second above the draw threshold, records one | off | `gpu_capture_<n>.xgc`, `gpu_capture.log` |
| `XENON_GPU_CAPTURE_FRAMES` | Frames per capture (1 to 600) | 2 | |
| `XENON_GPU_CAPTURE_DRAWS` | Draws in one second that trigger an automatic capture; 0 turns this off | 30000 | |
| `XENON_GPU_CAPTURE_COUNT` | Automatic captures per run | 1 | |
| `XENON_GPU_TRACE=<w>x<h>` | Traces GPU events once a colour target of that size is drawn | off | `gpu_trace.log` in the error log directory |
| `XENON_GPU_TRACE_EVENTS` | Events per trace | 3000 | |
| `XENON_GPU_TRACE_SKIP` | Leaves the first n events out | 0 | |
| `XENON_GPU_TRACE_TRIGGER=<file>` | Takes a trace each time the file appears (the file is removed) | none | `gpu_trace_<n>.log` |
| `XENON_GPU_TRACE_IMAGES` | While tracing, saves the destinations of supported colour resolves | off | `trace<n>_*.bmp` |
| `XENON_GPU_TRACE_IMAGE_BASE=<hex>` | Limits those images to resolves to one address | any | |
| `XENON_GPU_PROBE_FORMAT=<n>` | Samples colour target 0 after draws into render-target format n, a limited number of times | off | GPU log |
| `XENON_SHADER_DUMP=<dir>` | Writes each translated shader with its Xenos microcode | off | `<hash>.vs.hlsl`, `<hash>.ps.hlsl` |
| `XENON_AUDIO_CAPTURE=<file>` | Records what the runtime sends to the audio device | off | the file given |
| `XENON_AUDIO_STALL_PROBE` | Samples guest threads while an audio render callback overruns | off | `audio_stall_probe.log` |
| `XENON_XMA_DUMP=<dir>` | Dumps XMA contexts and their decoded streams | off | `events.txt`, `ctx*_s*` files |
| `XENON_CRASH_DUMP` | Windows only: `full` adds all committed memory; `off` or `0` writes no dump | small dump | `crash.dmp` beside `crash.log` |

## Guest CPU investigation

Only calls that go through the compiled lookup are visible to tracing and interpretation; direct calls within a module bypass them. See [`call_trace.hpp`](../../include/xenon/cpu/call_trace.hpp).

| Variable | Effect | Default | Writes |
| --- | --- | --- | --- |
| `XENON_CALL_TRACE=<hex>[@<reg>:<bytes>][,...]` | Traces calls to up to 16 guest functions, with optional memory dumps | off | `call_trace.log` |
| `XENON_CALL_TRACE_LIMIT` | Records per function | 64 | |
| `XENON_CALL_TRACE_EVERY` | After the limit, logs every n-th call | 1000 | |
| `XENON_CALL_TRACE_DIR` | Output directory for the call trace and call graph | working directory | |
| `XENON_CALL_GRAPH` | Counts guest call edges per thread | off | `call_graph.log` |
| `XENON_INTERPRET_RANGE=<hex>-<hex>[,...]` | Runs functions in these ranges in the fallback interpreter | none | |
| `XENON_WRITE_TRAP=<hex>[,...]` | Reports stores to the listed guest addresses | none | `signal_write_trap_diag.log` |
| `XENON_WRITE_WATCH=<hex>[:<hex length>]` | Reports stores to a physical range (length defaults to 16 bytes) | none | `write_watch_diag.log` |
| `XENON_WRITE_WATCH_REPORTS` | Maximum write-watch reports | 256 | |

## Comparison and behaviour switches

| Variable | Effect | Default |
| --- | --- | --- |
| `XENON_MEMORY_STRICT` | Turns off native guest memory access | off |
| `XENON_FP_STRICT` | Uses the per-operation floating-point path | off |
| `XENON_FP_EXACT_STATUS=0` | Restores the old floating-point status behaviour | exact |
| `XENON_WAIT_SPIN=<microseconds>` | Spin before a guest wait blocks; 0 turns it off (maximum 100) | 4 |
| `XENON_GPU_RPTR_AFTER_WORK` | Returns the ring read pointer only after the work is done | off |
| `XENON_EDRAM_GPU_CANONICAL=0` | Turns off GPU-side canonical EDRAM loads and flushes | on |
| `XENON_VERTEX_READ_NOW` | Reads vertex data as guest memory stands at each draw | off |
| `XENON_D3D12_ADAPTER=warp` | Forces the WARP software adapter | hardware |
| `XENON_D3D12_DEBUG` | Enables the Direct3D 12 debug layer and logs its messages | off |
| `XENON_VULKAN_MAX_STORAGE_BUFFER_RANGE=<bytes>` | Lowers the device's storage-buffer limit, to test small windows | device limit |

## GPU execution switches

Each part of [GPU execution](../architecture/OVERVIEW.md#gpu-execution-gpu-v3) can be switched off to compare against it.

| Variable | Effect | Default |
| --- | --- | --- |
| `XENON_GPU_BACKEND_THREAD=0` | IR is played on the pump thread | own thread |
| `XENON_GPU_PIPELINED_DRAINS=0` | Each drain waits for its own work before the next one starts | pipelined |
| `XENON_GPU_RECORD_THREADS=<n>` | Recording workers; 0 records every run inline (up to 16) | one per eight hardware threads, from one to four |
| `XENON_GPU_ASYNC_SHADERS=0` | Shaders compile where they are consumed | asynchronous |
| `XENON_GPU_SHADER_THREADS=<n>` | Shader compile workers (1 to 32) | one per four hardware threads, from one to six |
| `XENON_ASYNC_PIPELINES=0` | Creates pipelines on the draw path | worker pool |
| `XENON_PRESENT_AT_SWAP=0` | Presents at the next vblank instead of where the flip executes | at the flip |

## Input, mods, preparation and build

| Variable | Effect | Default |
| --- | --- | --- |
| `XENON_INPUT_SCRIPT=<file>` | Plays timed events as player 1's controller; overrides the launch configuration's `inputScript` | none |
| `XENON_TEXTURE_DUMP=<dir>` | Writes each game texture once as `<hash>_<width>x<height>_<format>.dds` | off |
| `XENON_TEXTURE_MODS=<dir>` | Samples replacement `.dds` files named by hash ([texture mods](../architecture/OVERVIEW.md#texture-mods)) | off |
| `XENON_CODEGEN_PROMOTE_REGS=0` | At preparation, stops keeping guest registers in C++ locals | on |
| `XENON_CODEGEN_INDIRECT_CACHE=0` | At preparation, turns off the per-site indirect-call caches | on |
| `XENON_GAME_COMPILER` | `auto`, `clang`, `msvc` or a path: the game module compiler for `xenon-prepare` (also `--compiler`) | `auto` |
| `CLANG_CL` | Path to clang-cl | searched for |
| `XENON_MSYS2_BASH` | MSYS2 `bash` used to build FFmpeg | searched for |
| `XENON_CMAKE_COMMAND`, `XENON_CMAKE_GENERATOR`, `XENON_CMAKE_GENERATOR_PLATFORM`, `XENON_CMAKE_GENERATOR_TOOLSET`, `XENON_CMAKE_GENERATOR_INSTANCE`, `XENON_CMAKE_MAKE_PROGRAM` | CMake settings for the dependency bootstrap (`tools/deps/bootstrap.py`) | inherited from the build |
| `XENON_RUN_CONFIG` | Settings file for `run_capture.py` | `~/.xenon/run_capture.json` |

## Test switches

| Variable | Effect | Default |
| --- | --- | --- |
| `XENON_FUZZ_ITERATIONS` | Iterations of `xenon_input_fuzz_tests` | 1500 |
| `XENON_FUZZ_SEED` | Base seed of the fuzzer | fixed |
| `XENON_FUZZ_REPLAY=<file>` with `XENON_FUZZ_TARGET=<name>` | Runs one input against one parser | none |
| `XENON_TEST_CXX`, `XENON_TEST_CLANG_CL` | Compilers used by the native cache tests | searched for |

## Tools

| Tool | Purpose |
| --- | --- |
| `draw-bench [--vulkan] [--profile]` | Deterministic renderer benchmark without a game (`tools/draw_bench.cpp`) |
| `gpu-replay <capture.xgc>` | Replays a captured frame as a benchmark of real work; `--verify` checks determinism, `--shader-cache DIR` fills a session's shader and pipeline cache |
| `tools/run_summary.py <run directory>` | Frame-time percentiles, audio rate, per-draw cost and wait totals; fails when a metric regresses past a budget against a saved baseline |
| `tools/development/run_capture.py` | Runs the game for a fixed time with a scripted controller, saves screenshots and reports frame times |
| `tools/development/frames_sheet.py` | Turns saved frames into contact sheets |

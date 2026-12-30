# Progress and measurements

Dated history for Project Gracemeria, the *Ace Combat 6: Fires of Liberation* integration. The current summary is in the [README](../README.md#current-milestone-project-gracemeria). Figures describe the run and date stated with them, and later work may have changed them.

## Status on 23 December 2026

From the project owner's testing and unattended runs of the US disc:

- **The game loads through the main menu, hangar and briefing into the first mission.** Geometry, HUD, the mission-failed screen and the replay view draw correctly in the frames checked.
- **Missions run at 30 fps, which is what the game asks for.** In a 381 s run on 23 December the median was 30.0 frames a second, and in the typical second 99% of frames took no more than 33.7 ms.
- **60 fps is not there yet.** With a timing-only override in the module (13 December), light scenes of about 890 draws held 16.7 ms and heavy scenes of about 1,700 draws took 33.4 ms. The limit is CPU-side graphics work and the waits between Xenon's graphics threads, not the GPU. The override also runs the game at double speed, because AC6 advances its simulation in fixed 1/30 s steps; a real 60 fps mode needs that handled in the Project Gracemeria module.
- **Open rendering faults:**
  - The screen turns white for one or two frames at points in the first mission, not only when the aircraft is hit. It is intermittent and unexplained.
  - On 13 December the same point also showed a frame of large coloured blocks, followed by dark frames.
  - Faults reported in November (the communication box, the gun camera, missing trees, shadow fragments on cutscene characters, blocky smoke, ghosting, cutscene synchronisation) have not been re-checked since and should be treated as open.
- **Audio** last held the device's full rate in a 12-minute run on 21 November. That has not been re-measured since.

## Latest progress (to 23 December 2026)

- **Unattended test runs.** `tools/development/run_capture.py` runs the game for a fixed time with a scripted controller, saves screenshots and reports frame times; `tools/development/frames_sheet.py` turns the screenshots into contact sheets.
- **GPU captures record guest memory as each drain read it.** They used to snapshot it when recording ended, so long replays showed stripes, blocks and garbled text that the game never drew.
- **Flash diagnostics.** When the picture suddenly changes brightness or turns white, the screen-wide passes of the last 32 frames are written to `post_history.log` with their shader constants.
- **Logs count repeats** instead of writing the same entry again.
- **Preparation** waits out a short Windows file hold before promoting a build, instead of failing with "Access is denied".
- **Project Gracemeria** has a revision profile for the US disc with Title Update 2.

## Latest progress (12 to 21 November 2026)

This is the work that landed after the 12 November test.

**Measured on 21 November** (one cold-cache run of about 12 minutes, Ace Combat 6 US, game module built with clang-cl; the first run since these changes, so nothing here is an A/B comparison of a single change):

| Measure | Result |
| --- | --- |
| Audio render callbacks | 187.5 a second, with no underruns (the game needs 187.5; earlier runs measured 105 to 115) |
| Frames | 21,252 presented in 719 s; frame time 33.4 ms median, 36.1 ms at the 99th percentile |
| GPU | idle 94.5% of the run: the GPU is not the limit |
| CPU cost, summed over threads | command ring decode 14.9 ms and backend work 11.7 ms per frame |
| Waits for shaders and pipelines | under 1% of the run, but mission loads still showed hitches up to 920 ms with 433 ms spent waiting on shaders |

The frame rate here is the 30 fps the game asks for, so it shows headroom, not a higher rate. The rendering faults listed above were still present: the depth-binding fix below was in this build and did not clear them.

- **Mission timing.** In missions the aircraft seemed to move about twice as fast as real time. A probe run ruled out Xenon's clocks: the game swaps about 30 times a second, the guest timebase runs at 50 MHz, vblank callbacks arrive about 59 times a second, and the game measures each frame at about 33.4 ms. A 20 November run then measured the mission clock at real time against the frame timestamps. Frames the game paced at 33.3 ms were reaching the screen 17 to 44 ms apart, because each was presented at the next vblank, queued behind the following frame's draws. Frames are now presented where their flip executes (see [Presentation](architecture/OVERVIEW.md#xenos-graphics)).
- **Mission audio crackled** because the guest's audio render callbacks ran below the rate the device needs, about 187 a second. Part of the shortfall was Xenon's: the callback pump waited out a 2 ms timeout after every batch even with credits free, which held AC6 to about 105 callbacks a second. It now issues the next callback as soon as a credit is free. AC6's mixer also spends most of its time in generated code, which the CPU changes below address. After these changes the 21 November run held the full rate; which change contributed how much has not been measured separately.
- **GPU V3, the multi-threaded renderer.** Rendering work moved off the command processor's thread (see [GPU execution](architecture/OVERVIEW.md#gpu-execution-gpu-v3)). Since then:
  - Direct3D 12 keeps compiled pipelines in a pipeline library, and long runs of draws are recorded on worker threads;
  - both backends submit up to 1024 draws per batch;
  - index buffers are converted once, cached, and drawn from a GPU-resident buffer;
  - EDRAM surfaces are looked up by exact keys instead of a byte-wise hash, and EDRAM loads, and flushes from native images back to canonical EDRAM, are done on the GPU;
  - cached resources are invalidated through an index, and resident memory uses best-fit allocation;
  - index buffers are read as guest memory stood at the latest synchronisation point, as vertices and textures already were, instead of taking a fresh memory epoch per draw, which could drain every core's store buffer once per draw;
  - IR command buffers are reused from a small pool instead of being allocated for every ring execution;
  - the GPU fence is queried only when something waits on it, and barriers are grouped by kind;
  - constant buffers are staged by dirty 256-byte block, texture changes are found through a journal of guest writes instead of a page walk where the journal covers them (in the 21 November run the walk was still used almost every time, which is being investigated), and bind state is shadowed so unchanged bindings are not set again;
  - pipelines are created on the shader worker pool while the frontend keeps preparing later draws, and a draw waits only at the point it is recorded (creating pipelines ahead of their first draw is designed but not yet wired) (`XENON_ASYNC_PIPELINES=0` restores creation on the draw path);
  - the pipeline cache key now covers whether a depth target is bound, its format and the pixel-shader variant, and a draw whose colour and depth targets share an EDRAM base binds no depth target (binding both had handed the colour tiles to the depth image, which the next colour use then copied back over the colour);
  - the ring read pointer the guest sees is the command processor's fetch position;
  - Vulkan samplers come from the state each draw binds, as on Direct3D 12.
- **Vulkan binds guest memory in windows** no larger than the device's storage-buffer limit, so devices with smaller limits can run it (XEN-001).
- **CPU and generated code:**
  - guest registers a function uses are kept in C++ locals inside the generated function, and written back to the CPU state before anything can observe it (calls, hooks, traps, system calls, safepoints, faults). `XENON_CODEGEN_PROMOTE_REGS=0` turns this off at preparation;
  - calls to the register save/restore helpers (`__savegprlr`/`__restgprlr`) and to native replacements such as `memcpy` are direct calls, not registry lookups;
  - the guest's spin-wait priority hints (`or 1,1,1`, `or 6,6,6`, `or 31,31,31`) now also emit a host spin-wait pause;
  - floating-point status is exact in the default path: the host's sticky flags are folded into the guest's FPSCR where the guest can observe it, instead of reading and writing MXCSR around every operation. Host code and vector arithmetic cannot leak flags into the guest's FPSCR, and a result is not written when an enabled invalid-operation or zero-divide exception applies. The per-operation path is used only when exceptions are enabled, rounding is not to nearest, or `XENON_FP_STRICT=1` (`XENON_FP_EXACT_STATUS=0` restores the old behaviour). In a microbenchmark the default path costs about 1.9 ns an operation against about 23 ns for the per-operation path. Not modelled: the exponent-adjusted result the architecture writes for an enabled overflow or underflow exception;
  - register spills for the save/restore helpers are emitted inline, and each indirect call site caches its last target, invalidated whenever the set of compiled functions changes (`XENON_CODEGEN_INDIRECT_CACHE=0` turns it off at preparation); the native `memcpy`/`memcmp`-family replacements no longer stage through the heap;
  - VMX semantics are inlined, partial quadword loads and stores are handled, and vector loads and stores, CR helpers and fused multiply-add are cheaper;
  - memory accesses store only the current instruction address, and write traps are tested out of line and catch stores of any width;
  - two host stack overflows about five minutes into a mission are fixed: returns and tail branches between interpreted and compiled code go back to the caller instead of nesting.
- **Recompilation and preparation:**
  - `.pdata` is read as the Xbox 360's 8-byte big-endian exception directory instead of as x64 records. AC6's directory now yields 8,163 functions instead of 2,739 bogus seeds, and the exception-handler words in front of a function are never treated as code;
  - game modules are built with clang-cl when it is installed (see [Requirements](development/BUILDING.md#requirements));
  - MSVC compiles a function whose generated body is over 3,000 lines with global optimisation off, which bounds compile time;
  - content-defined shard boundaries, so a changed function rewrites about one shard instead of several;
  - module workspaces share the runtime's verified objects, and the compilation graph stores only region IR;
  - runtime observations are compiled without failing preparation.
- **Kernel:** waits keep the 100 ns precision of guest timeouts, a zero delay yields the processor, and a wait spins for a few microseconds before blocking (`XENON_WAIT_SPIN=0` turns the spin off); in a microbenchmark a thread-to-thread wake-up fell from about 5.6 to 7.7 µs to about 0.6 to 0.7 µs. Spin locks and interlocked SLists take one compare-and-swap instead of a reservation loop under a process-wide mutex; each import thunk keeps its resolved export until the export registry changes; a race that let a plain store slip past a reservation is fixed.
- **Audio:** the render-callback pump issues the next callback as soon as a credit is free; XMA decoding continues correctly past a packet run-on, and races between XMA context locks and kicks are fixed.
- **Input:** game modules can supply input profiles, and the mouse can be captured. An input script (`XENON_INPUT_SCRIPT`, or `inputScript` in the launch configuration) plays timed events as player 1's controller, for repeatable runs.
- **Display timing:** each frame is presented where its flip executes; a vblank interrupt is never delivered in the middle of a present; guest vblanks are no longer locked to displays that wait slower than they report.
- **Tools and diagnostics:**
  - `draw-bench`, a deterministic renderer benchmark, and `gpu-replay`, which replays a frame captured from a live session as a benchmark of real work. `gpu-replay --shader-cache` fills a session's shader and pipeline cache from a capture;
  - a host sampling profiler, with symbols in Release builds, that names generated code by guest function;
  - every kernel call is timed. `slow_events.log` lists non-wait calls and callbacks over 5 ms, and `hitches.log` reports frames well over the recent median with what each guest thread was running (`XENON_HITCH_LOG=0` turns it off);
  - `XENON_FRAME_ANOMALY=1`, with `XENON_FRAME_DUMP`, saves black, white, green or sudden-brightness frames and lists them in `anomalies.log`; when the picture suddenly changes brightness or turns white, the screen-wide passes and resolves of the last 32 frames, with their shader constants, are written to `post_history.log`, each distinct one once with the frames it was in; `XENON_ANOMALY_CAPTURE=1` also arms a GPU capture when one is found (of `XENON_ANOMALY_CAPTURE_FRAMES` frames, default 2);
  - with `XENON_RESOLVE_SNAPSHOTS=1` as well, each resolve's destination over the last 8 frames is copied aside on the GPU, and at such a change the images are written to a `resolves_<time>_<frame>` folder beside the other probe logs (both backends, at most 6 times a run; off by default because the copies cost GPU time and 192 MiB of memory);
  - `bottlenecks.log` ranks where a run's time went (GPU counters, slow kernel calls, hitches), and `tools/run_summary.py` reduces a run to frame-time percentiles, audio rate, per-draw cost and wait totals, and fails when a metric regresses past a budget against a saved baseline;
  - the host sampler and guest profiler report which guest function called each hot or blocking call (`blocked_callers.log`);
  - fault reports name the `.pdata` function around a fault, with its prolog length and exception handler;
  - on Windows the runtime host writes `crash.dmp` beside `crash.log` (`XENON_CRASH_DUMP=full` or `off`);
  - guest and wait profiles are written every 30 s while they run, and GPU traces read resolves back before saving their images;
  - host threads named after the guest kernel threads they run;
  - wait attribution, a per-frame timeline and the backend's queue depth in the frame log;
  - `XENON_D3D12_ADAPTER=warp` forces the WARP software adapter.
- **Hardening:** `xenon_input_fuzz_tests` mutates inputs for every parser of untrusted data; the XEX header and portable capture size bounds it found are fixed. `XENON_ENABLE_ASAN` and a `windows-x64-asan` preset build under AddressSanitizer.

**Not measured:** whether any single change above is responsible for the audio rate or the CPU cost, and whether a warm shader cache removes the mission-load hitches.

## Earlier integration milestones (October 2026)

On `development-restructure`:

- The game is prepared, and its recompiled guest code runs on the shared runtime. Guest threads, the GPU command pump and audio callbacks keep running.
- **First graphical output: the Namco Bandai boot logo is drawn and presented** through the Direct3D 12 backend (28 October 2026). Getting there took generic fixes, not AC6 special cases. Shader ALU operands are now decoded as Xenos encodes them (component-relative swizzles, scalar operations reading source 3), vertex fetch indices are converted numerically, and scan-out applies the front buffer's swizzle.
- **Boot to the logos in about 3 seconds.** The first frame is presented about 1.5 s after launch, and the first visible logo appears after about 3.2 s; the rest is the game's own fade-in. This comes from compiling switch tables and callbacks rather than interpreting them, inline guest-RAM access in generated code, and import dispatch through a per-thunk index.
- **An earlier intro playback run measured logos at 60 fps and the intro movie at its native 30 fps, evenly paced** (29 October 2026). DXGI frame statistics showed each movie frame held for exactly two display refreshes in that run. These historical measurements are separate from the cutscene pacing issue reported later, in November. The fixes were all generic:
  - utility shaders are compiled once per process;
  - EDRAM depth moves between native owners on the GPU;
  - a VdSwap flip takes effect where the command processor reaches it, not when the CPU calls VdSwap;
  - guest vblanks are locked to the display's refresh;
  - the vblank interrupt waits until the frame it ends has been scanned out;
  - textures are read as guest memory stood at the GPU's last synchronisation with the CPU, so the movie decoder can no longer overwrite planes a draw is about to sample.
- **The main menu was reached before the current post-menu cutscene milestone.** Changes to AC6's simulation step or title-specific frame cap belong in the Project Gracemeria module; generic presentation and timing fixes belong in Xenon.

Any fix belongs in generic runtime code with its own tests, not in an Ace Combat 6 special case. The earlier runtime investigation is in [`docs/runtime/AC6_RUNTIME_INVESTIGATION.md`](runtime/AC6_RUNTIME_INVESTIGATION.md).

*Gears of War 2* is planned as a later target, chosen because it never received an official PC port. No work on it has started.

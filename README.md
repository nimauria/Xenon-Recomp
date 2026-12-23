# Xenon Recomp

[![Windows MSVC / CL](https://github.com/nimauria/Xenon-Recomp/actions/workflows/windows.yml/badge.svg?branch=development-restructure&event=push)](https://github.com/nimauria/Xenon-Recomp/actions/workflows/windows.yml?query=branch%3Adevelopment-restructure) [![Linux](https://github.com/nimauria/Xenon-Recomp/actions/workflows/linux.yml/badge.svg?branch=development-restructure&event=push)](https://github.com/nimauria/Xenon-Recomp/actions/workflows/linux.yml?query=branch%3Adevelopment-restructure) [![Overall CI](https://github.com/nimauria/Xenon-Recomp/actions/workflows/ci.yml/badge.svg?branch=development-restructure&event=push)](https://github.com/nimauria/Xenon-Recomp/actions/workflows/ci.yml?query=branch%3Adevelopment-restructure)

**An experimental Xbox 360 ahead-of-time recompilation framework and shared native runtime.**

Xenon takes the PowerPC code from an Xbox 360 executable, analyses it, and translates it ahead of time into C++ that a normal host compiler builds into a native module. That module then runs on a shared Xenon runtime, which implements the Xbox 360 hardware and system behaviour the game expects.

What sets the project apart:

- **Ahead-of-time recompilation.** Guest PowerPC code is analysed and compiled to native code before the game starts, not interpreted or translated instruction by instruction while it runs.
- **One runtime, many games.** Recompiled titles are meant to share one implementation of the Xbox 360 environment (CPU, memory, kernel, filesystem, audio, input and graphics) instead of each port carrying its own.
- **Reusable hardware subsystems.** Xbox-specific behaviour lives in generic Xenon subsystems. Game-specific knowledge lives in separate game modules.
- **Native graphics through a shared Xenos layer.** A common frontend interprets the Xbox 360 GPU, and the Vulkan and Direct3D 12 backends render from the same backend-neutral representation.
- **Reusable analysis knowledge.** Confidence-scored function fingerprints are designed to let analysis evidence carry over between executable revisions instead of being rediscovered.
- **A framework and launcher, not a single-game port.** Xenon includes tooling that prepares a game automatically and a launcher intended to host several titles.

The long-term goal is an adaptive, cross-platform Xbox 360 recompilation platform. You would import your lawfully obtained games into Xenon Launcher, Xenon would prepare native game modules automatically, and you would play supported titles from one library. The shared runtime's compatibility would improve as more titles are investigated. That platform does not exist yet; see [Long-term vision](#long-term-vision) for what is planned and how it builds on the existing foundation.

> [!WARNING]
> **Early development: no confirmed playable titles**
>
> Xenon is under active development. Much of the core infrastructure is implemented and covered by automated tests, but running commercial games is still experimental. **No commercial Xbox 360 game is currently confirmed playable**, and there is no public release or release date. You cannot yet download Xenon and play your Xbox 360 library with it.
>
> The first title, Ace Combat 6, loads through the main menu into the first mission and flies it at the 30 fps the game asks for, with its characters, aircraft and terrain drawn correctly. It is not yet playable: the mission still has one-frame white flashes and other rendering faults, and sustained play is unconfirmed. See [Current milestone](#current-milestone-project-gracemeria).

> [!NOTE]
> Xenon does not distribute Xbox 360 games, executables, firmware, title updates, DLC, encryption keys or any other proprietary content. You must supply content from lawful sources.

## Contents

- [Current milestone: Project Gracemeria](#current-milestone-project-gracemeria)
- [How Xenon differs from an emulator](#how-xenon-differs-from-an-emulator)
- [Component status](#component-status)
- [Architecture](#architecture)
- [Recompilation pipeline](#recompilation-pipeline)
- [Graphics and audio](#graphics-and-audio)
- [Platform support](#platform-support)
- [Building from source](#building-from-source)
- [Testing and CI](#testing-and-ci)
- [Long-term vision](#long-term-vision)
- [Roadmap](#roadmap)
- [Contributing](#contributing)
- [Documentation](#documentation)
- [Acknowledgements](#acknowledgements)
- [Legal](#legal)

---

## Current milestone: Project Gracemeria

**Project Gracemeria** is the integration effort for *Ace Combat 6: Fires of Liberation*. It is the first real title used to exercise the whole stack.

Status on 23 December 2026, from the project owner's testing and unattended runs of the US disc:

- **The game loads through the main menu, hangar and briefing into the first mission.** Geometry, HUD, the mission-failed screen and the replay view draw correctly in the frames checked.
- **Missions run at 30 fps, which is what the game asks for.** In a 381 s run on 23 December the median was 30.0 frames a second, and in the typical second 99% of frames took no more than 33.7 ms.
- **60 fps is not there yet.** With a timing-only override in the module (13 December), light scenes of about 890 draws held 16.7 ms and heavy scenes of about 1,700 draws took 33.4 ms. The limit is CPU-side graphics work and the waits between Xenon's graphics threads, not the GPU. The override also runs the game at double speed, because AC6 advances its simulation in fixed 1/30 s steps; a real 60 fps mode needs that handled in the Project Gracemeria module.
- **Open rendering faults:**
  - The screen turns white for one or two frames at points in the first mission, not only when the aircraft is hit. It is intermittent and unexplained.
  - On 13 December the same point also showed a frame of large coloured blocks, followed by dark frames.
  - Faults reported in November (the communication box, the gun camera, missing trees, shadow fragments on cutscene characters, blocky smoke, ghosting, cutscene synchronisation) have not been re-checked since and should be treated as open.
- **Audio** last held the device's full rate in a 12-minute run on 21 November. That has not been re-measured since.

### Latest progress (to 23 December 2026)

- **Unattended test runs.** `tools/development/run_capture.py` runs the game for a fixed time with a scripted controller, saves screenshots and reports frame times; `tools/development/frames_sheet.py` turns the screenshots into contact sheets.
- **GPU captures record guest memory as each drain read it.** They used to snapshot it when recording ended, so long replays showed stripes, blocks and garbled text that the game never drew.
- **Flash diagnostics.** When the picture suddenly changes brightness or turns white, the screen-wide passes of the last 32 frames are written to `post_history.log` with their shader constants.
- **Logs count repeats** instead of writing the same entry again.
- **Preparation** waits out a short Windows file hold before promoting a build, instead of failing with "Access is denied".
- **Project Gracemeria** has a revision profile for the US disc with Title Update 2.

### Latest progress (12 to 21 November 2026)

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

- **Mission timing.** In missions the aircraft seemed to move about twice as fast as real time. A probe run ruled out Xenon's clocks: the game swaps about 30 times a second, the guest timebase runs at 50 MHz, vblank callbacks arrive about 59 times a second, and the game measures each frame at about 33.4 ms. A 20 November run then measured the mission clock at real time against the frame timestamps. Frames the game paced at 33.3 ms were reaching the screen 17 to 44 ms apart, because each was presented at the next vblank, queued behind the following frame's draws. Frames are now presented where their flip executes (see [Presentation](#xenos-graphics)).
- **Mission audio crackled** because the guest's audio render callbacks ran below the rate the device needs, about 187 a second. Part of the shortfall was Xenon's: the callback pump waited out a 2 ms timeout after every batch even with credits free, which held AC6 to about 105 callbacks a second. It now issues the next callback as soon as a credit is free. AC6's mixer also spends most of its time in generated code, which the CPU changes below address. After these changes the 21 November run held the full rate; which change contributed how much has not been measured separately.
- **GPU V3, the multi-threaded renderer.** Rendering work moved off the command processor's thread (see [GPU execution](#gpu-execution-gpu-v3)). Since then:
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
  - game modules are built with clang-cl when it is installed (see [Requirements](#requirements));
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

Earlier integration milestones on `development-restructure`:

- The game is prepared, and its recompiled guest code runs on the shared runtime. Guest threads, the GPU command pump and audio callbacks keep running.
- **First graphical output: the Namco Bandai boot logo is drawn and presented** through the Direct3D 12 backend (28 October 2026). Getting there took generic fixes, not AC6 special cases. Shader ALU operands are now decoded as Xenos encodes them (component-relative swizzles, scalar operations reading source 3), vertex fetch indices are converted numerically, and scan-out applies the front buffer's swizzle.
- **Boot to the logos in about 3 seconds.** The first frame is presented about 1.5 s after launch, and the first visible logo appears after about 3.2 s; the rest is the game's own fade-in. This comes from compiling switch tables and callbacks rather than interpreting them, inline guest-RAM access in generated code, and import dispatch through a per-thunk index.
- **An earlier intro playback run measured logos at 60 fps and the intro movie at its native 30 fps, evenly paced** (29 October 2026). DXGI frame statistics showed each movie frame held for exactly two display refreshes in that run. These historical measurements are separate from the current cutscene pacing issue. The fixes were all generic:
  - utility shaders are compiled once per process;
  - EDRAM depth moves between native owners on the GPU;
  - a VdSwap flip takes effect where the command processor reaches it, not when the CPU calls VdSwap;
  - guest vblanks are locked to the display's refresh;
  - the vblank interrupt waits until the frame it ends has been scanned out;
  - textures are read as guest memory stood at the GPU's last synchronisation with the CPU, so the movie decoder can no longer overwrite planes a draw is about to sample.
- **The main menu was reached before the current post-menu cutscene milestone.** Changes to AC6's simulation step or title-specific frame cap belong in the Project Gracemeria module; generic presentation and timing fixes belong in Xenon.

Any fix belongs in generic runtime code with its own tests, not in an Ace Combat 6 special case. The earlier runtime investigation is in [`docs/runtime/AC6_RUNTIME_INVESTIGATION.md`](docs/runtime/AC6_RUNTIME_INVESTIGATION.md).

*Gears of War 2* is planned as a later target, chosen because it never received an official PC port. No work on it has started.

---

## How Xenon differs from an emulator

A conventional Xbox 360 emulator, such as Xenia, translates guest code while the game runs. It also emulates the console's hardware and operating-system services. That approach handles almost any title without per-game preparation, and it is the reference for much of what Xenon knows about the platform.

Xenon moves the CPU translation step to before the game runs:

- **Ahead-of-time recompilation.** Xbox 360 PowerPC (including VMX128) code is analysed and translated into C++, then built with a host compiler into a native game module.
- **Shared runtime.** Every recompiled title uses common CPU-execution, memory, kernel, XAM, filesystem, audio, input and graphics infrastructure.
- **Modular game integration.** Analysis hints, generated code and any unavoidable compatibility adjustments stay in the individual game project wherever possible. The architectural rule is: *game projects may depend on Xenon; Xenon must never depend on one specific game project.*
- **Native graphics.** A shared Xenos frontend turns Xbox 360 GPU commands, shaders and EDRAM behaviour into common representations that native Vulkan and Direct3D 12 backends consume.
- **Portability goals.** Windows and Linux on x86-64 are the current development platforms. Other architectures and operating systems are goals, not supported targets.

Recompilation does not remove the need to model the console. The runtime still implements Xbox 360 hardware behaviour in software: the GPU command processor, the 10 MiB EDRAM, XMA audio decoding, and kernel objects and scheduling. A bounded dynamic fallback executor also exists for executable guest code that static analysis did not discover ([Gen 7](docs/cpu/DYNAMIC_FALLBACK_GEN7.md)). Recompilation replaces the CPU interpreter or JIT on the normal path. It does not replace the rest of the console model.

### Game modules

A game module owns title-specific knowledge and consumes Xenon's shared APIs. That knowledge can include:

- supported title and version identifiers;
- symbols and function boundaries;
- generated recompilation output;
- hooks and compatibility patches;
- title-update and DLC definitions;
- launcher metadata and module settings;
- unavoidable title-specific renderer or service adaptations.

Modules must not duplicate Xbox 360 CPU semantics, guest memory, XEX parsing, Xenos command processing or generic xboxkrnl/XAM behaviour. See [`docs/modules/CONTENT_IDENTITY.md`](docs/modules/CONTENT_IDENTITY.md) and [`docs/modules/CONTENT_SERVICES.md`](docs/modules/CONTENT_SERVICES.md).

---

## Component status

Status labels:

- **Tested infrastructure:** implemented, with automated tests that run in CI.
- **Implemented foundation:** the core functionality exists, but testing is partial or the feature is not yet connected end to end.
- **Integration ongoing:** being connected to real-title execution, where open problems remain.
- **Working in tested AC6 sequence:** confirmed in the reached AC6 flow; broader title coverage remains open.
- **Under active development:** substantial work is still in progress.
- **Experimental:** works in limited, developer-controlled conditions.
- **Planned:** does not exist yet.

| Component | Status | Notes |
| --- | --- | --- |
| CPU and PowerPC recompilation | Tested infrastructure | PPC, VMX and VMX128 decoding and lifting, Xenon IR, optimiser, C++ AOT emission and compiled-function lookup. Generated functions keep guest registers in C++ locals and call register save/restore helpers and native replacements directly. Gen 8 checks generated code against independently transcribed semantics. Correctness across a whole retail title is not yet established. |
| Memory V2 | Tested infrastructure | 512 MiB unified physical RAM, Xbox address-space aliases, page protection, MMIO, load-reserve/store-conditional and a compare-and-swap coherent with it, host VM integration and CPU/GPU coherency notifications. |
| XEX loading | Implemented foundation | XEX1/XEX2 headers, AES decryption, Basic/LZX/delta decompression, imports/exports/TLS/relocations, the Xbox 360 `.pdata` exception directory and title updates. Header-declared sizes are bounded by what the image can hold. Exercised with Ace Combat 6. Wider retail qualification remains. |
| Recompilation analysis and generation | Implemented foundation | Function discovery, control-flow and value analysis, module hints, sharded C++ generation and a content-addressed cache (Gen 5–11). Exercised on Ace Combat 6. Not shown to be reliable across retail titles generally. |
| Kernel and guest threading | Integration ongoing | Handles, objects, threads, events, semaphores, mutants, timers, waits, spin locks and interlocked lists (one compare-and-swap each), file I/O and module management. Exercised by AC6 through the main menu into the first mission; wider title and gameplay validation remains. |
| Runtime session | Integration ongoing | `XenonSession` ties the subsystems together for one title. `xenon_runtime_host` runs it in a separate process with SDL3 presentation. |
| Xenos graphics frontend | Integration ongoing | PM4 processing, shader decoding and translation, textures, the EDRAM model, resolves and capture/replay have subsystem coverage. AC6 loads through the main menu into the first mission with correct geometry and terrain; missions run at the game's 30 fps; one-frame white flashes and other rendering faults are open; broader gameplay rendering remains unconfirmed. |
| Vulkan backend | Tested infrastructure | Vulkan 1.3. Tests run on Linux CI against Mesa llvmpipe. Shares all command handling with Direct3D 12, including GPU-side EDRAM tile transfers. Not yet shown rendering a commercial title. |
| Direct3D 12 backend | Integration ongoing | Feature level 12_0. Tests run on Windows CI against the Microsoft Basic Render Driver. AC6 reaches the first mission after the main menu with correct geometry; 60 fps in heavy scenes is not reached. |
| Temporal enhancements | Planned; analysis groundwork implemented | Temporal maths, revision profiles, pass classification and probes exist. XeSS/FSR/DLSS upscaling, native AA, frame generation and their launcher controls are planned, with per-title validation and fallback gates. |
| Audio and XMA | Working in tested AC6 sequence | SDL3 output, XMA decoding through FFmpeg `XMAFRAMES`, a voice mixer and Xbox render-driver callbacks, with regression coverage. AC6 audio decodes in real time and held the device's full rate in the last measured run (21 November); broader title qualification remains. |
| Input | Implemented foundation | SDL3 controllers (Valve's Steam Controller included, without Steam), XInput on Windows, keyboard and mouse used interchangeably with a controller, profiles, HOTAS mapping, timed input scripts for repeatable runs and XAM guest marshalling. |
| Filesystem and content management | Implemented foundation | VFS, host paths, GDFX disc images, STFS packages, Xbox path semantics, and title-update, DLC and save content services. |
| XAM services | Implemented foundation | Offline users and profiles, locale, content, notifications and achievements. Explicit "unsupported" results instead of fabricated success. |
| Networking | Experimental | Xenon Network client foundation, offline by default. There is no hosted service and no XAM/XNet mapping. This is not Xbox Live. |
| Desktop launcher | Under active development | Qt-free CEF + React launcher in `launcher-next`, with library, per-game settings, modules, profiles, themes and diagnostics. Production session transport is connected; preparation and live service integration remain in progress. |
| Game preparation | Experimental | `xenon-prepare` discovers, recompiles, builds and caches every XEX in a title. It requires a local C++ toolchain, and builds game modules with clang-cl on Windows when it is installed. Tested end to end with synthetic content in CI. |
| Platform support | Under active development | Windows and Linux x86-64 only. See [Platform support](#platform-support). |

**Component status is not game compatibility.** A subsystem that passes its own tests can still be incomplete or wrong for a specific title. Real-title validation has so far focused on Ace Combat 6, which loads through the main menu into the first mission with correct geometry. One-frame white flashes, other rendering faults and 60 fps in heavy scenes are open, and sustained gameplay is not yet confirmed.

---

## Architecture

Xenon works in two stages. **Preparation** happens once per game version, before play. **Execution** happens in a separate runtime process that the launcher supervises.

```text
PREPARATION (ahead of time)

  User-supplied game content
  (disc image, folder or XEX)
            │
            ▼
  XEX loader: parse, decrypt,
  decompress, apply title update
            │
            ▼
  Recompilation (xenon-prepare)
  analyse → decode → IR →
  optimise → C++ → host compiler
            │
            ▼
  Native game module
  (cached, content-addressed)


EXECUTION (xenon_runtime_host)

  Native game module + mapped XEX
            │
            ▼
  XenonSession: shared runtime
  ├─ CPU execution (AOT + fallback)
  ├─ Memory V2 (one guest RAM)
  ├─ Kernel / XAM exports
  ├─ Filesystem and content
  ├─ Audio (XMA, render driver)
  └─ Input
            │
            │ PM4 commands written
            │ to guest memory
            ▼
  Xenos frontend
  (PM4, shaders, EDRAM, textures)
            │
            ▼
  Backend-neutral graphics IR
  + shared backend core
            │
      ┌─────┴─────┐
      ▼           ▼
   Vulkan    Direct3D 12
      └─────┬─────┘
            ▼
  Host system (SDL3 window,
  audio device, controllers)
```

Important boundaries:

- The CPU, GPU, kernel, XEX loader and devices share **one guest memory** (Memory V2). No subsystem keeps a private copy of guest RAM.
- The launcher never executes guest code. It starts `xenon_runtime_host` for each session and talks to it through a file-based launch, status and stop contract ([`RUNTIME_HOST.md`](docs/runtime/RUNTIME_HOST.md)). The CEF launcher's production session transport and remaining framework work are tracked in [`INTEGRATION.md`](launcher-next/INTEGRATION.md).
- Vulkan and D3D12 contain no Xbox command processor. They consume the frontend's normalised state.

Source ownership, CMake targets and dependency rules are documented in [`docs/architecture/PROJECT_STRUCTURE.md`](docs/architecture/PROJECT_STRUCTURE.md).

---

## Recompilation pipeline

```text
XEX parsing → function discovery → control-flow analysis
  → PPC decoding → Xenon IR → optimisation
  → C++ AOT generation → native compilation
  → module registration → runtime execution
```

1. **XEX parsing.** The XEX loader produces the effective PE image and its section, import, export, TLS and relocation metadata ([`XEX_LOADER_V2.md`](docs/xbox/XEX_LOADER_V2.md)).
2. **Function discovery and control flow.** Discovery starts from the entry point, the `.pdata` exception directory, exports, direct calls and branches. It then adds value tracking and resolution of indirect calls and branches, jump-table recovery, and `NoReturn` inference. Indirect flow it cannot resolve is reported rather than guessed.
3. **Decoding and IR.** Each discovered function is decoded and lifted into the architecture-neutral Xenon IR, verified, and optimised.
4. **C++ generation.** The C++ AOT backend emits deterministic, sharded source along with a compiled-function registry, import tables and a CMake project.
5. **Native compilation and registration.** A host C++ compiler builds the generated project into a native module. The runtime binds that module's registry into the CPU execution context.
6. **Execution.** Guest calls dispatch to compiled native functions. If a target is missing, the bounded dynamic fallback runs it and records the observation, so a later preparation can include that code.

**Module hints** let a game project supply function boundaries, known symbols, data regions, hooks and patches. They never provide PowerPC semantics. An **instruction hook** runs a module's own C++ routine before or after one guest instruction, with full access to guest registers and memory, and can jump or return when it returns true. The module ships the routine's source and Xenon compiles the call into that function ([details](docs/recomp/RECOMPILATION_PIPELINE.md#instruction-hooks)).

**Automatic game preparation.** The existing `xenon-prepare` worker accepts a disc image, an extracted folder or a loose XEX. It discovers every executable module, then analyses, generates, compiles and validates each one. The result goes into a **content-addressed cache** keyed by the effective (decrypted, title-update-patched) image, the module and its hints, Xenon's generated-code ABI, the build configuration and the compiler, so unchanged modules are not rebuilt. Connecting this worker to the CEF launcher's persisted jobs and first-Play handoff remains [integration work](launcher-next/INTEGRATION.md#next-integration-stages). Preparation still needs a C++ toolchain on the local machine (MSVC or Build Tools on Windows; a C++20 compiler and CMake on Linux). Xenon does not bundle one yet. On Windows, `xenon-prepare` builds game modules with clang-cl when it finds one (`CLANG_CL`, the default LLVM install or `PATH`), because MSVC compiles very large generated functions with its global optimiser off to bound compile time; clang-cl uses the MSVC ABI and standard library. `--compiler auto|clang|msvc|<path>` or `XENON_GAME_COMPILER` chooses explicitly, and the choice is part of the cache key.

The standalone tools (`recomp-driver`, `ppc-disasm`, `ir-dump`, `import-scanner` and `module-inspector`) share the same analysis and are useful for inspecting a title. They accept a disc image or extracted folder as well as a loose XEX. `hint-port` carries a module's hints to another revision of the same title, such as another region's disc, by aligning the two executables ([details](docs/recomp/RECOMPILATION_PIPELINE.md#porting-hints-to-another-revision)).

These tools have been run on a single retail title. They are not yet proven reliable across commercial games in general.

| Analysis generation | Document |
| --- | --- |
| Pipeline overview | [`RECOMPILATION_PIPELINE.md`](docs/recomp/RECOMPILATION_PIPELINE.md) |
| V2/V3: parallel analysis, discovery quality | [`RECOMP_ANALYSIS_V2.md`](docs/recomp/RECOMP_ANALYSIS_V2.md), [`RECOMP_ANALYSIS_V3.md`](docs/recomp/RECOMP_ANALYSIS_V3.md) |
| Gen 5: adaptive analysis hardening | [`RECOMP_ANALYSIS_GEN5.md`](docs/recomp/RECOMP_ANALYSIS_GEN5.md) |
| Gen 6: value and indirect-flow analysis | [`RECOMP_ANALYSIS_GEN6.md`](docs/recomp/RECOMP_ANALYSIS_GEN6.md) |
| Gen 7: dynamic fallback safety net | [`DYNAMIC_FALLBACK_GEN7.md`](docs/cpu/DYNAMIC_FALLBACK_GEN7.md) |
| Gen 8: semantic verification | [`SEMANTIC_VERIFICATION_GEN8.md`](docs/cpu/SEMANTIC_VERIFICATION_GEN8.md) |
| Gen 9: universal knowledge base | [`UNIVERSAL_KNOWLEDGE_GEN9.md`](docs/recomp/UNIVERSAL_KNOWLEDGE_GEN9.md) |
| Gen 10: content-addressed compilation graph | [`COMPILATION_GRAPH_GEN10.md`](docs/recomp/COMPILATION_GRAPH_GEN10.md) |
| Gen 11: autonomous game intake | [`GAME_INTAKE_GEN11.md`](docs/recomp/GAME_INTAKE_GEN11.md) |
| Preparation, library and cache | [`GAME_PREPARATION.md`](docs/development/GAME_PREPARATION.md) |

---

## Graphics and audio

### Xenos graphics

The shared Xenos frontend (`src/graphics/xenos/`) processes PM4 command rings and indirect buffers. It also handles registers and predication, normalises draws and primitives, and decodes, reflects and lowers Xenos shaders. Texture tiling and endian conversion happen in the frontend too. A 10 MiB EDRAM model tracks colour and depth ownership per tile, and resolves are performed back into guest memory.

Shaders are lowered to HLSL and compiled with DXC to DXIL (Direct3D 12) and SPIR-V (Vulkan). Command handling above the native API is written once, in `src/graphics/common/`. That covers EDRAM ownership transfers, resolves, draw setup, shader variants, pipelines, submission and presentation. Each backend supplies only its native calls. A small number of known Vulkan/D3D12 behavioural differences are listed in [`RESTRUCTURE_FINDINGS.md`](docs/development/RESTRUCTURE_FINDINGS.md).

Unsupported packets, formats and shader features are counted and reported rather than silently approximated.

When a render target takes over EDRAM tiles that another native image of the same format holds, the tiles move image to image on the GPU, on both backends. Colour and depth/stencil both take this path; stencil is written through `SV_StencilRef` where the device supports it, or bit by bit where it does not. Guest memory reaches the GPU through a mirror that uploads only bytes the CPU changed, from a staging ring the GPU copies asynchronously. A resolve runs on the GPU when one native image owns its tiles.

Presentation follows the hardware's timing:

- A VdSwap flip is a record in the command stream. The front buffer changes when the command processor reaches it, after the frame's draws and resolve, and the frame is presented there as soon as the work before it is done. The vblank only latches a frame already presented. `XENON_PRESENT_AT_SWAP=0` presents at the next vblank instead.
- Guest vblanks fall on the display's own refresh when its rate is a whole multiple of 60 Hz (60, 120, 240 Hz), so each frame stays up for a whole number of refreshes. Other rates, such as 144 Hz, keep a 60 Hz timer.
- The vblank interrupt is delivered only once the frame it ends has been scanned out, and never in the middle of a present. Titles that resolve every frame into a single front buffer then cannot overwrite it while it is being presented.

The hardware samples textures microseconds after the command processor passes a wait or raises an interrupt. A host backend decodes them later, so at each such synchronisation point Xenon copies the recently sampled textures the CPU has changed. Draws decode those copies, which stops CPU code woken at that point from rewriting a texture under a pending draw. Vertex and index data are read as guest memory stood at the same point.

**What has been demonstrated:**

- subsystem and backend tests, including cross-backend EDRAM and resolve checks on software devices in CI;
- Ace Combat 6's boot, logos, intro movie, main menu, cutscenes, briefing and first mission through Direct3D 12, with skinned characters, aircraft and terrain drawn correctly. The rendering faults listed under the [current milestone](#current-milestone-project-gracemeria) are open.

**What remains unconfirmed:** gameplay rendering and sustained play. Replaying captured retail command streams is also still outstanding.

See [`GPU_V1.md`](docs/graphics/GPU_V1.md), [`NATIVE_BACKENDS.md`](docs/graphics/NATIVE_BACKENDS.md), [`EDRAM_RENDERING.md`](docs/graphics/EDRAM_RENDERING.md), [`HLSL_DXC.md`](docs/graphics/HLSL_DXC.md) and the historical validation log in [`VALIDATION.md`](docs/graphics/VALIDATION.md).

### GPU execution (GPU V3)

GPU work is spread over several threads. What the guest observes stays in the order it issued it.

- **Command processor (GPU pump thread).** It decodes the ring in order, raises interrupts, flips the front buffer and evaluates waits. It never waits for rendering, except where the guest could observe the result:
  - an interrupt, a flip or a wait;
  - a read of guest memory that a pending GPU write targets.

  A drain that streamed does not wait for its last work. The next drain decodes while that work runs, and the read pointer goes back to the guest only once the work is done. The guest therefore reuses ring words only after the commands in them have executed.
- **Backend thread.** Graphics IR streams here while decoding continues. This thread prepares each draw and makes the guest-visible writes the stream makes, such as fences and memory writes. Each write runs after the work before it, as the hardware does when the GPU reaches the packet. Short drains run on the pump thread itself, where a hand-off would cost more than it saves.
- **Draw preparation and recording.** Each draw is prepared, in order, into a self-contained record: descriptor tables, constants, indices and barrier decisions. Consecutive draws form a run, recorded by a pure function of the run. Long runs are recorded on worker threads into command lists of their own. The queue submits every batch's lists together, in order.
- **One heap pair per frame (Direct3D 12).** Descriptor tables live in one heap pair per frame, bound once per command list. A draw with nothing rebound reuses the previous draw's tables.
- **Merged render passes (Vulkan).** A run of draws on the same attachments is one rendering instance, not one per draw.
- **Shaders ahead of time.** Shaders are lowered and compiled on worker threads as soon as the command processor decodes their load. Each draw's shader variants are predicted from the registers at hand-off and compiled the same way. These are the D24FS8 depth-output, per-sample, PsParamGen and writable guest-memory variants. A draw whose variant was not predicted compiles it itself.
- **Persistent pipelines.** Pipelines are kept beside the shader cache, so later sessions load them instead of compiling them again. Vulkan uses a pipeline cache and Direct3D 12 a pipeline library. A file from another driver or device, or a damaged one, is ignored and rebuilt.

`perf_frame.log` reports, every second, the backend thread's time, and what the pump waited for and why. It also reports submissions, descriptor reuse, shader waits, and GPU time measured with timestamps around every submitted batch: busy, and idle between batches.

Each part can be switched off to compare against it:

| Variable | Effect |
| --- | --- |
| `XENON_GPU_BACKEND_THREAD=0` | IR is played on the pump thread |
| `XENON_GPU_PIPELINED_DRAINS=0` | Each drain waits for its own work before the next one starts |
| `XENON_GPU_RECORD_THREADS=<n>` | Recording workers; `0` records every run inline. The default is one per eight hardware threads, from one to four. |
| `XENON_GPU_ASYNC_SHADERS=0` | Shaders compile where they are consumed |
| `XENON_GPU_SHADER_THREADS=<n>` | Shader compile workers. The default is one per four hardware threads, from one to six. |
| `XENON_PRESENT_AT_SWAP=0` | Frames are presented at the next vblank instead of where their flip executes |

### Texture mods

Both backends can dump a game's textures and sample replacements in their place. This works for every title.

- **Naming.** A texture is named by a hash of its own guest bytes and shape, so the same asset has the same name on every run.
- **Dumping.** With `XENON_TEXTURE_DUMP` set to a directory, each texture the game loads from its own data is written once as `<hash>_<width>x<height>_<format>.dds`.
- **Replacing.** With `XENON_TEXTURE_MODS` set to a directory, any `.dds` file under it whose name starts with that hash is sampled instead. A replacement may have a different size and its own mip chain. It must keep the original's format, except that a four-channel colour texture may use any of RGBA8 or BC1, BC2 or BC3.
- **Not covered.** Render targets the GPU wrote are never dumped or replaced.
- **Channel order.** Dumps hold texels in the order the texture stores them; the game's fetch swizzle is applied afterwards.

### Planned upscaling and frame generation

The existing [temporal groundwork](docs/graphics/TEMPORAL_RENDERING.md) observes camera and pass information; it does not yet change rendered output. The new [XeSS, FSR, DLSS and frame-generation plan](docs/graphics/UPSCALING_FRAME_GENERATION_PLAN.md) stages shared GPU inputs, FSR native AA on D3D12, scaled rendering, XeSS/DLSS reconstruction, then frame generation and Vulkan integration. Reconstruction and frame generation are intended to be independently selectable where validated.

The [universal rendering support plan](docs/graphics/UNIVERSAL_RENDERING_SUPPORT_PLAN.md) covers per-revision assessment, motion and HUD quality, capability reporting and fallbacks for every game. The [launcher graphics menu plan](docs/graphics/LAUNCHER_GRAPHICS_MENU_PLAN.md) covers global/per-game settings and the actual active feature state. These are plans, not available renderer features or launcher controls. Real-title enhancement validation requires correct baseline rendering and pacing; generic groundwork can proceed independently.

### Audio

Audio V1 implements the Xbox render-driver and XMA context semantics in Xenon. That includes XMA packet and frame decoding through a pinned, Xenia-maintained FFmpeg build that exposes `XMAFRAMES`, plus bounded voice mixing and resampling, and an SDL3 host output device. There is deliberately no silent null backend.

The guest's render-driver callbacks are driven by **queue credits**. A credit is returned only when the host mixer consumes a frame the guest submitted, and the pump issues the next callback as soon as a credit is free. If a title's callback runs but submits nothing, the callbacks stop after eight invocations.

Mixer, XMA and export regression tests cover the shared audio path. **AC6 audio decodes in real time through the first mission** (measured per XMA context on 12 November 2026). The last measured run (21 November) held the device's full callback rate; see the [current milestone](#current-milestone-project-gracemeria). See [`AUDIO_V1.md`](docs/audio/AUDIO_V1.md) for current scope and historical investigation evidence.

---

## Platform support

| Platform | Architecture | Current state | End-user support |
| --- | --- | --- | --- |
| Windows | x86-64 | Development platform: MSVC, built and tested in CI | Not available (no release) |
| Linux | x86-64 | Development platform: GCC, built and tested in CI | Not available (no release) |
| Windows on ARM | ARM64 | Planned. Architecture detection only; no ARM64 code generation or CI | Not available |
| macOS / Apple Silicon | ARM64 | Planned. Platform detection and RPATH groundwork only; never built or validated | Not available |
| Android phones and tablets | ARM64 | Planned. An empty reserved source directory only; no runtime, launcher or graphics support | Not available |
| Metal (graphics backend) | n/a | Planned. No native Metal backend exists | n/a |

Development and validation target x86-64 only. The ARM64 code-generation directory is a placeholder ([`src/cpu/arm64/README.md`](src/cpu/arm64/README.md)), and ARM64 bring-up is deferred until a title runs end to end on x86-64. See [`HOST_PORTABILITY_V1.md`](docs/platforms/HOST_PORTABILITY_V1.md).

---

## Building from source

Xenon is currently a developer-oriented project. Building it produces the runtime, tools, tests and (optionally) the launcher. It does not produce a consumer application.

### Requirements

| Requirement | Notes |
| --- | --- |
| CMake 3.25+ and Ninja | The supplied presets use Ninja |
| C++20 compiler | MSVC (Visual Studio 2022 developer environment) on Windows; GCC on Linux. These are the configurations CI builds |
| Python 3 and Git | Dependency bootstrap and build-accountability tooling |
| SDL3 and XMA-capable FFmpeg | Required for audio, which is on by default. Resolved automatically in `AUTO` mode; see below |

Optional components:

| Component | Needed for |
| --- | --- |
| Vulkan SDK | Vulkan backend (the target is skipped if the SDK is not found) |
| Windows SDK | Direct3D 12 backend and XInput |
| DXC | Shader compilation to DXIL/SPIR-V |
| LLVM clang-cl | Building game modules on Windows. `xenon-prepare` prefers it over MSVC when installed; see [Recompilation pipeline](#recompilation-pipeline) |
| Node.js 22.12+ and the pinned CEF SDK | Building the standalone desktop launcher; neither Node nor Qt is required by the packaged application |
| SDL3 | Optional SDL3 input backend |
| Mesa `llvmpipe`, Vulkan validation layers | Running Vulkan tests on a machine without a GPU ([`TESTING.md`](docs/development/TESTING.md)) |

Native dependencies are resolved by one managed layer ([`DEPENDENCIES.md`](docs/development/DEPENDENCIES.md)). Development presets use `AUTO` mode: explicit or already-managed dependencies come first, compatible system packages may be used, and missing pinned dependencies can be provisioned. On Windows x64, `AUTO` builds may use the committed FFmpeg/XMA bundle under `third_party/xenon-ffmpeg`. Building the pinned FFmpeg from source needs MSYS2 `bash`/`make` on Windows, and `make` and NASM on Linux.

### Presets

```text
linux-x64-debug        development build with tests
linux-x64-sanitizers   reduced build under ASan/UBSan
linux-x64-release      managed runtime dependencies
windows-x64-debug      development build with tests
windows-x64-asan       Release build under AddressSanitizer
windows-x64-release    managed runtime dependencies
```

Linux:

```bash
cmake --preset linux-x64-debug
cmake --build build/linux-x64-debug
ctest --test-dir build/linux-x64-debug --output-on-failure
```

Windows (from a Visual Studio developer prompt):

```bash
cmake --preset windows-x64-debug
cmake --build build/windows-x64-debug
ctest --test-dir build/windows-x64-debug --output-on-failure
```

Build the launcher separately using [`launcher-next/README.md`](launcher-next/README.md). Root `XENON_BUILD_LAUNCHER=ON` also selects this Qt-free launcher and requires its built web assets and `CEF_ROOT`. [`TESTING.md`](docs/development/TESTING.md) covers the runtime source-ownership audit, headless Vulkan and D3D12 syntax checks.

A full debug test run takes a while. Several tests build generated projects against the Xenon tree.

<details>
<summary>Standalone launcher build</summary>

```powershell
cd launcher-next
npm ci
npm run cef:fetch
npm run desktop:build
npm run test:acceptance
npm run desktop:package -- --skip-build
```

The launcher workflow builds and tests Windows, Linux and macOS separately from the runtime workflow. See the migration status for platforms actually verified so far.

</details>

<details>
<summary>Major CMake options</summary>

The authoritative list is in [`CMakeLists.txt`](CMakeLists.txt) and [`cmake/Dependencies.cmake`](cmake/Dependencies.cmake).

```text
XENON_BUILD_TESTS                    XENON_ENABLE_AUDIO
XENON_BUILD_BENCHMARKS               XENON_ENABLE_INPUT
XENON_BUILD_LAUNCHER                 XENON_INPUT_ENABLE_SDL3
XENON_BUILD_RUNTIME_HOST             XENON_VULKAN_ROOT
XENON_BUILD_INSTALLER                XENON_INPUT_ENABLE_XINPUT
XENON_ENABLE_MEMORY                  XENON_ENABLE_NETWORK
XENON_MEMORY_DEFAULT_DIRECT_APERTURE XENON_ENABLE_FILESYSTEM
XENON_ENABLE_GRAPHICS                XENON_ENABLE_KERNEL
XENON_ENABLE_VULKAN                  XENON_DEPENDENCY_MODE
XENON_ENABLE_D3D12                   XENON_AUTO_BOOTSTRAP_DEPS
XENON_ENABLE_DXC                     XENON_FETCH_MISSING_DEPS
XENON_MANAGED_DEPS_ROOT              XENON_SDL3_ROOT
XENON_AUDIO_FFMPEG_ROOT              XENON_PREFER_BUNDLED_FFMPEG
XENON_ENABLE_ASAN
```

</details>

<details>
<summary>Release presets and packaging</summary>

The standalone launcher has its own packaging entry point:

```text
cd launcher-next
npm run desktop:package
```

Windows produces a portable ZIP; Linux/macOS produce a tar.gz with checksum and dependency notices. These packages contain the standalone launcher. The production runtime-host bridge is connected; preparation/content integration and bundled runtime distribution remain separate work. Publication requires a `launcher-vX.Y.Z` tag and repository variable `XENON_LAUNCHER_RELEASES_ENABLED=true`. See [`launcher-next/README.md`](launcher-next/README.md) and [`INTEGRATION.md`](launcher-next/INTEGRATION.md). The old combined Qt installer pipeline is retired.

</details>

---

## Testing and CI

Runtime changes use the following workflows; launcher changes additionally have a separate desktop matrix. The badges at the top of this page show runtime workflow results:

| Workflow | What it does |
| --- | --- |
| [Windows MSVC / CL](https://github.com/nimauria/Xenon-Recomp/actions/workflows/windows.yml?query=branch%3Adevelopment-restructure) | MSVC build with D3D12 and the runtime host, the full CTest suite, and the source-ownership audit |
| [Linux](https://github.com/nimauria/Xenon-Recomp/actions/workflows/linux.yml?query=branch%3Adevelopment-restructure) | GCC build with Vulkan (on llvmpipe), the runtime host, the full CTest suite, and the audit |
| [Overall CI](https://github.com/nimauria/Xenon-Recomp/actions/workflows/ci.yml?query=branch%3Adevelopment-restructure) | Coverage-asset checks, focused ASan/UBSan tests, and agreement of the Windows and Linux results for the same commit |
| [Launcher desktop](.github/workflows/release-launcher.yml) | Separate Windows/Linux/macOS launcher builds, native/frontend/desktop checks and package artifacts; remote results remain unverified until run |

The suite includes `xenon_input_fuzz_tests`, a deterministic mutation fuzzer for every parser of untrusted input (XEX images, LZX, STFS, GDFX, shaders, PM4, captures, JSON, launch configurations, profiles and hints); `XENON_FUZZ_ITERATIONS` and `XENON_FUZZ_SEED` scale a run.

CI does not skip or filter failing tests. Use the linked workflow results for the current revision; older test totals and failures are historical snapshots, not current build status. The graphics [validation log](docs/graphics/VALIDATION.md) retains scoped results from earlier passes.

The Linux workflow installs `libxcursor-dev` because SDL3's X11 configuration
requires the Xcursor development headers. Windows executable targets embed the
long-path-aware manifest through [`cmake/CompilerOptions.cmake`](cmake/CompilerOptions.cmake);
build Windows targets from a Visual Studio developer prompt so the Windows SDK
resource and manifest tools are available.

### Implementation coverage dashboard

[![Xenon implementation coverage summary](docs/coverage/summary.svg)](docs/coverage/README.md)

[Detailed dashboard](docs/coverage/README.md) · [Coverage report](docs/coverage/REPORT.md) · [Audit candidates](docs/coverage/AUDIT.md)

The dashboard's limits:

- Its **inventory is derived from Xenon's source**: kernel export registrations, the PPC decoder catalogue, shader frontend forms and PM4 packet types. It is not a complete list of the Xbox 360 API or instruction set.
- Its **percentages are lower bounds from audited evidence.** "Verified" requires a reviewed behaviour test whose CTest target passed in recorded CI.
- **Unassessed operations are unknown, not unsupported.** Most entries have not been audited yet.
- It **does not measure game compatibility.**

---

## Long-term vision

This section describes where Xenon is heading. **Unless a feature is explicitly described as existing, it is planned and not yet implemented.** Current capability is described in [Component status](#component-status) and [Platform support](#platform-support).

The long-term goal is for Xenon to become an adaptive, cross-platform Xbox 360 recompilation platform. It would combine automated game preparation, a reusable native runtime, compatibility that improves as more titles are investigated, verified knowledge reuse and a unified game library, so that using it feels closer to a modern game-management application than to a collection of command-line tools. Other projects, including ReXGlue-based ports and Xenia, approach Xbox 360 preservation differently. Xenon's aim is a specific architecture, not a claim to be better than them.

### Import to play: automated game preparation

The intended user workflow is **Import → Analyse → Recompile → Prepare → Play**. You add a lawfully obtained disc image in Xenon Launcher, without extracting files or running command-line tools, and Xenon does the rest. Much of the pipeline exists today:

| Step | Current state |
| --- | --- |
| 1. Identify the game's content | **Exists.** Reads `.iso`/`.xgd`/`.dvd` images directly, as well as folders and loose XEX files. Identity comes from the XEX header, not the file name. |
| 2. Discover XEX modules | **Exists.** Every executable module in a title is found and prepared ([Gen 11](docs/recomp/GAME_INTAKE_GEN11.md)). |
| 3. Analyse PowerPC code and control flow | **Exists.** Anything left unresolved is reported rather than guessed. |
| 4. Generate the intermediate representation | **Exists.** |
| 5. Recompile into native build artifacts | **Exists**, but it needs a C++ toolchain on the local machine. |
| 6. Produce a platform-compatible native module | **Host platform only.** Windows or Linux x86-64; there is no cross-compilation. |
| 7. Validate and cache the artifacts | **Exists.** Staged build, validation, then promotion into a content-addressed cache. |
| 8. Register the game in Xenon Launcher | **Implemented foundation.** Library import exists; connecting preparation jobs, progress, cancellation and cached-module registration remains in progress. |
| 9. Launch through the shared runtime | **Integration ongoing.** No title is confirmed playable. |

Three different outcomes need to be kept apart: **a game that recompiles is not necessarily a game that runs, and a game that runs is not necessarily playable.** Preparation can succeed for a title the runtime cannot yet execute correctly. Future work aims to remove the manual toolchain requirement and to make the workflow reliable for supported games. The full consumer workflow is not production-ready. See [`GAME_PREPARATION.md`](docs/development/GAME_PREPARATION.md).

### A runtime that improves across games

Xenon is designed to avoid accumulating game-specific hacks in the framework. When a title exposes a missing or incorrect Xbox 360 behaviour, that behaviour is researched and fixed once, in the shared subsystem that owns it.

For example, suppose a game depends on a kernel synchronisation operation that Xenon handles incorrectly. The correct console behaviour is researched, implemented in the kernel layer and covered by regression tests. Other titles that rely on the same behaviour can then benefit without separate fixes. That does not mean fixing one game fixes others automatically; each title still has to be validated on its own.

The division of responsibility:

- **Generic Xbox 360 behaviour** belongs in Xenon's shared runtime, with regression tests.
- **Game-specific configuration**, such as hints, patches and hooks, belongs in that game's module.
- **Reusable analysis evidence** belongs in the shared knowledge system (see below).
- **A genuine game-specific exception** stays labelled as one. It is never disguised as universal hardware behaviour.

### Adaptive recompilation and knowledge reuse

**The existing foundation** is deterministic, confidence-scored analysis knowledge. It is not machine learning:

- **[Gen 9 universal knowledge base](docs/recomp/UNIVERSAL_KNOWLEDGE_GEN9.md).** Functions are recorded as versioned structural fingerprints that cover instruction shape, entry anchor, CFG topology, constants and call neighbourhood. Records are stored in JSONL with their source image, observation count, confidence and curated/learned status. Fingerprints are meant to recognise the same function across executable revisions, and potentially across games that share compiler, runtime or library code. A match must clear a confidence threshold, and it only *nominates* a function boundary. It never supplies PowerPC semantics.
- **[Gen 7 runtime observations](docs/cpu/DYNAMIC_FALLBACK_GEN7.md).** Code reached through the dynamic fallback is recorded, and `xenon-prepare` can feed those records into the next preparation so that the code is compiled ahead of time.
- **[Gen 8 semantic verification](docs/cpu/SEMANTIC_VERIFICATION_GEN8.md)** checks generated code against independently transcribed PowerPC semantics.
- **[Gen 10 content-addressed compilation graph](docs/recomp/COMPILATION_GRAPH_GEN10.md).** Unchanged analysis and generation work is reused. The knowledge base's fingerprint is part of the cache key, so a module is rebuilt when the relevant knowledge changes.

**Future development** aims to grow this foundation into a controlled adaptive compatibility system that could:

- recognise previously analysed compiler and runtime functions;
- reuse verified function-discovery knowledge on unfamiliar games;
- identify recurring recompilation failures;
- group similar runtime diagnostics;
- detect recurring unsupported Xbox 360 behaviours;
- produce structured compatibility reports;
- suggest known solutions to problems seen before.

The limits are deliberate. Learned knowledge informs analysis, but it never silently overrides Xbox 360 semantics. New knowledge carries provenance and confidence, and it has to pass validation and regression testing before it is relied on. Changes to the generic runtime stay ordinary, reviewable, tested code changes. Xenon does not train models, and it does not modify its own runtime.

### Xenon Launcher

Xenon Launcher is intended to become the main way users manage their recompiled Xbox 360 games.

**Existing launcher infrastructure:**

- a Qt-free library with move-or-keep import, multi-disc and multi-region media, per-game settings and accumulated play time;
- bounded background jobs with progress and cancellation for current launcher operations; connecting `xenon-prepare` is still integration work;
- module discovery, the shared [Xenon-Modules repository](https://github.com/nimauria/Xenon-Modules), and package installation and updates;
- DLC handling and module settings schemas;
- profiles with per-profile save, game and capture paths;
- input-device routing;
- settings, notifications and privacy-sanitised support bundles;
- runtime-host supervision.

**Planned:** per-game compatibility information (the library has a placeholder for it but no data source yet), graphics and performance profiles, fuller save management, and cross-device preparation and transfer.

Xenon Launcher manages user-supplied, lawfully obtained content. It does not distribute commercial games, and its module catalogue lists only open-source module packages.

**Developer Mode.** Ordinary users should not need to understand recompilation internals, so advanced tools would sit behind an optional Developer Mode. Today the launcher has a Developer page that shows runtime session state, compiled subsystems, the loaded XEX, unresolved imports and logs. The analysis tools (`recomp-driver`, `ppc-disasm`, `ir-dump`, `import-scanner` and `module-inspector`) are command-line only. Planned additions include:

- manual recompilation and compilation configuration;
- function-discovery and IR inspection;
- module development;
- graphics and shader debugging;
- cache management;
- advanced logging;
- compatibility-report inspection.

The GUI and CLI are meant to share the same underlying services rather than duplicate them.

### Cross-platform native recompilation

The long-term targets are Windows and Linux on x86-64, and Windows on ARM, macOS on Apple Silicon and Android phones and tablets on ARM64. These are development targets, not supported releases. Their current state is in [Platform support](#platform-support).

A native module has to be compiled for its destination operating system, ABI and CPU architecture. A Windows x86-64 module cannot be copied to an Android ARM64 device and run. Each new target needs:

- a native build toolchain;
- a runtime port, including host memory and threading;
- a graphics backend;
- platform integration for windowing, audio, input and storage.

Vulkan, Direct3D 12 and a future Metal backend are intended to keep consuming the same shared Xenos semantics. A native Metal backend does not exist yet.

### Desktop-assisted preparation and Xenon Device Link

*Planned; not a supported workflow.* Recompiling a game is expensive. The idea is to let a desktop do that work for a less powerful device. The interaction design is inspired by Wallpaper Engine's desktop-to-Android companion app; Xenon has no technical dependency on it or affiliation with it.

A possible flow, after the user picks something like **Prepare for Device → Android phone** on a game already imported on the desktop:

1. Reuse validated, architecture-independent analysis where possible.
2. Generate target-specific native code.
3. Cross-compile a module with the toolchain for that target.
4. Package the module with its metadata.
5. Include the user's own game content only where it is required and legally permitted.
6. Transfer the package and register it with the receiving Xenon installation.
7. Launch it there if the destination runtime and the title are compatible.

The principle is **analyse once where possible, then generate and compile separately for each target**. Some analysis artifacts may be portable between targets. Native code, platform-specific resources and runtime integration are not. This is not one executable that runs everywhere.

**Xenon Device Link** is the working name for a future system that would pair Xenon installations across devices. It does not exist. Possible capabilities include:

- local device discovery and secure pairing;
- target architecture identification and compatibility checks;
- remote preparation requests;
- Wi-Fi, USB and offline package transfer, with progress;
- per-device preparation status;
- possibly, later, settings and save synchronisation.

The recompilation pipeline, packaging and device transfer would stay separate components. Security requirements include:

- authenticated pairing;
- integrity-checked packages;
- narrowly scoped permissions.

Any future community diagnostic submission would be opt-in. It would never upload game content, encryption keys or personal information without explicit permission.

### Scope: Xbox 360 only

Xenon is exclusively an Xbox 360 project. Original Xbox (XBE/NV2A) recompilation is out of scope and would be a separate project. Xenon will not be restructured into a multi-console runtime. In this README, "cross-platform" means host operating systems and CPU architectures, not other consoles.

---

## Roadmap

These are goals in a rough order, not commitments or dates. Nothing here promises universal compatibility or automatic game fixes.

**Current priorities**

1. Make AC6 playable: fix the white flash and the other open rendering faults, hold 60 fps in heavy scenes, then run gameplay at 60 fps or higher while cutscenes stay at 30. *(Active; the first mission runs at 30 fps.)*
2. Validate sustained gameplay and full-title compatibility.
3. Extend real-title rendering validation to Vulkan and keep Windows/Linux build and test workflows reliable.
4. Deliver the shared [rendering enhancement plan](docs/graphics/UPSCALING_FRAME_GENERATION_PLAN.md): GPU inputs, native AA/upscaling, then frame generation, with per-title quality and fallback gates.
5. Connect the planned global/per-game graphics settings and capability reporting to the real renderer.
6. Establish the first confirmed playable title. *(First graphical output was achieved on 28 October 2026; full playability remains unconfirmed.)*

**Framework maturity**

- Improve reusable Xbox 360 compatibility in the shared runtime.
- Validate additional independent titles.
- Strengthen module interfaces and runtime stability.
- Expand automated recompilation coverage.
- Improve preparation caching and tooling.

**Platform experience**

- Make the import-to-play workflow reliable for supported games.
- Reduce or remove manual toolchain setup.
- Bring developer tools into the launcher's Developer Mode.
- Expand compatibility reporting and module management.

**Adaptive compatibility**

- Expand the universal knowledge system.
- Improve cross-title analysis reuse.
- Introduce structured diagnostics and compatibility knowledge.
- Develop validated learning and feedback mechanisms.

**Cross-platform expansion**

- Qualify additional desktop platforms.
- Add ARM64 native module generation.
- Develop macOS support and a Metal backend.
- Develop Android runtime and launcher support.
- Implement desktop-assisted cross-platform preparation.
- Introduce Xenon Device Link.

These remaining goals do not change the current compatibility limits described above.

---

## Contributing

Xenon is a solo-led project that is still moving quickly. There is no formal contributor programme yet, but issues, research notes and focused pull requests are welcome. See [`CONTRIBUTING.md`](CONTRIBUTING.md) for what to read first, what a pull request should include, and what must never be submitted. Before making a large architectural change, read [`PROJECT_STRUCTURE.md`](docs/architecture/PROJECT_STRUCTURE.md) and the relevant subsystem document under [`docs/`](docs/).

Engineering principles:

- **Keep Xbox behaviour generic.** Behaviour that belongs to the Xbox 360 hardware or system software is implemented once, in the shared runtime.
- **Keep title knowledge in modules.** Never add hard-coded game checks to the runtime to make one title work. A fix found through one game should become a reusable correction.
- **Keep one memory truth.** CPU, GPU, DMA, XEX loading, kernel services and devices agree on guest-memory ownership and coherency.
- **Keep native backends native.** Vulkan and D3D12 consume canonical Xenon state rather than implementing divergent Xbox semantics.
- **Preserve layer boundaries.** CEF belongs to the launcher, game patches belong to modules, and host APIs do not leak into guest-semantic layers.
- **Fail visibly.** Unsupported commands, formats, imports or states produce clear diagnostics instead of plausible but wrong results.
- **Make changes testable.** New behaviour comes with focused tests where practical.
- **Record research provenance.** Work informed by third-party research says so in [`RESEARCH_PROVENANCE.md`](docs/development/RESEARCH_PROVENANCE.md).
- **Keep documentation accurate.** Documents describe what the code does today, not the intended end state.
- **Never distribute proprietary Xbox content.**

### AI-assisted development

AI tools have played a part in accelerating progress on this project. Every AI-assisted change is audited and checked before it is added or approved: it is reviewed against the code it touches and the Xbox 360 behaviour it claims to implement, and it is held to the same testing and documentation standards as any other change.

---

## Documentation

Start with the [documentation guide](docs/README.md) for current status, the graphics plans and the distinction between subsystem references and historical evidence.

| Area | Documents |
| --- | --- |
| Architecture | [Project structure](docs/architecture/PROJECT_STRUCTURE.md) · [Restructure findings](docs/development/RESTRUCTURE_FINDINGS.md) |
| Building and testing | [Testing](docs/development/TESTING.md) · [Dependencies](docs/development/DEPENDENCIES.md) · [Launcher packaging](launcher-next/README.md#distribution-and-self-updating) · [Windows native](docs/development/WINDOWS_NATIVE.md) |
| Runtime | [Runtime session](docs/runtime/RUNTIME_SESSION.md) · [Runtime host](docs/runtime/RUNTIME_HOST.md) · [AC6 investigation](docs/runtime/AC6_RUNTIME_INVESTIGATION.md) · [Boot checkpoints](docs/runtime/BOOT_CHECKPOINTS.md) |
| CPU and memory | [CPU V2](docs/cpu/CPU_V2_DESIGN.md) · [Memory V2](docs/memory/MEMORY_V2.md) |
| Recompilation | [Pipeline](docs/recomp/RECOMPILATION_PIPELINE.md) · [Game preparation](docs/development/GAME_PREPARATION.md) · [Game intake](docs/recomp/GAME_INTAKE_GEN11.md) |
| Xbox system | [XEX loader](docs/xbox/XEX_LOADER_V2.md) · [Import dispatch](docs/xbox/IMPORT_DISPATCH.md) · [Kernel](docs/kernel/KERNEL_V1.md) · [XAM](docs/xam/XAM_V1.md) |
| Graphics | [GPU V1](docs/graphics/GPU_V1.md) · [Native backends](docs/graphics/NATIVE_BACKENDS.md) · [Temporal rendering](docs/graphics/TEMPORAL_RENDERING.md) · [Validation log](docs/graphics/VALIDATION.md) |
| Graphics plans | [XeSS/FSR/DLSS and frame generation](docs/graphics/UPSCALING_FRAME_GENERATION_PLAN.md) · [Universal rendering support](docs/graphics/UNIVERSAL_RENDERING_SUPPORT_PLAN.md) · [Launcher graphics menus](docs/graphics/LAUNCHER_GRAPHICS_MENU_PLAN.md) |
| Audio, input, files | [Audio V1](docs/audio/AUDIO_V1.md) · [Input V2](docs/input/INPUT_V2.md) · [Input module API](docs/modules/INPUT_API_V1.md) · [Filesystem](docs/filesystem/FILESYSTEM_V1.md) · [Content services](docs/modules/CONTENT_SERVICES.md) · [Module distribution](docs/modules/GITHUB_MODULE_RELEASES.md) · [Content identity](docs/modules/CONTENT_IDENTITY.md) |
| Network | [Xenon Network client](docs/network/XENON_NETWORK_V1.md) |
| Launcher | [Launcher](launcher-next/README.md) · [Migration status](launcher-next/MIGRATION_STATUS.md) · [Contracts](launcher-next/contracts/launcher.ts) |
| Provenance | [Research provenance](docs/development/RESEARCH_PROVENANCE.md) · [Third-party notices](THIRD_PARTY_NOTICES.md) |
| Project | [Contributing](CONTRIBUTING.md) · [Security policy](SECURITY.md) |

---

## Acknowledgements

Xenon builds on a large body of public Xbox 360 emulation, recompilation, graphics and hardware research. Many of its techniques come from that work and were not developed independently. References used for behavioural research, architecture comparison and cross-checking include:

- **[Xenia](https://github.com/xenia-project/xenia)**: the reference for Xbox 360 CPU, memory, kernel, XAM, Xenos, texture, EDRAM and shader behaviour. Xenon's audio uses the Xenia-maintained FFmpeg fork for XMA decoding.
- **[ReXGlue / rexglue-sdk](https://github.com/rexglue/rexglue-sdk)** and public ReXGlue-based ports: static-recompilation and runtime architecture reference.
- **[AC6_recomp](https://github.com/sal063/AC6_recomp)**: Ace Combat 6 recompilation reference for Project Gracemeria.
- **[UnleashedRecomp](https://github.com/hedge-dev/UnleashedRecomp)**: production-oriented Xbox 360 native recompilation and rendering reference.
- **[XenosRecomp](https://github.com/hedge-dev/XenosRecomp)**: Xenos shader recompilation research.
- IBM PowerPC architecture documentation, AltiVec/VMX documentation and public VMX128 research.
- Public ATI/AMD R400/R500, AddrLib and Yamato/Adreno A2xx research, where it applies to Xenos.
- Khronos Vulkan specifications, and Microsoft Direct3D 12, DXGI, Windows and DXC documentation.

These projects remain the work of their authors under their own licences. Third-party code or data that Xenon incorporates keeps its required attribution. See [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md), [`THIRD_PARTY_SOURCE_OFFER.md`](THIRD_PARTY_SOURCE_OFFER.md) and [`RESEARCH_PROVENANCE.md`](docs/development/RESEARCH_PROVENANCE.md).

---

## Legal

Xenon Recomp is an independent open-source project. It is not affiliated with, endorsed by, sponsored by or approved by Microsoft, Xbox, Bandai Namco Entertainment, Project Aces or any other platform or game rights holder. Xbox, Xbox 360, Direct3D, Xbox Live, game names and related marks belong to their respective owners.

This repository does not include proprietary Xbox 360 firmware, operating-system files, game executables, copyrighted game data, title updates, DLC, encryption keys or Microsoft-owned software. You are responsible for complying with the laws and licences that apply to software and content you use with Xenon.

## License

Xenon Recomp is released under the [MIT License](LICENSE). Third-party components retain their own licences; see [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md).

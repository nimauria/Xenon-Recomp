# Architecture overview

How Xenon works and where each component stands. Source ownership, CMake targets and dependency rules are in [Project structure](PROJECT_STRUCTURE.md).

[Back to the README](../../README.md) · [Building](../development/BUILDING.md) · [Diagnostics](../development/DIAGNOSTICS.md)

## How Xenon differs from an emulator

A conventional Xbox 360 emulator, such as Xenia, translates guest code while the game runs. It also emulates the console's hardware and operating-system services. That approach handles almost any title without per-game preparation, and it is the reference for much of what Xenon knows about the platform.

Xenon moves the CPU translation step to before the game runs:

- **Ahead-of-time recompilation.** Xbox 360 PowerPC (including VMX128) code is analysed and translated into C++, then built with a host compiler into a native game module.
- **Shared runtime.** Every recompiled title uses common CPU-execution, memory, kernel, XAM, filesystem, audio, input and graphics infrastructure.
- **Modular game integration.** Analysis hints, generated code and any unavoidable compatibility adjustments stay in the individual game project wherever possible. The architectural rule is: *game projects may depend on Xenon; Xenon must never depend on one specific game project.*
- **Native graphics.** A shared Xenos frontend turns Xbox 360 GPU commands, shaders and EDRAM behaviour into common representations that native Vulkan and Direct3D 12 backends consume.
- **Portability goals.** Windows and Linux on x86-64 are the current development platforms. Other architectures and operating systems are goals, not supported targets.

Recompilation does not remove the need to model the console. The runtime still implements Xbox 360 hardware behaviour in software: the GPU command processor, the 10 MiB EDRAM, XMA audio decoding, and kernel objects and scheduling. A bounded dynamic fallback executor also exists for executable guest code that static analysis did not discover ([Gen 7](../cpu/DYNAMIC_FALLBACK_GEN7.md)). Recompilation replaces the CPU interpreter or JIT on the normal path. It does not replace the rest of the console model.

### Game modules

A game module owns title-specific knowledge and consumes Xenon's shared APIs. That knowledge can include:

- supported title and version identifiers;
- symbols and function boundaries;
- generated recompilation output;
- hooks and compatibility patches;
- title-update and DLC definitions;
- launcher metadata and module settings;
- unavoidable title-specific renderer or service adaptations.

Modules must not duplicate Xbox 360 CPU semantics, guest memory, XEX parsing, Xenos command processing or generic xboxkrnl/XAM behaviour. See [`docs/modules/CONTENT_IDENTITY.md`](../modules/CONTENT_IDENTITY.md) and [`docs/modules/CONTENT_SERVICES.md`](../modules/CONTENT_SERVICES.md).

## Component status in detail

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
| Platform support | Under active development | Windows and Linux x86-64 only. See [Platform support](../../README.md#platform-support). |

**Component status is not game compatibility.** A subsystem that passes its own tests can still be incomplete or wrong for a specific title. Real-title validation has so far focused on Ace Combat 6, which loads through the main menu into the first mission with correct geometry. One-frame white flashes, other rendering faults and 60 fps in heavy scenes are open, and sustained gameplay is not yet confirmed.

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
- The launcher never executes guest code. It starts `xenon_runtime_host` for each session and talks to it through a file-based launch, status and stop contract ([`RUNTIME_HOST.md`](../runtime/RUNTIME_HOST.md)). The CEF launcher's production session transport and remaining framework work are tracked in [`INTEGRATION.md`](../../launcher-next/INTEGRATION.md).
- Vulkan and D3D12 contain no Xbox command processor. They consume the frontend's normalised state.

Source ownership, CMake targets and dependency rules are documented in [`docs/architecture/PROJECT_STRUCTURE.md`](PROJECT_STRUCTURE.md).

## Recompilation pipeline

```text
XEX parsing → function discovery → control-flow analysis
  → PPC decoding → Xenon IR → optimisation
  → C++ AOT generation → native compilation
  → module registration → runtime execution
```

1. **XEX parsing.** The XEX loader produces the effective PE image and its section, import, export, TLS and relocation metadata ([`XEX_LOADER_V2.md`](../xbox/XEX_LOADER_V2.md)).
2. **Function discovery and control flow.** Discovery starts from the entry point, the `.pdata` exception directory, exports, direct calls and branches. It then adds value tracking and resolution of indirect calls and branches, jump-table recovery, and `NoReturn` inference. Indirect flow it cannot resolve is reported rather than guessed.
3. **Decoding and IR.** Each discovered function is decoded and lifted into the architecture-neutral Xenon IR, verified, and optimised.
4. **C++ generation.** The C++ AOT backend emits deterministic, sharded source along with a compiled-function registry, import tables and a CMake project.
5. **Native compilation and registration.** A host C++ compiler builds the generated project into a native module. The runtime binds that module's registry into the CPU execution context.
6. **Execution.** Guest calls dispatch to compiled native functions. If a target is missing, the bounded dynamic fallback runs it and records the observation, so a later preparation can include that code.

**Module hints** let a game project supply function boundaries, known symbols, data regions, hooks and patches. They never provide PowerPC semantics. An **instruction hook** runs a module's own C++ routine before or after one guest instruction, with full access to guest registers and memory, and can jump or return when it returns true. The module ships the routine's source and Xenon compiles the call into that function ([details](../recomp/RECOMPILATION_PIPELINE.md#instruction-hooks)).

**Automatic game preparation.** The existing `xenon-prepare` worker accepts a disc image, an extracted folder or a loose XEX. It discovers every executable module, then analyses, generates, compiles and validates each one. The result goes into a **content-addressed cache** keyed by the effective (decrypted, title-update-patched) image, the module and its hints, Xenon's generated-code ABI, the build configuration and the compiler, so unchanged modules are not rebuilt. Connecting this worker to the CEF launcher's persisted jobs and first-Play handoff remains [integration work](../../launcher-next/INTEGRATION.md#next-integration-stages). Preparation still needs a C++ toolchain on the local machine (MSVC or Build Tools on Windows; a C++20 compiler and CMake on Linux). Xenon does not bundle one yet. On Windows, `xenon-prepare` builds game modules with clang-cl when it finds one (`CLANG_CL`, the default LLVM install or `PATH`), because MSVC compiles very large generated functions with its global optimiser off to bound compile time; clang-cl uses the MSVC ABI and standard library. `--compiler auto|clang|msvc|<path>` or `XENON_GAME_COMPILER` chooses explicitly, and the choice is part of the cache key.

The standalone tools (`recomp-driver`, `ppc-disasm`, `ir-dump`, `import-scanner` and `module-inspector`) share the same analysis and are useful for inspecting a title. They accept a disc image or extracted folder as well as a loose XEX. `hint-port` carries a module's hints to another revision of the same title, such as another region's disc, by aligning the two executables ([details](../recomp/RECOMPILATION_PIPELINE.md#porting-hints-to-another-revision)).

These tools have been run on a single retail title. They are not yet proven reliable across commercial games in general.

| Analysis generation | Document |
| --- | --- |
| Pipeline overview | [`RECOMPILATION_PIPELINE.md`](../recomp/RECOMPILATION_PIPELINE.md) |
| V2/V3: parallel analysis, discovery quality | [`RECOMP_ANALYSIS_V2.md`](../recomp/RECOMP_ANALYSIS_V2.md), [`RECOMP_ANALYSIS_V3.md`](../recomp/RECOMP_ANALYSIS_V3.md) |
| Gen 5: adaptive analysis hardening | [`RECOMP_ANALYSIS_GEN5.md`](../recomp/RECOMP_ANALYSIS_GEN5.md) |
| Gen 6: value and indirect-flow analysis | [`RECOMP_ANALYSIS_GEN6.md`](../recomp/RECOMP_ANALYSIS_GEN6.md) |
| Gen 7: dynamic fallback safety net | [`DYNAMIC_FALLBACK_GEN7.md`](../cpu/DYNAMIC_FALLBACK_GEN7.md) |
| Gen 8: semantic verification | [`SEMANTIC_VERIFICATION_GEN8.md`](../cpu/SEMANTIC_VERIFICATION_GEN8.md) |
| Gen 9: universal knowledge base | [`UNIVERSAL_KNOWLEDGE_GEN9.md`](../recomp/UNIVERSAL_KNOWLEDGE_GEN9.md) |
| Gen 10: content-addressed compilation graph | [`COMPILATION_GRAPH_GEN10.md`](../recomp/COMPILATION_GRAPH_GEN10.md) |
| Gen 11: autonomous game intake | [`GAME_INTAKE_GEN11.md`](../recomp/GAME_INTAKE_GEN11.md) |
| Preparation, library and cache | [`GAME_PREPARATION.md`](../development/GAME_PREPARATION.md) |

## Graphics and audio

### Xenos graphics

The shared Xenos frontend (`src/graphics/xenos/`) processes PM4 command rings and indirect buffers. It also handles registers and predication, normalises draws and primitives, and decodes, reflects and lowers Xenos shaders. Texture tiling and endian conversion happen in the frontend too. A 10 MiB EDRAM model tracks colour and depth ownership per tile, and resolves are performed back into guest memory.

Shaders are lowered to HLSL and compiled with DXC to DXIL (Direct3D 12) and SPIR-V (Vulkan). Command handling above the native API is written once, in `src/graphics/common/`. That covers EDRAM ownership transfers, resolves, draw setup, shader variants, pipelines, submission and presentation. Each backend supplies only its native calls. A small number of known Vulkan/D3D12 behavioural differences are listed in [`RESTRUCTURE_FINDINGS.md`](../development/RESTRUCTURE_FINDINGS.md).

Unsupported packets, formats and shader features are counted and reported rather than silently approximated.

When a render target takes over EDRAM tiles that another native image of the same format holds, the tiles move image to image on the GPU, on both backends. Colour and depth/stencil both take this path; stencil is written through `SV_StencilRef` where the device supports it, or bit by bit where it does not. Guest memory reaches the GPU through a mirror that uploads only bytes the CPU changed, from a staging ring the GPU copies asynchronously. A resolve runs on the GPU when one native image owns its tiles.

Presentation follows the hardware's timing:

- A VdSwap flip is a record in the command stream. The front buffer changes when the command processor reaches it, after the frame's draws and resolve, and the frame is presented there as soon as the work before it is done. The vblank only latches a frame already presented. `XENON_PRESENT_AT_SWAP=0` presents at the next vblank instead.
- Guest vblanks fall on the display's own refresh when its rate is a whole multiple of 60 Hz (60, 120, 240 Hz), so each frame stays up for a whole number of refreshes. Other rates, such as 144 Hz, keep a 60 Hz timer.
- The vblank interrupt is delivered only once the frame it ends has been scanned out, and never in the middle of a present. Titles that resolve every frame into a single front buffer then cannot overwrite it while it is being presented.

The hardware samples textures microseconds after the command processor passes a wait or raises an interrupt. A host backend decodes them later, so at each such synchronisation point Xenon copies the recently sampled textures the CPU has changed. Draws decode those copies, which stops CPU code woken at that point from rewriting a texture under a pending draw. Vertex and index data are read as guest memory stood at the same point.

**What has been demonstrated:**

- subsystem and backend tests, including cross-backend EDRAM and resolve checks on software devices in CI;
- Ace Combat 6's boot, logos, intro movie, main menu, cutscenes, briefing and first mission through Direct3D 12, with skinned characters, aircraft and terrain drawn correctly. The rendering faults listed under the [current milestone](../../README.md#current-milestone-project-gracemeria) are open.

**What remains unconfirmed:** gameplay rendering and sustained play. Replaying captured retail command streams is also still outstanding.

See [`GPU_V1.md`](../graphics/GPU_V1.md), [`NATIVE_BACKENDS.md`](../graphics/NATIVE_BACKENDS.md), [`EDRAM_RENDERING.md`](../graphics/EDRAM_RENDERING.md), [`HLSL_DXC.md`](../graphics/HLSL_DXC.md) and the historical validation log in [`VALIDATION.md`](../graphics/VALIDATION.md).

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

Each part can be switched off to compare against it. The switches are listed in [Diagnostics](../development/DIAGNOSTICS.md#gpu-execution-switches).

### Texture mods

Both backends can dump a game's textures and sample replacements in their place. This works for every title.

- **Naming.** A texture is named by a hash of its own guest bytes and shape, so the same asset has the same name on every run.
- **Dumping.** With `XENON_TEXTURE_DUMP` set to a directory, each texture the game loads from its own data is written once as `<hash>_<width>x<height>_<format>.dds`.
- **Replacing.** With `XENON_TEXTURE_MODS` set to a directory, any `.dds` file under it whose name starts with that hash is sampled instead. A replacement may have a different size and its own mip chain. It must keep the original's format, except that a four-channel colour texture may use any of RGBA8 or BC1, BC2 or BC3.
- **Not covered.** Render targets the GPU wrote are never dumped or replaced.
- **Channel order.** Dumps hold texels in the order the texture stores them; the game's fetch swizzle is applied afterwards.

## Audio

Audio V1 implements the Xbox render-driver and XMA context semantics in Xenon. That includes XMA packet and frame decoding through a pinned, Xenia-maintained FFmpeg build that exposes `XMAFRAMES`, plus bounded voice mixing and resampling, and an SDL3 host output device. There is deliberately no silent null backend.

The guest's render-driver callbacks are driven by **queue credits**. A credit is returned only when the host mixer consumes a frame the guest submitted, and the pump issues the next callback as soon as a credit is free. If a title's callback runs but submits nothing, the callbacks stop after eight invocations.

Mixer, XMA and export regression tests cover the shared audio path. **AC6 audio decodes in real time through the first mission** (measured per XMA context on 12 November 2026). The last measured run (21 November) held the device's full callback rate; see the [current milestone](../../README.md#current-milestone-project-gracemeria). See [`AUDIO_V1.md`](../audio/AUDIO_V1.md) for current scope and historical investigation evidence.

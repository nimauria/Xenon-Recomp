# Xenon Recomp

[![Windows MSVC / CL](https://github.com/nimauria/Xenon-Recomp/actions/workflows/windows.yml/badge.svg?branch=development-restructure&event=push)](https://github.com/nimauria/Xenon-Recomp/actions/workflows/windows.yml?query=branch%3Adevelopment-restructure) [![Linux](https://github.com/nimauria/Xenon-Recomp/actions/workflows/linux.yml/badge.svg?branch=development-restructure&event=push)](https://github.com/nimauria/Xenon-Recomp/actions/workflows/linux.yml?query=branch%3Adevelopment-restructure) [![Overall CI](https://github.com/nimauria/Xenon-Recomp/actions/workflows/ci.yml/badge.svg?branch=development-restructure&event=push)](https://github.com/nimauria/Xenon-Recomp/actions/workflows/ci.yml?query=branch%3Adevelopment-restructure)

**An experimental Xbox 360 ahead-of-time recompilation framework and shared native runtime.**

Xenon takes the PowerPC code from an Xbox 360 executable, analyses it, and translates it ahead of time into C++ that a normal host compiler builds into a native module. That module then runs on a shared Xenon runtime, which implements the Xbox 360 hardware and system behaviour the game expects.

What sets the project apart:

- **Ahead-of-time recompilation.** Guest code is analysed and compiled to native code before the game starts, not translated while it runs.
- **One runtime, many games.** Recompiled titles are meant to share one implementation of the CPU, memory, kernel, filesystem, audio, input and graphics behaviour instead of each port carrying its own. Game-specific knowledge lives in separate game modules.
- **Native graphics through a shared Xenos layer.** A common frontend interprets the Xbox 360 GPU, and the Vulkan and Direct3D 12 backends render from the same backend-neutral representation.
- **Reusable analysis knowledge.** Confidence-scored function fingerprints let analysis evidence carry over between executable revisions.
- **A framework and launcher, not a single-game port.** Xenon includes tooling that prepares a game automatically and a launcher intended to host several titles.

The long-term goal is an adaptive, cross-platform Xbox 360 recompilation platform: you would import your lawfully obtained games into Xenon Launcher and play supported titles from one library. That platform does not exist yet; see the [long-term vision](docs/VISION.md).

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
- [How Xenon works](#how-xenon-works)
- [Component status](#component-status)
- [Platform support](#platform-support)
- [Building and testing](#building-and-testing)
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
- **60 fps is not there yet.** With a timing-only override in the module (13 December), light scenes of about 890 draws held 16.7 ms and heavy scenes of about 1,700 draws took 33.4 ms. The limit is CPU-side graphics work and waits between Xenon's graphics threads, not the GPU. The override also runs the game at double speed, because AC6 advances its simulation in fixed 1/30 s steps; a real 60 fps mode needs that handled in the Project Gracemeria module.
- **Open rendering faults:**
  - The screen turns white for one or two frames at points in the first mission, not only when the aircraft is hit. It is intermittent and unexplained.
  - On 13 December the same point also showed a frame of large coloured blocks, followed by dark frames.
  - Faults reported in November (the communication box, the gun camera, missing trees, shadow fragments on cutscene characters, blocky smoke, ghosting, cutscene synchronisation) have not been re-checked since and should be treated as open.
- **Audio** last held the device's full rate in a 12-minute run on 21 November. That has not been re-measured since.

Dated work and measurements are in [Progress](docs/PROGRESS.md). *Gears of War 2* is planned as a later target; no work on it has started.

## How Xenon works

An emulator such as Xenia translates guest code while the game runs. Xenon moves that CPU translation to before the game runs: Xbox 360 PowerPC (including VMX128) code is analysed, translated into C++ and built with a host compiler. Recompilation does not remove the need to model the console. The runtime still implements the GPU command processor, the 10 MiB EDRAM, XMA audio decoding, and kernel objects and scheduling in software, and a bounded dynamic fallback executor runs any guest code that static analysis did not discover.

It works in two stages. **Preparation** happens once per game version, before play. **Execution** happens in a separate runtime process that the launcher supervises.

```text
PREPARATION     game content -> XEX loader -> analyse, decode, IR, optimise,
(xenon-prepare) generate C++ -> host compiler -> cached native module

EXECUTION       native module + mapped XEX
(runtime host)  -> XenonSession: CPU, one guest memory, kernel/XAM,
                   filesystem, audio, input
                -> Xenos frontend (PM4, shaders, EDRAM, textures)
                -> Vulkan or Direct3D 12 -> window, audio device, controllers
```

The CPU, GPU, kernel and devices share one guest memory. The launcher never executes guest code. Game projects may depend on Xenon; Xenon never depends on a specific game project. The full description is in the [architecture overview](docs/architecture/OVERVIEW.md).

## Component status

**Tested** means implemented with automated tests in CI. **Foundation** means the core exists but testing or end-to-end connection is partial. **Integrating** means it is being connected to real-title execution. **Experimental** and **Planned** speak for themselves. Full notes are in the [architecture overview](docs/architecture/OVERVIEW.md#component-status-in-detail).

| Component | Status | Notes |
| --- | --- | --- |
| CPU and PowerPC recompilation | Tested | Not yet shown correct across a whole retail title |
| Memory V2 | Tested | 512 MiB unified physical RAM and Xbox address aliases |
| XEX loading | Foundation | Exercised with Ace Combat 6 only |
| Analysis and generation | Foundation | Exercised on Ace Combat 6 only |
| Kernel and guest threading | Integrating | Exercised into AC6's first mission |
| Runtime session | Integrating | Runs one title in `xenon_runtime_host` with SDL3 |
| Xenos graphics frontend | Integrating | One-frame white flashes and other faults open |
| Vulkan backend | Tested | Not yet shown rendering a commercial title |
| Direct3D 12 backend | Integrating | Renders AC6; 60 fps in heavy scenes not reached |
| Temporal enhancements | Planned | Analysis groundwork only |
| Audio and XMA | Working in tested AC6 sequence | Broader title coverage open |
| Input | Foundation | SDL3, XInput, keyboard and mouse, HOTAS |
| Filesystem and content | Foundation | GDFX, STFS, title updates, DLC and saves |
| XAM services | Foundation | Offline only; unsupported calls say so |
| Networking | Experimental | Offline by default; this is not Xbox Live |
| Desktop launcher | Under development | CEF and React, in `launcher-next` |
| Game preparation | Experimental | Needs a local C++ toolchain |

Component status is not game compatibility: a subsystem that passes its own tests can still be wrong for a specific title.

## Platform support

| Platform | Architecture | Current state | End-user support |
| --- | --- | --- | --- |
| Windows | x86-64 | Development platform: MSVC, built and tested in CI | Not available (no release) |
| Linux | x86-64 | Development platform: GCC, built and tested in CI | Not available (no release) |
| Windows on ARM | ARM64 | Planned. Architecture detection only | Not available |
| macOS / Apple Silicon | ARM64 | Planned. Never built or validated | Not available |
| Android phones and tablets | ARM64 | Planned. Reserved source directory only | Not available |
| Metal (graphics backend) | n/a | Planned. No native Metal backend exists | n/a |

The ARM64 code-generation directory is a placeholder ([`src/cpu/arm64/README.md`](src/cpu/arm64/README.md)). See [host portability](docs/platforms/HOST_PORTABILITY_V1.md).

## Building and testing

Building produces the runtime, tools, tests and (optionally) the launcher, not a consumer application. You need CMake 3.25+, Ninja, a C++20 compiler (MSVC on Windows, GCC on Linux), Python 3 and Git.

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

A full debug test run takes a while, because several tests build generated projects against the Xenon tree. Requirements, presets, CMake options, the launcher build and CI are in [Building and testing](docs/development/BUILDING.md). Diagnostic switches and tools are in [Diagnostics](docs/development/DIAGNOSTICS.md).

[![How much of the Xbox 360 Xenon implements](https://raw.githubusercontent.com/nimauria/Xenon-Recomp/coverage/summary.svg)](https://github.com/nimauria/Xenon-Recomp/tree/coverage)

This counts the kernel and system functions, CPU and shader instructions and GPU commands that Xenon implements. It does not say which games run. The [full report](https://github.com/nimauria/Xenon-Recomp/tree/coverage) lists each one, and [this page](docs/coverage/README.md) explains the numbers.

## Roadmap

The current priorities are to make AC6 playable, validate sustained gameplay, extend real-title rendering to Vulkan and establish the first confirmed playable title. These are goals, not commitments or dates. See the [roadmap](docs/ROADMAP.md) and [long-term vision](docs/VISION.md).

## Contributing

Xenon is a solo-led project that is still moving quickly. There is no formal contributor programme yet, but issues, research notes and focused pull requests are welcome. See [`CONTRIBUTING.md`](CONTRIBUTING.md) for what to read first, what a pull request should include, and what must never be submitted. Before a large architectural change, read [`PROJECT_STRUCTURE.md`](docs/architecture/PROJECT_STRUCTURE.md) and the relevant subsystem document under [`docs/`](docs/).

Engineering principles:

- **Keep Xbox behaviour generic.** It is implemented once, in the shared runtime.
- **Keep title knowledge in modules.** Never add game checks to the runtime to make one title work.
- **Keep one memory truth.** CPU, GPU, DMA, loader, kernel and devices agree on guest-memory ownership and coherency.
- **Keep native backends native.** Vulkan and D3D12 consume canonical Xenon state.
- **Preserve layer boundaries.** CEF belongs to the launcher, game patches to modules, and host APIs do not leak into guest-semantic layers.
- **Fail visibly.** Unsupported commands, formats, imports or states produce clear diagnostics.
- **Make changes testable,** record research in [`RESEARCH_PROVENANCE.md`](docs/development/RESEARCH_PROVENANCE.md), and keep documentation describing what the code does today.
- **Never distribute proprietary Xbox content.**

### AI-assisted development

Xenon is a developer-led project that uses AI-assisted tooling alongside conventional software development. I have personally written substantial portions of the codebase and remain responsible for its architecture, implementation, testing and technical direction.

AI-assisted contributions are subject to the same review and quality requirements as other contributions.

## Documentation

Start with the [documentation guide](docs/README.md).

| Area | Documents |
| --- | --- |
| Project | [Progress](docs/PROGRESS.md) · [Roadmap](docs/ROADMAP.md) · [Long-term vision](docs/VISION.md) · [Contributing](CONTRIBUTING.md) · [Security policy](SECURITY.md) |
| Architecture | [Overview](docs/architecture/OVERVIEW.md) · [Project structure](docs/architecture/PROJECT_STRUCTURE.md) · [Restructure findings](docs/development/RESTRUCTURE_FINDINGS.md) |
| Building and testing | [Building](docs/development/BUILDING.md) · [Testing](docs/development/TESTING.md) · [Diagnostics](docs/development/DIAGNOSTICS.md) · [Dependencies](docs/development/DEPENDENCIES.md) · [Launcher packaging](launcher-next/README.md#distribution-and-self-updating) · [Windows native](docs/development/WINDOWS_NATIVE.md) |
| Runtime | [Runtime session](docs/runtime/RUNTIME_SESSION.md) · [Runtime host](docs/runtime/RUNTIME_HOST.md) · [AC6 investigation](docs/runtime/AC6_RUNTIME_INVESTIGATION.md) · [Boot checkpoints](docs/runtime/BOOT_CHECKPOINTS.md) |
| CPU and memory | [CPU V2](docs/cpu/CPU_V2_DESIGN.md) · [Memory V2](docs/memory/MEMORY_V2.md) |
| Recompilation | [Pipeline](docs/recomp/RECOMPILATION_PIPELINE.md) · [Game preparation](docs/development/GAME_PREPARATION.md) · [Game intake](docs/recomp/GAME_INTAKE_GEN11.md) |
| Xbox system | [XEX loader](docs/xbox/XEX_LOADER_V2.md) · [Import dispatch](docs/xbox/IMPORT_DISPATCH.md) · [Kernel](docs/kernel/KERNEL_V1.md) · [XAM](docs/xam/XAM_V1.md) |
| Graphics | [GPU V1](docs/graphics/GPU_V1.md) · [Native backends](docs/graphics/NATIVE_BACKENDS.md) · [Temporal rendering](docs/graphics/TEMPORAL_RENDERING.md) · [Validation log](docs/graphics/VALIDATION.md) |
| Graphics plans | [XeSS/FSR/DLSS and frame generation](docs/graphics/UPSCALING_FRAME_GENERATION_PLAN.md) · [Universal rendering support](docs/graphics/UNIVERSAL_RENDERING_SUPPORT_PLAN.md) · [Launcher graphics menus](docs/graphics/LAUNCHER_GRAPHICS_MENU_PLAN.md) |
| Audio, input, files | [Audio V1](docs/audio/AUDIO_V1.md) · [Input V2](docs/input/INPUT_V2.md) · [Input module API](docs/modules/INPUT_API_V1.md) · [Filesystem](docs/filesystem/FILESYSTEM_V1.md) · [Content services](docs/modules/CONTENT_SERVICES.md) · [Module distribution](docs/modules/GITHUB_MODULE_RELEASES.md) · [Packaged games](docs/modules/PACKAGED_GAMES.md) · [Content identity](docs/modules/CONTENT_IDENTITY.md) |
| Network | [Xenon Network client](docs/network/XENON_NETWORK_V1.md) |
| Launcher | [Launcher](launcher-next/README.md) · [Migration status](launcher-next/MIGRATION_STATUS.md) · [Contracts](launcher-next/contracts/launcher.ts) |
| Provenance | [Research provenance](docs/development/RESEARCH_PROVENANCE.md) · [Third-party notices](THIRD_PARTY_NOTICES.md) |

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

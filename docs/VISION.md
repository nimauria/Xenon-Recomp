# Long-term vision

[Back to the README](../README.md) · [Roadmap](ROADMAP.md) · [Progress](PROGRESS.md)

This section describes where Xenon is heading. **Unless a feature is explicitly described as existing, it is planned and not yet implemented.** Current capability is described in [Component status](../README.md#component-status) and [Platform support](../README.md#platform-support).

The long-term goal is for Xenon to become an adaptive, cross-platform Xbox 360 recompilation platform. It would combine automated game preparation, a reusable native runtime, compatibility that improves as more titles are investigated, verified knowledge reuse and a unified game library, so that using it feels closer to a modern game-management application than to a collection of command-line tools. Other projects, including ReXGlue-based ports and Xenia, approach Xbox 360 preservation differently. Xenon's aim is a specific architecture, not a claim to be better than them.

## Import to play: automated game preparation

The intended user workflow is **Import → Analyse → Recompile → Prepare → Play**. You add a lawfully obtained disc image in Xenon Launcher, without extracting files or running command-line tools, and Xenon does the rest. Much of the pipeline exists today:

| Step | Current state |
| --- | --- |
| 1. Identify the game's content | **Exists.** Reads `.iso`/`.xgd`/`.dvd` images directly, as well as folders and loose XEX files. Identity comes from the XEX header, not the file name. |
| 2. Discover XEX modules | **Exists.** Every executable module in a title is found and prepared ([Gen 11](recomp/GAME_INTAKE_GEN11.md)). |
| 3. Analyse PowerPC code and control flow | **Exists.** Anything left unresolved is reported rather than guessed. |
| 4. Generate the intermediate representation | **Exists.** |
| 5. Recompile into native build artifacts | **Exists**, but it needs a C++ toolchain on the local machine. |
| 6. Produce a platform-compatible native module | **Host platform only.** Windows or Linux x86-64; there is no cross-compilation. |
| 7. Validate and cache the artifacts | **Exists.** Staged build, validation, then promotion into a content-addressed cache. |
| 8. Register the game in Xenon Launcher | **Implemented foundation.** Library import exists; connecting preparation jobs, progress, cancellation and cached-module registration remains in progress. |
| 9. Launch through the shared runtime | **Integration ongoing.** No title is confirmed playable. |

Three different outcomes need to be kept apart: **a game that recompiles is not necessarily a game that runs, and a game that runs is not necessarily playable.** Preparation can succeed for a title the runtime cannot yet execute correctly. Future work aims to remove the manual toolchain requirement and to make the workflow reliable for supported games. The full consumer workflow is not production-ready. See [`GAME_PREPARATION.md`](development/GAME_PREPARATION.md).

## A runtime that improves across games

Xenon is designed to avoid accumulating game-specific hacks in the framework. When a title exposes a missing or incorrect Xbox 360 behaviour, that behaviour is researched and fixed once, in the shared subsystem that owns it.

For example, suppose a game depends on a kernel synchronisation operation that Xenon handles incorrectly. The correct console behaviour is researched, implemented in the kernel layer and covered by regression tests. Other titles that rely on the same behaviour can then benefit without separate fixes. That does not mean fixing one game fixes others automatically; each title still has to be validated on its own.

The division of responsibility:

- **Generic Xbox 360 behaviour** belongs in Xenon's shared runtime, with regression tests.
- **Game-specific configuration**, such as hints, patches and hooks, belongs in that game's module.
- **Reusable analysis evidence** belongs in the shared knowledge system (see below).
- **A genuine game-specific exception** stays labelled as one. It is never disguised as universal hardware behaviour.

## Adaptive recompilation and knowledge reuse

**The existing foundation** is deterministic, confidence-scored analysis knowledge. It is not machine learning:

- **[Gen 9 universal knowledge base](recomp/UNIVERSAL_KNOWLEDGE_GEN9.md).** Functions are recorded as versioned structural fingerprints that cover instruction shape, entry anchor, CFG topology, constants and call neighbourhood. Records are stored in JSONL with their source image, observation count, confidence and curated/learned status. Fingerprints are meant to recognise the same function across executable revisions, and potentially across games that share compiler, runtime or library code. A match must clear a confidence threshold, and it only *nominates* a function boundary. It never supplies PowerPC semantics.
- **[Gen 7 runtime observations](cpu/DYNAMIC_FALLBACK_GEN7.md).** Code reached through the dynamic fallback is recorded, and `xenon-prepare` can feed those records into the next preparation so that the code is compiled ahead of time.
- **[Gen 8 semantic verification](cpu/SEMANTIC_VERIFICATION_GEN8.md)** checks generated code against independently transcribed PowerPC semantics.
- **[Gen 10 content-addressed compilation graph](recomp/COMPILATION_GRAPH_GEN10.md).** Unchanged analysis and generation work is reused. The knowledge base's fingerprint is part of the cache key, so a module is rebuilt when the relevant knowledge changes.

**Future development** aims to grow this foundation into a controlled adaptive compatibility system that could:

- recognise previously analysed compiler and runtime functions;
- reuse verified function-discovery knowledge on unfamiliar games;
- identify recurring recompilation failures;
- group similar runtime diagnostics;
- detect recurring unsupported Xbox 360 behaviours;
- produce structured compatibility reports;
- suggest known solutions to problems seen before.

The limits are deliberate. Learned knowledge informs analysis, but it never silently overrides Xbox 360 semantics. New knowledge carries provenance and confidence, and it has to pass validation and regression testing before it is relied on. Changes to the generic runtime stay ordinary, reviewable, tested code changes. Xenon does not train models, and it does not modify its own runtime.

## Xenon Launcher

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

## Cross-platform native recompilation

The long-term targets are Windows and Linux on x86-64, and Windows on ARM, macOS on Apple Silicon and Android phones and tablets on ARM64. These are development targets, not supported releases. Their current state is in [Platform support](../README.md#platform-support).

A native module has to be compiled for its destination operating system, ABI and CPU architecture. A Windows x86-64 module cannot be copied to an Android ARM64 device and run. Each new target needs:

- a native build toolchain;
- a runtime port, including host memory and threading;
- a graphics backend;
- platform integration for windowing, audio, input and storage.

Vulkan, Direct3D 12 and a future Metal backend are intended to keep consuming the same shared Xenos semantics. A native Metal backend does not exist yet.

## Desktop-assisted preparation and Xenon Device Link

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

## Planned upscaling and frame generation

The existing [temporal groundwork](graphics/TEMPORAL_RENDERING.md) observes camera and pass information; it does not yet change rendered output. The new [XeSS, FSR, DLSS and frame-generation plan](graphics/UPSCALING_FRAME_GENERATION_PLAN.md) stages shared GPU inputs, FSR native AA on D3D12, scaled rendering, XeSS/DLSS reconstruction, then frame generation and Vulkan integration. Reconstruction and frame generation are intended to be independently selectable where validated.

The [universal rendering support plan](graphics/UNIVERSAL_RENDERING_SUPPORT_PLAN.md) covers per-revision assessment, motion and HUD quality, capability reporting and fallbacks for every game. The [launcher graphics menu plan](graphics/LAUNCHER_GRAPHICS_MENU_PLAN.md) covers global/per-game settings and the actual active feature state. These are plans, not available renderer features or launcher controls. Real-title enhancement validation requires correct baseline rendering and pacing; generic groundwork can proceed independently.

## Scope: Xbox 360 only

Xenon is exclusively an Xbox 360 project. Original Xbox (XBE/NV2A) recompilation is out of scope and would be a separate project. Xenon will not be restructured into a multi-console runtime. In these documents, "cross-platform" means host operating systems and CPU architectures, not other consoles.

# Building and testing

[Back to the README](../../README.md) · [Testing](TESTING.md) · [Dependencies](DEPENDENCIES.md)

Xenon is currently a developer-oriented project. Building it produces the runtime, tools, tests and (optionally) the launcher. It does not produce a consumer application.

## Requirements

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
| LLVM clang-cl | Building game modules on Windows. `xenon-prepare` prefers it over MSVC when installed; see [Recompilation pipeline](../architecture/OVERVIEW.md#recompilation-pipeline) |
| Node.js 22.12+ and the pinned CEF SDK | Building the standalone desktop launcher; neither Node nor Qt is required by the packaged application |
| SDL3 | Optional SDL3 input backend |
| Mesa `llvmpipe`, Vulkan validation layers | Running Vulkan tests on a machine without a GPU ([`TESTING.md`](TESTING.md)) |

Native dependencies are resolved by one managed layer ([`DEPENDENCIES.md`](DEPENDENCIES.md)). Development presets use `AUTO` mode: explicit or already-managed dependencies come first, compatible system packages may be used, and missing pinned dependencies can be provisioned. On Windows x64, `AUTO` builds may use the committed FFmpeg/XMA bundle under `third_party/xenon-ffmpeg`. Building the pinned FFmpeg from source needs MSYS2 `bash`/`make` on Windows, and `make` and NASM on Linux.

## Presets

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

Build the launcher separately using [`launcher-next/README.md`](../../launcher-next/README.md). Root `XENON_BUILD_LAUNCHER=ON` also selects this Qt-free launcher and requires its built web assets and `CEF_ROOT`. [`TESTING.md`](TESTING.md) covers the runtime source-ownership audit, headless Vulkan and D3D12 syntax checks.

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

The authoritative list is in [`CMakeLists.txt`](../../CMakeLists.txt) and [`cmake/Dependencies.cmake`](../../cmake/Dependencies.cmake).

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

A build also produces `xenon-package`, which turns a prepared game module into a zip or single program for other people to play; see [Packaged games](../modules/PACKAGED_GAMES.md).

<details>
<summary>Release presets and packaging</summary>

The standalone launcher has its own packaging entry point:

```text
cd launcher-next
npm run desktop:package
```

Windows produces a portable ZIP; Linux/macOS produce a tar.gz with checksum and dependency notices. These packages contain the standalone launcher. The runtime host and game preparation are connected; bundling a runtime with the launcher remains separate work. Publication requires a `launcher-vX.Y.Z` tag and repository variable `XENON_LAUNCHER_RELEASES_ENABLED=true`. See [`launcher-next/README.md`](../../launcher-next/README.md) and [`INTEGRATION.md`](../../launcher-next/INTEGRATION.md). The old combined Qt installer pipeline is retired.

</details>

## Testing and CI

Runtime changes use the following workflows; launcher changes additionally have a separate desktop matrix. The badges at the top of the [README](../../README.md) show runtime workflow results:

| Workflow | What it does |
| --- | --- |
| [Windows MSVC / CL](https://github.com/nimauria/Xenon-Recomp/actions/workflows/windows.yml?query=branch%3Adevelopment-restructure) | MSVC build with D3D12 and the runtime host, the full CTest suite, and the source-ownership audit |
| [Linux](https://github.com/nimauria/Xenon-Recomp/actions/workflows/linux.yml?query=branch%3Adevelopment-restructure) | GCC build with Vulkan (on llvmpipe), the runtime host, the full CTest suite, and the audit |
| [Overall CI](https://github.com/nimauria/Xenon-Recomp/actions/workflows/ci.yml?query=branch%3Adevelopment-restructure) | Coverage-asset checks, focused ASan/UBSan tests, and agreement of the Windows and Linux results for the same commit |
| [Launcher desktop](../../.github/workflows/release-launcher.yml) | Separate Windows/Linux/macOS launcher builds, native/frontend/desktop checks and package artifacts; remote results remain unverified until run |

The suite includes `xenon_input_fuzz_tests`, a deterministic mutation fuzzer for every parser of untrusted input (XEX images, LZX, STFS, GDFX, shaders, PM4, captures, JSON, launch configurations, profiles and hints); `XENON_FUZZ_ITERATIONS` and `XENON_FUZZ_SEED` scale a run.

CI does not skip or filter failing tests. Use the linked workflow results for the current revision; older test totals and failures are historical snapshots, not current build status. The graphics [validation log](../graphics/VALIDATION.md) retains scoped results from earlier passes.

The Linux workflow installs `libxcursor-dev` because SDL3's X11 configuration
requires the Xcursor development headers. Windows executable targets embed the
long-path-aware manifest through [`cmake/CompilerOptions.cmake`](../../cmake/CompilerOptions.cmake);
build Windows targets from a Visual Studio developer prompt so the Windows SDK
resource and manifest tools are available.

## Implementation coverage dashboard

[![Xenon implementation coverage summary](../coverage/summary.svg)](../coverage/README.md)

[Detailed dashboard](../coverage/README.md) · [Coverage report](../coverage/REPORT.md) · [Audit candidates](../coverage/AUDIT.md)

The dashboard's limits:

- Its **inventory is derived from Xenon's source**: kernel export registrations, the PPC decoder catalogue, shader frontend forms and PM4 packet types. It is not a complete list of the Xbox 360 API or instruction set.
- Its **percentages are lower bounds from audited evidence.** "Verified" requires a reviewed behaviour test whose CTest target passed in recorded CI.
- **Unassessed operations are unknown, not unsupported.** Most entries have not been audited yet.
- It **does not measure game compatibility.**

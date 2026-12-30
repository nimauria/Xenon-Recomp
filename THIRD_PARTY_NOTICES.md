# Third-party notices

Xenon Recomp itself is licensed under the MIT License. Components under
`third_party/`, the managed native dependency set, and Qt retain their own
licenses. Official packages install the corresponding license texts under
`share/licenses/Xenon`.

## Xenia export reference data

`tools/coverage/reference/xenia_xboxkrnl_997d055.json` and
`tools/coverage/reference/xenia_xam_997d055.json` contain ordinal, name, and
kind facts transcribed from the Xenia
[xboxkrnl](https://github.com/xenia-project/xenia/blob/997d0555dbd6358dffd2950097424993763051af/src/xenia/kernel/xboxkrnl/xboxkrnl_table.inc)
and [xam](https://github.com/xenia-project/xenia/blob/997d0555dbd6358dffd2950097424993763051af/src/xenia/kernel/xam/xam_table.inc)
tables at revision `997d0555dbd6358dffd2950097424993763051af`.
The Xenia project is credited to Copyright (c) 2015, Ben Vanik, and is
distributed under the [BSD 3-Clause license at that revision](https://github.com/xenia-project/xenia/blob/997d0555dbd6358dffd2950097424993763051af/LICENSE).
This reference data supports a development audit and does not establish an
official or version-qualified Xbox 360 ABI.

## Xenia-maintained FFmpeg / XMA decoder support

Audio V1 links dynamically to `libavcodec` and `libavutil` built from the
Xenia-maintained FFmpeg fork at revision
`15ece0882e8d5875051ff5b73c5a8326f7cee9f5`. Xenon uses this fork because it
exposes `AV_CODEC_ID_XMAFRAMES`, the raw Xbox 360 XMA frame decoder interface
needed by Xenon's own XMA context/packet implementation.

Xenon does **not** embed, download, or run the Xenia emulator. Only the pinned
FFmpeg fork is used as a codec dependency.

The selected FFmpeg configuration is distributed as shared libraries in public
packages. FFmpeg is primarily LGPL-2.1-or-later under this configuration. The
matching source archive is published alongside each official binary release;
see `THIRD_PARTY_SOURCE_OFFER.md`.

## Qt 6

The Xenon launcher uses dynamically linked Qt 6 desktop libraries and QML
modules. Official builds currently target Qt 6.10.3. The package contains the
Qt license files from the exact SDK used for the build, and the corresponding
Qt source-module archives used by the launcher are published alongside each
official binary release.

The Qt modules used by Xenon are selected from modules available under Qt's
open-source licensing terms. Public releases must preserve the bundled Qt
license material and the accompanying source-availability artifact.

## SDL3

The runtime window, desktop audio and input use SDL3. The managed production build pins SDL3 3.4.18
(the exact revision is recorded in `tools/deps/manifest.json`) and links it statically. SDL3 is distributed under
the zlib license. The upstream license text is retained with the package.

## Vulkan-Headers and Vulkan-Loader

The Vulkan backend is built against pinned Khronos Vulkan-Headers and the
Khronos Vulkan-Loader version recorded in `tools/deps/manifest.json`. Public
packages may ship the managed Vulkan loader, but do not and cannot bundle the
GPU vendor's Vulkan ICD/driver. A supported graphics driver remains an end-user
host requirement.

Vulkan-Headers and Vulkan-Loader are distributed under their upstream
Apache-2.0-compatible license terms; the managed dependency licenses are
included in the package.

## DirectX Shader Compiler (DXC)

Shader translation uses Microsoft's DirectX Shader Compiler release pinned in
`tools/deps/manifest.json` (currently v1.9.2607). The release bootstrap verifies
the SHA-256 of Microsoft's official DXC archive before installation. Public
packages carry the required `dxcompiler` runtime and Microsoft's accompanying
license/notice files.

## Roboto (runtime menu font)

The Xenon runtime menu embeds `Roboto-Medium.ttf` by Christian Robertson
(Google), from `third_party/fonts/roboto/`, into `xenon_runtime_host`. Roboto is
licensed under the Apache License, Version 2.0; the full license text is in
`third_party/fonts/roboto/LICENSE-Apache-2.0.txt` and accompanies binary
packages. The font file is unmodified. Source:
<https://fonts.google.com/specimen/Roboto>.

## stb_truetype

`third_party/stb/stb_truetype.h` (v1.26, Sean Barrett, in the form distributed
with Dear ImGui as `imstb_truetype.h`) rasterises the embedded menu font. It is
dual-licensed as public domain (Unlicense) or MIT, at the user's choice; the
license text is at the end of the header. Xenon uses it under the MIT
alternative:

    Copyright (c) 2017 Sean Barrett

    Permission is hereby granted, free of charge, to any person obtaining a copy
    of this software and associated documentation files (the "Software"), to deal
    in the Software without restriction, including without limitation the rights
    to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
    copies of the Software, and to permit persons to whom the Software is
    furnished to do so, subject to the following conditions:

    The above copyright notice and this permission notice shall be included in
    all copies or substantial portions of the Software.

    THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
    IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
    FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
    AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
    LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
    OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
    SOFTWARE.

## Microsoft runtime / Windows platform libraries

Windows packages may include Microsoft redistributable compiler/UCRT runtime
files using CMake's `InstallRequiredSystemLibraries` support and Qt's deployment
support. Direct3D 12 and GPU drivers remain Windows/driver-provided platform
components and are not copied from an SDK into the package.

## Source availability

Official Xenon binary releases are accompanied by a matching third-party source
bundle for redistributed LGPL components. See
[THIRD_PARTY_SOURCE_OFFER.md](THIRD_PARTY_SOURCE_OFFER.md) and the current
[dependency and packaging boundary](docs/development/DEPENDENCIES.md#packaging-boundary).

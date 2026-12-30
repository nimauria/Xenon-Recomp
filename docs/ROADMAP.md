# Roadmap

[Back to the README](../README.md) · [Long-term vision](VISION.md) · [Progress](PROGRESS.md)

These are goals in a rough order, not commitments or dates. Nothing here promises universal compatibility or automatic game fixes.

**Current priorities**

1. Make AC6 playable: fix the white flash and the other open rendering faults, hold 60 fps in heavy scenes, then run gameplay at 60 fps or higher while cutscenes stay at 30. *(Active; the first mission runs at 30 fps.)*
2. Validate sustained gameplay and full-title compatibility.
3. Extend real-title rendering validation to Vulkan and keep Windows/Linux build and test workflows reliable.
4. Deliver the shared [rendering enhancement plan](graphics/UPSCALING_FRAME_GENERATION_PLAN.md): GPU inputs, native AA/upscaling, then frame generation, with per-title quality and fallback gates.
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

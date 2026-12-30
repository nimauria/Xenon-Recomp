# How much of the Xbox 360 Xenon implements

[![Coverage summary](https://raw.githubusercontent.com/nimauria/Xenon-Recomp/coverage/summary.svg)](https://github.com/nimauria/Xenon-Recomp/tree/coverage)

The current numbers are on the [`coverage` branch](https://github.com/nimauria/Xenon-Recomp/tree/coverage), which GitHub Actions updates after every push to `development-restructure`. It holds a report (`README.md`), the picture above (`summary.svg`), a searchable page (`index.html`) and the data behind them (`inventory.json`).

The numbers count operations. They do not say which games run: most games use a small part of the kernel and system functions.

## What is counted

| Area | Everything that is counted | Where the list comes from |
| --- | --- | --- |
| Kernel functions | Every known `xboxkrnl.exe` export | `tools/coverage/reference/`, taken from Xenia at a fixed revision |
| System (XAM) functions | Every known `xam.xex` export | the same folder |
| CPU instructions | Every PowerPC and VMX128 instruction Xenon decodes | `src/cpu/ppc/decoder/opcode_catalog.inc` |
| Shader instructions | Every control-flow, ALU and fetch form | the shader decoder and translator |
| GPU commands | Every packet type and type 3 command | `include/xenon/gpu/types.hpp` |

The two export lists are research data, not an official list from Microsoft, and they do not say which console version had which export.

## What the states mean

| State | Meaning |
| --- | --- |
| Verified | A person checked that a test proves the behaviour, and that test passes in CI |
| Tested | The source implements it, and a test that names it passes in CI |
| Implemented | The source implements it, but no passing test is known to name it |
| Partial | It works with a known limitation |
| Stub | It only pretends to work |
| Missing | It is not implemented |

"Working" is the first three together. The [verification policy](VERIFICATION_POLICY.md) has the exact rules.

## Using the tool

`tools/coverage` is a small Rust program. It needs [Rust](https://rustup.rs) 1.88 or newer and nothing else, and does not need Xenon to be built. From the repository:

```sh
cd tools/coverage
cargo run -- generate   # writes build/coverage; open index.html in a browser
cargo run -- check      # what CI requires
cargo test
```

Test results come from GitHub Actions, so a plain `generate` shows nothing as tested or verified. Add `--published` to reuse the results on the `coverage` branch and to list what changed since. `cargo run -- --help` lists every command.

`check --registry FILE` also compares the scan with the output of `import-scanner --registry`, which lists what a built Xenon really registers. The Windows and Linux workflows do this on every run, so the scan cannot quietly drift away from the program.

## Adding or changing an operation

A new instruction, command or export is counted without any extra step. Export registrations that declare a limitation are shown as partial or stub, with the reason given in the source.

To record a reviewed state, edit `tools/coverage/coverage.json`:

1. Add an entry with the operation's `id`, as shown in `inventory.json`.
2. Set `state` to `verified`, `implemented_unverified`, `partial`, `stub` or `unimplemented`. The last three need a `note` that says why.
3. Name the `implementation` file. If the operation's name is not in that file, add an `implementation_token` that is.
4. A `verified` entry also needs `test`, `test_token` (normally the test function) and `test_target` (the name CTest knows it by). If one test really proves two operations, set `"shared_test": true` on both.
5. Run `cargo run -- check`.

See also [how the numbers are updated](AUTOMATION.md) and [the CI badges](CI_BADGES.md).

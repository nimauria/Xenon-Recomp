# Coverage verification policy

This decides which state an operation gets. The tool in `tools/coverage` applies every rule that a program can check. A person decides the rest by editing `tools/coverage/coverage.json`.

## Without a review

The state comes from the source and the tests:

- **Missing**: an export is not registered, or no code names the instruction or command.
- **Stub** or **partial**: the registration says so, or the code only handles some cases.
- **Tested**: the source implements it, and a test that names it passes in CI.
- **Implemented**: the source implements it, and no passing test is known to name it.

A test names an operation by using its identifier, or with a comment such as `// coverage-evidence: kernel:time:KeQuerySystemTime`. That a test names something does not prove what the test checks, which is why "tested" is not "verified".

## Verified

An operation is shown as verified only when all of these hold:

1. **A person reviewed it** and set `verified` in `coverage.json`. The tool never edits that file.
2. **An implementation exists.** The entry names a file under `src/` or `include/`, and the operation's name or the given token is in it.
3. **A test proves the behaviour.** The entry names a test source, a token in it, and the CTest name that runs it. A test that only checks decoding or registration does not count. If the token is a function, the test has to call it.
4. **The test passes.** It passed on Windows or Linux in the latest results, and did not fail, time out or get skipped on either.

When only the fourth stops holding, the operation is shown as implemented, with the reason in the report. It becomes verified again when the test passes.

## Reviews and the source

A review always decides the state. If the source says something else, for example when a registration declares a limitation but the entry says `verified`, the report lists it as a conflict until a person settles it.

An entry that names a missing file, token or test is an error, and CI fails until it is corrected.

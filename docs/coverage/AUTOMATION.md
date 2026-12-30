# How the coverage numbers are updated

`.github/workflows/coverage-refresh.yml` measures `development-restructure` and puts the result on the `coverage` branch. Nothing generated is stored next to the source, so nothing there can go out of date, and there is no pull request to merge.

## When it runs

| Event | What happens |
| --- | --- |
| Push to `development-restructure` that changes the source, the tests or the tool | Measured twice: straight away with the newest test results there are, and again when that commit's Windows and Linux runs have finished (150 minutes at most) |
| Monday 05:23 UTC, or started by hand | Measured once with the newest test results |

A new push replaces a run that is still waiting. GitHub only runs the weekly schedule once the two workflow files are on the default branch, `main`.

## What it does

Each measurement is `coverage-publish.yml`, which has two jobs.

`measure` can only read. It takes the test results from the `ctest-results-windows` and `ctest-results-linux` artifacts, or from the job logs when an artifact is gone. It then scans the source and writes the four files, and lists what changed in the job summary.

`publish` can write, and only commits those four files to the `coverage` branch:

- It never forces a push, so existing commits stay.
- It does nothing when the files are the same as before.
- It does nothing when the branch already shows a newer revision, so a slow run cannot put old numbers back.

If an entry in `coverage.json` is wrong, `measure` fails and the last good numbers stay.

## Test results

- A result always names the commit it came from. When that is not the measured commit, the report says so.
- When a platform has no readable results, the last published ones are kept and the report says so.
- A missing result never counts as a pass.

## The interactive page

GitHub shows `index.html` as text. To open it in a browser, download it from the branch, or turn on GitHub Pages for the `coverage` branch in the repository settings.

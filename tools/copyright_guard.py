#!/usr/bin/env python3
"""Conservative screening of tracked paths; not a copyright determination."""
import argparse
import os
from pathlib import Path, PurePosixPath
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
EXTENSIONS = {".xex", ".xexp", ".iso", ".xiso", ".stfs", ".xcontent", ".pirs", ".live"}
PRIVATE_DIRS = {".local", "local-content", "game-data", "generated", "title-updates", "dlc"}
MAGIC = {b"XEX1", b"XEX2", b"CON ", b"LIVE", b"PIRS"}


def git(*args):
    return subprocess.check_output(["git", "-C", str(ROOT), *args])


def reason(path, header=b""):
    parts = PurePosixPath(path.casefold()).parts
    if any(part in PRIVATE_DIRS for part in parts[:-1]):
        return "local/generated/game-content directory"
    if PurePosixPath(path.casefold()).suffix in EXTENSIONS:
        return "likely retail content extension"
    if header in MAGIC:
        return "Xbox executable or content-container signature"
    return None


def self_test():
    assert reason("game.XEX")
    assert reason("development/game/generated/game.cpp")
    assert reason(".local/artwork/cover.png")
    assert reason("renamed.dat", b"XEX2")
    assert not reason("src/xex_loader.cpp", b"#inc")
    assert not reason("games/example/bin/windows-x64/module.dll", b"MZ\x00\x00")
    assert not reason("third_party/lib/example.lib")
    print("Copyright guard self-tests passed.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--base", help="Compare tracked changes to this commit.")
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    if args.self_test:
        self_test()
        return 0
    if args.base:
        base = git("rev-parse", "--verify", "--end-of-options", args.base + "^{commit}").decode().strip()
        raw = git("diff", "--name-only", "--diff-filter=ACMRT", "-z", base, "HEAD", "--")
    else:
        raw = git("ls-files", "-z")
    failures = []
    for item in sorted(set(raw.split(b"\0")) - {b""}):
        path = os.fsdecode(item)
        candidate = ROOT / path
        why = reason(path)
        if why is None and candidate.is_file() and not candidate.is_symlink():
            with candidate.open("rb") as f:
                why = reason(path, f.read(4))
        if why:
            failures.append((path, why))
    for path, why in failures:
        print(f"REVIEW {path!r}: {why}", file=sys.stderr)
    print(f"Copyright guard: {len(failures)} flagged path(s).")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())

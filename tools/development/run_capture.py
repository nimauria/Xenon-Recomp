#!/usr/bin/env python3
"""Run the game for a fixed time, unattended, and report what the logs say.

    py tools/development/run_capture.py --name clean1 --profile clean --seconds 240 \
        --input-script scripts/mission.txt
    py tools/development/run_capture.py --name diag1 --profile diag --seconds 240 \
        --input-script scripts/mission.txt --frames-every 120
    py tools/development/run_capture.py --compare <run A> <run B>

One run is: a launch configuration made from a template, the module the last
`xenon-prepare` built for this Xenon, the profile's environment, the runtime
host started with a scripted controller (xenon/input/scripted_driver.hpp), a
graceful stop after the time is up, and `report.json` / `report.txt` beside the
logs. Nothing is changed in the game or the runtime.

Profiles
  clean   no recording beyond the always-on logs (perf_frame.log, hitches,
          slow events, bottlenecks): the timing the player gets.
  diag    clean plus the host sampler, wait profile, frame timeline and the
          module's frame-cadence probe with the front-end hold off
          (GRACEMERIA_FRAME_HOLD=0 GRACEMERIA_FRAME_PROBE=1).
  scene   short, with a screenshot every --frames-every frames (default 30):
          for working out where an input script has got to.

Local settings (paths of this machine) are read from the file named by
$XENON_RUN_CONFIG, else ~/.xenon/run_capture.json, and may be overridden on the
command line:
    {
      "template": "<launch.json to start from>",
      "run_root": "<folder that gets one sub-folder per run>",
      "xenon": "<Xenon checkout>",
      "vcvars": "<vcvars64.bat>",
      "cmake_bin": "<folder with cmake and ctest>",
      "prepare_cache": "<xenon-prepare cache root>",
      "observations": "<adaptive observations file, optional>"
    }

The run refuses to start while a build, a preparation or another game run is
going: two heavy jobs at once have shut this PC down before.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import statistics
import subprocess
import sys
import time
from datetime import datetime
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]

HEAVY_PROCESSES = ("cl.exe", "link.exe", "ninja.exe", "xenon-prepare.exe", "xenon_runtime_host.exe",
                   "msbuild.exe", "cmake.exe", "ctest.exe")

PROFILES = {
    "clean": {},
    "diag": {
        "XENON_HOST_PROFILE": "1",
        "XENON_WAIT_PROFILE": "1",
        "XENON_FRAME_TIMELINE": "1",
        "XENON_GUEST_PROFILE": "1",
        "GRACEMERIA_FRAME_HOLD": "0",
        "GRACEMERIA_FRAME_PROBE": "1",
        "XENON_FRAME_ANOMALY": "1",
    },
    "scene": {
        "XENON_FRAME_TIMELINE": "1",
        # Black, white, green and jumping frames: anomalies.log, and the frames
        # after one go to a replayable GPU capture (gpu_replay).
        "XENON_FRAME_ANOMALY": "1",
        "XENON_ANOMALY_CAPTURE": "1",
    },
}


def load_settings(args: argparse.Namespace) -> dict:
    path = Path(os.environ.get("XENON_RUN_CONFIG") or Path.home() / ".xenon" / "run_capture.json")
    settings: dict = {}
    if path.is_file():
        settings = json.loads(path.read_text(encoding="utf-8"))
    for key in ("template", "run_root", "xenon", "vcvars", "cmake_bin", "prepare_cache", "observations"):
        value = getattr(args, key, None)
        if value:
            settings[key] = value
    settings.setdefault("xenon", str(REPO))
    return settings


def running_heavy_jobs() -> list[str]:
    if os.name != "nt":
        return []
    out = subprocess.run(["tasklist", "/FO", "CSV", "/NH"], capture_output=True, text=True).stdout
    names = {line.split('","')[0].strip('"').lower() for line in out.splitlines() if line}
    return sorted(n for n in HEAVY_PROCESSES if n in names)


def query_module(settings: dict, config: dict, run: Path) -> str:
    """The module xenon-prepare built for this Xenon, Gracemeria and disc."""
    xenon = Path(settings["xenon"])
    prepare = xenon / "build" / "windows-x64-release" / "xenon-prepare.exe"
    module = str(Path(config["modulePath"]) / "xenon-analysis").replace("/", "\\")
    content = config["contentPath"].replace("/", "\\")
    lines = ["@echo off", f'call "{str(settings["vcvars"]).replace("/", chr(92))}" >nul',
             f'set PATH={str(settings["cmake_bin"]).replace("/", chr(92))};%PATH%']
    # The cache key hashes the path text, so spell paths as the preparation did
    # (Windows backslashes) or the entry is not found.
    win = lambda path: str(path).replace("/", "\\")
    command = (f'"{prepare}" --content "{content}" --cache-root "{win(settings["prepare_cache"])}" '
               f'--module "{module}" --module-id {config["moduleId"]}')
    if settings.get("observations"):
        command += f' --observations "{win(settings["observations"])}"'
    lines.append(command + " --query")
    bat = run / "query_module.cmd"
    bat.write_text("\r\n".join(lines) + "\r\n", encoding="utf-8")
    result = subprocess.run(f'cmd /c ""{bat}" 2>nul"', capture_output=True, text=True, shell=True)
    last = [line for line in result.stdout.splitlines() if line.strip()][-1:]
    try:
        answer = json.loads(last[0])
    except (IndexError, json.JSONDecodeError):
        raise SystemExit(f"module query gave no answer:\n{result.stdout[-400:]}")
    if not answer.get("ok") or answer.get("needsPreparation") or not answer.get("nativeExtensionPath"):
        raise SystemExit(f"the game is not prepared for this Xenon and module "
                         f"(status {answer.get('status')}); prepare it first")
    return answer["nativeExtensionPath"].replace("\\", "/")


def share_shader_cache(settings: dict, run: Path) -> None:
    """One shader cache for every run: the session's shader_cache is a junction
    to it, so a run does not compile every shader again in the middle of play
    (a cold cache is most of the shader-compile and pipeline hitches a fresh
    run shows). Entries are keyed by output format, so both renderers share it."""
    shared = Path(settings["run_root"]).parent / "shader-cache"
    shared.mkdir(parents=True, exist_ok=True)
    link = run / "session" / "shader_cache"
    if link.exists():
        return
    if os.name == "nt":
        subprocess.run(["cmd", "/c", "mklink", "/J", str(link), str(shared)], capture_output=True)
    else:
        link.symlink_to(shared, target_is_directory=True)


def make_launch_config(settings: dict, args: argparse.Namespace, run: Path) -> Path:
    config = json.loads(Path(settings["template"]).read_text(encoding="utf-8"))
    stamp = run.name
    config["sessionId"] = f"capture-{stamp}"
    config["sessionDir"] = str(run / "session").replace("\\", "/")
    config["screenshotsPath"] = str(run / "screenshots").replace("\\", "/")
    config["renderer"] = args.renderer
    if args.mute:
        config["audioMasterVolume"] = 0.0
    if args.title_update is not None:
        config["titleUpdatePath"] = args.title_update
    for folder in ("session", "screenshots", "frames"):
        (run / folder).mkdir(parents=True, exist_ok=True)
    share_shader_cache(settings, run)
    if settings.get("observations"):
        config["adaptiveObservationPath"] = settings["observations"].replace("\\", "/")
    if not args.dry_run:
        config["nativeExtensionPath"] = query_module(settings, config, run)
    launch = run / "launch.json"
    launch.write_text(json.dumps(config, indent=2), encoding="utf-8")
    return launch


def make_environment(args: argparse.Namespace, run: Path) -> dict:
    env = dict(os.environ)
    for key in [k for k in env if k.startswith(("XENON_", "GRACEMERIA_"))]:
        del env[key]  # a stray setting from this shell must not colour the run
    env.update(PROFILES[args.profile])
    env["XENON_CRASH_DUMP"] = "mini"
    if args.input_script:
        script = Path(args.input_script).resolve()
        if not script.is_file():
            raise SystemExit(f"input script not found: {script}")
        (run / "input_script.txt").write_bytes(script.read_bytes())
        env["XENON_INPUT_SCRIPT"] = str(script)
    every = args.frames_every if args.frames_every is not None else (30 if args.profile == "scene" else 0)
    if every:
        env["XENON_FRAME_DUMP"] = str(run / "frames")
        env["XENON_FRAME_DUMP_EVERY"] = str(every)
    for pair in args.env or []:
        key, _, value = pair.partition("=")
        env[key] = value
    return env


def stop_gracefully(process: subprocess.Popen, grace: float) -> str:
    """Close the window as the user would, so every log is closed properly."""
    if process.poll() is not None:
        return "exited by itself"
    if os.name == "nt":
        subprocess.run(["taskkill", "/PID", str(process.pid)], capture_output=True)
    else:
        process.terminate()
    try:
        process.wait(timeout=grace)
        return "closed on request"
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()
        return f"did not close in {grace:.0f} s; killed"


# perf_frame.log: one line a second. Each metric is a pattern with the group
# that holds its value.
PERF_PATTERNS = {
    "fps": r"frames ([\d.]+)/s",
    "frame_p50_ms": r"ms p50 ([\d.]+)",
    "frame_p99_ms": r"p99 ([\d.]+)",
    "ring_ms": r"ring ([\d.]+) ms",
    "ir_ms": r"\bir ([\d.]+) ms",
    "present_ms": r"present ([\d.]+) ms",
    "backend_wait_ms": r"backend [\d.]+ ms wait ([\d.]+) ms",
    "holds_barrier": r"holds barrier (\d+)",
    "holds_sync": r"holds barrier \d+ sync (\d+)",
    "waits_met": r"waits already met (\d+)",
    "waits_met_ms": r"waits already met \d+ \(([\d.]+) ms\)",
    "sync_held_ms": r"sync held ([\d.]+) ms",
    "gpu_idle_ms": r"gpu busy [\d.]+ ms idle ([\d.]+) ms",
    "gpu_busy_ms": r"gpu busy ([\d.]+) ms",
}


def summarise_perf(run: Path, skip_seconds: int) -> dict:
    logs = sorted(run.rglob("perf_frame.log"), key=lambda p: p.stat().st_mtime)
    if not logs:
        return {}
    lines = [l for l in logs[-1].read_text(errors="replace").splitlines() if l.startswith("frames ")]
    lines = [l for l in lines[skip_seconds:] if re.search(r"frames [1-9]", l)]  # seconds with frames
    out: dict = {"seconds": len(lines)}
    for name, pattern in PERF_PATTERNS.items():
        values = [float(m.group(1)) for l in lines if (m := re.search(pattern, l))]
        if values:
            out[name] = {"mean": round(statistics.fmean(values), 2), "p50": round(statistics.median(values), 2),
                         "max": round(max(values), 2)}
    return out


def summarise_anomalies(run: Path) -> dict:
    """What the frame-anomaly detector (XENON_FRAME_ANOMALY) saw, if it ran."""
    logs = sorted(run.rglob("anomalies.log"), key=lambda p: p.stat().st_mtime)
    captures = sorted(p.name for p in run.rglob("gpu_capture_anomaly_*.xgc"))
    if not logs:
        return {"log": False, "captures": captures}
    lines = [l.strip() for l in logs[-1].read_text(errors="replace").splitlines() if l.strip()]
    return {"log": True, "count": len(lines), "first": lines[:5], "captures": captures}


def run_summary(run: Path) -> dict:
    result = subprocess.run([sys.executable, "-I", str(REPO / "tools" / "run_summary.py"), str(run), "--json"],
                            capture_output=True, text=True)
    try:
        return json.loads(result.stdout)
    except json.JSONDecodeError:
        return {"error": (result.stdout + result.stderr)[-300:]}


def write_report(run: Path, args: argparse.Namespace, outcome: str, started: float) -> dict:
    report = {"run": run.name, "profile": args.profile, "renderer": args.renderer,
              "input_script": bool(args.input_script), "wall_seconds": round(time.time() - started, 1),
              "outcome": outcome, "perf": summarise_perf(run, args.skip_seconds),
              "anomalies": summarise_anomalies(run),
              "summary": run_summary(run)}
    (run / "report.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    (run / "report.txt").write_text(render(report), encoding="utf-8")
    return report


def render(report: dict) -> str:
    perf = report.get("perf", {})
    lines = [f"{report['run']}: {report['profile']} profile, {report['renderer']}, {report['outcome']}, "
             f"{report['wall_seconds']} s"]
    lines.append(f"  seconds with frames after the warm-up: {perf.get('seconds', 0)}")
    for name, label in (("fps", "frames/s"), ("frame_p99_ms", "frame p99 ms"), ("ring_ms", "ring decode ms/s"),
                        ("ir_ms", "IR ms/s"), ("present_ms", "present ms/s"),
                        ("backend_wait_ms", "backend wait ms/s"), ("holds_barrier", "barrier holds/s"),
                        ("waits_met", "waits already met/s"), ("waits_met_ms", "  time held by them ms/s"),
                        ("sync_held_ms", "sync points held ms/s"), ("gpu_idle_ms", "gpu idle ms/s"),
                        ("gpu_busy_ms", "gpu busy ms/s")):
        if name in perf:
            m = perf[name]
            lines.append(f"  {label:28} mean {m['mean']:9.2f}   median {m['p50']:9.2f}   max {m['max']:9.2f}")
    anomalies = report.get("anomalies", {})
    if anomalies.get("log"):
        lines.append(f"  frame anomalies logged: {anomalies['count']}")
        lines += [f"    {l[:150]}" for l in anomalies.get("first", [])]
        if anomalies.get("captures"):
            lines.append(f"    GPU captures: {', '.join(anomalies['captures'])}")
    else:
        lines.append("  frame anomaly detector was not running (profile clean)")
    return "\n".join(lines) + "\n"


def compare(a: Path, b: Path) -> int:
    ra, rb = (json.loads((p / "report.json").read_text()) for p in (a, b))
    print(f"{'metric':30}{a.name[:24]:>26}{b.name[:24]:>26}")
    names = sorted(set(ra["perf"]) | set(rb["perf"]))
    for name in names:
        if name == "seconds":
            continue
        va, vb = ra["perf"].get(name, {}).get("mean"), rb["perf"].get(name, {}).get("mean")
        print(f"{name:30}{'n/a' if va is None else va:>26}{'n/a' if vb is None else vb:>26}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", default="run")
    parser.add_argument("--profile", choices=sorted(PROFILES), default="clean")
    parser.add_argument("--seconds", type=int, default=240, help="wall time from launch until the window is closed")
    parser.add_argument("--renderer", choices=("D3D12", "Vulkan"), default="D3D12")
    parser.add_argument("--input-script", help="timed controller script (see scripted_driver.hpp)")
    parser.add_argument("--frames-every", type=int, help="a screenshot every N presented frames (0 = none)")
    parser.add_argument("--skip-seconds", type=int, default=30, help="warm-up seconds left out of the report")
    parser.add_argument("--mute", action="store_true", help="master volume 0")
    parser.add_argument("--title-update", help="titleUpdatePath for the launch (default: the template's)")
    parser.add_argument("--env", action="append", metavar="KEY=VALUE", help="extra environment for the run")
    parser.add_argument("--close-grace", type=float, default=60.0)
    parser.add_argument("--dry-run", action="store_true", help="write the configuration and report what would run")
    parser.add_argument("--compare", nargs=2, metavar=("RUN_A", "RUN_B"))
    for key in ("template", "run_root", "xenon", "vcvars", "cmake_bin", "prepare_cache", "observations"):
        parser.add_argument("--" + key.replace("_", "-"), dest=key)
    args = parser.parse_args()

    if args.compare:
        return compare(Path(args.compare[0]), Path(args.compare[1]))
    settings = load_settings(args)
    missing = [k for k in ("template", "run_root", "vcvars", "cmake_bin", "prepare_cache") if not settings.get(k)]
    if missing and not (args.dry_run and missing == ["vcvars", "cmake_bin", "prepare_cache"]):
        raise SystemExit(f"missing settings: {', '.join(missing)} (see the file header)")

    busy = running_heavy_jobs()
    if busy and not args.dry_run:
        raise SystemExit(f"not starting: {', '.join(busy)} running; wait for it to finish")

    run = Path(settings["run_root"]) / f"run-{datetime.now():%Y%m%d-%H%M%S}-{args.renderer}-{args.name}"
    run.mkdir(parents=True)
    launch = make_launch_config(settings, args, run)
    env = make_environment(args, run)
    host = Path(settings["xenon"]) / "build" / "windows-x64-release" / "runtime_host" / "xenon_runtime_host.exe"
    print(f"run folder: {run}")
    if args.dry_run:
        print(f"would start: {host} --launch-config {launch}\n"
              f"for {args.seconds} s with {sorted(k for k in env if k.startswith(('XENON_', 'GRACEMERIA_')))}")
        return 0
    if not host.is_file():
        raise SystemExit(f"runtime host not built: {host}")

    started = time.time()
    with open(run / "host_stdout.txt", "wb") as out, open(run / "host_stderr.txt", "wb") as err:
        process = subprocess.Popen([str(host), "--launch-config", str(launch)], cwd=run, env=env,
                                   stdout=out, stderr=err)
        try:
            while process.poll() is None and time.time() - started < args.seconds:
                time.sleep(1.0)
        except KeyboardInterrupt:
            pass
        outcome = stop_gracefully(process, args.close_grace)
    report = write_report(run, args, outcome, started)
    print(render(report))
    return 0 if outcome != "exited by itself" or process.returncode == 0 else 1


if __name__ == "__main__":
    sys.exit(main())

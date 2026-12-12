#!/usr/bin/env python3
"""Run a short ADB game/host smoke test with battery temperature guards.

Usage:
  python scripts/adb_test_runner.py --package PACKAGE [--activity ACTIVITY]
  python scripts/adb_test_runner.py --package PACKAGE --intent ACTION

Always force-stops the package in a finally block. Writes logs/latest_run.log.
"""

from __future__ import annotations

import argparse
import datetime as dt
import os
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_LOG = REPO_ROOT / "logs" / "latest_run.log"
MAX_TEMP_TENTHS = 420  # dumpsys battery temperature is tenths of °C
TIMEOUT_S = 25
COOLDOWN_S = 90
MAX_COOLDOWN_WAITS = 2


def find_adb() -> str:
    env = os.environ.get("ADB")
    if env and Path(env).exists():
        return env
    which = shutil.which("adb")
    if which:
        return which
    candidates = [
        Path(os.environ.get("LOCALAPPDATA", "")) / "Android" / "Sdk" / "platform-tools" / "adb.exe",
        Path(os.environ.get("ANDROID_HOME", "")) / "platform-tools" / "adb.exe",
        Path(os.environ.get("ANDROID_SDK_ROOT", "")) / "platform-tools" / "adb.exe",
    ]
    for c in candidates:
        if c.is_file():
            return str(c)
    raise SystemExit("adb not found: install platform-tools or put adb on PATH")


def run(adb: str, args: list[str], check: bool = False, timeout: float | None = 60) -> subprocess.CompletedProcess[str]:
    cmd = [adb, *args]
    return subprocess.run(cmd, text=True, capture_output=True, check=check, timeout=timeout)


def require_device(adb: str) -> str:
    out = run(adb, ["devices"]).stdout
    lines = [ln.strip() for ln in out.splitlines()[1:] if ln.strip()]
    ready = [ln.split("\t", 1)[0] for ln in lines if "\tdevice" in ln]
    if not ready:
        raise SystemExit(f"no authorized adb device\n{out}")
    return ready[0]


def battery_temperature(adb: str) -> int | None:
    out = run(adb, ["shell", "dumpsys", "battery"]).stdout
    m = re.search(r"^\s*temperature:\s*(\d+)\s*$", out, re.M)
    return int(m.group(1)) if m else None


def wait_for_cool_battery(adb: str, log: list[str]) -> None:
    waits = 0
    while True:
        temp = battery_temperature(adb)
        if temp is None:
            log.append("WARN: could not read dumpsys battery temperature; continuing")
            return
        log.append(f"battery temperature: {temp} ({temp / 10.0:.1f} C)")
        if temp <= MAX_TEMP_TENTHS:
            return
        if waits >= MAX_COOLDOWN_WAITS:
            raise SystemExit(
                f"battery temperature {temp} > {MAX_TEMP_TENTHS} after {MAX_COOLDOWN_WAITS} cooldowns; aborting"
            )
        waits += 1
        log.append(f"temperature too high; waiting {COOLDOWN_S}s (wait {waits}/{MAX_COOLDOWN_WAITS})")
        time.sleep(COOLDOWN_S)


def append_section(log: list[str], title: str, body: str) -> None:
    log.append("")
    log.append(f"===== {title} =====")
    log.append(body.rstrip() or "(empty)")


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--package", required=True, help="Android package name to launch/stop")
    p.add_argument("--activity", help="Fully-qualified activity (package/activity or .Activity)")
    p.add_argument("--intent", help="Optional am start intent action instead of activity")
    p.add_argument("--timeout", type=int, default=TIMEOUT_S, help="Launch dwell time in seconds (max 25)")
    p.add_argument("--log", type=Path, default=DEFAULT_LOG, help="Output log path")
    p.add_argument("--skip-clear-logcat", action="store_true")
    args = p.parse_args()

    timeout = min(max(args.timeout, 1), TIMEOUT_S)
    args.log.parent.mkdir(parents=True, exist_ok=True)
    lines: list[str] = [
        f"adb_test_runner started: {dt.datetime.now(dt.timezone.utc).isoformat()}",
        f"package={args.package}",
        f"timeout_s={timeout}",
    ]
    exit_code = 1
    adb = None
    serial = None
    try:
        adb = find_adb()
        lines.append(f"adb={adb}")
        serial = require_device(adb)
        lines.append(f"device={serial}")
        wait_for_cool_battery(adb, lines)
        if not args.skip_clear_logcat:
            run(adb, ["logcat", "-c"])
            lines.append("logcat cleared")

        if args.intent:
            start = run(adb, ["shell", "am", "start", "-a", args.intent, args.package])
        elif args.activity:
            component = args.activity if "/" in args.activity else f"{args.package}/{args.activity}"
            start = run(adb, ["shell", "am", "start", "-n", component])
        else:
            start = run(adb, ["shell", "monkey", "-p", args.package, "-c", "android.intent.category.LAUNCHER", "1"])
        append_section(lines, "am start / monkey", (start.stdout or "") + (start.stderr or ""))
        if start.returncode != 0:
            lines.append(f"launch failed with code {start.returncode}")
            exit_code = start.returncode
        else:
            lines.append(f"dwelling {timeout}s")
            time.sleep(timeout)
            exit_code = 0

        logcat = run(adb, ["logcat", "-d", "-v", "threadtime"])
        append_section(lines, "logcat -d", (logcat.stdout or "") + (logcat.stderr or ""))

        tombs = run(adb, ["shell", "ls", "-la", "/data/tombstones"], timeout=20)
        append_section(lines, "tombstones listing", (tombs.stdout or "") + (tombs.stderr or ""))
        if tombs.returncode == 0 and tombs.stdout.strip():
            for name in re.findall(r"tombstone_\d+", tombs.stdout):
                body = run(adb, ["shell", "tail", "-n", "200", f"/data/tombstones/{name}"], timeout=20)
                append_section(lines, f"tombstone {name} (tail)", (body.stdout or "") + (body.stderr or ""))
    except subprocess.TimeoutExpired as e:
        lines.append(f"ERROR: command timed out: {e}")
        exit_code = 124
    except SystemExit as e:
        msg = str(e) if e.code is None or isinstance(e.code, int) and e.args else (e.args[0] if e.args else str(e))
        if isinstance(e.code, str):
            msg = e.code
        lines.append(f"ABORT: {msg}")
        exit_code = e.code if isinstance(e.code, int) else 1
    except Exception as e:  # noqa: BLE001 - surface unexpected runner failures in the log
        lines.append(f"ERROR: {type(e).__name__}: {e}")
        exit_code = 1
    finally:
        if adb is not None and serial is not None:
            stop = run(adb, ["shell", "am", "force-stop", args.package], timeout=30)
            append_section(lines, "am force-stop", (stop.stdout or "") + (stop.stderr or ""))
        lines.append(f"adb_test_runner finished exit={exit_code}")
        args.log.write_text("\n".join(lines) + "\n", encoding="utf-8")
        print(f"wrote {args.log}")

    return exit_code if isinstance(exit_code, int) else 1


if __name__ == "__main__":
    sys.exit(main())

#!/usr/bin/env python3
"""One-shot USB deploy for DDDA Mali-G720 (`dev.nxnative.peanutmali.ddda`).

Checks ADB + install permission + battery temp (< 42.0 °C), installs the newest
debug APK, pushes env/packs/firmware into the app files dir, optionally pushes the
game dump to /sdcard/SW2/, runs adb_test_runner.py, and pulls logs to logs/device_logs/.

Usage (at home):
  python scripts/deploy_ddda_adb.py
  python scripts/deploy_ddda_adb.py --push-dump
  python scripts/deploy_ddda_adb.py --apk C:\\ddda-assets\\transfer_auto\\nxnative-android-ddda-auto.apk

Does not commit dumps, packs, shaders, keys, or firmware into Git.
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

REPO = Path(__file__).resolve().parents[1]
ASSETS = Path(r"C:\ddda-assets")
PKG = "dev.nxnative.peanutmali.ddda"
TITLE = "010032C00AC58000"
REMOTE_FILES = f"/sdcard/Android/data/{PKG}/files"
REMOTE_SAVES = f"{REMOTE_FILES}/saves/{TITLE}"
SAVE_BACKUP_ROOT = ASSETS / "save_backups" / "latest" / TITLE
REMOTE_DUMP = "/sdcard/SW2/DragonsDogmaDarkArisen"
MAX_TEMP_TENTHS = 420          # abort if still this hot after cooldowns
PAUSE_TEMP_TENTHS = 415        # pause at 41.5 °C (autonomous-ddda-loop)
COOLDOWN_S = 90
MAX_COOLDOWN_WAITS = 2
MAX_RUN_S = 35                 # default dwell + screenshots (12 s / ~28 s)
MAX_ENTER_RUN_S = 90           # --enter-game: title → menu → New Game / 3D load


def die(msg: str, code: int = 1) -> None:
    print(f"[RED] {msg}", file=sys.stderr)
    raise SystemExit(code)


def find_adb() -> str:
    env = os.environ.get("ADB")
    if env and Path(env).exists():
        return env
    which = shutil.which("adb")
    if which:
        return which
    for c in (
        Path(os.environ.get("LOCALAPPDATA", "")) / "Android" / "Sdk" / "platform-tools" / "adb.exe",
        Path(os.environ.get("ANDROID_HOME", "")) / "platform-tools" / "adb.exe",
        Path(os.environ.get("ANDROID_SDK_ROOT", "")) / "platform-tools" / "adb.exe",
    ):
        if c.is_file():
            return str(c)
    die("adb not found")


def run(adb: str, args: list[str], timeout: float | None = 120) -> subprocess.CompletedProcess[str]:
    # adb logcat can emit non-cp1252 bytes on Windows consoles; never crash the deploy on decode
    return subprocess.run(
        [adb, *args],
        text=True,
        capture_output=True,
        timeout=timeout,
        encoding="utf-8",
        errors="replace",
    )


def require_device(adb: str) -> str:
    out = run(adb, ["devices"]).stdout
    ready = [ln.split("\t", 1)[0] for ln in out.splitlines()[1:] if "\tdevice" in ln]
    if not ready:
        die(f"no authorized adb device\n{out}")
    return ready[0]


def battery_temp(adb: str) -> int | None:
    out = run(adb, ["shell", "dumpsys", "battery"]).stdout
    m = re.search(r"^\s*temperature:\s*(\d+)\s*$", out, re.M)
    return int(m.group(1)) if m else None


def wait_cool(adb: str) -> None:
    waits = 0
    while True:
        t = battery_temp(adb)
        if t is None:
            print("WARN: battery temperature unread; continuing")
            return
        print(f"battery temperature: {t} ({t / 10.0:.1f} C)")
        if t < PAUSE_TEMP_TENTHS:
            return
        if t < MAX_TEMP_TENTHS and waits == 0:
            # 41.5–41.9: one mandatory cool-down, then accept if under 42.0
            waits += 1
            print(f"warm (>={PAUSE_TEMP_TENTHS / 10:.1f} C); waiting {COOLDOWN_S}s ({waits}/{MAX_COOLDOWN_WAITS})")
            time.sleep(COOLDOWN_S)
            continue
        if waits >= MAX_COOLDOWN_WAITS:
            die(f"battery temperature {t} >= {MAX_TEMP_TENTHS} after cooldowns")
        waits += 1
        print(f"too hot; waiting {COOLDOWN_S}s ({waits}/{MAX_COOLDOWN_WAITS})")
        time.sleep(COOLDOWN_S)


def check_install_permission(adb: str) -> None:
    # Best-effort: HyperOS may still refuse with INSTALL_FAILED_USER_RESTRICTED.
    out = run(adb, ["shell", "settings", "get", "global", "install_non_market_apps"]).stdout.strip()
    print(f"install_non_market_apps={out or '(unset)'}")
    # Probe pm path / installer; real gate is adb install result.
    who = run(adb, ["shell", "cmd", "package", "install-existing", "--help"]).stderr + run(
        adb, ["shell", "pm", "get-install-location"]
    ).stdout
    print(f"pm install-location probe ok={bool(who.strip())}")


def newest_apk(explicit: Path | None) -> Path:
    if explicit:
        if not explicit.is_file():
            die(f"APK missing: {explicit}")
        return explicit
    candidates = [
        ASSETS / "transfer_auto" / "nxnative-android-ddda-auto.apk",
        ASSETS / "transfer" / "nxnative-android-ddda.apk",
        REPO / "android" / "app" / "build" / "outputs" / "apk" / "debug" / "nxnative-debug.apk",
        REPO / "android" / "app" / "out" / "nxnative-android-ddda.apk",
    ]
    existing = [p for p in candidates if p.is_file()]
    if not existing:
        die("no APK found; pass --apk or build assembleDebug first")
    existing.sort(key=lambda p: p.stat().st_mtime, reverse=True)
    return existing[0]


def bootstrap_src() -> Path:
    """Real env/packs/fonts under apk-bootstrap (sync_real_bootstrap.py after pack_android + nximport fonts)."""
    p = ASSETS / "apk-bootstrap" / "assets" / "ddda_bootstrap"
    if not p.is_dir():
        die(f"missing bootstrap tree: {p} (run C:\\ddda-assets\\tools\\sync_real_bootstrap.py)")
    packs = p / "packs" / TITLE
    fonts = p / "firmware" / "fonts"
    if not (packs / "pack.tsv").is_file():
        die(f"bootstrap packs incomplete (no pack.tsv): {packs}")
    if not any(fonts.glob("*.ttf")):
        die(f"bootstrap fonts incomplete (no .ttf): {fonts}")
    if any(p.rglob(".bootstrap_placeholder")):
        die(f"bootstrap still has placeholders under {p}; re-run sync_real_bootstrap.py")
    return p


def dump_src() -> Path:
    # Prefer laid-out dump; else ExeFS/RomFS extract.
    for p in (
        ASSETS / "transfer_auto" / "dump_layout" / "DragonsDogmaDarkArisen",
        ASSETS / "extracted" / "ddda" / "dump" / "DragonsDogmaDarkArisen",
    ):
        if (p / "base" / "exefs" / "main").is_file():
            return p
    exefs = ASSETS / "extracted" / "ddda" / "ExeFS"
    romfs = ASSETS / "extracted" / "ddda" / "RomFS"
    if (exefs / "main").is_file() and romfs.is_dir():
        # Logical dump root for adb push of base pieces
        return ASSETS / "extracted" / "ddda"  # special-cased below
    die("no dump layout under C:\\ddda-assets\\extracted\\ddda")


def adb_push(adb: str, local: Path, remote: str) -> None:
    print(f"adb push {local} → {remote}")
    r = run(adb, ["push", str(local), remote], timeout=None)
    if r.returncode != 0:
        die(f"adb push failed:\n{r.stderr or r.stdout}")


def remote_exists(adb: str, path: str) -> bool:
    r = run(adb, ["shell", f"if [ -e '{path}' ]; then echo YES; else echo NO; fi"])
    return "YES" in r.stdout


def backup_saves(adb: str) -> None:
    """Pull phone saves to C:\\ddda-assets\\save_backups\\latest\\ before install/deploy. Never deletes phone saves."""
    if not remote_exists(adb, REMOTE_SAVES):
        print(f"save backup: no remote saves at {REMOTE_SAVES} (skip)")
        return
    SAVE_BACKUP_ROOT.mkdir(parents=True, exist_ok=True)
    # adb pull into an empty staging dir, then replace latest contents file-by-file (no phone deletes).
    staging = ASSETS / "save_backups" / "_pull_staging" / TITLE
    if staging.exists():
        shutil.rmtree(staging, ignore_errors=True)
    staging.mkdir(parents=True, exist_ok=True)
    print(f"save backup: adb pull {REMOTE_SAVES} → {staging}")
    r = run(adb, ["pull", REMOTE_SAVES + "/.", str(staging)], timeout=120)
    if r.returncode != 0:
        print(f"WARN: save backup pull failed:\n{r.stderr or r.stdout}")
        return
    for src in staging.rglob("*"):
        if not src.is_file():
            continue
        rel = src.relative_to(staging)
        dst = SAVE_BACKUP_ROOT / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst)
        print(f"save backup: {dst} ({dst.stat().st_size} bytes)")
    stamp = SAVE_BACKUP_ROOT / "BACKUP_STAMP.txt"
    stamp.write_text(
        f"pulled={dt.datetime.now().isoformat(timespec='seconds')}\nsource={REMOTE_SAVES}\n",
        encoding="utf-8",
    )
    print(f"save backup: OK → {SAVE_BACKUP_ROOT}")


def push_bootstrap(adb: str, src: Path) -> None:
    run(adb, ["shell", "mkdir", "-p", REMOTE_FILES])
    env = src / f"env-{TITLE}.txt"
    if env.is_file():
        # Seed only: the launcher drops a line whose setting the player chose (GameActivity.seedEnv).
        # env-<id>.txt stays the explicit per-run override (merge_remote_env) and is cleared here.
        adb_push(adb, env, f"{REMOTE_FILES}/env-seed-{TITLE}.txt")
        run(adb, ["shell", "rm", "-f", f"{REMOTE_FILES}/env-{TITLE}.txt"])
    packs = src / "packs" / TITLE
    if packs.is_dir():
        run(adb, ["shell", "mkdir", "-p", f"{REMOTE_FILES}/packs"])
        adb_push(adb, packs, f"{REMOTE_FILES}/packs/{TITLE}")
    fonts = src / "firmware" / "fonts"
    if fonts.is_dir():
        run(adb, ["shell", "mkdir", "-p", f"{REMOTE_FILES}/firmware"])
        adb_push(adb, fonts, f"{REMOTE_FILES}/firmware/fonts")
    ver = src / "ddda_bootstrap.version"
    if ver.is_file():
        adb_push(adb, ver, f"{REMOTE_FILES}/ddda_bootstrap.version")


# Ephemeral deploy overrides that must not stick in the on-device env after a test run
# (launcher Dock/Handheld + Upscaler own DM_OPMODE / SGSR; DM_KEYS is only for --enter-game). The 0.2.1 launcher also sends its own FSR / NDSR lines every start,
# so a deploy override of those is replaced by the launcher at the next start and needs no entry here.
EPHEMERAL_ENV_KEYS = frozenset({
    "DM_OPMODE", "DM_VK_PRESENT_SGSR", "DM_KEYS",
})


def merge_remote_env(adb: str, extras: list[str]) -> None:
    """Append/override KEY=VAL lines on the device env file (does not rewrite the PC bootstrap)."""
    if not extras:
        return
    remote = f"{REMOTE_FILES}/env-{TITLE}.txt"
    # Pull current, merge by key, push back via a temp file under the log-less transfer path
    cur = run(adb, ["shell", "cat", remote], timeout=30).stdout or ""
    kv: dict[str, str] = {}
    order: list[str] = []
    for ln in cur.splitlines():
        s = ln.strip()
        if not s or s.startswith("#") or "=" not in s:
            continue
        k, v = s.split("=", 1)
        if k not in kv:
            order.append(k)
        kv[k] = v
    for e in extras:
        if "=" not in e:
            die(f"bad --env line (need KEY=VAL): {e}")
        k, v = e.split("=", 1)
        if k not in kv:
            order.append(k)
        kv[k] = v
        print(f"env override: {k}={v}")
    body = "\n".join(f"{k}={kv[k]}" for k in order) + "\n"
    tmp = Path(os.environ.get("TEMP", ".")) / f"ddda-env-{TITLE}.txt"
    tmp.write_text(body, encoding="utf-8")
    adb_push(adb, tmp, remote)
    try:
        tmp.unlink()
    except OSError:
        pass


def restore_bootstrap_env(adb: str) -> None:
    """Re-push the PC bootstrap env so ephemeral test keys (DM_KEYS / OPMODE / SR) do not stick."""
    src = bootstrap_src() / f"env-{TITLE}.txt"
    if not src.is_file():
        print(f"restore env: missing {src}")
        return
    adb_push(adb, src, f"{REMOTE_FILES}/env-seed-{TITLE}.txt")
    run(adb, ["shell", "rm", "-f", f"{REMOTE_FILES}/env-{TITLE}.txt"])
    print(f"restored bootstrap seed from {src}; per-run env cleared")


def sleep_device(adb: str) -> None:
    run(adb, ["shell", "input", "keyevent", "KEYCODE_SLEEP"])
    print("KEYCODE_SLEEP sent")


# Title → menus: A after first present, then repeated A/Down for New Game confirmations (DDDA Capcom menus).
ENTER_GAME_KEYS = (
    "f1:A~0.2*8/90,"
    "6:A,8:A,10:A,12:A,14:A,16:Down,17:A,19:A,21:A,23:A,25:A,"
    "28:A,30:Down,31:A,33:A,35:A,38:A,42:A,48:A,55:A,65:A,75:A"
)


def push_dump(adb: str) -> None:
    src = dump_src()
    run(adb, ["shell", "mkdir", "-p", "/sdcard/SW2"])
    if (src / "base" / "exefs" / "main").is_file():
        adb_push(adb, src, REMOTE_DUMP)
        return
    # extracted/ddda with ExeFS + RomFS
    run(adb, ["shell", "mkdir", "-p", f"{REMOTE_DUMP}/base"])
    adb_push(adb, src / "ExeFS", f"{REMOTE_DUMP}/base/exefs")
    adb_push(adb, src / "RomFS", f"{REMOTE_DUMP}/base/romfs")


def make_log_dir(out_dir: Path) -> Path:
    out_dir.mkdir(parents=True, exist_ok=True)
    dest = out_dir / dt.datetime.now().strftime("%Y%m%d-%H%M%S")
    dest.mkdir(parents=True, exist_ok=True)
    return dest


def pull_logs(adb: str, dest: Path, out_dir: Path | None = None) -> None:
    remote_logs = f"{REMOTE_FILES}/logs"
    print(f"pulling {remote_logs} → {dest}")
    run(adb, ["pull", remote_logs, str(dest)])
    # Also try last-exit at files root or logs/
    for name in ("last-exit.txt", "logs/last-exit.txt"):
        run(adb, ["pull", f"{REMOTE_FILES}/{name}", str(dest / Path(name).name)])
    # Internal last-exit (GameActivity writes NX_EXIT_RECORD under getFilesDir(), not externalFilesDir)
    r = run(adb, ["shell", "run-as", PKG, "cat", "files/last-exit.txt"])
    if r.returncode == 0 and (r.stdout or "").strip():
        (dest / "last-exit-internal.txt").write_text(r.stdout, encoding="utf-8", errors="replace")
        print(f"last-exit (internal): {len(r.stdout)} chars")
    # Keep a "latest" pointer copy of newest .log if any
    root = out_dir or dest.parent
    logs = sorted(dest.rglob("*.log"), key=lambda p: p.stat().st_mtime, reverse=True)
    if logs:
        shutil.copy2(logs[0], root / "latest.log")
        print(f"latest log: {logs[0].name}")


def remote_pack(adb: str) -> str:
    return f"{REMOTE_FILES}/packs/{TITLE}"


def pidof_pkg(adb: str) -> str | None:
    r = run(adb, ["shell", "pidof", PKG])
    pid = (r.stdout or "").strip().split()
    return pid[0] if pid else None


def screencap(adb: str, dest: Path, name: str) -> None:
    r = subprocess.run(
        [adb, "exec-out", "screencap", "-p"],
        capture_output=True,
        timeout=30,
    )
    if r.returncode != 0 or not r.stdout:
        print(f"WARN: screencap {name} failed rc={r.returncode}")
        return
    path = dest / name
    path.write_bytes(r.stdout)
    print(f"screencap → {path} ({len(r.stdout)} bytes)")


def uiautomator_tap_dialogs(adb: str) -> bool:
    """Best-effort tap of residual readiness dialogs (Try anyway / Continue / OK)."""
    xml_path = "/sdcard/ui_ddda_auto.xml"
    r = run(adb, ["shell", "uiautomator", "dump", xml_path], timeout=20)
    if r.returncode != 0:
        return False
    pull = run(adb, ["shell", "cat", xml_path], timeout=10)
    xml = pull.stdout or ""
    if not xml.strip():
        return False
    labels = ("Try anyway", "Continue", "OK", "Start anyway", "Continuar", "Aceptar")
    for label in labels:
        # bounds="[x1,y1][x2,y2]" near text=
        for m in re.finditer(
            rf'text="{re.escape(label)}"[^>]*bounds="\[(\d+),(\d+)\]\[(\d+),(\d+)\]"',
            xml,
        ):
            x1, y1, x2, y2 = map(int, m.groups())
            x, y = (x1 + x2) // 2, (y1 + y2) // 2
            print(f"uiautomator tap '{label}' at {x},{y}")
            run(adb, ["shell", "input", "tap", str(x), str(y)])
            return True
        for m in re.finditer(
            rf'bounds="\[(\d+),(\d+)\]\[(\d+),(\d+)\]"[^>]*text="{re.escape(label)}"',
            xml,
        ):
            x1, y1, x2, y2 = map(int, m.groups())
            x, y = (x1 + x2) // 2, (y1 + y2) // 2
            print(f"uiautomator tap '{label}' at {x},{y}")
            run(adb, ["shell", "input", "tap", str(x), str(y)])
            return True
    return False


def wake_and_stayon(adb: str) -> None:
    run(adb, ["shell", "svc", "power", "stayon", "usb"])
    run(adb, ["shell", "input", "keyevent", "KEYCODE_WAKEUP"])
    run(adb, ["shell", "wm", "dismiss-keyguard"])
    print("power stayon usb + wakeup + dismiss-keyguard")


def stayon_off(adb: str) -> None:
    run(adb, ["shell", "svc", "power", "stayon", "false"])
    print("power stayon false")


def capture_logcat(adb: str, dest: Path) -> None:
    full = run(adb, ["logcat", "-d", "-v", "threadtime"], timeout=120)
    (dest / "logcat_full.txt").write_text(full.stdout or full.stderr or "", encoding="utf-8", errors="replace")
    filt = run(
        adb,
        [
            "logcat",
            "-d",
            "-v",
            "threadtime",
            "-s",
            "nxnative:*",
            "nxhost:*",
            "nxlaunch:*",
            "DddaBootstrap:*",
            "AndroidRuntime:E",
            "libc:F",
            "DEBUG:F",
            "vulkan:*",
            "mali:*",
            "ActivityManager:I",
        ],
        timeout=60,
    )
    filtered = filt.stdout or filt.stderr or ""
    (dest / "logcat_filtered.txt").write_text(filtered, encoding="utf-8", errors="replace")
    keys = (
        "[RED]",
        "FATAL",
        "AndroidRuntime",
        "GameActivity",
        "readiness",
        "Vulkan",
        "mali",
        "dmsh",
        "Native crash",
        "ANR",
        "ddda",
        "SetHeapSize",
        "auto try",
    )
    lines = [ln for ln in (full.stdout or "").splitlines() if any(k.lower() in ln.lower() for k in keys)]
    (dest / "logcat_key.txt").write_text("\n".join(lines[-400:]) + ("\n" if lines else ""), encoding="utf-8")
    print(f"logcat → {dest / 'logcat_filtered.txt'} ({len(filtered)} chars), key lines={len(lines)}")


def tap_face_button_a(adb: str) -> None:
    """Best-effort tap near on-screen A (right cluster) in common landscape screencap space."""
    # Portrait panel ~1220x2712; game drawn landscape. Try a few A-cluster candidates.
    for x, y in ((980, 1500), (1050, 1600), (900, 1400), (1100, 1750)):
        run(adb, ["shell", "input", "tap", str(x), str(y)])


def launch_ddda(adb: str, timeout_s: int, dest: Path, *, enter_game: bool = False) -> None:
    """Start dump+prebuilt pack via MainActivity extras (test APK always accepts AdbControl)."""
    cap = MAX_ENTER_RUN_S if enter_game else MAX_RUN_S
    timeout_s = min(max(timeout_s, 1), cap)
    pack = remote_pack(adb)
    if not remote_exists(adb, f"{pack}/pack.tsv"):
        die(f"pack missing on device after bootstrap: {pack}/pack.tsv")
    if not remote_exists(adb, f"{REMOTE_DUMP}/base/exefs/main"):
        die(f"dump missing on device: {REMOTE_DUMP}/base/exefs/main")

    run(adb, ["shell", "appops", "set", PKG, "MANAGE_EXTERNAL_STORAGE", "allow"])
    run(adb, ["shell", "pm", "grant", PKG, "android.permission.READ_EXTERNAL_STORAGE"])
    run(adb, ["shell", "pm", "grant", PKG, "android.permission.WRITE_EXTERNAL_STORAGE"])

    run(adb, ["logcat", "-c"])
    component = f"{PKG}/dev.nxnative.android.MainActivity"
    start_args = [
        "shell",
        "am",
        "start",
        "-n",
        component,
        "--es",
        "game",
        REMOTE_DUMP,
        "--es",
        "pack",
        pack,
        "--ez",
        "run",
        "true",
        "--ez",
        "no_pause",
        "true",
        "--ez",
        "ddda_auto_try_anyway",
        "true",
        "--ez",
        "show_when_locked",
        "true",
    ]
    print("launch:", " ".join(["adb", *start_args]))
    r = run(adb, start_args)
    print((r.stdout or "") + (r.stderr or ""))
    if r.returncode != 0:
        die("am start failed")

    print(f"dwelling {timeout_s}s (screenshots + uiautomator fallback; enter_game={enter_game})")
    t0 = time.time()
    shots_done: set[int] = set()
    shot_at = [12, 28] + ([18, 40, 55, 75] if enter_game else [])
    next_tap = 8.0
    while True:
        elapsed = time.time() - t0
        if elapsed >= 3.0 and elapsed < 10.0:
            uiautomator_tap_dialogs(adb)
        if enter_game and elapsed >= next_tap and elapsed < timeout_s - 2:
            tap_face_button_a(adb)
            next_tap = elapsed + 4.0
        for mark in shot_at:
            if mark not in shots_done and elapsed >= float(mark) and mark < timeout_s:
                if pidof_pkg(adb):
                    screencap(adb, dest, f"screen_{mark}s.png")
                else:
                    print(f"WARN: process dead before {mark}s screencap")
                shots_done.add(mark)
        if elapsed >= timeout_s:
            break
        time.sleep(0.4)

    if 12 not in shots_done and pidof_pkg(adb):
        screencap(adb, dest, "screen_12s.png")
    if pidof_pkg(adb):
        screencap(adb, dest, "screen.png")
    capture_logcat(adb, dest)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--apk", type=Path, help="APK to install (default: newest transfer_auto / build output)")
    ap.add_argument("--push-dump", action="store_true", help="Always push the game dump to /sdcard/SW2/")
    ap.add_argument("--skip-dump", action="store_true", help="Never push the dump")
    ap.add_argument("--skip-run", action="store_true", help="Install + push only; do not launch the game")
    ap.add_argument("--timeout", type=int, default=35, help=f"dwell seconds (max {MAX_RUN_S}, or {MAX_ENTER_RUN_S} with --enter-game)")
    ap.add_argument("--enter-game", action="store_true", help="DM_KEYS + tap A to cross title toward New Game / 3D")
    ap.add_argument("--handheld", action="store_true", help="Force DM_OPMODE=0 (1280x720 handheld)")
    ap.add_argument("--docked", action="store_true", help="Force DM_OPMODE=1 (1600x900 docked)")
    ap.add_argument("--sgsr-off", action="store_true", help="Force DM_VK_PRESENT_SGSR=0 for present A/B")
    ap.add_argument("--env", action="append", default=[], help="Extra KEY=VAL merged into env-TITLE.txt (repeatable)")
    ap.add_argument("--skip-install", action="store_true", help="Reuse installed APK (env-only experiments)")
    args = ap.parse_args(argv)

    adb = find_adb()
    serial = require_device(adb)
    print(f"device={serial} adb={adb}")
    wait_cool(adb)
    check_install_permission(adb)

    stayon = False
    extras: list[str] = []
    log_root = REPO / "logs" / "device_logs"
    dest = make_log_dir(log_root)
    try:
        wake_and_stayon(adb)
        stayon = True

        # Always snapshot saves before any install or bootstrap push (never deletes phone saves).
        try:
            backup_saves(adb)
        except Exception as e:  # noqa: BLE001 — deploy must continue; warn only
            print(f"WARN: save backup failed: {e}")

        if not args.skip_install:
            apk = newest_apk(args.apk)
            print(f"installing {apk} ({apk.stat().st_size} bytes)")
            r = run(adb, ["install", "-r", str(apk)], timeout=300)
            print((r.stdout or "") + (r.stderr or ""))
            if r.returncode != 0:
                die("adb install failed (enable HyperOS USB install / security debugging if USER_RESTRICTED)")
            print("B5: adb install -r OK")
        else:
            print("skip-install: keeping current APK")

        push_bootstrap(adb, bootstrap_src())

        extras = list(args.env)
        if args.handheld:
            extras.append("DM_OPMODE=0")
        if args.docked:
            extras.append("DM_OPMODE=1")
        if args.sgsr_off:
            extras.append("DM_VK_PRESENT_SGSR=0")
        if args.enter_game:
            extras.append(f"DM_KEYS={ENTER_GAME_KEYS}")
        merge_remote_env(adb, extras)

        need_dump = False
        if args.push_dump:
            need_dump = True
        elif args.skip_dump:
            need_dump = False
        else:
            need_dump = not remote_exists(adb, f"{REMOTE_DUMP}/base/exefs/main")
            print(f"dump on device: {'yes' if not need_dump else 'no'} → {'skip' if not need_dump else 'push'}")
        if need_dump:
            push_dump(adb)

        if not args.skip_run:
            to = args.timeout
            if args.enter_game and to <= 35:
                to = 75
            launch_ddda(adb, to, dest, enter_game=args.enter_game)
        pull_logs(adb, dest, log_root)
    finally:
        run(adb, ["shell", "am", "force-stop", PKG])
        # Drop ephemeral test overrides so the next cold start follows launcher + bootstrap.
        if any(k.split("=", 1)[0] in EPHEMERAL_ENV_KEYS for k in extras) or args.enter_game or args.handheld or args.docked or args.sgsr_off:
            try:
                restore_bootstrap_env(adb)
            except Exception as e:  # noqa: BLE001 — never fail the force-stop/sleep path
                print(f"restore env failed: {e}")
        if stayon:
            stayon_off(adb)
        try:
            sleep_device(adb)
        except Exception as e:  # noqa: BLE001
            print(f"sleep failed: {e}")
    print("deploy_ddda_adb done")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

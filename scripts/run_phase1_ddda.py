#!/usr/bin/env python3
"""Phase 1 kickoff for Dragon's Dogma: Dark Arisen (DDDA) on Mali-G720.

When C:\\ddda-assets\\game\\ and C:\\ddda-assets\\prod.keys exist, this script:
  1. Validates paths and available extract/tools.
  2. Extracts (or reuses) a dump under C:\\ddda-assets\\extracted\\ (outside Git).
  3. Prints Title ID, update version, NSO Build IDs, and main imports summary.
  4. Runs a diagnostic ARC/SPK pass (header versions + optional shader_split dry scan).
  5. Writes docs/ddda_dump_inspection.md in the repo.

Usage:
  python scripts/run_phase1_ddda.py
  python scripts/run_phase1_ddda.py --assets C:\\ddda-assets --repo <repo>

Does NOT commit game data or keys into the repository.
"""
from __future__ import annotations

import argparse
import datetime as dt
import os
import shutil
import struct
import subprocess
import sys
from collections import Counter
from pathlib import Path

REPO_DEFAULT = Path(__file__).resolve().parents[1]
ASSETS_DEFAULT = Path(r"C:\ddda-assets")
EXTRACT_DEFAULT = ASSETS_DEFAULT / "extracted"
CANDIDATE_TITLE = "010032C00AC58000"


def die(msg: str, code: int = 1) -> None:
    print(f"[RED] {msg}", file=sys.stderr)
    raise SystemExit(code)


def say(msg: str) -> None:
    print(msg, flush=True)


def find_tool(names: list[str]) -> str | None:
    for n in names:
        p = shutil.which(n)
        if p:
            return p
    return None


def resolve_keys(assets: Path) -> Path:
    """Accept a flat prod.keys file, a directory, or a ProdKeys_*.zip under assets/prod.keys."""
    keys = assets / "prod.keys"
    if keys.is_file():
        return keys
    if keys.is_dir():
        direct = list(keys.glob("prod.keys")) + list(keys.glob("**/prod.keys"))
        for p in direct:
            if p.is_file():
                return p
        zips = sorted(keys.glob("*.zip")) + sorted(keys.glob("**/*.zip"))
        if zips:
            import zipfile

            dest = assets / "tools" / "keys_unpacked"
            dest.mkdir(parents=True, exist_ok=True)
            marker = dest / ".from_zip"
            if not (dest / "prod.keys").is_file():
                with zipfile.ZipFile(zips[0], "r") as zf:
                    zf.extractall(dest)
                marker.write_text(zips[0].name, encoding="utf-8")
            found = list(dest.rglob("prod.keys"))
            if found:
                return found[0]
    die(f"missing keys file: {keys} (file, dir with prod.keys, or ProdKeys_*.zip)")


def validate_assets(assets: Path) -> tuple[Path, Path]:
    game = assets / "game"
    if not game.is_dir():
        die(f"missing dump folder: {game}")
    files = [p for p in game.iterdir() if p.is_file()]
    if not files:
        die(f"{game} is empty — place base+update NSP/XCI (no subfolders) first")
    keys = resolve_keys(assets)
    # Never print key material; only confirm presence/size.
    say(f"OK assets: game files={len(files)} keys_bytes={keys.stat().st_size} keys_path={keys}")
    return game, keys


def already_extracted(out: Path) -> Path | None:
    """Return an ExeFS directory if a previous extract looks usable."""
    candidates = [
        out / "ddda" / "ExeFS",  # nx_extract --merged layout used in Phase 1A
        out / "ddda" / "exefs",
        out / "ExeFS",
        out / "exefs",
        out / "base" / "exefs",
        out / "base" / "ExeFS",
        out / "base" / "program" / "0" / "exefs",
    ]
    for ups in sorted((out / "updates").glob("*"), reverse=True) if (out / "updates").is_dir() else []:
        candidates.insert(0, ups / "exefs")
        candidates.insert(0, ups / "ExeFS")
        candidates.insert(0, ups / "program" / "0" / "exefs")
    for c in candidates:
        if (c / "main").is_file() and (c / "main.npdm").is_file():
            return c
    return None


def try_extract(game: Path, keys: Path, out: Path, repo: Path) -> Path:
    out.mkdir(parents=True, exist_ok=True)
    existing = already_extracted(out)
    if existing:
        say(f"reusing extract: {existing}")
        return existing

    nsps = sorted(list(game.glob("*.nsp")) + list(game.glob("*.NSP")))
    xcis = sorted(list(game.glob("*.xci")) + list(game.glob("*.XCI")))

    # 1) Plaintext NSP Box dumps: repo tool, no keys.
    nsp_extract = repo / "scripts" / "nsp_extract.py"
    if nsps and nsp_extract.is_file():
        say(f"trying plaintext nsp_extract.py → {out}")
        cmd = [sys.executable, str(nsp_extract), *[str(p) for p in nsps], "--out", str(out)]
        r = subprocess.run(cmd, text=True, capture_output=True)
        if r.returncode == 0:
            got = already_extracted(out)
            if got:
                return got
        else:
            err = (r.stderr or r.stdout or "").strip().splitlines()[-1:] or ["(no output)"]
            say(f"nsp_extract failed (likely encrypted NCAs): {err[0]}")

    # 2) External extractors that consume prod.keys (must be installed by the user).
    nx = find_tool(["nx_extract", "nx_extract.exe"])
    hactoolnet = find_tool(["hactoolnet", "hactoolnet.exe"])
    env = os.environ.copy()
    env["PROD_KEYS"] = str(keys)
    env["HACTOOL_KEYS"] = str(keys)

    if nx:
        say(f"trying nx_extract ({nx})")
        # Convention: nx_extract <game_dir> --keys <prod.keys> --out <extracted>
        cmd = [nx, str(game), "--keys", str(keys), "--out", str(out)]
        r = subprocess.run(cmd, text=True, capture_output=True, env=env)
        say((r.stdout or "")[-2000:])
        if r.returncode != 0:
            say((r.stderr or "")[-2000:])
        got = already_extracted(out)
        if got:
            return got

    if hactoolnet and (nsps or xcis):
        say(f"trying hactoolnet ({hactoolnet}) — best-effort per file")
        for src in nsps + xcis:
            dest = out / src.stem
            dest.mkdir(parents=True, exist_ok=True)
            cmd = [hactoolnet, "-k", str(keys), "-t", "pfs0" if src.suffix.lower() == ".nsp" else "xci",
                   "--outdir", str(dest), str(src)]
            subprocess.run(cmd, text=True, capture_output=True, env=env)
        got = already_extracted(out)
        if got:
            return got

    die(
        "could not extract dump. Need either plaintext NSP (nsp_extract) or an "
        "external decryptor on PATH (nx_extract / hactoolnet) that accepts prod.keys. "
        f"keys present at {keys}; game at {game}; out {out}"
    )


def find_romfs(exefs: Path) -> Path | None:
    for rel in ("../RomFS", "../romfs", "../../romfs", "../program/0/romfs", "../../RomFS"):
        p = (exefs / rel).resolve()
        if p.is_dir() and any(p.iterdir()):
            return p
    # Walk up from extracted root
    root = exefs
    for _ in range(5):
        root = root.parent
        for name in ("RomFS", "romfs"):
            hits = list(root.rglob(name))
            for h in hits:
                if h.is_dir() and any(h.iterdir()):
                    return h
    return None


def title_id_from_npdm(npdm: Path) -> str | None:
    data = npdm.read_bytes()
    # NPDM: ACI0 section holds title id at +0x10 within ACI0.
    i = data.find(b"ACI0")
    if i < 0:
        return None
    if i + 0x18 > len(data):
        return None
    tid = struct.unpack_from("<Q", data, i + 0x10)[0]
    return f"{tid:016X}"


def nso_build_id(path: Path) -> str:
    b = path.read_bytes()[:0x60]
    if b[:4] != b"NSO0":
        raise ValueError(f"{path}: not NSO0")
    return b[0x40:0x50].hex()


def main_imports(exefs: Path) -> list[str]:
    sys.path.insert(0, str(REPO_DEFAULT / "dm" / "tools"))
    import nso_syms  # noqa: WPS433

    try:
        return sorted(nso_syms.imports(str(exefs), "main"))
    except Exception as e:  # noqa: BLE001
        say(f"WARN: could not list imports: {e}")
        return []


def peek_arc_version(data: bytes) -> int | None:
    if len(data) < 8 or data[:4] != b"ARC\0":
        return None
    return struct.unpack_from("<H", data, 4)[0]


def diagnose_arc_spk(romfs: Path, limit_files: int = 50000) -> dict:
    """Walk RomFS counting .arc / .spk and ARC header versions (first 8 bytes only)."""
    arc_n = spk_n = 0
    versions: Counter[int | str] = Counter()
    sample_paths: list[str] = []
    scanned = 0
    for p in romfs.rglob("*"):
        if not p.is_file():
            continue
        scanned += 1
        if scanned > limit_files:
            versions["truncated_walk"] += 1
            break
        name = p.name.lower()
        if name.endswith(".spk"):
            spk_n += 1
            if len(sample_paths) < 8:
                sample_paths.append(str(p.relative_to(romfs)))
        if name.endswith(".arc"):
            arc_n += 1
            try:
                head = p.read_bytes()[:8]
            except OSError:
                versions["unreadable"] += 1
                continue
            ver = peek_arc_version(head)
            if ver is None:
                versions["non_mtarc_or_short"] += 1
            else:
                versions[ver] += 1
            if len(sample_paths) < 8 and ver is not None:
                sample_paths.append(f"{p.relative_to(romfs)} (ARCv{ver})")
    return {
        "files_scanned": scanned,
        "arc_count": arc_n,
        "spk_count": spk_n,
        "arc_versions": dict(versions),
        "samples": sample_paths,
    }


def try_shader_split_diag(repo: Path, romfs: Path, exefs: Path, work: Path) -> dict:
    """Best-effort diagnostic shader_split; never fails the whole Phase 1 script."""
    out = work / "shader_diag"
    out.mkdir(parents=True, exist_ok=True)
    main = exefs / "main"
    if not main.is_file():
        return {"ran": False, "reason": "no main NSO"}
    ss = repo / "dm" / "gfx" / "tools" / "shader_split.py"
    if not ss.is_file():
        return {"ran": False, "reason": "shader_split.py missing"}
    # Minimal args: RomFS, main, out pkg, map, facts. May exit non-zero without a profile.
    map_tsv = out / "shader_map.tsv"
    facts = out / "shader_facts.tsv"
    env = os.environ.copy()
    env["DM_GAME"] = env.get("DM_GAME", CANDIDATE_TITLE)
    env["J"] = "4"
    cmd = [sys.executable, str(ss), str(romfs), str(main), str(out / "pkg"), str(map_tsv), str(facts)]
    say("running shader_split diagnostic (may warn without profile)…")
    try:
        r = subprocess.run(cmd, text=True, capture_output=True, env=env, timeout=600, cwd=str(repo))
    except subprocess.TimeoutExpired:
        return {"ran": True, "ok": False, "reason": "timeout 600s"}
    log = (r.stdout or "") + "\n" + (r.stderr or "")
    (out / "shader_split_diag.log").write_text(log[-200000:], encoding="utf-8", errors="replace")
    shaders = 0
    if map_tsv.is_file():
        shaders = sum(1 for ln in map_tsv.read_text(encoding="utf-8", errors="replace").splitlines() if ln.strip() and not ln.startswith("#"))
    return {
        "ran": True,
        "ok": r.returncode == 0,
        "exit": r.returncode,
        "shader_map_rows": shaders,
        "log_tail": "\n".join(log.strip().splitlines()[-40:]),
    }


def write_report(repo: Path, info: dict) -> Path:
    path = repo / "docs" / "ddda_dump_inspection.md"
    path.parent.mkdir(parents=True, exist_ok=True)
    lines = [
        "# DDDA dump inspection",
        "",
        f"Generated: {info['generated']}",
        f"Script: `scripts/run_phase1_ddda.py`",
        "",
        "## Identity",
        "",
        f"- Title ID: `{info.get('title_id')}` (candidate was `{CANDIDATE_TITLE}`)",
        f"- Match candidate: **{'YES' if info.get('title_id') == CANDIDATE_TITLE else 'NO / unknown'}**",
        f"- ExeFS: `{info.get('exefs')}`",
        f"- RomFS: `{info.get('romfs')}`",
        f"- Update/version hint: `{info.get('version_hint')}`",
        "",
        "## NSO Build IDs",
        "",
    ]
    for mod, bid in info.get("build_ids", {}).items():
        lines.append(f"- `{mod}`: `{bid}`")
    lines += ["", "## main imports (sample)", ""]
    imps = info.get("imports", [])
    lines.append(f"- count: {len(imps)}")
    for s in imps[:40]:
        lines.append(f"- `{s}`")
    if len(imps) > 40:
        lines.append(f"- … +{len(imps) - 40} more")
    lines += ["", "## ARC / SPK diagnostic", ""]
    diag = info.get("arc_diag", {})
    lines.append(f"- files scanned: {diag.get('files_scanned')}")
    lines.append(f"- `.arc` count: {diag.get('arc_count')}")
    lines.append(f"- `.spk` count: {diag.get('spk_count')}")
    lines.append(f"- ARC header versions: `{diag.get('arc_versions')}`")
    lines.append("- samples:")
    for s in diag.get("samples", []):
        lines.append(f"  - `{s}`")
    lines += ["", "## shader_split", ""]
    ss = info.get("shader_split", {})
    for k, v in ss.items():
        if k == "log_tail":
            lines.append("- log_tail:")
            lines.append("```")
            lines.append(str(v))
            lines.append("```")
        else:
            lines.append(f"- {k}: `{v}`")
    lines += [
        "",
        "## Notes",
        "",
        "- Extraction output lives under `C:\\ddda-assets\\extracted\\` (gitignored / outside repo).",
        "- Do not copy `prod.keys` or RomFS into the Git tree.",
        "- If ARC version ≠ 7 dominates, document header bytes before changing `mtarc_members`.",
        "",
    ]
    path.write_text("\n".join(lines), encoding="utf-8")
    return path


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--assets", type=Path, default=ASSETS_DEFAULT)
    ap.add_argument("--repo", type=Path, default=REPO_DEFAULT)
    ap.add_argument("--out", type=Path, default=EXTRACT_DEFAULT)
    ap.add_argument("--skip-shader-split", action="store_true")
    args = ap.parse_args(argv)

    say("=== DDDA Phase 1 kickoff ===")
    game, keys = validate_assets(args.assets)
    # Tool presence
    say(f"python={sys.version.split()[0]}")
    say(f"nsp_extract.py={'yes' if (args.repo / 'scripts' / 'nsp_extract.py').is_file() else 'no'}")
    say(f"nx_extract={find_tool(['nx_extract', 'nx_extract.exe']) or 'not on PATH'}")
    say(f"hactoolnet={find_tool(['hactoolnet', 'hactoolnet.exe']) or 'not on PATH'}")

    exefs = try_extract(game, keys, args.out, args.repo)
    romfs = find_romfs(exefs)
    tid = title_id_from_npdm(exefs / "main.npdm") if (exefs / "main.npdm").is_file() else None
    version_hint = exefs.parent.name
    build_ids = {}
    for mod in ("main", "sdk", "rtld", "subsdk0", "subsdk1"):
        p = exefs / mod
        if p.is_file():
            try:
                build_ids[mod] = nso_build_id(p)
            except ValueError as e:
                build_ids[mod] = f"ERROR {e}"

    say(f"Title ID: {tid}")
    say(f"Build IDs: {build_ids}")
    imps = main_imports(exefs)
    say(f"main imports: {len(imps)}")

    arc_diag = {}
    if romfs:
        say(f"RomFS: {romfs}")
        arc_diag = diagnose_arc_spk(romfs)
        say(f"ARC/SPK: {arc_diag}")
    else:
        say("WARN: RomFS not found beside ExeFS")

    ss_info: dict = {"ran": False, "reason": "skipped"}
    if not args.skip_shader_split and romfs:
        work = args.out / "ddda-work"
        ss_info = try_shader_split_diag(args.repo, romfs, exefs, work)

    info = {
        "generated": dt.datetime.now(dt.timezone.utc).isoformat(),
        "title_id": tid,
        "exefs": str(exefs),
        "romfs": str(romfs) if romfs else None,
        "version_hint": version_hint,
        "build_ids": build_ids,
        "imports": imps,
        "arc_diag": arc_diag,
        "shader_split": ss_info,
    }
    report = write_report(args.repo, info)
    say(f"wrote {report}")
    say("=== Phase 1 kickoff done ===")
    return 0


if __name__ == "__main__":
    # Allow dry validation when assets missing: print readiness instead of hard-failing if --check-only.
    if "--check-only" in sys.argv:
        assets = ASSETS_DEFAULT
        game, keys = assets / "game", assets / "prod.keys"
        keys_ok = keys.is_file() or (keys.is_dir() and any(keys.rglob("prod.keys"))) or (
            keys.is_dir() and any(keys.rglob("*.zip"))
        )
        print("check-only:")
        print(f"  game_dir_exists={game.is_dir()} empty={not any(game.iterdir()) if game.is_dir() else True}")
        print(f"  prod_keys_ok={keys_ok}")
        print(f"  extract_dir={EXTRACT_DEFAULT}")
        sys.exit(0 if game.is_dir() and keys_ok and any(game.iterdir()) else 2)
    sys.exit(main())

#!/usr/bin/env python3
"""Puts a built APK where a release wants it: <outdir>/<name>-<versionName>.apk and <outdir>/SHA256SUMS.txt ("<hex>  <file>" lines, what sha256sum writes and the in-app updater
(MaliUpdater) checks the download against before it starts the installer).

Usage: python scripts/ci_package_release.py <apk> <outdir> [--name MaliPeanutGPT]   prints the file name of the APK it wrote
       python scripts/ci_package_release.py --version                              prints <upstream>-mali.<rev>"""
import hashlib, re, shutil, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def version_name():
    """<upstream X.Y.Z>-mali.<rev> from UPSTREAM_VERSION and MALI_REVISION, as android/app/mali_ext.gradle builds it."""
    tag = (ROOT / 'UPSTREAM_VERSION').read_text(encoding='utf-8').strip()
    m = re.match(r'v?(\d+\.\d+\.\d+)', tag)
    if not m:
        raise SystemExit(f'UPSTREAM_VERSION is not a version tag: {tag!r}')
    rev = (ROOT / 'MALI_REVISION').read_text(encoding='utf-8').strip() if (ROOT / 'MALI_REVISION').is_file() else '1'
    if not re.fullmatch(r'\d{1,2}', rev):
        raise SystemExit(f'MALI_REVISION must be 1 or 2 digits, not {rev!r}')
    return f'{m.group(1)}-mali.{rev}'


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def main(argv):
    if argv == ['--version']:
        print(version_name())
        return 0
    if len(argv) < 2:
        print(__doc__)
        return 2
    apk, out = Path(argv[0]), Path(argv[1])
    name = argv[argv.index('--name') + 1] if '--name' in argv else 'MaliPeanutGPT'
    if not re.fullmatch(r'[A-Za-z0-9_.-]+', name):
        raise SystemExit(f'--name takes letters, digits, _ . - only, not {name!r}')
    if not apk.is_file():
        raise SystemExit(f'no APK at {apk}')
    out.mkdir(parents=True, exist_ok=True)
    target = out / f'{name}-{version_name()}.apk'
    shutil.copyfile(apk, target)
    (out / 'SHA256SUMS.txt').write_text(f'{sha256(target)}  {target.name}\n', encoding='utf-8', newline='\n')
    print(target.name)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))

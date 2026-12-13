#!/usr/bin/env python3
"""CI guard of the Mali thin fork: no game dump, key, pack, keystore, font or built package may be tracked by Git.

Looks at every tracked file (git ls-files; the working tree when there is no git), by name, by extension, by folder, by size and (text files) for a private key block.
Exit 0 = clean, 1 = something forbidden (every hit is printed). Allowed exceptions live in ALLOW below, one path each, with the reason.

Usage: python scripts/ci_forbidden_files.py [--root DIR]"""
import os, re, subprocess, sys
from pathlib import Path

BAD_EXT = {
    '.nsp', '.xci', '.nsz', '.xcz', '.nca', '.nso', '.nro', '.pfs0',      # console dumps and containers
    '.keys', '.jks', '.keystore', '.p12', '.pfx', '.pem', '.key',          # keys and keystores
    '.nup', '.pak', '.apk', '.apks', '.aab',                               # packs and built packages
    '.ttf', '.otf', '.ttc',                                                # Capcom (and any) fonts
}
BAD_NAME = {'prod.keys', 'title.keys', 'console.keys', 'keystore.properties', 'local.properties', 'google-services.json'}
BAD_DIR = {'5', 'avatar', 'miimodel', 'save_backups', 'device_logs'}       # residues the fork keeps out of Git
BAD_DIR_SUFFIX = ('-work',)                                                # <dump>/<id>-work
MAX_BYTES = 25 * 1024 * 1024
KEY_BLOCK = re.compile(rb'-----BEGIN (?:RSA |EC |DSA |OPENSSH |ENCRYPTED )?PRIVATE KEY-----')
ALLOW = {
    # 'path/relative/to/root': 'why it is fine',
}
# Upstream-owned folders whose test fixtures look like what this guard forbids (TLS pin certificates, fuzz corpora, the open-licence UI font, mbedtls sources).
ALLOW_PREFIX = {
    'dm/peanuts/': 'upstream: TLS pin test certificates, mbedtls sources',
    'dm/third_party/': 'upstream: vendored libraries and the open-licence UI font',
    'dm/tools/fuzz/corpus/': 'upstream: tiny hand-made fuzz inputs',
}


def tracked(root: Path):
    try:
        out = subprocess.run(['git', 'ls-files', '-z'], cwd=root, check=True, capture_output=True).stdout
        return [p for p in out.decode('utf-8', 'surrogateescape').split('\0') if p]
    except (OSError, subprocess.CalledProcessError):
        skip = {'.git', 'build', '.gradle', '.mali-dev'}
        found = []
        for d, dirs, files in os.walk(root):
            dirs[:] = [x for x in dirs if x not in skip]
            found += [os.path.relpath(os.path.join(d, f), root).replace(os.sep, '/') for f in files]
        return found


def problems(root: Path):
    hits = []
    for rel in tracked(root):
        if rel in ALLOW or rel.startswith(tuple(ALLOW_PREFIX)):
            continue
        p = root / rel
        if not p.is_file():
            continue
        parts = rel.split('/')
        name = parts[-1].lower()
        why = None
        if name in BAD_NAME:
            why = 'forbidden file name'
        elif os.path.splitext(name)[1] in BAD_EXT:
            why = 'forbidden extension (dump, key, pack, keystore, font or built package)'
        elif any(d in BAD_DIR or d.endswith(BAD_DIR_SUFFIX) for d in parts[:-1]):
            why = 'residue folder that stays out of Git'
        else:
            try:
                size = p.stat().st_size
                if size > MAX_BYTES:
                    why = f'larger than {MAX_BYTES // 1024 // 1024} MB ({size} bytes)'
                elif size < 2 * 1024 * 1024 and KEY_BLOCK.search(p.read_bytes()):
                    why = 'contains a private key block'
            except OSError:
                pass
        if why:
            hits.append((rel, why))
    return hits


def main(argv):
    root = Path(argv[argv.index('--root') + 1]) if '--root' in argv else Path(__file__).resolve().parent.parent
    hits = problems(root)
    for rel, why in hits:
        print(f'[RED] {rel}: {why}')
    if hits:
        print(f'{len(hits)} forbidden file(s) tracked; remove them from Git (git rm --cached) and keep them outside the repository')
        return 1
    print('no dump, key, pack, keystore, font or package tracked')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
# (temporary branch: registers the inherited workflows so they can be disabled)

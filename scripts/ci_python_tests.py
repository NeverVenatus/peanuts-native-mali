#!/usr/bin/env python3
"""The checks both CI workflows (ci-build.yml, upstream-sync.yml) run before they build anything, in one place so the lists never drift:
  1. scripts/ci_forbidden_files.py   no dump, key, pack, keystore, font or package tracked
  2. dm/tools/recommend.py           every game.tsv recommend row valid
  3. unittest SUITES                 docs, env switches, advanced settings, launcher recommend, in-app updater (needs a JDK on PATH for the JVM part)
Runs every step (a failure does not hide the next one), prints one line per step, exits 1 if any failed.

Usage: python scripts/ci_python_tests.py"""
import subprocess, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SUITES = [
    'dm.tools.tests.test_docs',
    'dm.tools.tests.test_env_switches',
    'dm.tools.tests.test_advanced_settings',
    'dm.tools.tests.test_android_recommend',
    'dm.tools.tests.test_mali_update',
]
STEPS = [
    ('forbidden files', [sys.executable, 'scripts/ci_forbidden_files.py']),
    ('recommend rows', [sys.executable, 'dm/tools/recommend.py']),
    ('unittest suites', [sys.executable, '-m', 'unittest', '-v', *SUITES]),
]


def main():
    failed = []
    for name, cmd in STEPS:
        print(f'::group::{name}', flush=True)
        rc = subprocess.run(cmd, cwd=ROOT).returncode
        print('::endgroup::', flush=True)
        print(f'{"ok  " if rc == 0 else "FAIL"} {name}', flush=True)
        if rc:
            failed.append(name)
    if failed:
        print('failed: ' + ', '.join(failed))
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())

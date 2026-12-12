"""[MALI-EXT] The fork's updater (android/app/src/mali_ext/java/dev/nxnative/android/MaliUpdater*.java): the rules that are plain Java (MaliUpdateLogic: fork version
compare, GitHub-only HTTPS URLs, the release JSON, SHA256SUMS.txt, the SHA-256 gate before the installer) run on the JVM; the wiring is checked as text. The JVM part is
skipped without a JDK."""
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
APP = REPO / 'android/app'
EXT = APP / 'src/mali_ext/java/dev/nxnative/android'
MAIN = APP / 'src/main/java/dev/nxnative/android'
TEST = APP / 'src/mali_ext/jvmtest/java/dev/nxnative/android/MaliUpdateJvmTest.java'


def read(p):
    return p.read_text(encoding='utf-8')


class Wiring(unittest.TestCase):
    def test_hooks_are_one_liners_marked(self):
        m = read(MAIN / 'MainActivity.java')
        for call in ('MaliUpdater.onStart(this);', 'MaliUpdater.addSettings(this, upd);', 'MaliUpdater.resume(this);', 'MaliUpdater.checkNow(this)', 'MaliUpdater.versionLine(this)'):
            line = next((l for l in m.splitlines() if call in l), None)
            self.assertIsNotNone(line, call)
            self.assertIn('[MALI-EXT]', line)

    def test_no_secrets_no_upstream_updater_reuse(self):
        t = read(EXT / 'MaliUpdater.java') + read(EXT / 'MaliUpdateLogic.java')
        self.assertNotIn('Authorization', t, 'the releases of a public repository need no token')
        self.assertNotIn('Updater.fetch', t)
        # the installer is only reached through install(), after fetch() verified the APK
        up = read(EXT / 'MaliUpdater.java')
        self.assertLess(up.index('MaliUpdateLogic.verified(part, want)'), up.index('new Intent(Intent.ACTION_VIEW)'))
        self.assertIn('install(a, got)', up)

    def test_provider_declared(self):
        mf = read(APP / 'src/main/AndroidManifest.xml')
        self.assertIn('android:name=".MaliFileProvider" android:authorities="${applicationId}.maliupdate" android:exported="false"', mf)
        self.assertIn('MALI_UPDATE_REPO', read(APP / 'mali_ext.gradle'))


@unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
class MaliUpdateJvm(unittest.TestCase):
    def test_jvm(self):
        with tempfile.TemporaryDirectory() as d:
            srcs = [MAIN / 'Json.java', EXT / 'MaliUpdateLogic.java']
            r = subprocess.run(['javac', '-Xlint:all', '-Werror', '-encoding', 'UTF-8', '-d', d, *map(str, srcs), str(TEST)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            r = subprocess.run(['java', '-cp', d, 'dev.nxnative.android.MaliUpdateJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')


if __name__ == '__main__':
    unittest.main()

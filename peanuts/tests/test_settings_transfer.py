"""Export settings / Import settings (Settings, App, Backup): every settings file of the app as one JSON file and back (SettingsTransfer, run on the JVM
by SettingsTransferJvmTest), the screen that opens the system's picker (SettingsBackup), and its rows, place and help."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
JAVA = ROOT / 'android/app/src/main/java'
SETTINGS = JAVA / 'dev/peanuts/settings'
TEST = ROOT / 'android/app/src/jvmtest/java/dev/peanuts/settings/SettingsTransferJvmTest.java'


def read(p):
    return Path(p).read_text(encoding='utf-8')


class Transfer(unittest.TestCase):
    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
    def test_jvm(self):
        with tempfile.TemporaryDirectory() as t:
            subprocess.run(['javac', '-encoding', 'UTF-8', '-Xlint:all', '-Werror', '-d', t, str(SETTINGS / 'SettingsTransfer.java'), str(TEST)], check=True)
            r = subprocess.run(['java', '-cp', t, 'dev.peanuts.settings.SettingsTransferJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')

    def test_plain_java(self):
        self.assertNotIn('import android.', read(SETTINGS / 'SettingsTransfer.java'), 'the file format stays testable on the JVM')

    def test_state_files_left_out(self):
        src = read(SETTINGS / 'SettingsTransfer.java')
        for name in ('peanuts_update', 'peanuts_buildlog', 'peanuts_game_return', 'picked'):
            self.assertIn(f'"{name}"', src)


class Screen(unittest.TestCase):
    def test_declared(self):
        m = read(ROOT / 'android/app/src/main/AndroidManifest.xml')
        line = next(l for l in m.splitlines() if 'dev.peanuts.settings.SettingsBackup' in l)
        self.assertIn('android:exported="false"', line)

    def test_import_restarts_every_process(self):
        src = read(SETTINGS / 'SettingsBackup.java')
        self.assertIn('getRunningAppProcesses()', src)
        self.assertIn('Process.killProcess(Process.myPid())', src)
        self.assertIn('e.commit()', src, 'written before the app stops')

    def test_rows_place_and_help(self):
        sections = read(JAVA / 'dev/peanuts/ui/SettingsSections.java')
        rows = read(JAVA / 'dev/peanuts/ui/LibrarySettings.java')
        helps = read(JAVA / 'dev/peanuts/ui/SettingsHelp.java')
        self.assertIn('new Group("Backup", r("Export settings", "share"), r("Import settings", "download"))', sections)
        for title in ('Export settings', 'Import settings'):
            self.assertIn(f'"{title}", Haptics.on(', rows)
            self.assertIn(f'put(m, "{title}", ', helps)


if __name__ == '__main__':
    unittest.main()

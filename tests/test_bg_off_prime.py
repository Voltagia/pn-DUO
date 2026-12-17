"""Background off fast cores, from Kenny-PR's Emu-Native test branch bg-threads-test: the background compile threads stay off the phone's fastest cores while
the game runs. Switch in Settings > Graphics (Speed), off by default on the DUO (not measured on the Retroid Pocket Duo yet). Placement is by thread name in
nxlaunch.c, checked every few seconds from GameActivity's pin loop; the preparing step before the game starts (vk-psoprep) and the upload helpers a frame waits
for (vk-upload) are not placed, and pinThreads never places these names."""
import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[1]
JAVA = REPO / 'app/src/main/java'
NX = JAVA / 'dev/peanuts/app'
C = REPO / 'app/src/main/cpp/nxlaunch.c'


class BgOffPrime(unittest.TestCase):
    def test_switch(self):
        prefs = (NX / 'Prefs.java').read_text(encoding='utf-8')
        self.assertIn('static boolean bgOffPrime(Context c) { return of(c).getBoolean("bg_off_prime", false); }', prefs)
        self.assertNotIn('gameKey("bg_off_prime"', prefs)   # every game, one switch
        self.assertIn('"Background off fast cores"', (NX / 'MainActivity.java').read_text(encoding='utf-8'))
        self.assertIn('r("Background off fast cores", "cores")', (JAVA / 'dev/peanuts/ui/SettingsSections.java').read_text(encoding='utf-8'))
        self.assertIn('"Background off fast cores"', (JAVA / 'dev/peanuts/ui/SettingsHelp.java').read_text(encoding='utf-8'))

    def test_placement(self):
        ga = (NX / 'GameActivity.java').read_text(encoding='utf-8')
        self.assertIn('Native.placeBackgroundThreads()', ga)
        self.assertIn('Native.unplaceBackgroundThreads()', ga)
        self.assertIn('Prefs.bgOffPrime(this) || bgPlaced', ga)   # the pin loop runs for it
        native = (NX / 'Native.java').read_text(encoding='utf-8')
        self.assertIn('static native int placeBackgroundThreads();', native)
        self.assertIn('static native int unplaceBackgroundThreads();', native)
        c = C.read_text(encoding='utf-8')
        names = [l for l in c.splitlines() if 'static const char *const names[]' in l][0]
        for name in ('vk-prewarm', 'vk-psopt', 'vk-cswarm', 'vk-psoasync', 'vk-psopre', 'vk-cslane', 'vk-pcache'):
            self.assertIn(f'"{name}"', names)
        self.assertNotIn('vk-psoprep', names)   # the preparing step the player waits for
        self.assertNotIn('vk-upload', names)    # a frame waits for its helpers
        self.assertIn('background threads off the fast cores', c)   # the log line

    def test_names_exist(self):
        # each placed name is a thread the engine starts, so a rename upstream shows here
        src = '\n'.join(p.read_text(encoding='utf-8', errors='replace') for p in (REPO / 'engine').rglob('*.c'))
        for name in ('vk-prewarm', 'vk-psopt', 'vk-cswarm', 'vk-psoasync', 'vk-psopre', 'vk-cslane', 'vk-pcache'):
            self.assertRegex(src, re.escape(f'"{name}'))

    def test_pin_threads_leaves_them(self):
        c = C.read_text(encoding='utf-8')
        pin = c[c.index('Java_dev_peanuts_app_Native_pinThreads'):c.index('Java_dev_peanuts_app_Native_unpinThreads')]
        for name in ('vk-prewarm', 'vk-psopt', 'vk-pcache'):
            self.assertNotIn(name, pin)


if __name__ == '__main__':
    unittest.main()

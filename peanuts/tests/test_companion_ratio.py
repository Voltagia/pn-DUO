"""Companion ratio (Settings, Screens, Companion ratio, and a game's own choice): a companion page of another shape than the second screen is drawn there with
Fit or Stretch, and the runtime maps touches the same way. The rules on the JVM (CompanionRatioJvmTest), and the hooks that keep the launcher's picture, the
CRT filter's rect and the runtime's touch mapping in step."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
JAVA = ROOT / 'android/app/src/main/java'
PEANUTS = JAVA / 'dev/peanuts'
JVMTEST = ROOT / 'android/app/src/jvmtest/java/dev/peanuts'


def read(rel):
    return (ROOT / rel).read_text(encoding='utf-8')


def body(src, head):
    b = src[src.index(head):]
    return b[:b.index('\n    }')]


class Rules(unittest.TestCase):
    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
    def test_jvm(self):
        with tempfile.TemporaryDirectory() as t:
            subprocess.run(['javac', '-encoding', 'UTF-8', '-Xlint:all', '-Werror', '-d', t, str(PEANUTS / 'CompanionRatio.java'),
                            str(JVMTEST / 'CompanionRatioJvmTest.java')], check=True)
            r = subprocess.run(['java', '-cp', t, 'dev.peanuts.CompanionRatioJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')

    def test_plain_java(self):
        self.assertNotRegex(read('android/app/src/main/java/dev/peanuts/CompanionRatio.java'), r'import android\.', 'the rules stay testable on the JVM')

    def test_default_is_one_line(self):
        # A build that wants another default changes this one line and nothing else
        src = read('android/app/src/main/java/dev/peanuts/CompanionRatio.java')
        self.assertEqual(len(re.findall(r'^    public static final int DEFAULT = (?:FIT|STRETCH);$', src, re.M)), 1)

    def test_numbers_match_the_runtime(self):
        h = read('dm/peanuts/rt/shim/video_core/dsmod/aux_routing.h')
        self.assertRegex(h, r'Fit = 0,')
        self.assertRegex(h, r'Stretch = 1,')
        self.assertIn('public static final int FIT = 0, STRETCH = 1;', read('android/app/src/main/java/dev/peanuts/CompanionRatio.java'))


class Native(unittest.TestCase):
    def test_runtime_setter_stores_the_option(self):
        src = body(read('dm/peanuts/rt/peanuts_rt.cpp'), 'void pn_rt_set_companion_ratio(int ratio) {')
        self.assertIn('SecondScreenOptions::companion_ratio.store', src)
        self.assertIn('void pn_rt_set_companion_ratio(int ratio);', read('dm/peanuts/rt/peanuts_rt.h'))

    def test_inline_stays_fit(self):
        # The runtime's own rule, kept: a panel drawn inline is Fit whatever the setting says
        self.assertIn('return is_inline ? CompanionRatio::Fit : Ratio();', read('dm/peanuts/rt/shim/video_core/dsmod/aux_routing.h'))

    def test_host_hook_and_launch_environment(self):
        c = read('dm/peanuts/peanuts.c')
        self.assertIn('void nxhost_peanuts_companion_ratio(int ratio) { pn_rt_set_companion_ratio(', c)
        start = c[c.index('static void rt_start(void) {'):]
        # Set from the launch environment before the package is looked for, so before the runtime's first frame
        self.assertLess(start.index('getenv("PN_COMPANION_RATIO")'), start.index('rt_find_package(dir'))
        self.assertIn('nxhost_peanuts_companion_ratio(int ratio);', read('dm/peanuts/peanuts.h'))

    def test_jni(self):
        jni = read('dm/peanuts/peanuts_jni.c')
        self.assertIn('#pragma weak nxhost_peanuts_companion_ratio', jni)
        self.assertIn('Java_dev_peanuts_Bridge_companionRatio(JNIEnv *env, jclass cls, jint ratio)', jni)
        self.assertIn('public static native void companionRatio(int ratio);', read('android/app/src/main/java/dev/peanuts/Bridge.java'))


class Page(unittest.TestCase):
    def test_second_screen_only(self):
        pres = read('android/app/src/main/java/dev/peanuts/CompanionPresentation.java')
        self.assertIn('page.secondScreen(Screens.ownScreen(outer, display));', pres)
        for other in ('CompanionDialog.java', 'CompanionScreen.java', 'CompanionBeside.java'):
            self.assertNotIn('secondScreen(', read('android/app/src/main/java/dev/peanuts/' + other), other)
        page = read('android/app/src/main/java/dev/peanuts/CompanionPage.java')
        self.assertIn('if (!secondScreen) return CompanionRatio.FIT;', page)

    def test_picture_and_touches_agree(self):
        page = read('android/app/src/main/java/dev/peanuts/CompanionPage.java')
        self.assertIn('ImageView.ScaleType.FIT_XY : ImageView.ScaleType.FIT_CENTER', page)
        tell = body(page, 'private void tellPanel() {')
        self.assertLess(tell.index('Bridge.panel('), tell.index('Bridge.companionRatio(ratio)'))
        follow = body(page, 'private void followRatio() {')
        for s in ('image.setScaleType(scaleType(r));', 'crtKey = null;', 'panelSet = false;'):
            self.assertIn(s, follow, s)
        self.assertIn('followRatio(); tellPanel();', page)

    def test_beside_page_keeps_its_fit(self):
        # PageSurface (the page beside the game) fits the bitmap itself and is never stretched
        page = read('android/app/src/main/java/dev/peanuts/CompanionPage.java')
        self.assertIn('float s = Math.min(w / (float) bw, h / (float) bh);', body(page, '        void paint() {'))

    def test_crt_follows_the_picture(self):
        crt = body(read('android/app/src/main/java/dev/peanuts/CompanionCrt.java'), 'private static RectF picture(ImageView page) {')
        self.assertIn('ImageView.ScaleType.FIT_XY', crt)
        self.assertIn('CompanionRatio.picture(CompanionRatio.STRETCH', crt)

    def test_launch_environment(self):
        env = body(read('android/app/src/main/java/dev/peanuts/Companion.java'), 'public static void env(')
        self.assertIn('env.add("PN_COMPANION_RATIO=stretch")', env)
        self.assertIn('hasSecondDisplay(c)', env)


class Settings(unittest.TestCase):
    def test_global_row(self):
        lib = read('android/app/src/main/java/dev/peanuts/ui/LibrarySettings.java')
        self.assertIn('"Companion ratio"', lib)
        self.assertIn('r("Companion ratio", "scale")', read('android/app/src/main/java/dev/peanuts/ui/SettingsSections.java'))
        self.assertIn('put(m, "Companion ratio",', read('android/app/src/main/java/dev/peanuts/ui/SettingsHelp.java'))

    def test_game_row(self):
        sec = read('android/app/src/main/java/dev/peanuts/settings/CompanionSection.java')
        self.assertIn('KEY_RATIO = "companion_ratio_"', sec)
        self.assertIn('"Use global setting (', sec)

    def test_read_across_processes(self):
        # The launcher's process writes the setting while the game's process reads it
        prefs = read('android/app/src/main/java/dev/peanuts/PeanutsPrefs.java')
        self.assertIn('getSharedPreferences("peanuts", Context.MODE_MULTI_PROCESS).getString("companion_ratio"', prefs)


if __name__ == '__main__':
    unittest.main()

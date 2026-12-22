"""Companion ratio (Settings, Screens, Companion ratio, and a game's own choice): a companion page of another shape than the second screen is drawn there with
Fit or Stretch, or laid out again by the runtime in the screen's shape (Rearrange), and the runtime maps touches the same way. The rules on the JVM (CompanionRatioJvmTest), and the hooks that keep the launcher's picture, the
CRT filter's rect and the runtime's touch mapping in step."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
JAVA = ROOT / 'app/src/main/java'
PEANUTS = JAVA / 'dev/peanuts'
JVMTEST = ROOT / 'app/src/jvmtest/java/dev/peanuts'


def read(rel):
    return (ROOT / rel).read_text(encoding='utf-8')


def body(src, head):
    b = src[src.index(head):]
    return b[:b.index('\n    }')]


class Rules(unittest.TestCase):
    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'no JDK')
    def test_jvm(self):
        with tempfile.TemporaryDirectory() as t:
            subprocess.run(['javac', '-encoding', 'UTF-8', '-Xlint:all', '-Werror', '-d', t, str(PEANUTS / 'companion' / 'CompanionRatio.java'),
                            str(JVMTEST / 'companion' / 'CompanionRatioJvmTest.java')], check=True)
            r = subprocess.run(['java', '-cp', t, 'dev.peanuts.companion.CompanionRatioJvmTest'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(r.stdout.strip(), 'ok')

    def test_plain_java(self):
        self.assertNotRegex(read('app/src/main/java/dev/peanuts/companion/CompanionRatio.java'), r'import android\.', 'the rules stay testable on the JVM')

    def test_default_is_one_line(self):
        # A build that wants another default changes this one line and nothing else
        src = read('app/src/main/java/dev/peanuts/companion/CompanionRatio.java')
        self.assertEqual(len(re.findall(r'^    public static final int DEFAULT = (?:FIT|STRETCH);$', src, re.M)), 1)

    def test_numbers_match_the_runtime(self):
        h = read('engine/peanuts/rt/shim/video_core/dsmod/aux_routing.h')
        self.assertRegex(h, r'Fit = 0,')
        self.assertRegex(h, r'Stretch = 1,')
        self.assertIn('public static final int FIT = 0, STRETCH = 1, REARRANGE = 2;', read('app/src/main/java/dev/peanuts/companion/CompanionRatio.java'))


class Native(unittest.TestCase):
    def test_runtime_setter_stores_the_option(self):
        src = body(read('engine/peanuts/rt/peanuts_rt.cpp'), 'void pn_rt_set_companion_ratio(int ratio) {')
        self.assertIn('SecondScreenOptions::companion_ratio.store', src)
        self.assertIn('SecondScreenOptions::companion_rearrange.store(ratio == 2', src)
        self.assertIn('void pn_rt_set_companion_ratio(int ratio);', read('engine/peanuts/rt/peanuts_rt.h'))

    def test_inline_stays_fit(self):
        # The runtime's own rule, kept: a panel drawn inline is Fit whatever the setting says
        self.assertIn('return is_inline ? CompanionRatio::Fit : Ratio();', read('engine/peanuts/rt/shim/video_core/dsmod/aux_routing.h'))

    def test_host_hook_and_launch_environment(self):
        c = read('engine/peanuts/peanuts.c')
        self.assertIn('void nxhost_peanuts_companion_ratio(int ratio) { pn_rt_set_companion_ratio(ratio == 1 || ratio == 2 ? ratio : 0); }', c)
        self.assertIn('!strcmp(e, "rearrange") ? 2', c)
        start = c[c.index('static void rt_start(void) {'):]
        # Set from the launch environment before the package is looked for, so before the runtime's first frame
        self.assertLess(start.index('getenv("PN_COMPANION_RATIO")'), start.index('rt_find_package(dir'))
        self.assertIn('nxhost_peanuts_companion_ratio(int ratio);', read('engine/peanuts/peanuts.h'))

    def test_jni(self):
        jni = read('engine/peanuts/peanuts_jni.c')
        self.assertIn('#pragma weak nxhost_peanuts_companion_ratio', jni)
        self.assertIn('Java_dev_peanuts_Bridge_companionRatio(JNIEnv *env, jclass cls, jint ratio)', jni)
        self.assertIn('public static native void companionRatio(int ratio);', read('app/src/main/java/dev/peanuts/Bridge.java'))


class Page(unittest.TestCase):
    def test_second_screen_only(self):
        pres = read('app/src/main/java/dev/peanuts/companion/CompanionPresentation.java')
        self.assertIn('page.secondScreen(Screens.ownScreen(outer, display));', pres)
        for other in ('CompanionDialog.java', 'CompanionScreen.java', 'CompanionBeside.java'):
            self.assertNotIn('secondScreen(', read('app/src/main/java/dev/peanuts/companion/' + other), other)
        page = read('app/src/main/java/dev/peanuts/companion/CompanionPage.java')
        self.assertIn('if (!secondScreen) return CompanionRatio.FIT;', page)

    def test_picture_and_touches_agree(self):
        page = read('app/src/main/java/dev/peanuts/companion/CompanionPage.java')
        self.assertIn('ImageView.ScaleType.FIT_XY : ImageView.ScaleType.FIT_CENTER', page)
        tell = body(page, 'private void tellPanel() {')
        self.assertLess(tell.index('Bridge.panel('), tell.index('Bridge.companionRatio(ratio)'))
        follow = body(page, 'private void followRatio() {')
        for s in ('image.setScaleType(scaleType(r));', 'crtKey = null;', 'panelSet = false;'):
            self.assertIn(s, follow, s)
        self.assertIn('followRatio(); tellPanel();', page)

    def test_beside_page_keeps_its_fit(self):
        # PageSurface (the page beside the game) fits the bitmap itself and is never stretched
        page = read('app/src/main/java/dev/peanuts/companion/CompanionPage.java')
        self.assertIn('float s = Math.min(w / (float) bw, h / (float) bh);', body(page, '        void paint() {'))

    def test_crt_follows_the_picture(self):
        crt = body(read('app/src/main/java/dev/peanuts/companion/CompanionCrt.java'), 'private static RectF picture(ImageView page) {')
        self.assertIn('ImageView.ScaleType.FIT_XY', crt)
        self.assertIn('CompanionRatio.picture(CompanionRatio.STRETCH', crt)

    def test_launch_environment(self):
        env = body(read('app/src/main/java/dev/peanuts/companion/Companion.java'), 'public static void env(')
        self.assertIn('env.add("PN_COMPANION_RATIO=" + CompanionRatio.value(ratio))', env)
        self.assertIn('hasSecondDisplay(c)', env)


class Rearrange(unittest.TestCase):
    RT = 'engine/peanuts/rt/mods/'

    def test_rules_are_tested(self):
        # The pure rules (mod_rearrange.h) have their own C++ test, run by ctest with the other host tests
        cm = read('engine/peanuts/rt/CMakeLists.txt')
        self.assertIn('add_executable(rearrange_test test/rearrange_test.cpp)', cm)
        self.assertIn('add_test(NAME rearrange_test COMMAND rearrange_test)', cm)

    def test_only_the_default_canvas(self):
        # Rearrange lays out the manifest's default canvas only: a package's own canvas_alt is put back to the authored rects before its swap
        red = read(self.RT + 'mod_redraw.cpp')
        swap = red[red.index('void ModRuntime::ApplyCanvasVariant(bool alt) {'):]
        self.assertLess(swap.index('RearrangePages(0);'), swap.index('std::swap(widget.rect, *widget.rect_alt);'))
        sel = red[red.index('CanvasChoice ModRuntime::SelectCanvas('):red.index('void ModRuntime::ApplyCanvasVariant(bool alt) {')]
        self.assertEqual(sel.count('UpdateRearrange(panel_w, panel_h, w, h)'), 2)
        self.assertIn('return CanvasChoice{manifest.canvas_alt_w, manifest.canvas_alt_h, true};', sel)

    def test_reload_forgets_it(self):
        man = read(self.RT + 'mod_manifest.cpp')
        for s in ('rearrange_w = 0;', 'rearrange_saved = {};', 'rearrange_pending_since = {};'):
            self.assertIn(s, man)

    def test_bound_positions_follow_their_column(self):
        # Every live x of an x_bind widget goes through ResolveBindX, which applies the page's column map
        for f, n in (('mod_ui_expand.cpp', 1), ('mod_nav.cpp', 0), ('mod_redraw.cpp', 0)):   # 1: ResolveBindX's own
            self.assertEqual(len(re.findall(r'ResolveBindOffset\(\w+\.rect\[0\]', read(self.RT + f))), n, f)
        self.assertIn('return widget.x_spread ? widget.x_spread->Map(x) : x;', read(self.RT + 'mod_ui_expand.cpp'))

    def test_drawn_as_fit(self):
        # The rearranged page has the screen's shape: the launcher draws it FIT_CENTER and the runtime maps touches as Fit
        page = read('app/src/main/java/dev/peanuts/companion/CompanionPage.java')
        self.assertIn('return ratio == CompanionRatio.STRETCH ? ImageView.ScaleType.FIT_XY : ImageView.ScaleType.FIT_CENTER;', page)
        self.assertIn('const auto value = ratio == 1 ? CompanionRatio::Stretch : CompanionRatio::Fit;', read('engine/peanuts/rt/peanuts_rt.cpp'))


class Settings(unittest.TestCase):
    def test_global_row(self):
        lib = read('app/src/main/java/dev/peanuts/ui/LibrarySettings.java')
        self.assertIn('"Companion ratio"', lib)
        self.assertIn('r("Companion ratio", "scale")', read('app/src/main/java/dev/peanuts/ui/SettingsSections.java'))
        self.assertIn('put(m, "Companion ratio",', read('app/src/main/java/dev/peanuts/ui/SettingsHelp.java'))

    def test_game_row(self):
        sec = read('app/src/main/java/dev/peanuts/settings/CompanionSection.java')
        self.assertIn('KEY_RATIO = "companion_ratio_"', sec)
        self.assertIn('"Use global setting (', sec)

    def test_read_across_processes(self):
        # The launcher's process writes the setting while the game's process reads it
        prefs = read('app/src/main/java/dev/peanuts/PeanutsPrefs.java')
        self.assertIn('getSharedPreferences("peanuts", Context.MODE_MULTI_PROCESS).getString("companion_ratio"', prefs)


if __name__ == '__main__':
    unittest.main()

package dev.peanuts.companion;

import android.app.Activity;
import android.graphics.Color;
import android.os.Bundle;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

/**
 * DUO: a black activity on the device's second screen, under the companion's Presentation (Companion.coverUp). Without it, Android's launcher stays the
 * resumed activity of that display behind the companion and keeps drawing and running: TotK Native, which shows its companion the same way, measured the
 * Retroid Pocket Duo with such a cover at 40 frames over 50 ms instead of 101 (24 windows of 300), and the launcher on the AYN Thor at 0.05 % of a core
 * instead of 27 %. With the cover the launcher is stopped.
 * <p>
 * The Presentation is a window above every activity of its display, so the companion's page and touches are unchanged: this window takes no touch. It can
 * take that display's focus, as CompanionScreen's does: a display whose front activity has no focusable window made Android hold its keys for 5 s and report
 * the app as not responding. The controller's keys and sticks that reach it go to the game, Back from that display's navigation bar is the game's Back, and
 * each time it is resumed the game's display takes the focus back (Companion.refocusGame). Companion starts and finishes it; Settings › Screens › Cover
 * the launcher turns it off.
 */
public final class CompanionCover extends Activity {
    static CompanionCover current;
    private boolean resumed;

    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (saved != null || !Companion.coverWanted(this)) { finish(); return; }   // a stale or restored start: the game ended, went away, or the companion moved
        current = this;
        Window w = getWindow();
        w.addFlags(WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE);
        // The display's system bars hidden, as CompanionScreen's window does: this is the focusable front window of its display, which decides them, and with
        // the bars shown the navigation bar's inset left a black bar under every companion on the Retroid Pocket Duo (the launcher it covers had hidden them)
        w.setDecorFitsSystemWindows(false);
        WindowManager.LayoutParams a = w.getAttributes();
        a.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        w.setAttributes(a);
        View black = new View(this);
        black.setBackgroundColor(Color.BLACK);
        black.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        setContentView(black);
        // After setContentView, as CompanionScreen: before it the window has no decor, and getInsetsController threw a NullPointerException on the Duo
        // (the app crashed each time the cover started). A failure here only leaves the bars as they are
        try {
            WindowInsetsController bars = w.getInsetsController();
            if (bars != null) {
                bars.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                bars.hide(WindowInsets.Type.systemBars());
            }
        } catch (RuntimeException e) { android.util.Log.w("peanuts", "launcher cover: the system bars stay: " + e); }
        overridePendingTransition(0, 0);
    }

    @Override protected void onResume() { super.onResume(); resumed = true; getWindow().getDecorView().post(Companion::refocusGame); }
    @Override protected void onPause() { resumed = false; super.onPause(); }
    @Override protected void onDestroy() {
        if (current == this) { current = null; Companion.coverGone(); }   // gone without close(): Home or Recents on its display (noHistory)
        super.onDestroy();
    }

    @Override public boolean dispatchKeyEvent(KeyEvent e) {
        switch (ScreenKeys.route(e.getKeyCode(), e.getSource(), e.getAction(), e.getFlags())) {
            case ScreenKeys.GAME: if (Companion.gameKey(e)) return true; break;
            case ScreenKeys.BACK: Companion.gameBack(); return true;
            case ScreenKeys.EAT: return true;
            default: break;
        }
        return super.dispatchKeyEvent(e);
    }

    @Override public boolean dispatchGenericMotionEvent(MotionEvent e) {
        if (ScreenKeys.joystick(e.getSource()) && Companion.gameMotion(e)) return true;
        return super.dispatchGenericMotionEvent(e);
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) getWindow().getDecorView().requestUnbufferedDispatch(InputDevice.SOURCE_CLASS_JOYSTICK);
    }

    /** Never finishes this activity: Companion does */
    @SuppressWarnings("deprecation")
    @Override public void onBackPressed() { Companion.gameBack(); }

    /** Up and resumed: the front activity of its display */
    static boolean inFront() { CompanionCover s = current; return s != null && s.resumed && !s.isFinishing(); }

    /** The display it is on, INVALID_DISPLAY when none is up */
    static int displayId() {
        CompanionCover s = current;
        android.view.Display d = s != null && !s.isFinishing() ? s.getDisplay() : null;
        return d != null ? d.getDisplayId() : android.view.Display.INVALID_DISPLAY;
    }

    static void close() {
        CompanionCover s = current;
        current = null;
        if (s != null && !s.isFinishing()) { s.finish(); s.overridePendingTransition(0, 0); }
    }
}

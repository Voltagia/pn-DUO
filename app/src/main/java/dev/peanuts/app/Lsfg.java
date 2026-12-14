package dev.peanuts.app;

import android.content.Context;
import android.content.SharedPreferences;
import android.net.Uri;
import android.view.View;
import android.widget.CheckBox;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.TextView;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.FileWriter;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.List;

/**
 * Frame generation: two engines and the settings. Lossless Scaling (LSFG) uses the user's own Lossless.dll, which is never part of the APK: the launcher looks for it in a
 * few known places on the phone's storage (it has All files access), takes the first it finds, and keeps a copy in the app's private files; the user can also pick it by
 * hand. The own engine runs the fork's own chain (engine/gfx/vk_android/fg) and needs no DLL. The host reads the copy (DM_LSFG_DLL) and the settings (DM_LSFG*, DM_FG_OWN),
 * and takes changes made while the game runs through Native.frameGenSet and Native.frameGenEngineSet.
 */
final class Lsfg {
    private Lsfg() {}

    /** The places looked in, in order; then the app's own folders */
    static final String[] KNOWN = {"/storage/emulated/0/Documents/Emulation/bios/Lossless.dll", "/storage/emulated/0/Switch2/Lossless.dll", "/storage/emulated/0/Download/Lossless.dll"};
    static final int[] MULTS = {2, 3, 4}, TARGETS = {0, 60, 90, 120}, FLOWS = {25, 50, 75, 100}, ENGINES = {1, 0};   // the engine: 1 own, 0 Lossless

    static File privateCopy(Context c) { return new File(c.getFilesDir(), "lsfg/Lossless.dll"); }

    private static SharedPreferences prefs(Context c) { return Prefs.of(c); }
    static boolean on(Context c) { return prefs(c).getBoolean("lsfg", false); }
    /** On or off for one game: its own (the game's page, the in-game panel), else Settings'. Only on / off is per game; the other three are for every game */
    static boolean on(Context c, String titleId) { return titleId == null ? on(c) : prefs(c).getBoolean(Prefs.gameKey("lsfg", titleId), on(c)); }
    static void on(Context c, String titleId, boolean v) { prefs(c).edit().putBoolean(titleId == null ? "lsfg" : Prefs.gameKey("lsfg", titleId), v).commit(); }
    static int engine(Context c) { return prefs(c).getInt("lsfg_engine", 0); }   // 0 Lossless, 1 own
    static boolean own(Context c) { return engine(c) == 1; }
    /** PEANUTS DUO: EmuFlow's newer anti-ghosting mix (DM_FG_GHOST, fg_generate.comp, from Emu-Native by Kenny-PR), for every game. Off by default: it reads the pictures more often, and its cost on the Duo is not measured yet */
    static boolean lessGhosting(Context c) { return prefs(c).getBoolean("fg_ghost", false); }
    private static void lessGhosting(Context c, boolean v) {
        prefs(c).edit().putBoolean("fg_ghost", v).commit();
        File ext = c.getExternalFilesDir(null);   // GameActivity's DM_CTL: <app files>/ctl.txt (only the running game reads it), as CrtFilter sends its choice
        if (ext == null) return;
        try (FileWriter w = new FileWriter(new File(ext, "ctl.txt"), true)) {
            w.write("env DM_FG_GHOST=" + (v ? 1 : 0) + "\n");
        } catch (IOException e) { android.util.Log.w("Lsfg", "Less ghosting applies at the next start: " + e.getMessage()); }
    }
    static int multiplier(Context c) { return prefs(c).getInt("lsfg_mult", 2); }
    static int target(Context c) { return prefs(c).getInt("lsfg_target", 0); }
    /** Motion estimation resolution, % of the picture: 50 by default (at 1280x720 on an Adreno 740, 3x at the game's own 33 fps where 100 % was not worth one
     *  generated frame). The old Auto (0) was the full size: read as 100 */
    static int flow(Context c) { int v = prefs(c).getInt("lsfg_flow", 50); return v <= 0 ? 100 : v; }

    /** Where the DLL in use came from (for the main screen and the log) */
    static String note = "";

    private static boolean looksLikeDll(File f) {
        if (!f.isFile() || f.length() < 100_000) return false;
        try (InputStream in = new FileInputStream(f)) { return in.read() == 'M' && in.read() == 'Z'; } catch (IOException | SecurityException e) { return false; }
    }

    private static void copy(InputStream in, File to) throws IOException {
        File dir = to.getParentFile();
        if (dir != null && !dir.isDirectory() && !dir.mkdirs()) throw new IOException("cannot create " + dir);
        File tmp = new File(to.getPath() + ".part");
        try (OutputStream out = new FileOutputStream(tmp)) {
            byte[] b = new byte[1 << 16]; int n;
            while ((n = in.read(b)) > 0) out.write(b, 0, n);
        }
        if (!tmp.renameTo(to)) throw new IOException("cannot replace " + to);
    }

    /** The DLL to use: the first known place that has one (copied into private files when the copy differs from it), else an earlier copy. Null = none. */
    static File find(Context c) {
        File copy = privateCopy(c);
        File ext = c.getExternalFilesDir(null);
        String[] where = ext != null ? new String[KNOWN.length + 1] : KNOWN;
        if (ext != null) { System.arraycopy(KNOWN, 0, where, 0, KNOWN.length); where[KNOWN.length] = new File(ext, "Lossless.dll").getPath(); }
        for (String p : where) {
            File f = new File(p);
            if (!looksLikeDll(f)) continue;
            try {
                if (!copy.isFile() || copy.length() != f.length() || copy.lastModified() != f.lastModified()) {
                    try (InputStream in = new FileInputStream(f)) { copy(in, copy); }
                    copy.setLastModified(f.lastModified());
                }
                note = "Lossless.dll from " + p;
                return copy;
            } catch (IOException | SecurityException e) {
                note = "Lossless.dll at " + p + " could not be copied: " + e.getMessage();
            }
        }
        if (looksLikeDll(copy)) { note = "Lossless.dll: the copy picked earlier"; return copy; }
        if (note.isEmpty() || !note.contains("could not")) note = "Lossless.dll not found (looked in Documents/Emulation/bios, Switch2, Download and the app's files)";
        return null;
    }

    /** The manual pick (the fallback when it is in none of the known places): copied into private files. Null = done, else the error. */
    static String install(Context c, Uri uri) {
        try (InputStream in = c.getContentResolver().openInputStream(uri)) {
            if (in == null) return "cannot open " + uri;
            copy(in, privateCopy(c));
        } catch (IOException | SecurityException e) { return e.getMessage(); }
        if (!looksLikeDll(privateCopy(c))) { privateCopy(c).delete(); return "that file is not a Windows DLL"; }
        note = "Lossless.dll: picked by hand";
        return null;
    }

    /** The host's switches for a run (env.txt lines come after these and win) */
    static void env(Context c, String titleId, List<String> env) {
        File dll = find(c);
        if (dll != null) env.add("DM_LSFG_DLL=" + dll.getPath());
        env.add("DM_LSFG=" + (on(c, titleId) ? 1 : 0));
        env.add("DM_FG_OWN=" + (own(c) ? 1 : 0));
        env.add("DM_FG_GHOST=" + (lessGhosting(c) ? 1 : 0));
        env.add("DM_LSFG_MULT=" + multiplier(c));
        env.add("DM_LSFG_TARGET=" + target(c));
        env.add("DM_LSFG_FLOW=" + flow(c));
    }

    private static RadioGroup choice(Context c, int[] values, int current, String[] labels, java.util.function.IntConsumer pick) {
        RadioGroup g = new RadioGroup(c);
        g.setOrientation(LinearLayout.HORIZONTAL);
        for (int i = 0; i < values.length; i++) {
            RadioButton b = new RadioButton(c);
            b.setText(labels[i]);
            b.setId(1000 + i);
            g.addView(b);
            if (values[i] == current) b.setChecked(true);
        }
        g.setOnCheckedChangeListener((gr, id) -> pick.accept(values[id - 1000]));
        return g;
    }

    /** The settings rows (main screen dialog and the in-game panel); apply runs after each change (in game: Native.frameGenSet and Native.frameGenEngineSet). titleId: the game whose own on / off the switch keeps (the in-game panel), null for Settings'. Returns the status line (null without LSFG in this build) */
    static TextView rows(Context c, LinearLayout box, String status, String titleId, Runnable apply) {
        TextView head = new TextView(c);
        head.setText("Frame generation");
        head.setPadding(0, 24, 0, 0);
        box.addView(head);
        if (!BuildConfig.NX_LSFG) { TextView t = new TextView(c); t.setText(dev.peanuts.smooth.DevView.panel(c, "Not in this build (built with -PnxLsfg=false)."));   /* PEANUTS: Developer view off: player words */ box.addView(t); return null; }
        // The options only where they apply: everything below the switch only with frame generation on; the motion
        // resolution and the mode only for the Lossless engine (the own engine has no flow setting: its motion search
        // runs at its own resolution); the frames per game frame only with a fixed rate (with a target the multiplier
        // follows the target). The target and the frames per game frame apply to both engines since stage 3, when
        // the own engine started generating.
        LinearLayout opts = new LinearLayout(c), fixed = new LinearLayout(c), lsfgOnly = new LinearLayout(c), ownOnly = new LinearLayout(c);
        opts.setOrientation(LinearLayout.VERTICAL); fixed.setOrientation(LinearLayout.VERTICAL); lsfgOnly.setOrientation(LinearLayout.VERTICAL); ownOnly.setOrientation(LinearLayout.VERTICAL);
        Runnable vis = () -> { opts.setVisibility(on(c, titleId) ? View.VISIBLE : View.GONE); fixed.setVisibility(target(c) == 0 ? View.VISIBLE : View.GONE); lsfgOnly.setVisibility(on(c, titleId) && engine(c) == 0 ? View.VISIBLE : View.GONE); ownOnly.setVisibility(own(c) ? View.VISIBLE : View.GONE); };
        CheckBox on = new CheckBox(c);
        on.setText("Frame generation");
        on.setChecked(on(c, titleId));
        on.setOnCheckedChangeListener((b, v) -> { on(c, titleId, v); vis.run(); apply.run(); });
        box.addView(on);
        if (titleId != null) { TextView own = new TextView(c); own.setText("On or off is kept for this game. The other choices count for every game."); own.setTextSize(12); box.addView(own); }
        TextView st = new TextView(c);
        st.setText(status);
        st.setTextSize(12);
        box.addView(st);
        TextView l0 = new TextView(c); l0.setText("Engine"); opts.addView(l0);
        opts.addView(choice(c, ENGINES, engine(c), new String[]{"EmuFlow", "Lossless"}, v -> { prefs(c).edit().putInt("lsfg_engine", v).commit(); vis.run(); apply.run(); }));
        TextView engineNote = new TextView(c);   // PEANUTS DUO: what each engine trades (owner, 2026-12-10)
        engineNote.setText("Lossless: better picture quality, at the cost of performance.\nEmuFlow: worse picture quality, but runs smoother.");
        engineNote.setTextSize(12);
        opts.addView(engineNote);
        CheckBox ghost = new CheckBox(c);   // PEANUTS DUO
        ghost.setText("Less ghosting (experimental)");
        ghost.setChecked(lessGhosting(c));
        ghost.setOnCheckedChangeListener((b, v) -> lessGhosting(c, v));
        ownOnly.addView(ghost);
        TextView ghostNote = new TextView(c);
        ghostNote.setText("Fewer double edges in fast motion, and the HUD stays sharper. May use more GPU. Counts for every game.");
        ghostNote.setTextSize(12);
        ownOnly.addView(ghostNote);
        opts.addView(ownOnly);
        TextView l2 =new TextView(c); l2.setText("Target frame rate"); opts.addView(l2);
        opts.addView(choice(c, TARGETS, target(c), new String[]{"Fixed", "60", "90", "120"}, v -> { prefs(c).edit().putInt("lsfg_target", v).commit(); vis.run(); apply.run(); }));
        TextView l1 = new TextView(c); l1.setText("Frames per game frame"); fixed.addView(l1);
        fixed.addView(choice(c, MULTS, multiplier(c), new String[]{"2x", "3x", "4x"}, v -> { prefs(c).edit().putInt("lsfg_mult", v).commit(); apply.run(); }));
        opts.addView(fixed);
        TextView l3 = new TextView(c); l3.setText("Motion estimation resolution (lower is faster)"); lsfgOnly.addView(l3);
        lsfgOnly.addView(choice(c, FLOWS, flow(c), new String[]{"25%", "50%", "75%", "100%"}, v -> { prefs(c).edit().putInt("lsfg_flow", v).commit(); apply.run(); }));
        TextView mode = new TextView(c);   // Eden ports only the performance shader set (lossless_dll.h PerformanceShader); the quality set would need its own chain
        mode.setText(dev.peanuts.smooth.DevView.panel(c, "Mode: performance (the only shader set Eden's LSFG uses)"));   // PEANUTS: Developer view off: player words
        mode.setTextSize(12);
        lsfgOnly.addView(mode);
        opts.addView(lsfgOnly);
        box.addView(opts);
        vis.run();
        return st;
    }

    static void push(Context c, String titleId) {
        boolean enabled = on(c, titleId);
        dev.peanuts.display.RunningDisplayMode.beforeFrameGeneration(c, enabled);   // PEANUTS: release the window request before enabling FG
        Native.frameGenEngineSet(own(c));
        Native.frameGenSet(enabled, multiplier(c), target(c), flow(c));
    }
}

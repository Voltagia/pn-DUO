package dev.peanuts.app;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/**
 * Frame generation's choice (Off, ZeroFG, LSFG; DUO: EmuFlow) in plain Java, so that the JVM test reads it (app/src/jvmtest's FrameGenChoiceJvmTest): the stored values, the words,
 * the host's switches for each, and the move from the older on / off switch. Lsfg keeps the preferences and the rows. ZeroFG needs nothing; LSFG needs the player's own
 * Lossless.dll and is never replaced by ZeroFG behind the player's back (DM_FG_BACKEND names the one chosen, vka_fg_backend.h). DUO: EmuFlow (Emu-Native's own shaders,
 * engine/gfx/vk_android/fg) needs nothing either and is in every build with frame generation; the host runs it only when it is chosen.
 */
final class FrameGenChoice {
    private FrameGenChoice() {}

    /** The stored values (KEY, and Prefs.gameKey(KEY, titleId) for a game's own). Never renumber them */
    static final int OFF = 0, ZEROFG = 1, LSFG = 2, EMUFLOW = 3;
    static final String KEY = "fg_choice";
    /** The older on / off switch ("lsfg", "lsfg@<title ID>"), moved to KEY once (migrate) */
    static final String OLD_KEY = "lsfg";
    /** DUO: the fork's older engine switch beside it (1: EmuFlow, 0: Lossless), moved with it (migrate) */
    static final String OLD_ENGINE_KEY = "lsfg_engine";

    /** The values offered, in the order shown: ZeroFG only in a build that has it (BuildConfig.NX_ZEROFG); EmuFlow last, in every build with frame generation */
    static int[] offered(boolean zerofgBuilt) { return zerofgBuilt ? new int[]{OFF, ZEROFG, LSFG, EMUFLOW} : new int[]{OFF, LSFG, EMUFLOW}; }

    /** The short name (Settings' row, the overlay) */
    static String name(int v) { return v == ZEROFG ? "ZeroFG" : v == LSFG ? "LSFG" : v == EMUFLOW ? "EmuFlow" : "Off"; }

    /** The words in a list of choices */
    static String label(int v) { return v == ZEROFG ? "ZeroFG (built in)" : v == LSFG ? "LSFG (needs your Lossless.dll)" : v == EMUFLOW ? "EmuFlow (built in)" : "Off"; }

    static String[] labels(boolean zerofgBuilt) {
        int[] o = offered(zerofgBuilt);
        String[] l = new String[o.length];
        for (int i = 0; i < o.length; i++) l[i] = label(o[i]);
        return l;
    }

    /** The place of a value in offered(); 0 (Off) when it is not offered */
    static int index(int v, boolean zerofgBuilt) {
        int[] o = offered(zerofgBuilt);
        for (int i = 0; i < o.length; i++) if (o[i] == v) return i;
        return 0;
    }

    /** A stored value as this build runs it: ZeroFG in a build without it is LSFG (that build's only generator, as before), anything unknown is Off */
    static int valid(int v, boolean zerofgBuilt) {
        if (v == ZEROFG) return zerofgBuilt ? ZEROFG : LSFG;
        return v == LSFG || v == EMUFLOW ? v : OFF;
    }

    /** DM_FG_BACKEND's value for a choice (vka_fg_backend.h); null for Off */
    static String backend(int v) { return v == ZEROFG ? "zerofg" : v == LSFG ? "lsfg" : v == EMUFLOW ? "emuflow" : null; }

    /** A host's answer to Native.frameGenBackend ("lsfg", "zerofg", "emuflow", "") as a name; null for none */
    static String running(String backend) { return "zerofg".equals(backend) ? "ZeroFG" : "lsfg".equals(backend) ? "LSFG" : "emuflow".equals(backend) ? "EmuFlow" : null; }

    /** The stats page's pill (GameControls.Host.frameGen): "FG off"; else the generator the host runs ("ZeroFG", "LSFG"; "FG" when it names none) with the target or
     *  the multiplier: "ZeroFG 2×", "LSFG 60", "FG 3×" */
    static String pill(boolean on, String running, int target, int multiplier) {
        if (!on) return "FG off";
        String n = running(running);
        return (n != null ? n : "FG") + " " + (target > 0 ? String.valueOf(target) : multiplier + "×");
    }

    /** The host's switches for a choice at a game's start: DM_LSFG (on or off for either generator) and, when on, DM_FG_BACKEND */
    static List<String> env(int v) {
        List<String> l = new ArrayList<>();
        l.add("DM_LSFG=" + (v == OFF ? 0 : 1));
        if (v != OFF) l.add("DM_FG_BACKEND=" + backend(v));
        return l;
    }

    /**
     * The move from the older on / off switch, once: on with a Lossless.dll becomes LSFG; on without one becomes ZeroFG (LSFG in a build without ZeroFG, which is what
     * that build ran); off stays Off. DUO: on with the fork's older engine switch at EmuFlow (OLD_ENGINE_KEY 1) becomes EmuFlow, which is what it ran. The global value and
     * each game's own move alike; a new value already stored wins. Returns the new values to write; the caller then removes oldKeys(all)
     */
    static Map<String, Integer> migrate(Map<String, ?> all, boolean dll, boolean zerofgBuilt) {
        Map<String, Integer> out = new LinkedHashMap<>();
        boolean emuflow = Integer.valueOf(1).equals(all.get(OLD_ENGINE_KEY));
        for (Map.Entry<String, ?> e : all.entrySet()) {
            String nk = newKey(e.getKey());
            if (nk == null || !(e.getValue() instanceof Boolean) || all.containsKey(nk)) continue;
            boolean on = (Boolean) e.getValue();
            out.put(nk, !on ? OFF : emuflow ? EMUFLOW : dll || !zerofgBuilt ? LSFG : ZEROFG);
        }
        return out;
    }

    /** The older switch's keys among all (DUO: and the fork's engine switch) */
    static List<String> oldKeys(Map<String, ?> all) {
        List<String> l = new ArrayList<>();
        for (String k : all.keySet()) if (newKey(k) != null || k.equals(OLD_ENGINE_KEY)) l.add(k);
        return l;
    }

    /** "lsfg" to KEY, "lsfg@<title ID>" to KEY + "@<title ID>"; null for any other key (lsfg_mult, lsfg_target, lsfg_flow stay as they are) */
    private static String newKey(String k) {
        if (k.equals(OLD_KEY)) return KEY;
        if (k.startsWith(OLD_KEY + "@")) return KEY + k.substring(OLD_KEY.length());
        return null;
    }
}

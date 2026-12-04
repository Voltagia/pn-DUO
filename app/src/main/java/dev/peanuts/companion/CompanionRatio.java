package dev.peanuts.companion;

/**
 * Companion ratio (Settings › Screens › Companion ratio, and a game's own choice in its Companion section): how a companion page whose shape differs from
 * the second screen's is drawn there. Fit keeps the page's shape, centred, with bars at its sides; Stretch fills the whole screen. A page made for the AYN
 * Thor's almost square bottom screen (1240 x 1080) fills a 4:3 bottom screen (1280 x 960) with Stretch instead of leaving a bar at each side. Rearrange has
 * the runtime lay the page out again in the screen's own shape (engine/peanuts/rt/mods/mod_rearrange.h: the extra width goes between its blocks of content, which
 * keep their size); the page it draws then has the screen's shape and is drawn and touched as with Fit.
 *
 * <p>Only the page on the device's own second screen follows the setting (CompanionPresentation). The page beside the game, the page over it and the page on
 * a TV or on the built-in screen are always Fit. The runtime maps touches with the same ratio the page is drawn with: CompanionPage tells it together with the
 * page's size (Bridge.companionRatio), and the launch environment's PN_COMPANION_RATIO gives it before the page shows (engine/peanuts/peanuts.c rt_start).
 *
 * <p>Plain Java, so the rules are tested on the JVM (CompanionRatioJvmTest).
 */
public final class CompanionRatio {
    private CompanionRatio() {}

    /** The ratios, as the runtime numbers them (VideoCore::DSMod::CompanionRatio in engine/peanuts/rt/shim/video_core/dsmod/aux_routing.h; REARRANGE is
     *  pn_rt_set_companion_ratio's 2, SecondScreenOptions::companion_rearrange) */
    public static final int FIT = 0, STRETCH = 1, REARRANGE = 2;

    /** The ratio a player who never chose one gets */
    public static final int DEFAULT = STRETCH;

    /** The stored values: the global setting is one of the ratios, a game's own choice is one of them or GLOBAL (follow the global setting) */
    public static final String FIT_VALUE = "fit", STRETCH_VALUE = "stretch", REARRANGE_VALUE = "rearrange", GLOBAL = "";

    /** A stored value as a ratio, or -1 when it names none (not set, GLOBAL, or something this version does not know) */
    public static int parse(String value) {
        if (FIT_VALUE.equals(value)) return FIT;
        if (STRETCH_VALUE.equals(value)) return STRETCH;
        if (REARRANGE_VALUE.equals(value)) return REARRANGE;
        return -1;
    }

    /** A ratio as its stored value */
    public static String value(int ratio) { return ratio == STRETCH ? STRETCH_VALUE : ratio == REARRANGE ? REARRANGE_VALUE : FIT_VALUE; }

    /** The ratio a game's page uses: the game's own choice when it made one, else the global setting, else DEFAULT */
    public static int resolve(String global, String game) {
        int own = parse(game);
        if (own >= 0) return own;
        int all = parse(global);
        return all >= 0 ? all : DEFAULT;
    }

    /** The ratio a page is drawn with: the setting on the device's own second screen, Fit anywhere else */
    public static int forPage(int setting, boolean secondScreen) { return secondScreen && (setting == STRETCH || setting == REARRANGE) ? setting : FIT; }

    /** The ratios in the order Settings lists them, which is their numbers */
    public static final int[] CHOICES = {FIT, STRETCH, REARRANGE};

    /** The setting's words in Settings, for the row's value and its choices */
    public static String label(int ratio) { return ratio == STRETCH ? "Stretch to screen" : ratio == REARRANGE ? "Rearrange for the screen" : "Fit (keep shape)"; }

    /** What the setting does, for the Settings row */
    public static String describe(int ratio) {
        if (ratio == STRETCH) return "Stretch to screen: a companion fills the second screen, also when it was made for another shape.";
        if (ratio == REARRANGE) return "Rearrange for the screen: a companion made for a narrower screen is laid out again to fill it, its parts moved apart, not stretched.";
        return "Fit (keep shape): a companion keeps its shape, with bars at its sides where the second screen's shape differs.";
    }

    /** All the labels, for a choice list */
    public static String[] labels() {
        String[] out = new String[CHOICES.length];
        for (int i = 0; i < out.length; i++) out[i] = label(CHOICES[i]);
        return out;
    }

    /**
     * Where a bw x bh page is drawn in a view's content box of w x h pixels, as {x, y, width, height} in content-box pixels: the whole box with Stretch
     * (ImageView's FIT_XY), else the page's shape scaled to fit and centred (FIT_CENTER; a rearranged page already has the box's shape, so it fills it). An empty
     * page or box gives the whole box.
     */
    public static float[] picture(int ratio, float w, float h, float bw, float bh) {
        if (ratio == STRETCH || w <= 0 || h <= 0 || bw <= 0 || bh <= 0) return new float[] {0, 0, Math.max(0, w), Math.max(0, h)};
        float s = Math.min(w / bw, h / bh);
        float dw = bw * s, dh = bh * s;
        return new float[] {(w - dw) / 2, (h - dh) / 2, dw, dh};
    }
}

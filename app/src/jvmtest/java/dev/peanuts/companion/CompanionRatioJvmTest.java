package dev.peanuts.companion;

/** CompanionRatio on the JVM (no argument; prints "ok" or throws) */
public final class CompanionRatioJvmTest {
    private static void eq(int got, int want, String what) {
        if (got != want) throw new AssertionError(what + ": got " + got + ", want " + want);
    }

    private static void near(float got, float want, float slack, String what) {
        if (Math.abs(got - want) > slack) throw new AssertionError(what + ": got " + got + ", want " + want);
    }

    /** The runtime's own Fit rect (FitCompanion in aux_routing.h), without its 2-pixel rule: {x, y, w, h} */
    private static long[] nativeFit(long fw, long fh, long cw, long ch) {
        long frame = fw * ch, canvas = fh * cw;
        if (frame == canvas) return new long[] {0, 0, fw, fh};
        if (frame > canvas) { long w = (canvas + ch / 2) / ch; return new long[] {(fw - w) / 2, 0, w, fh}; }
        long h = (frame + cw / 2) / cw;
        return new long[] {0, (fh - h) / 2, fw, h};
    }

    public static void main(String[] args) {
        // The numbers are the runtime's (CompanionRatio in aux_routing.h), and the default is Fit, as upstream has always drawn the page
        eq(CompanionRatio.FIT, 0, "Fit");
        eq(CompanionRatio.STRETCH, 1, "Stretch");
        eq(CompanionRatio.REARRANGE, 2, "Rearrange (pn_rt_set_companion_ratio's 2)");
        for (int i = 0; i < CompanionRatio.CHOICES.length; i++) eq(CompanionRatio.CHOICES[i], i, "Settings lists the ratios by number, choice " + i);

        // Stored values, both ways; anything else names no ratio
        eq(CompanionRatio.parse("fit"), CompanionRatio.FIT, "parse fit");
        eq(CompanionRatio.parse("stretch"), CompanionRatio.STRETCH, "parse stretch");
        eq(CompanionRatio.parse(""), -1, "parse global");
        eq(CompanionRatio.parse(null), -1, "parse null");
        eq(CompanionRatio.parse("zoom"), -1, "parse unknown");
        eq(CompanionRatio.parse(CompanionRatio.value(CompanionRatio.STRETCH)), CompanionRatio.STRETCH, "round trip stretch");
        eq(CompanionRatio.parse(CompanionRatio.value(CompanionRatio.FIT)), CompanionRatio.FIT, "round trip fit");
        eq(CompanionRatio.parse("rearrange"), CompanionRatio.REARRANGE, "parse rearrange");
        eq(CompanionRatio.parse(CompanionRatio.value(CompanionRatio.REARRANGE)), CompanionRatio.REARRANGE, "round trip rearrange");
        eq(CompanionRatio.resolve("fit", "rearrange"), CompanionRatio.REARRANGE, "game's Rearrange over global Fit");

        // A game's own choice wins; "Use global setting" follows the global one; nothing chosen anywhere is the default
        eq(CompanionRatio.resolve("stretch", "fit"), CompanionRatio.FIT, "game's Fit over global Stretch");
        eq(CompanionRatio.resolve("fit", "stretch"), CompanionRatio.STRETCH, "game's Stretch over global Fit");
        eq(CompanionRatio.resolve("stretch", CompanionRatio.GLOBAL), CompanionRatio.STRETCH, "global Stretch");
        eq(CompanionRatio.resolve("fit", null), CompanionRatio.FIT, "global Fit");
        eq(CompanionRatio.resolve(null, null), CompanionRatio.DEFAULT, "nothing chosen");
        eq(CompanionRatio.resolve("zoom", "zoom"), CompanionRatio.DEFAULT, "values this version does not know");

        // Only the page on the device's own second screen stretches: beside the game, over it, on a TV or on the built-in screen it is Fit
        eq(CompanionRatio.forPage(CompanionRatio.STRETCH, true), CompanionRatio.STRETCH, "second screen, Stretch");
        eq(CompanionRatio.forPage(CompanionRatio.STRETCH, false), CompanionRatio.FIT, "elsewhere, Stretch asked");
        eq(CompanionRatio.forPage(CompanionRatio.FIT, true), CompanionRatio.FIT, "second screen, Fit");
        eq(CompanionRatio.forPage(CompanionRatio.REARRANGE, true), CompanionRatio.REARRANGE, "second screen, Rearrange");
        eq(CompanionRatio.forPage(CompanionRatio.REARRANGE, false), CompanionRatio.FIT, "elsewhere, Rearrange asked");

        // A Thor page (1240x1080) on a 4:3 bottom screen (1280x960). Stretch: the whole screen, which is where the CRT filter draws too
        float[] s = CompanionRatio.picture(CompanionRatio.STRETCH, 1280, 960, 1240, 1080);
        near(s[0], 0, 0, "stretch x"); near(s[1], 0, 0, "stretch y"); near(s[2], 1280, 0, "stretch w"); near(s[3], 960, 0, "stretch h");
        // Fit: a bar at each side, the page's own shape, within a pixel of the rect the runtime maps touches through
        float[] f = CompanionRatio.picture(CompanionRatio.FIT, 1280, 960, 1240, 1080);
        long[] n = nativeFit(1280, 960, 1240, 1080);
        for (int k = 0; k < 4; k++) near(f[k], n[k], 1, "fit vs runtime, part " + k);
        near(f[1], 0, 0, "fit: no bar above");
        near(f[2] / f[3], 1240f / 1080f, 0.001f, "fit keeps the page's shape");
        // A page taller than the screen's shape: bars above and below
        f = CompanionRatio.picture(CompanionRatio.FIT, 1240, 1080, 1280, 720);
        n = nativeFit(1240, 1080, 1280, 720);
        for (int k = 0; k < 4; k++) near(f[k], n[k], 1, "letterbox vs runtime, part " + k);
        // The same shape: the whole screen either way
        f = CompanionRatio.picture(CompanionRatio.FIT, 2480, 2160, 1240, 1080);
        near(f[0], 0, 0, "same shape x"); near(f[2], 2480, 0.01f, "same shape w");
        // Rearrange: the runtime's page already has the screen's shape (1440 x 1080 on 1280 x 960), drawn as Fit, so it fills the screen with no bar
        f = CompanionRatio.picture(CompanionRatio.REARRANGE, 1280, 960, 1440, 1080);
        near(f[0], 0, 0.01f, "rearranged x"); near(f[1], 0, 0.01f, "rearranged y"); near(f[2], 1280, 0.01f, "rearranged w"); near(f[3], 960, 0.01f, "rearranged h");
        // Nothing to draw yet: the whole box, never a division by zero
        f = CompanionRatio.picture(CompanionRatio.FIT, 1280, 960, 0, 0);
        near(f[2], 1280, 0, "empty page");

        // The words in Settings
        if (!CompanionRatio.label(CompanionRatio.FIT).equals("Fit (keep shape)")) throw new AssertionError("Fit's label");
        if (!CompanionRatio.label(CompanionRatio.STRETCH).equals("Stretch to screen")) throw new AssertionError("Stretch's label");
        if (!CompanionRatio.label(CompanionRatio.REARRANGE).equals("Rearrange for the screen")) throw new AssertionError("Rearrange's label");
        if (CompanionRatio.labels().length != 3) throw new AssertionError("three choices");
        System.out.println("ok");
    }
}

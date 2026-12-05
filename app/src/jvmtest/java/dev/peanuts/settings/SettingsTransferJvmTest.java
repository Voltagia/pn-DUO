package dev.peanuts.settings;

import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.Map;
import java.util.Set;

/** SettingsTransfer on the JVM (no argument; prints "ok" or throws) */
public final class SettingsTransferJvmTest {
    private static void check(boolean ok, String what) { if (!ok) throw new AssertionError(what); }

    private static void refused(String json, String what) {
        try {
            SettingsTransfer.read(json);
        } catch (SettingsTransfer.NotSettings e) {
            check(e.getMessage() != null && !e.getMessage().isEmpty(), what + ": says why");
            return;
        }
        throw new AssertionError(what + ": was read");
    }

    public static void main(String[] args) throws Exception {
        Map<String, Map<String, Object>> files = new LinkedHashMap<>();
        Map<String, Object> peanuts = new LinkedHashMap<>();
        peanuts.put("on", true);
        peanuts.put("ratio", 2);
        peanuts.put("played", 1234567890123L);
        peanuts.put("scale", 1.5f);
        peanuts.put("tiny", 1.0E-5f);
        peanuts.put("odd", Float.NaN);
        peanuts.put("text", "a \"quoted\" line\nand a tab\t, a backslash \\, \u0001 and ünïcode ✓");
        peanuts.put("empty", "");
        peanuts.put("set", new LinkedHashSet<>(Arrays.asList("b", "a")));
        peanuts.put("api_token", "hidden");
        peanuts.put("Password", "hidden");
        files.put("peanuts", peanuts);
        Map<String, Object> launcher = new LinkedHashMap<>();
        launcher.put("gameKey(env,0100000000010000)", "PN_COMPANION_RATIO=rearrange");
        files.put("launcher", launcher);
        files.put("peanuts_update", new LinkedHashMap<>(Map.of("seen", "0.1.11")));
        files.put("picked", new LinkedHashMap<>(Map.of("x", "content://x")));
        files.put("WebViewChromiumPrefs", new LinkedHashMap<>(Map.of("x", 1)));
        files.put("com.google.android.gms.measurement", new LinkedHashMap<>(Map.of("x", 1)));
        files.put("empty_file", new LinkedHashMap<>());

        String json = SettingsTransfer.write(files, "dev.nxnative.android.peanutsstretch", "0.1.11", "2026-12-04T23:00:00+0100");
        check(!json.contains("hidden"), "secrets are left out");
        check(!json.contains("peanuts_update") && !json.contains("content://") && !json.contains("WebView") && !json.contains("com.google"),
                "state files, documents and others' files are left out");

        SettingsTransfer.Backup b = SettingsTransfer.read(json);
        check(b.app.equals("dev.nxnative.android.peanutsstretch") && b.appVersion.equals("0.1.11") && b.made.startsWith("2026-12-04"), "the header");
        check(b.files.keySet().equals(new LinkedHashSet<>(Arrays.asList("empty_file", "launcher", "peanuts"))), "the files kept: " + b.files.keySet());
        Map<String, Object> p = b.files.get("peanuts");
        check(Boolean.TRUE.equals(p.get("on")), "a boolean");
        check(Integer.valueOf(2).equals(p.get("ratio")), "an int stays an int");
        check(Long.valueOf(1234567890123L).equals(p.get("played")), "a long stays a long");
        check(Float.valueOf(1.5f).equals(p.get("scale")), "a float stays a float");
        check(Float.valueOf(1.0E-5f).equals(p.get("tiny")), "a small float, exactly");
        check(p.get("odd") instanceof Float && ((Float) p.get("odd")).isNaN(), "a float that is not a number");
        check(peanuts.get("text").equals(p.get("text")), "text, escaped and back");
        check("".equals(p.get("empty")), "an empty text");
        check(new LinkedHashSet<>(Arrays.asList("a", "b")).equals(p.get("set")) && p.get("set") instanceof Set, "a set of texts");
        check(!p.containsKey("api_token") && !p.containsKey("Password"), "no secret keys");
        check(b.keys() == 10, "count: " + b.keys());
        check("PN_COMPANION_RATIO=rearrange".equals(b.files.get("launcher").get("gameKey(env,0100000000010000)")), "a game's own settings");
        check(SettingsTransfer.write(Map.of(), "a", "1", "now").contains("\"files\": {}"), "no files at all");
        SettingsTransfer.read(SettingsTransfer.write(Map.of(), "a", "1", "now"));

        // Read back, written again: the same file
        Map<String, Map<String, Object>> again = new LinkedHashMap<>(b.files);
        check(SettingsTransfer.write(again, b.app, b.appVersion, b.made).equals(json), "written again, the same");

        // What is not an export is refused with a reason, never half read
        refused("", "an empty file");
        refused("PK\u0003\u0004", "a zip");
        refused("[]", "not an object");
        refused("{\"format\": \"other\", \"version\": 1, \"files\": {}}", "another format");
        refused("{\"format\": \"peanuts-settings\", \"version\": 2, \"files\": {}}", "a newer version");
        refused("{\"format\": \"peanuts-settings\", \"version\": 1}", "no files");
        refused(json.substring(0, json.length() / 2), "cut short");
        refused(json + "x", "more after the end");
        refused("{\"format\": \"peanuts-settings\", \"version\": 1, \"files\": {\"peanuts\": {\"k\": {\"t\": \"i\", \"v\": 3000000000}}}}", "an int too big");
        refused("{\"format\": \"peanuts-settings\", \"version\": 1, \"files\": {\"peanuts\": {\"k\": {\"t\": \"i\", \"v\": 1.5}}}}", "an int with a fraction");
        refused("{\"format\": \"peanuts-settings\", \"version\": 1, \"files\": {\"peanuts\": {\"k\": {\"t\": \"b\", \"v\": \"yes\"}}}}", "a boolean that is text");
        refused("{\"format\": \"peanuts-settings\", \"version\": 1, \"files\": {\"peanuts\": {\"k\": {\"t\": \"x\", \"v\": 1}}}}", "an unknown type");
        refused("{\"format\": \"peanuts-settings\", \"version\": 1, \"files\": {\"peanuts\": {\"k\": {\"t\": \"ss\", \"v\": [1]}}}}", "a set of numbers");
        String deep = "[".repeat(40) + "]".repeat(40);
        refused(deep, "nested too deep");

        // A file named in an export that names a path, or that the export never holds, is not written
        SettingsTransfer.Backup odd = SettingsTransfer.read("{\"format\": \"peanuts-settings\", \"version\": 1, \"files\": {\"../x\": {}, \"peanuts_update\": {}, \"ok\": {}}}");
        check(odd.files.keySet().equals(new LinkedHashSet<>(Arrays.asList("ok"))), "only safe names: " + odd.files.keySet());

        System.out.println("ok");
    }
}

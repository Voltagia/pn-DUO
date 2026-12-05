package dev.peanuts.settings;

import java.util.ArrayList;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;
import java.util.regex.Pattern;

/**
 * Export settings / Import settings (Settings › App › Backup; SettingsBackup is the screen): every settings file of the app (shared_prefs/*.xml), each
 * value with its type, as one JSON file the player keeps, and the same file read back. Plain Java, no Android: SettingsTransferJvmTest runs it on the JVM.
 *
 * What is left out: files that only record what the app was doing (an update it found, a build log, a game to return to, upgrades it has done), the
 * system's and libraries' own files, files that name content:// documents (their permissions do not come along), and any key whose name looks like a
 * secret. Keys and firmware are files, not settings, and never in it.
 */
public final class SettingsTransfer {
    public static final String FORMAT = "peanuts-settings";
    public static final int VERSION = 1;
    /** A settings file is at most this long to read back (a real one is a few kilobytes) */
    public static final int MAX_BYTES = 4 << 20;

    /** Settings files that only record state, not a choice of the player's */
    static final Set<String> SKIP_FILES = Collections.unmodifiableSet(new LinkedHashSet<>(java.util.Arrays.asList(
            "peanuts_update", "peanuts_buildlog", "peanuts_game_return", "peanuts_shader_upgrade", "peanuts_pack", "peanuts_drivers", "picked")));
    private static final Pattern SECRET = Pattern.compile("(?i).*(token|secret|password|passwd|cookie|credential|auth).*");
    private static final Pattern NAME = Pattern.compile("[A-Za-z0-9_.-]{1,100}");

    private SettingsTransfer() {}

    /** Whether the settings file of this name (without .xml) goes in the export, and is written on import */
    public static boolean keepsFile(String name) {
        if (name == null || !NAME.matcher(name).matches() || SKIP_FILES.contains(name)) return false;
        String n = name.toLowerCase(java.util.Locale.ROOT);
        return !(n.startsWith("com.") || n.startsWith("androidx") || n.startsWith("android") || n.contains("webview") || n.contains("firebase"));
    }

    /** Whether a key is kept: not one that looks like a secret */
    public static boolean keepsKey(String key) { return key != null && !SECRET.matcher(key).matches(); }

    /** The export: files → their values (SharedPreferences.getAll()), as JSON. Files and keys left out are dropped here. */
    public static String write(Map<String, ? extends Map<String, ?>> files, String app, String appVersion, String made) {
        StringBuilder b = new StringBuilder(4096);
        b.append("{\n  \"format\": ").append(str(FORMAT)).append(",\n  \"version\": ").append(VERSION)
                .append(",\n  \"app\": ").append(str(app)).append(",\n  \"appVersion\": ").append(str(appVersion))
                .append(",\n  \"made\": ").append(str(made)).append(",\n  \"files\": {");
        boolean firstFile = true;
        for (Map.Entry<String, ? extends Map<String, ?>> f : new TreeMap<>(files).entrySet()) {
            if (!keepsFile(f.getKey())) continue;
            b.append(firstFile ? "\n    " : ",\n    ").append(str(f.getKey())).append(": {");
            firstFile = false;
            boolean firstKey = true;
            for (Map.Entry<String, ?> e : new TreeMap<String, Object>(f.getValue()).entrySet()) {
                String v = value(e.getValue());
                if (v == null || !keepsKey(e.getKey())) continue;
                b.append(firstKey ? "\n      " : ",\n      ").append(str(e.getKey())).append(": ").append(v);
                firstKey = false;
            }
            b.append(firstKey ? "}" : "\n    }");
        }
        return b.append(firstFile ? "}\n}\n" : "\n  }\n}\n").toString();
    }

    /** {"t": type, "v": value}; null for a value SharedPreferences cannot hold */
    private static String value(Object v) {
        if (v instanceof Boolean) return "{\"t\": \"b\", \"v\": " + v + "}";
        if (v instanceof Integer) return "{\"t\": \"i\", \"v\": " + v + "}";
        if (v instanceof Long) return "{\"t\": \"l\", \"v\": " + v + "}";
        if (v instanceof Float) {
            float f = (Float) v;
            return Float.isFinite(f) ? "{\"t\": \"f\", \"v\": " + f + "}" : "{\"t\": \"f\", \"v\": " + str(Float.toString(f)) + "}";
        }
        if (v instanceof String) return "{\"t\": \"s\", \"v\": " + str((String) v) + "}";
        if (v instanceof Set) {
            List<String> s = new ArrayList<>();
            for (Object o : (Set<?>) v) if (o instanceof String) s.add((String) o);
            Collections.sort(s);
            StringBuilder b = new StringBuilder("{\"t\": \"ss\", \"v\": [");
            for (int i = 0; i < s.size(); i++) b.append(i == 0 ? "" : ", ").append(str(s.get(i)));
            return b.append("]}").toString();
        }
        return null;
    }

    static String str(String s) {
        if (s == null) return "null";
        StringBuilder b = new StringBuilder(s.length() + 2).append('"');
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            switch (c) {
                case '"': b.append("\\\""); break;
                case '\\': b.append("\\\\"); break;
                case '\n': b.append("\\n"); break;
                case '\r': b.append("\\r"); break;
                case '\t': b.append("\\t"); break;
                default:
                    if (c < 0x20 || c == 0x2028 || c == 0x2029) b.append(String.format(java.util.Locale.ROOT, "\\u%04x", (int) c));
                    else b.append(c);
            }
        }
        return b.append('"').toString();
    }

    /** What an export file holds, read back */
    public static final class Backup {
        public final String app, appVersion, made;
        /** file → key → value (Boolean, Integer, Long, Float, String or Set&lt;String&gt;), in the file's order */
        public final Map<String, Map<String, Object>> files;
        Backup(String app, String appVersion, String made, Map<String, Map<String, Object>> files) {
            this.app = app; this.appVersion = appVersion; this.made = made; this.files = files;
        }
        public int keys() { int n = 0; for (Map<String, Object> f : files.values()) n += f.size(); return n; }
    }

    /** Thrown for a file that is not an export of this app's settings; the message is for the player */
    public static final class NotSettings extends Exception {
        private static final long serialVersionUID = 1L;
        NotSettings(String why) { super(why); }
    }

    /** Reads an export back. Files and keys an export never holds are dropped, as on export. */
    public static Backup read(String json) throws NotSettings {
        if (json == null || json.length() > MAX_BYTES) throw new NotSettings("That file is too big to be a settings file.");
        Object root;
        try {
            Json p = new Json(json);
            root = p.any();
            p.end();
        } catch (IllegalArgumentException e) {
            throw new NotSettings("That file is not a settings file (" + e.getMessage() + ").");
        }
        if (!(root instanceof Map)) throw new NotSettings("That file is not a settings file.");
        Map<?, ?> r = (Map<?, ?>) root;
        if (!FORMAT.equals(r.get("format"))) throw new NotSettings("That file is not a Peanuts Native settings file.");
        Object ver = r.get("version");
        if (!(ver instanceof Number) || ((Number) ver).doubleValue() != VERSION)
            throw new NotSettings("That settings file is from a newer version of the app. Update the app first.");
        if (!(r.get("files") instanceof Map)) throw new NotSettings("That settings file holds no settings.");
        Map<String, Map<String, Object>> files = new LinkedHashMap<>();
        for (Map.Entry<?, ?> f : ((Map<?, ?>) r.get("files")).entrySet()) {
            String name = (String) f.getKey();
            if (!keepsFile(name) || !(f.getValue() instanceof Map)) continue;
            Map<String, Object> values = new LinkedHashMap<>();
            for (Map.Entry<?, ?> e : ((Map<?, ?>) f.getValue()).entrySet()) {
                String key = (String) e.getKey();
                if (!keepsKey(key)) continue;
                Object v = typed(e.getValue());
                if (v == null) throw new NotSettings("The setting \"" + key + "\" in that file is damaged.");
                values.put(key, v);
            }
            files.put(name, values);
        }
        return new Backup(text(r.get("app")), text(r.get("appVersion")), text(r.get("made")), files);
    }

    private static String text(Object o) { return o instanceof String ? (String) o : ""; }

    private static Object typed(Object o) {
        if (!(o instanceof Map)) return null;
        Object t = ((Map<?, ?>) o).get("t"), v = ((Map<?, ?>) o).get("v");
        if (!(t instanceof String)) return null;
        switch ((String) t) {
            case "b": return v instanceof Boolean ? v : null;
            case "i": return whole(v, Integer.MIN_VALUE, Integer.MAX_VALUE) ? (Object) Integer.valueOf((int) ((Number) v).longValue()) : null;
            case "l": return whole(v, Long.MIN_VALUE, Long.MAX_VALUE) ? (Object) ((Number) v).longValue() : null;
            case "f":
                if (v instanceof Number) return ((Number) v).floatValue();
                if (v instanceof String) try { return Float.parseFloat((String) v); } catch (NumberFormatException e) { return null; }
                return null;
            case "s": return v instanceof String ? v : null;
            case "ss":
                if (!(v instanceof List)) return null;
                Set<String> s = new LinkedHashSet<>();
                for (Object x : (List<?>) v) { if (!(x instanceof String)) return null; s.add((String) x); }
                return s;
            default: return null;
        }
    }

    private static boolean whole(Object v, long min, long max) {
        if (v instanceof Long) return (Long) v >= min && (Long) v <= max;
        return false;
    }

    /** A small JSON reader: objects (ordered), arrays, strings, true/false/null, numbers (Long when whole, else Double) */
    static final class Json {
        private final String s;
        private int i, depth;
        Json(String s) { this.s = s; }

        Object any() {
            space();
            if (i >= s.length()) throw new IllegalArgumentException("it ends too soon");
            char c = s.charAt(i);
            if (c == '{') return object();
            if (c == '[') return array();
            if (c == '"') return string();
            if (s.startsWith("true", i)) { i += 4; return Boolean.TRUE; }
            if (s.startsWith("false", i)) { i += 5; return Boolean.FALSE; }
            if (s.startsWith("null", i)) { i += 4; return null; }
            if (c == '-' || (c >= '0' && c <= '9')) return number();
            throw new IllegalArgumentException("unexpected '" + c + "' at " + i);
        }

        void end() { space(); if (i != s.length()) throw new IllegalArgumentException("more after the end at " + i); }

        private void space() { while (i < s.length() && (s.charAt(i) == ' ' || s.charAt(i) == '\n' || s.charAt(i) == '\r' || s.charAt(i) == '\t' || s.charAt(i) == '﻿')) i++; }

        private void expect(char c) {
            space();
            if (i >= s.length() || s.charAt(i) != c) throw new IllegalArgumentException("expected '" + c + "' at " + i);
            i++;
        }

        private Map<String, Object> object() {
            if (++depth > 16) throw new IllegalArgumentException("nested too deep");
            Map<String, Object> m = new LinkedHashMap<>();
            expect('{');
            space();
            if (i < s.length() && s.charAt(i) == '}') { i++; depth--; return m; }
            while (true) {
                space();
                if (i >= s.length() || s.charAt(i) != '"') throw new IllegalArgumentException("expected a name at " + i);
                String k = string();
                expect(':');
                m.put(k, any());
                space();
                if (i < s.length() && s.charAt(i) == ',') { i++; continue; }
                expect('}');
                depth--;
                return m;
            }
        }

        private List<Object> array() {
            if (++depth > 16) throw new IllegalArgumentException("nested too deep");
            List<Object> l = new ArrayList<>();
            expect('[');
            space();
            if (i < s.length() && s.charAt(i) == ']') { i++; depth--; return l; }
            while (true) {
                l.add(any());
                space();
                if (i < s.length() && s.charAt(i) == ',') { i++; continue; }
                expect(']');
                depth--;
                return l;
            }
        }

        private String string() {
            expect('"');
            StringBuilder b = new StringBuilder();
            while (true) {
                if (i >= s.length()) throw new IllegalArgumentException("a text never ends");
                char c = s.charAt(i++);
                if (c == '"') return b.toString();
                if (c != '\\') { b.append(c); continue; }
                if (i >= s.length()) throw new IllegalArgumentException("a text never ends");
                char e = s.charAt(i++);
                switch (e) {
                    case '"': b.append('"'); break;
                    case '\\': b.append('\\'); break;
                    case '/': b.append('/'); break;
                    case 'b': b.append('\b'); break;
                    case 'f': b.append('\f'); break;
                    case 'n': b.append('\n'); break;
                    case 'r': b.append('\r'); break;
                    case 't': b.append('\t'); break;
                    case 'u':
                        if (i + 4 > s.length()) throw new IllegalArgumentException("a bad \\u at " + i);
                        try { b.append((char) Integer.parseInt(s.substring(i, i + 4), 16)); } catch (NumberFormatException x) { throw new IllegalArgumentException("a bad \\u at " + i); }
                        i += 4;
                        break;
                    default: throw new IllegalArgumentException("a bad escape at " + i);
                }
            }
        }

        private Object number() {
            int start = i;
            if (s.charAt(i) == '-') i++;
            while (i < s.length() && "0123456789.eE+-".indexOf(s.charAt(i)) >= 0) i++;
            String n = s.substring(start, i);
            try {
                if (n.indexOf('.') < 0 && n.indexOf('e') < 0 && n.indexOf('E') < 0) return Long.parseLong(n);
                return Double.parseDouble(n);
            } catch (NumberFormatException e) {
                throw new IllegalArgumentException("a bad number at " + start);
            }
        }
    }
}

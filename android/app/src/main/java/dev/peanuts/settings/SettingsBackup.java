package dev.peanuts.settings;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.util.Log;
import android.widget.Toast;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.LinkedHashMap;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/**
 * Settings › App › Backup's Export settings and Import settings (SettingsTransfer is the file): a screen of its own that draws nothing but the system's
 * file picker and, for an import, one question, so MainActivity's picker results stay as they are. An import writes the values, then starts the app again,
 * every process of it, so nothing still holds the old ones.
 */
public final class SettingsBackup extends Activity {
    private static final String TAG = "peanuts.settings", EXTRA = "import";
    private static final int REQ_EXPORT = 1, REQ_IMPORT = 2;

    /** Opens the picker: a place to save the file, or the file to read */
    public static void start(Context c, boolean importing) {
        c.startActivity(new Intent(c, SettingsBackup.class).putExtra(EXTRA, importing));
    }

    @Override
    protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        if (saved != null) return;   // the picker is already open
        boolean importing = getIntent().getBooleanExtra(EXTRA, false);
        Intent i;
        if (importing) {
            i = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*")
                    .putExtra(Intent.EXTRA_MIME_TYPES, new String[] {"application/json", "text/plain", "application/octet-stream"});
        } else {
            String day = new SimpleDateFormat("yyyy-MM-dd", Locale.ROOT).format(new Date());
            i = new Intent(Intent.ACTION_CREATE_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("application/json")
                    .putExtra(Intent.EXTRA_TITLE, "PeanutsNative-settings-" + day + ".json");
        }
        try {
            startActivityForResult(i, importing ? REQ_IMPORT : REQ_EXPORT);
        } catch (RuntimeException e) {
            say("No file picker on this device.");
            finish();
        }
    }

    @Override
    protected void onActivityResult(int req, int result, Intent data) {
        super.onActivityResult(req, result, data);
        Uri uri = result == RESULT_OK && data != null ? data.getData() : null;
        if (uri == null) { finish(); return; }
        if (req == REQ_EXPORT) exportTo(uri);
        else if (req == REQ_IMPORT) importFrom(uri);
        else finish();
    }

    /** Every settings file of the app, as it is on disk now */
    @SuppressWarnings("deprecation")   // MODE_MULTI_PROCESS: read what the game's process wrote, as upstream's Prefs does
    private Map<String, Map<String, ?>> current() {
        Map<String, Map<String, ?>> out = new LinkedHashMap<>();
        File[] xml = new File(getApplicationInfo().dataDir, "shared_prefs").listFiles();
        if (xml == null) return out;
        for (File f : xml) {
            String n = f.getName();
            if (!n.endsWith(".xml")) continue;
            n = n.substring(0, n.length() - 4);
            if (SettingsTransfer.keepsFile(n)) out.put(n, getSharedPreferences(n, MODE_MULTI_PROCESS).getAll());
        }
        return out;
    }

    private void exportTo(Uri uri) {
        String made = new SimpleDateFormat("yyyy-MM-dd'T'HH:mm:ssZ", Locale.ROOT).format(new Date());
        String json = SettingsTransfer.write(current(), getPackageName(), dev.nxnative.android.BuildConfig.VERSION_NAME, made);
        try (OutputStream o = getContentResolver().openOutputStream(uri, "wt")) {
            if (o == null) throw new IOException("no stream");
            o.write(json.getBytes(StandardCharsets.UTF_8));
            say("Settings saved.");
        } catch (IOException | RuntimeException e) {
            Log.w(TAG, "export", e);
            say("Could not save the settings: " + e.getMessage());
        }
        finish();
    }

    private void importFrom(Uri uri) {
        SettingsTransfer.Backup b;
        try (InputStream in = getContentResolver().openInputStream(uri)) {
            if (in == null) throw new IOException("no stream");
            ByteArrayOutputStream buf = new ByteArrayOutputStream();
            byte[] chunk = new byte[16384];
            for (int n; (n = in.read(chunk)) > 0; ) {
                buf.write(chunk, 0, n);
                if (buf.size() > SettingsTransfer.MAX_BYTES) break;
            }
            b = SettingsTransfer.read(buf.toString(StandardCharsets.UTF_8.name()));
        } catch (SettingsTransfer.NotSettings e) {
            tell(e.getMessage());
            return;
        } catch (IOException | RuntimeException e) {
            Log.w(TAG, "import", e);
            tell("Could not read that file: " + e.getMessage());
            return;
        }
        if (b.files.isEmpty()) { tell("That settings file holds no settings."); return; }
        String from = b.made.length() >= 10 ? " saved on " + b.made.substring(0, 10) : "";
        String other = b.app.isEmpty() || b.app.equals(getPackageName()) ? "" : "\n\nIt was saved by another install (" + b.app + ").";
        new AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
                .setTitle("Import settings?")
                .setMessage("This replaces the app's settings and every game's own settings with the " + b.keys() + " in this file" + from + "." + other
                        + "\n\nYour games, saves, keys, firmware and drivers stay as they are. The app starts again when it is done.")
                .setPositiveButton("Import", (d, w) -> apply(b))
                .setNegativeButton("Cancel", (d, w) -> finish())
                .setOnCancelListener(d -> finish())
                .show();
    }

    @SuppressWarnings({"deprecation", "unchecked"})
    private void apply(SettingsTransfer.Backup b) {
        boolean ok = true;
        for (Map.Entry<String, Map<String, Object>> f : b.files.entrySet()) {
            SharedPreferences p = getSharedPreferences(f.getKey(), MODE_MULTI_PROCESS);
            SharedPreferences.Editor e = p.edit();
            for (String k : p.getAll().keySet()) if (SettingsTransfer.keepsKey(k)) e.remove(k);   // the file's settings become the export's; a secret stays
            for (Map.Entry<String, Object> v : f.getValue().entrySet()) {
                Object o = v.getValue();
                if (o instanceof Boolean) e.putBoolean(v.getKey(), (Boolean) o);
                else if (o instanceof Integer) e.putInt(v.getKey(), (Integer) o);
                else if (o instanceof Long) e.putLong(v.getKey(), (Long) o);
                else if (o instanceof Float) e.putFloat(v.getKey(), (Float) o);
                else if (o instanceof String) e.putString(v.getKey(), (String) o);
                else if (o instanceof Set) e.putStringSet(v.getKey(), (Set<String>) o);
            }
            ok &= e.commit();
        }
        if (!ok) { tell("Some settings could not be written. Try again."); return; }
        Toast.makeText(getApplicationContext(), "Settings imported. Starting again…", Toast.LENGTH_SHORT).show();
        restart();
    }

    /** Every other process of the app stopped, the app's start screen opened in a new task, and this process gone, so all of it reads the new settings */
    private void restart() {
        ActivityManager am = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
        if (am != null && am.getRunningAppProcesses() != null)
            for (ActivityManager.RunningAppProcessInfo p : am.getRunningAppProcesses())
                if (p.uid == Process.myUid() && p.pid != Process.myPid()) Process.killProcess(p.pid);
        Intent launch = getPackageManager().getLaunchIntentForPackage(getPackageName());
        if (launch != null) startActivity(Intent.makeRestartActivityTask(launch.getComponent()));
        finishAffinity();
        new Handler(Looper.getMainLooper()).postDelayed(() -> Process.killProcess(Process.myPid()), 400);
    }

    private void tell(String text) {
        new AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert).setTitle("Import settings").setMessage(text)
                .setPositiveButton(android.R.string.ok, (d, w) -> finish()).setOnCancelListener(d -> finish()).show();
    }

    private void say(String text) { Toast.makeText(getApplicationContext(), text, Toast.LENGTH_LONG).show(); }
}

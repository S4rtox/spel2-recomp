package com.spel2recomp.app;

import android.content.Context;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Properties;

/**
 * Cross-process-safe settings storage backed by filesDir/spel2_prefs.properties
 * with atomic temp-file rename so LauncherActivity (main process) and
 * GameActivity (:game process) always see consistent values.
 */
public final class AppPrefs {
    private static final String TAG = "spel2";
    private static final String FILE_NAME = "spel2_prefs.properties";

    public static final String KEY_TOUCH_MODE = "touch_mode";           // auto | on | off
    public static final String KEY_TOUCH_OPACITY = "touch_opacity";     // 15..100
    public static final String KEY_TOUCH_SCALE = "touch_scale";         // 60..150
    public static final String KEY_TOUCH_HAPTICS = "touch_haptics";     // true | false
    public static final String KEY_TOUCH_THEME = "touch_theme";         // sprites | vector | custom
    public static final String KEY_TOUCH_STICK_MODE = "touch_stick_mode"; // floating | fixed
    public static final String KEY_TOUCH_LAYOUT_V2 = "touch_layout_v2"; // legacy
    public static final String KEY_TOUCH_LAYOUT_V3 = "touch_layout_v3"; // serialized TouchLayout (LB=Run, RB=Door)
    public static final String KEY_DEBUG_LOGGING = "debug_logging";     // true | false (default from BuildConfig)
    public static final String KEY_DEADZONE_PCT = "deadzone_pct";       // 0..50
    public static final String KEY_VSYNC_MODE = "vsync_mode";           // auto | on | off
    public static final String KEY_SAFE_AREA_MODE = "safe_area_mode";   // full | safe
    public static final String KEY_RENDER_SCALE = "render_scale_mode";  // 720p | native
    public static final String KEY_PERF_OVERLAY = "perf_overlay_mode";  // off | fps | verbose

    public static final String KEY_POS_DPAD_X = "pos_dpad_x";
    public static final String KEY_POS_DPAD_Y = "pos_dpad_y";
    public static final String KEY_POS_ABXY_X = "pos_abxy_x";
    public static final String KEY_POS_ABXY_Y = "pos_abxy_y";
    public static final String KEY_POS_LB_X = "pos_lb_x";
    public static final String KEY_POS_LB_Y = "pos_lb_y";
    public static final String KEY_POS_RB_X = "pos_rb_x";
    public static final String KEY_POS_RB_Y = "pos_rb_y";
    public static final String KEY_POS_MENU_X = "pos_menu_x";
    public static final String KEY_POS_MENU_Y = "pos_menu_y";

    private final File file;
    private final Properties props = new Properties();

    public AppPrefs(Context ctx) {
        this.file = new File(ctx.getFilesDir(), FILE_NAME);
        reload();
    }

    public synchronized void reload() {
        props.clear();
        if (!file.isFile()) return;
        try (InputStream in = new FileInputStream(file)) {
            props.load(in);
        } catch (Exception e) {
            Log.w(TAG, "Failed to read " + file.getName() + ": " + e.getMessage());
        }
    }

    public synchronized void save() {
        File parent = file.getParentFile();
        if (parent != null) parent.mkdirs();
        File tmp = new File(file.getAbsolutePath() + ".tmp");
        try (OutputStream out = new FileOutputStream(tmp)) {
            props.store(out, "spel2-recomp preferences");
            out.flush();
        } catch (Exception e) {
            Log.w(TAG, "Failed to write " + tmp.getName() + ": " + e.getMessage());
            tmp.delete();
            return;
        }
        if (!tmp.renameTo(file)) {
            // Fallback replace if rename over existing fails on older FS.
            try (InputStream in = new FileInputStream(tmp);
                 OutputStream out = new FileOutputStream(file)) {
                byte[] buf = new byte[4096];
                int n;
                while ((n = in.read(buf)) >= 0) {
                    out.write(buf, 0, n);
                }
            } catch (Exception e) {
                Log.w(TAG, "Failed to replace " + file.getName() + ": " + e.getMessage());
            }
            tmp.delete();
        }
    }

    public synchronized String getString(String key, String def) {
        String v = props.getProperty(key);
        return (v == null || v.isEmpty()) ? def : v;
    }

    public synchronized void setString(String key, String val) {
        props.setProperty(key, val);
    }

    public synchronized int getInt(String key, int def, int min, int max) {
        String v = props.getProperty(key);
        if (v == null || v.isEmpty()) return def;
        try {
            return Math.max(min, Math.min(max, Integer.parseInt(v.trim())));
        } catch (NumberFormatException ignored) {
            return def;
        }
    }

    public synchronized void setInt(String key, int val) {
        props.setProperty(key, String.valueOf(val));
    }

    public synchronized float getFloat(String key, float def, float min, float max) {
        String v = props.getProperty(key);
        if (v == null || v.isEmpty()) return def;
        try {
            return Math.max(min, Math.min(max, Float.parseFloat(v.trim())));
        } catch (NumberFormatException ignored) {
            return def;
        }
    }

    public synchronized void setFloat(String key, float val) {
        props.setProperty(key, String.valueOf(val));
    }

    public synchronized boolean getBoolean(String key, boolean def) {
        String v = props.getProperty(key);
        if (v == null || v.isEmpty()) return def;
        return "true".equalsIgnoreCase(v.trim()) || "1".equals(v.trim());
    }

    public synchronized void setBoolean(String key, boolean val) {
        props.setProperty(key, val ? "true" : "false");
    }

    public String getTouchMode() {
        return getString(KEY_TOUCH_MODE, "auto");
    }

    public int getTouchOpacity() {
        return getInt(KEY_TOUCH_OPACITY, 75, 15, 100);
    }

    public int getTouchScale() {
        return getInt(KEY_TOUCH_SCALE, 100, 60, 150);
    }

    public boolean getTouchHaptics() {
        return getBoolean(KEY_TOUCH_HAPTICS, true);
    }

    public String getTouchTheme() {
        return getString(KEY_TOUCH_THEME, "sprites");
    }

    public String getTouchStickMode() {
        return getString(KEY_TOUCH_STICK_MODE, "floating");
    }

    public String getTouchLayoutRaw() {
        return getString(KEY_TOUCH_LAYOUT_V3, "");
    }

    public void setTouchLayoutRaw(String raw) {
        setString(KEY_TOUCH_LAYOUT_V3, raw != null ? raw : "");
    }

    public boolean getDebugLogging() {
        return getBoolean(KEY_DEBUG_LOGGING, BuildConfig.SPEL2_DEBUG_DEFAULT);
    }

    public int getDeadzonePercent() {
        return getInt(KEY_DEADZONE_PCT, 10, 0, 50);
    }

    public String getVsyncMode() {
        return getString(KEY_VSYNC_MODE, "auto");
    }

    public String getSafeAreaMode() {
        return getString(KEY_SAFE_AREA_MODE, "full");
    }

    public String getRenderScaleMode() {
        return getString(KEY_RENDER_SCALE, "720p");
    }

    public String getPerfOverlayMode() {
        return getString(KEY_PERF_OVERLAY, "off");
    }

    public synchronized void resetTouchLayout() {
        props.remove(KEY_TOUCH_LAYOUT_V3);
        props.remove(KEY_TOUCH_LAYOUT_V2);
        props.remove(KEY_POS_DPAD_X);
        props.remove(KEY_POS_DPAD_Y);
        props.remove(KEY_POS_ABXY_X);
        props.remove(KEY_POS_ABXY_Y);
        props.remove(KEY_POS_LB_X);
        props.remove(KEY_POS_LB_Y);
        props.remove(KEY_POS_RB_X);
        props.remove(KEY_POS_RB_Y);
        props.remove(KEY_POS_MENU_X);
        props.remove(KEY_POS_MENU_Y);
        save();
    }

    public static File getInternalSkinDir(Context ctx) {
        return new File(ctx.getFilesDir(), "touch_skin");
    }

    public static File getExternalSkinDir(Context ctx) {
        File ext = ctx.getExternalFilesDir(null);
        return ext != null ? new File(ext, "touch_skin") : null;
    }

    /**
     * Resolve Spelunky 2's savegame.sav location under SwARc's overlay data root.
     * Prefers existing savegame.sav (including nested Saves/<id>/savegame.sav),
     * otherwise returns the default target path for new imports.
     */
    public static File resolveSaveFile(Context ctx) {
        File installRoot = new File(ctx.getFilesDir(), "data/spel2/install");
        File savesDir = new File(installRoot, "Saves");
        File preferred = new File(savesDir, "savegame.sav");
        if (preferred.isFile()) return preferred;

        File nested = findSaveRecursive(savesDir, 2);
        if (nested != null) return nested;

        File direct = new File(installRoot, "savegame.sav");
        if (direct.isFile()) return direct;

        return preferred;
    }

    private static File findSaveRecursive(File dir, int depth) {
        if (dir == null || !dir.isDirectory() || depth < 0) return null;
        File[] list = dir.listFiles();
        if (list == null) return null;
        for (File f : list) {
            if (f.isFile() && "savegame.sav".equalsIgnoreCase(f.getName())) {
                return f;
            }
        }
        if (depth > 0) {
            for (File f : list) {
                if (f.isDirectory()) {
                    File found = findSaveRecursive(f, depth - 1);
                    if (found != null) return found;
                }
            }
        }
        return null;
    }
}

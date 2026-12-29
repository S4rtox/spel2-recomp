package com.spel2recomp.app;

import android.content.Context;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.hardware.input.InputManager;
import android.net.Uri;
import android.os.Bundle;
import android.os.Process;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.Display;
import android.view.DisplayCutout;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.widget.RelativeLayout;
import android.widget.TextView;
import android.widget.Toast;

import org.libsdl.app.SDLActivity;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.List;

/**
 * Runs the lifted game inside an isolated ":game" process so static state
 * starts clean on every launch and exits completely when finished (CelesteAndroid pattern).
 */
public class GameActivity extends SDLActivity implements InputManager.InputDeviceListener {
    private static final String TAG = "spel2";
    public static final String EXTRA_EXE_PATH = "exe_path";
    public static final String EXTRA_GAME_DIR = "game_dir";

    private static final int REQ_EXPORT_SAVE = 2001;
    private static final int REQ_IMPORT_SAVE = 2002;

    private String dxbcCachePath = "";
    private boolean fmodInitialized = false;
    private AppPrefs prefs;
    private TouchOverlayView touchOverlay;
    private TextView settingsButton;
    private InputManager inputManager;

    @Override
    protected String[] getLibraries() {
        List<String> libs = new ArrayList<>();
        libs.add("c++_shared");
        libs.add("SDL3");

        String nativeDir = getApplicationInfo().nativeLibraryDir;
        if (new File(nativeDir, "libfmod.so").isFile()
                && new File(nativeDir, "libfmodstudio.so").isFile()) {
            libs.add("fmod");
            libs.add("fmodstudio");
        } else {
            Log.w(TAG, "libfmod/libfmodstudio not bundled; fmod_bridge will run silent fallback");
        }

        libs.add("dxvk_dxgi");
        libs.add("dxvk_d3d11");
        libs.add("recomp_log");
        libs.add("recomp_base");
        libs.add("recomp_x87");
        libs.add("recomp_pe");
        libs.add("recomp_gfx");
        libs.add("recomp_x86");
        libs.add("recomp_win32");
        libs.add("recomp_ucrt");
        libs.add("spel2");
        return libs.toArray(new String[0]);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        prefs = new AppPrefs(this);
        dxbcCachePath = ensureDxbcCacheExtracted();
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        requestMaxRefreshRate();
        applySafeAreaMode();
        applyImmersiveMode();
        initFmod();
        syncNativeSettings();
        attachOverlayAndMenuButton();
        inputManager = (InputManager) getSystemService(Context.INPUT_SERVICE);
        updateTouchOverlayVisibility();
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (prefs != null) prefs.reload();
        syncNativeSettings();
        if (inputManager != null) {
            inputManager.registerInputDeviceListener(this, null);
        }
        updateTouchOverlayVisibility();
    }

    @Override
    protected void onPause() {
        if (inputManager != null) {
            inputManager.unregisterInputDeviceListener(this);
        }
        if (touchOverlay != null) {
            touchOverlay.clearInputs();
        }
        super.onPause();
    }

    @Override
    public void onInputDeviceAdded(int deviceId) {
        updateTouchOverlayVisibility();
    }

    @Override
    public void onInputDeviceRemoved(int deviceId) {
        updateTouchOverlayVisibility();
    }

    @Override
    public void onInputDeviceChanged(int deviceId) {
        updateTouchOverlayVisibility();
    }

    private void syncNativeSettings() {
        if (prefs == null) return;
        NativeBridge.setVsyncMode(prefs.getVsyncMode());
        NativeBridge.setDeadzonePercent(prefs.getDeadzonePercent());
    }

    private void attachOverlayAndMenuButton() {
        if (mLayout == null) return;
        final float d = getResources().getDisplayMetrics().density;

        touchOverlay = new TouchOverlayView(this, prefs);
        touchOverlay.setEditListener(() -> {
            if (settingsButton != null) settingsButton.setVisibility(View.VISIBLE);
            updateTouchOverlayVisibility();
        });
        RelativeLayout.LayoutParams overlayLp = new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT);
        mLayout.addView(touchOverlay, overlayLp);

        // Subtle translucent gear button in top-right corner
        settingsButton = new TextView(this);
        settingsButton.setText("\u2699");
        settingsButton.setTextSize(18f);
        settingsButton.setTextColor(Color.argb(190, 255, 255, 255));
        settingsButton.setGravity(Gravity.CENTER);
        GradientDrawable bg = new GradientDrawable();
        bg.setShape(GradientDrawable.OVAL);
        bg.setColor(Color.argb(95, 18, 22, 30));
        bg.setStroke(Math.max(1, Math.round(1.2f * d)), Color.argb(120, 235, 240, 250));
        settingsButton.setBackground(bg);
        int sz = Math.round(36 * d);
        RelativeLayout.LayoutParams btnLp = new RelativeLayout.LayoutParams(sz, sz);
        btnLp.addRule(RelativeLayout.ALIGN_PARENT_TOP);
        btnLp.addRule(RelativeLayout.ALIGN_PARENT_RIGHT);
        btnLp.topMargin = Math.round(10 * d);
        btnLp.rightMargin = Math.round(10 * d);
        settingsButton.setOnClickListener(v -> openSettingsDialog());
        mLayout.addView(settingsButton, btnLp);
    }

    private void openSettingsDialog() {
        if (touchOverlay != null) touchOverlay.clearInputs();
        SettingsDialog.show(this, prefs, true, new SettingsDialog.Callbacks() {
            @Override
            public void onSettingsChanged() {
                applySafeAreaMode();
                if (touchOverlay != null) touchOverlay.reloadPrefs();
                updateTouchOverlayVisibility();
            }

            @Override
            public void onRequestEditLayout() {
                if (touchOverlay == null) return;
                touchOverlay.setVisibility(View.VISIBLE);
                touchOverlay.reloadPrefs();
                touchOverlay.setEditMode(true);
                NativeBridge.setTouchEnabled(false);
                if (settingsButton != null) settingsButton.setVisibility(View.GONE);
            }

            @Override
            public void onRequestResetLayout() {
                if (touchOverlay != null) touchOverlay.resetLayout();
                Toast.makeText(GameActivity.this, "Touch layout reset", Toast.LENGTH_SHORT).show();
            }

            @Override
            public void onRequestExportSave() {
                launchSaveExport();
            }

            @Override
            public void onRequestImportSave() {
                launchSaveImport();
            }

            @Override
            public void onRequestOpenLauncher() {
                Intent intent = new Intent(GameActivity.this, LauncherActivity.class);
                intent.putExtra(LauncherActivity.EXTRA_OPEN_LAUNCHER, true);
                intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TOP);
                startActivity(intent);
                finish();
            }
        });
    }

    private boolean isPhysicalGamepadConnected() {
        int[] ids = InputDevice.getDeviceIds();
        for (int id : ids) {
            InputDevice dev = InputDevice.getDevice(id);
            if (dev == null || dev.isVirtual()) continue;
            int src = dev.getSources();
            if ((src & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                    || (src & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK) {
                return true;
            }
        }
        return NativeBridge.hasPhysicalGamepad();
    }

    private void updateTouchOverlayVisibility() {
        if (touchOverlay == null) return;
        if (touchOverlay.isEditMode()) {
            touchOverlay.setVisibility(View.VISIBLE);
            NativeBridge.setTouchEnabled(false);
            return;
        }
        String mode = prefs.getTouchMode();
        boolean show;
        if ("on".equalsIgnoreCase(mode)) {
            show = true;
        } else if ("off".equalsIgnoreCase(mode)) {
            show = false;
        } else {
            show = !isPhysicalGamepadConnected();
        }
        touchOverlay.setVisibility(show ? View.VISIBLE : View.GONE);
        if (!show) {
            touchOverlay.clearInputs();
        }
        NativeBridge.setTouchEnabled(show);
    }

    private void applySafeAreaMode() {
        boolean safe = "safe".equalsIgnoreCase(prefs.getSafeAreaMode());
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.layoutInDisplayCutoutMode = safe
                ? WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_NEVER
                : WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        getWindow().setAttributes(lp);

        if (mLayout != null) {
            if (safe) {
                WindowInsets insets = getWindow().getDecorView().getRootWindowInsets();
                DisplayCutout cutout = (insets != null) ? insets.getDisplayCutout() : null;
                if (cutout != null) {
                    mLayout.setPadding(cutout.getSafeInsetLeft(), cutout.getSafeInsetTop(),
                            cutout.getSafeInsetRight(), cutout.getSafeInsetBottom());
                }
            } else {
                mLayout.setPadding(0, 0, 0, 0);
            }
        }
    }

    private void launchSaveExport() {
        File save = AppPrefs.resolveSaveFile(this);
        if (!save.isFile()) {
            Toast.makeText(this, "No savegame.sav found to export", Toast.LENGTH_SHORT).show();
            return;
        }
        Intent intent = new Intent(Intent.ACTION_CREATE_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("application/octet-stream");
        intent.putExtra(Intent.EXTRA_TITLE, "savegame.sav");
        startActivityForResult(intent, REQ_EXPORT_SAVE);
    }

    private void launchSaveImport() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        startActivityForResult(intent, REQ_IMPORT_SAVE);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (resultCode != RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData();
        if (requestCode == REQ_EXPORT_SAVE) {
            exportSaveToUri(this, uri);
        } else if (requestCode == REQ_IMPORT_SAVE) {
            importSaveFromUri(this, uri, true);
        }
    }

    static void exportSaveToUri(Context ctx, Uri uri) {
        File src = AppPrefs.resolveSaveFile(ctx);
        if (!src.isFile()) {
            Toast.makeText(ctx, "No savegame.sav found", Toast.LENGTH_SHORT).show();
            return;
        }
        try (InputStream in = new FileInputStream(src);
             OutputStream out = ctx.getContentResolver().openOutputStream(uri)) {
            if (out == null) throw new IllegalStateException("Cannot open destination");
            byte[] buf = new byte[16 * 1024];
            int n;
            while ((n = in.read(buf)) >= 0) {
                out.write(buf, 0, n);
            }
            Toast.makeText(ctx, "Exported savegame.sav (" + src.length() + " bytes)", Toast.LENGTH_SHORT).show();
        } catch (Exception e) {
            Log.e(TAG, "Save export failed", e);
            Toast.makeText(ctx, "Export failed: " + e.getMessage(), Toast.LENGTH_LONG).show();
        }
    }

    static void importSaveFromUri(Context ctx, Uri uri, boolean inGame) {
        File dst = AppPrefs.resolveSaveFile(ctx);
        File parent = dst.getParentFile();
        if (parent != null) parent.mkdirs();
        if (dst.isFile()) {
            File bak = new File(dst.getAbsolutePath() + ".bak");
            try (InputStream in = new FileInputStream(dst);
                 OutputStream out = new FileOutputStream(bak)) {
                byte[] buf = new byte[16 * 1024];
                int n;
                while ((n = in.read(buf)) >= 0) out.write(buf, 0, n);
            } catch (Exception ignored) {}
        }
        File tmp = new File(dst.getAbsolutePath() + ".tmp");
        try (InputStream in = ctx.getContentResolver().openInputStream(uri);
             OutputStream out = new FileOutputStream(tmp)) {
            if (in == null) throw new IllegalStateException("Cannot open source");
            byte[] buf = new byte[16 * 1024];
            int n;
            while ((n = in.read(buf)) >= 0) out.write(buf, 0, n);
            if (tmp.length() == 0) throw new IllegalArgumentException("Selected file is empty");
        } catch (Exception e) {
            tmp.delete();
            Log.e(TAG, "Save import failed", e);
            Toast.makeText(ctx, "Import failed: " + e.getMessage(), Toast.LENGTH_LONG).show();
            return;
        }
        if (dst.exists()) dst.delete();
        if (!tmp.renameTo(dst)) {
            Toast.makeText(ctx, "Failed to finalize imported save", Toast.LENGTH_LONG).show();
            return;
        }
        String msg = inGame
                ? "Imported savegame.sav. Restart game to load it."
                : "Imported savegame.sav (" + dst.length() + " bytes)";
        Toast.makeText(ctx, msg, Toast.LENGTH_LONG).show();
    }

    private void requestMaxRefreshRate() {
        try {
            WindowManager wm = getWindowManager();
            if (wm == null) return;
            Display disp = wm.getDefaultDisplay();
            if (disp == null) return;
            Display.Mode cur = disp.getMode();
            Display.Mode best = cur;
            for (Display.Mode m : disp.getSupportedModes()) {
                if (m.getPhysicalWidth() == cur.getPhysicalWidth()
                        && m.getPhysicalHeight() == cur.getPhysicalHeight()
                        && m.getRefreshRate() > best.getRefreshRate()) {
                    best = m;
                }
            }
            if (best != null && best.getModeId() != cur.getModeId()) {
                WindowManager.LayoutParams lp = getWindow().getAttributes();
                lp.preferredDisplayModeId = best.getModeId();
                getWindow().setAttributes(lp);
                Log.i(TAG, "Requested display mode " + best.getPhysicalWidth() + "x"
                        + best.getPhysicalHeight() + "@" + best.getRefreshRate() + "Hz");
            }
        } catch (Throwable t) {
            Log.w(TAG, "Failed to request max refresh rate: " + t.getMessage());
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            applyImmersiveMode();
        }
    }

    private void applyImmersiveMode() {
        View decor = getWindow().getDecorView();
        decor.setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                        | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                        | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                        | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                        | View.SYSTEM_UI_FLAG_FULLSCREEN);
    }

    private void initFmod() {
        try {
            Class<?> fmodCls = Class.forName("org.fmod.FMOD");
            Method initMethod = fmodCls.getMethod("init", Context.class);
            initMethod.invoke(null, this);
            fmodInitialized = true;
            Log.i(TAG, "org.fmod.FMOD.init() succeeded");
        } catch (Throwable t) {
            Log.w(TAG, "org.fmod.FMOD.init() unavailable: " + t.getMessage());
        }
    }

    private void closeFmod() {
        if (!fmodInitialized) return;
        try {
            Class<?> fmodCls = Class.forName("org.fmod.FMOD");
            Method closeMethod = fmodCls.getMethod("close");
            closeMethod.invoke(null);
        } catch (Throwable t) {
            Log.w(TAG, "org.fmod.FMOD.close() failed: " + t.getMessage());
        }
        fmodInitialized = false;
    }

    private String ensureDxbcCacheExtracted() {
        File outFile = new File(getFilesDir(), "dxbc_cache.bin");
        try {
            long assetLen = -1;
            try (InputStream probe = getAssets().open("dxbc_cache.bin")) {
                assetLen = probe.available();
            }
            long pkgUpdateTime = 0;
            try {
                pkgUpdateTime = getPackageManager().getPackageInfo(getPackageName(), 0).lastUpdateTime;
            } catch (Throwable ignored) {}
            if (outFile.isFile() && outFile.length() > 0
                    && (assetLen <= 0 || outFile.length() == assetLen)
                    && outFile.lastModified() >= pkgUpdateTime) {
                return outFile.getAbsolutePath();
            }
            try (InputStream in = getAssets().open("dxbc_cache.bin");
                 OutputStream out = new FileOutputStream(outFile)) {
                byte[] buf = new byte[64 * 1024];
                int n;
                while ((n = in.read(buf)) >= 0) {
                    out.write(buf, 0, n);
                }
            }
            Log.i(TAG, "Extracted dxbc_cache.bin (" + outFile.length() + " bytes) to " + outFile.getAbsolutePath());
        } catch (Exception e) {
            Log.e(TAG, "Failed to extract assets/dxbc_cache.bin", e);
        }
        return outFile.getAbsolutePath();
    }

    /**
     * Route physical keyboard Esc and fallback Back keys directly to SDL as Escape
     * instead of letting Android finish the Activity (CelesteAndroid fix).
     * System Back gesture/button opens the native Settings dialog (or exits edit mode).
     */
    @Override
    public boolean dispatchKeyEvent(KeyEvent e) {
        if (e != null && (e.getKeyCode() == KeyEvent.KEYCODE_ESCAPE || isKeyboardBack(e))) {
            if (e.getAction() == KeyEvent.ACTION_DOWN) {
                onNativeKeyDown(KeyEvent.KEYCODE_ESCAPE);
            } else if (e.getAction() == KeyEvent.ACTION_UP) {
                onNativeKeyUp(KeyEvent.KEYCODE_ESCAPE);
            }
            return true;
        }
        if (e != null && e.getKeyCode() == KeyEvent.KEYCODE_BACK && e.getAction() == KeyEvent.ACTION_UP) {
            if (touchOverlay != null && touchOverlay.isEditMode()) {
                touchOverlay.setEditMode(false);
                if (settingsButton != null) settingsButton.setVisibility(View.VISIBLE);
                updateTouchOverlayVisibility();
                return true;
            }
            openSettingsDialog();
            return true;
        }
        return super.dispatchKeyEvent(e);
    }

    private static boolean isKeyboardBack(KeyEvent e) {
        if (e.getKeyCode() != KeyEvent.KEYCODE_BACK) return false;
        if ((e.getFlags() & KeyEvent.FLAG_FALLBACK) != 0) return true;
        InputDevice device = e.getDevice();
        return device != null
                && !device.isVirtual()
                && device.getKeyboardType() == InputDevice.KEYBOARD_TYPE_ALPHABETIC
                && (e.getSource() & InputDevice.SOURCE_GAMEPAD) != InputDevice.SOURCE_GAMEPAD;
    }

    @Override
    protected String[] getArguments() {
        String exePath = getIntent().getStringExtra(EXTRA_EXE_PATH);
        String gameDir = getIntent().getStringExtra(EXTRA_GAME_DIR);
        if (exePath == null || exePath.isEmpty()) {
            File extDir = getExternalFilesDir(null);
            exePath = (extDir != null ? new File(extDir, "Spel2.exe") : new File(new File(getFilesDir(), "game"), "Spel2.exe")).getAbsolutePath();
        }
        if (gameDir == null || gameDir.isEmpty()) {
            File parent = new File(exePath).getParentFile();
            gameDir = parent != null ? parent.getAbsolutePath() : getFilesDir().getAbsolutePath();
        }
        File dataDir = new File(getFilesDir(), "data");
        dataDir.mkdirs();

        if (prefs == null) prefs = new AppPrefs(this);
        boolean wantNative = "native".equalsIgnoreCase(prefs.getRenderScaleMode());

        int targetW = 1280;
        int targetH = 720;
        try {
            DisplayMetrics dm = new DisplayMetrics();
            WindowManager wm = getWindowManager();
            if (wm != null) {
                Display disp = wm.getDefaultDisplay();
                if (disp != null) {
                    disp.getRealMetrics(dm);
                    int realW = Math.max(dm.widthPixels, dm.heightPixels);
                    int realH = Math.min(dm.widthPixels, dm.heightPixels);
                    if (wantNative && realW > 0 && realH > 0) {
                        targetW = realW & ~1;
                        targetH = realH & ~1;
                    } else if (realH > 720) {
                        targetH = 720;
                        targetW = ((int) Math.round((double) realW * 720.0 / (double) realH)) & ~1;
                    } else if (realW > 0 && realH > 0) {
                        targetW = realW;
                        targetH = realH;
                    }
                }
            }
        } catch (Throwable t) {
            Log.w(TAG, "Failed to query real display metrics, defaulting to 1280x720", t);
        }

        return new String[] {
                "--game-dir", gameDir,
                "--exe", exePath,
                "--data-dir", dataDir.getAbsolutePath(),
                "--dxbc-cache", dxbcCachePath,
                "--desktop", targetW + "x" + targetH,
                "--vsync", prefs.getVsyncMode(),
                "--deadzone", String.valueOf(prefs.getDeadzonePercent())
        };
    }

    @Override
    protected void onDestroy() {
        closeFmod();
        super.onDestroy();
        if (isFinishing()) {
            Process.killProcess(Process.myPid());
        }
    }
}

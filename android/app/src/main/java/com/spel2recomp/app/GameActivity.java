package com.spel2recomp.app;

import android.content.Context;
import android.os.Bundle;
import android.os.Process;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.Display;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.View;
import android.view.WindowManager;

import org.libsdl.app.SDLActivity;

import java.io.File;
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
public class GameActivity extends SDLActivity {
    private static final String TAG = "spel2";
    public static final String EXTRA_EXE_PATH = "exe_path";
    public static final String EXTRA_GAME_DIR = "game_dir";

    private String dxbcCachePath = "";
    private boolean fmodInitialized = false;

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
        dxbcCachePath = ensureDxbcCacheExtracted();
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        requestMaxRefreshRate();
        applyImmersiveMode();
        initFmod();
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

        // Default to 720p height at the phone's native landscape aspect ratio
        // (e.g. 2756x1268 -> 1564x720) so Mali-G720 avoids running Spelunky 2's
        // 21 full-screen render targets at 3.5 MP.
        int scaledW = 1280;
        int scaledH = 720;
        try {
            DisplayMetrics dm = new DisplayMetrics();
            WindowManager wm = getWindowManager();
            if (wm != null) {
                Display disp = wm.getDefaultDisplay();
                if (disp != null) {
                    disp.getRealMetrics(dm);
                    int realW = Math.max(dm.widthPixels, dm.heightPixels);
                    int realH = Math.min(dm.widthPixels, dm.heightPixels);
                    if (realH > 720) {
                        scaledH = 720;
                        scaledW = ((int) Math.round((double) realW * 720.0 / (double) realH)) & ~1;
                    } else if (realW > 0 && realH > 0) {
                        scaledW = realW;
                        scaledH = realH;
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
                "--desktop", scaledW + "x" + scaledH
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

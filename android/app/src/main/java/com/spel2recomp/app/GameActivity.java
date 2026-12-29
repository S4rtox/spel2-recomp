package com.spel2recomp.app;

import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.hardware.input.InputManager;
import android.net.Uri;
import android.os.Bundle;
import android.os.Process;
import android.provider.DocumentsContract;
import android.util.DisplayMetrics;
import android.util.Log;
import android.view.Display;
import android.view.DisplayCutout;
import android.view.Gravity;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.SurfaceHolder;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.RelativeLayout;
import android.widget.TextView;
import android.widget.Toast;

import com.spel2recomp.app.TouchLayout.ControlType;
import com.spel2recomp.app.TouchLayout.TouchControl;

import org.libsdl.app.SDLActivity;
import org.libsdl.app.SDLSurface;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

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
    private static final int REQ_IMPORT_SKIN_DIR = 2003;

    private static final String[] NON_GAMEPAD_NAME_TOKENS = {
            "fingerprint", "fpc", "goodix", "uinput", "touchscreen", "fts_ts",
            "xiaomi_touch", "mtk-tpd", "mtk-kpd", "gpio", "pwrkey", "sensor",
            "accelerometer", "gyroscope", "earpiece", "headset", "hdmi", "avr", "virtual"
    };

    private static final int[] GAMEPAD_PROBE_KEYS = {
            KeyEvent.KEYCODE_BUTTON_A,
            KeyEvent.KEYCODE_BUTTON_B,
            KeyEvent.KEYCODE_BUTTON_X,
            KeyEvent.KEYCODE_BUTTON_Y,
            KeyEvent.KEYCODE_BUTTON_L1,
            KeyEvent.KEYCODE_BUTTON_R1,
            KeyEvent.KEYCODE_BUTTON_START,
            KeyEvent.KEYCODE_BUTTON_1,
            KeyEvent.KEYCODE_BUTTON_2
    };

    private String dxbcCachePath = "";
    private boolean fmodInitialized = false;
    private AppPrefs prefs;
    private TouchIconRenderer iconRenderer;
    private TouchOverlayView touchOverlay;
    private ImageView settingsButton;
    private TextView perfOverlayView;
    private RelativeLayout splashOverlay;
    private boolean splashDismissed = false;
    private final Runnable dismissSplashRunnable = this::dismissSplashOverlay;
    private LinearLayout editorToolbar;
    private TextView editorSelLabel;
    private TextView editorToggleBtn;
    private TextView editorDupBtn;
    private TextView editorDelBtn;
    private InputManager inputManager;
    private volatile boolean nativeGamepadConnected = false;
    private boolean activityResumed = false;
    private boolean debugLogging = false;
    private boolean loggedGamepadState = false;
    private boolean lastAndroidGamepadState = false;
    private boolean lastNativeGamepadState = false;
    private final Runnable recheckGamepadRunnable = this::updateTouchOverlayVisibility;
    private final Runnable perfOverlayRunnable = new Runnable() {
        @Override
        public void run() {
            if (!activityResumed || perfOverlayView == null || prefs == null) return;
            String mode = prefs.getPerfOverlayMode();
            if ("off".equalsIgnoreCase(mode)) {
                perfOverlayView.setVisibility(View.GONE);
                NativeBridge.getPerfOverlayText("off");
                return;
            }
            String txt = NativeBridge.getPerfOverlayText(mode);
            if (!txt.isEmpty()) {
                perfOverlayView.setText(txt);
                perfOverlayView.setVisibility(View.VISIBLE);
            }
            if (mLayout != null) {
                mLayout.postDelayed(this, 500L);
            }
        }
    };

    private static final class GameSdlSurface extends SDLSurface {
        GameSdlSurface(Context context) {
            super(context);
        }

        @Override
        public void surfaceCreated(SurfaceHolder holder) {
            super.surfaceCreated(holder);
        }

        @Override
        public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
            if (width > 0 && height > 0) {
                // Bump DXVK surface epoch BEFORE super.surfaceChanged resumes SDLThread.
                NativeBridge.setSurfaceActive(true);
            }
            super.surfaceChanged(holder, format, width, height);
        }

        @Override
        public void surfaceDestroyed(SurfaceHolder holder) {
            // Stop DXVK Present BEFORE SDL releases ANativeWindow.
            NativeBridge.setSurfaceActive(false);
            super.surfaceDestroyed(holder);
        }
    }

    @Override
    protected SDLSurface createSDLSurface(Context context) {
        return new GameSdlSurface(context);
    }

    private boolean hasNativeLibrary(String libName) {
        ClassLoader cl = getClassLoader();
        if (cl instanceof dalvik.system.BaseDexClassLoader) {
            if (((dalvik.system.BaseDexClassLoader) cl).findLibrary(libName) != null) {
                return true;
            }
        }
        String nativeDir = getApplicationInfo().nativeLibraryDir;
        return nativeDir != null && new File(nativeDir, "lib" + libName + ".so").isFile();
    }

    @Override
    protected String[] getLibraries() {
        List<String> libs = new ArrayList<>();
        libs.add("c++_shared");
        libs.add("SDL3");

        if (hasNativeLibrary("fmod") && hasNativeLibrary("fmodstudio")) {
            libs.add("fmod");
            libs.add("fmodstudio");
        } else if (debugLogging) {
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
        debugLogging = prefs.getDebugLogging();
        dxbcCachePath = ensureDxbcCacheExtracted();
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        requestMaxRefreshRate();
        applySafeAreaMode();
        applyImmersiveMode();
        initFmod();
        syncNativeSettings();
        NativeBridge.registerActivity(this);
        attachOverlayAndMenuButton();
        attachStartupSplash();
        inputManager = (InputManager) getSystemService(Context.INPUT_SERVICE);
        updateTouchOverlayVisibility();
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        applyImmersiveMode();
    }

    @Override
    protected void onResume() {
        super.onResume();
        applyImmersiveMode();
        activityResumed = true;
        NativeBridge.setAudioSuspended(false);
        if (prefs != null) prefs.reload();
        syncNativeSettings();
        if (inputManager != null) {
            inputManager.registerInputDeviceListener(this, null);
        }
        updateTouchOverlayVisibility();
        updatePerfOverlaySchedule();
    }

    @Override
    protected void onPause() {
        activityResumed = false;
        NativeBridge.setAudioSuspended(true);
        if (mLayout != null) {
            mLayout.removeCallbacks(recheckGamepadRunnable);
            mLayout.removeCallbacks(perfOverlayRunnable);
        }
        if (inputManager != null) {
            inputManager.unregisterInputDeviceListener(this);
        }
        if (touchOverlay != null) {
            touchOverlay.clearInputs();
        }
        super.onPause();
    }

    @Override
    protected void onStop() {
        NativeBridge.setAudioSuspended(true);
        super.onStop();
    }

    /**
     * Called via JNI (from SDL3 RefreshPadsLocked) whenever physical gamepad presence flips.
     */
    public void onNativeGamepadStateChanged(final boolean connected) {
        nativeGamepadConnected = connected;
        runOnUiThread(() -> {
            nativeGamepadConnected = connected;
            updateTouchOverlayVisibility();
        });
    }

    @Override
    public void onInputDeviceAdded(int deviceId) {
        scheduleGamepadRecheck();
    }

    @Override
    public void onInputDeviceRemoved(int deviceId) {
        scheduleGamepadRecheck();
    }

    @Override
    public void onInputDeviceChanged(int deviceId) {
        scheduleGamepadRecheck();
    }

    private void scheduleGamepadRecheck() {
        updateTouchOverlayVisibility();
        if (mLayout != null) {
            mLayout.removeCallbacks(recheckGamepadRunnable);
            mLayout.postDelayed(recheckGamepadRunnable, 650L);
        }
    }

    private void syncNativeSettings() {
        if (prefs == null) return;
        NativeBridge.setVsyncMode(prefs.getVsyncMode());
        NativeBridge.setDeadzonePercent(prefs.getDeadzonePercent());
    }

    private void attachOverlayAndMenuButton() {
        if (mLayout == null) return;
        final float d = getResources().getDisplayMetrics().density;

        iconRenderer = new TouchIconRenderer(this);
        touchOverlay = new TouchOverlayView(this, prefs, iconRenderer);
        touchOverlay.setEditListener(new TouchOverlayView.EditListener() {
            @Override
            public void onEditFinished() {
                exitEditModeUi();
            }

            @Override
            public void onSelectionChanged(TouchControl selected) {
                refreshEditorToolbar(selected);
            }
        });
        RelativeLayout.LayoutParams overlayLp = new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT);
        mLayout.addView(touchOverlay, overlayLp);

        // Thematic carved-stone & brushed-gold settings medallion in top-right corner
        int sz = Math.round(44 * d);
        settingsButton = new ImageView(this);
        settingsButton.setScaleType(ImageView.ScaleType.FIT_CENTER);
        settingsButton.setImageBitmap(iconRenderer.renderSettingsMedallion(sz));
        settingsButton.setAlpha(0.84f);
        RelativeLayout.LayoutParams btnLp = new RelativeLayout.LayoutParams(sz, sz);
        btnLp.addRule(RelativeLayout.ALIGN_PARENT_TOP);
        btnLp.addRule(RelativeLayout.ALIGN_PARENT_RIGHT);
        btnLp.topMargin = Math.round(10 * d);
        btnLp.rightMargin = Math.round(10 * d);
        settingsButton.setOnClickListener(v -> openSettingsDialog());
        mLayout.addView(settingsButton, btnLp);

        // Compact native editor toolbar (View.GONE during gameplay)
        editorToolbar = buildEditorToolbar(d);
        editorToolbar.setVisibility(View.GONE);
        RelativeLayout.LayoutParams barLp = new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        barLp.addRule(RelativeLayout.ALIGN_PARENT_TOP);
        barLp.addRule(RelativeLayout.CENTER_HORIZONTAL);
        barLp.topMargin = Math.round(10 * d);
        mLayout.addView(editorToolbar, barLp);

        // Lightweight top-left FPS / Verbose stats HUD (View.GONE when off)
        perfOverlayView = new TextView(this);
        perfOverlayView.setTypeface(Typeface.MONOSPACE);
        perfOverlayView.setTextSize(11f);
        perfOverlayView.setTextColor(Color.rgb(248, 232, 196));
        perfOverlayView.setPadding(Math.round(8 * d), Math.round(5 * d), Math.round(8 * d), Math.round(5 * d));
        perfOverlayView.setFocusable(false);
        perfOverlayView.setClickable(false);
        GradientDrawable hudBg = new GradientDrawable();
        hudBg.setCornerRadius(8 * d);
        hudBg.setColor(0xAA14110E);
        hudBg.setStroke(Math.max(1, Math.round(1f * d)), 0x66DAAC52);
        perfOverlayView.setBackground(hudBg);
        perfOverlayView.setVisibility(View.GONE);
        RelativeLayout.LayoutParams hudLp = new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        hudLp.addRule(RelativeLayout.ALIGN_PARENT_TOP);
        hudLp.addRule(RelativeLayout.ALIGN_PARENT_LEFT);
        hudLp.topMargin = Math.round(10 * d);
        hudLp.leftMargin = Math.round(10 * d);
        mLayout.addView(perfOverlayView, hudLp);
    }

    private void attachStartupSplash() {
        if (mLayout == null) return;
        final float d = getResources().getDisplayMetrics().density;
        int pad = Math.round(28 * d);

        splashOverlay = new RelativeLayout(this);
        splashOverlay.setBackgroundColor(Color.parseColor("#0C0B0A"));
        splashOverlay.setClickable(true);
        splashOverlay.setFocusable(false);
        splashOverlay.setPadding(pad, pad, pad, pad);

        LinearLayout center = new LinearLayout(this);
        center.setOrientation(LinearLayout.VERTICAL);
        center.setGravity(Gravity.CENTER);

        TextView badge = new TextView(this);
        badge.setText("OFFICIAL DOWNLOAD");
        badge.setTextSize(12f);
        badge.setTypeface(Typeface.DEFAULT_BOLD);
        badge.setLetterSpacing(0.12f);
        badge.setTextColor(Color.parseColor("#E6B85C"));
        badge.setGravity(Gravity.CENTER);
        center.addView(badge);

        TextView repo = new TextView(this);
        repo.setText("github.com/S4rtox/spel2-recomp");
        repo.setTextSize(20f);
        repo.setTypeface(Typeface.DEFAULT_BOLD);
        repo.setTextColor(Color.WHITE);
        repo.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams repoLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        repoLp.topMargin = Math.round(6 * d);
        center.addView(repo, repoLp);

        TextView safety = new TextView(this);
        safety.setText("Free & open-source (BYOC).\nNever pay for this port or trust third-party pre-bundled APKs.");
        safety.setTextSize(14f);
        safety.setTextColor(Color.parseColor("#D6DCE8"));
        safety.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams safetyLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        safetyLp.topMargin = Math.round(10 * d);
        center.addView(safety, safetyLp);

        TextView hint = new TextView(this);
        hint.setText("Tap anywhere or press any button to skip");
        hint.setTextSize(12f);
        hint.setTextColor(Color.parseColor("#8C95A6"));
        hint.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams hintLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        hintLp.topMargin = Math.round(20 * d);
        center.addView(hint, hintLp);

        RelativeLayout.LayoutParams centerLp = new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        centerLp.addRule(RelativeLayout.CENTER_IN_PARENT);
        splashOverlay.addView(center, centerLp);

        TextView legal = new TextView(this);
        legal.setText("Unofficial community builder. Not affiliated with Mossmouth, BlitWorks, Valve, or Firelight Technologies.\nRequires your own legal copy of Spelunky 2 and official FMOD SDK. Do not redistribute built APKs.");
        legal.setTextSize(10.5f);
        legal.setTextColor(Color.parseColor("#7A8291"));
        legal.setGravity(Gravity.CENTER);
        RelativeLayout.LayoutParams legalLp = new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        legalLp.addRule(RelativeLayout.ALIGN_PARENT_BOTTOM);
        legalLp.addRule(RelativeLayout.CENTER_HORIZONTAL);
        legalLp.bottomMargin = Math.round(6 * d);
        splashOverlay.addView(legal, legalLp);

        RelativeLayout.LayoutParams overlayLp = new RelativeLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT);
        mLayout.addView(splashOverlay, overlayLp);

        splashOverlay.setOnClickListener(v -> dismissSplashOverlay());
        mLayout.postDelayed(dismissSplashRunnable, 3200L);
    }

    private void dismissSplashOverlay() {
        if (splashDismissed || splashOverlay == null) return;
        splashDismissed = true;
        if (mLayout != null) {
            mLayout.removeCallbacks(dismissSplashRunnable);
        }
        final RelativeLayout overlay = splashOverlay;
        overlay.setOnClickListener(null);
        overlay.animate()
                .alpha(0f)
                .setDuration(300L)
                .withEndAction(() -> {
                    if (mLayout != null) {
                        mLayout.removeView(overlay);
                    }
                    if (splashOverlay == overlay) {
                        splashOverlay = null;
                    }
                })
                .start();
    }

    private void updatePerfOverlaySchedule() {
        if (mLayout == null || perfOverlayView == null || prefs == null) return;
        mLayout.removeCallbacks(perfOverlayRunnable);
        String mode = prefs.getPerfOverlayMode();
        if ("off".equalsIgnoreCase(mode)) {
            perfOverlayView.setVisibility(View.GONE);
            NativeBridge.getPerfOverlayText("off");
            return;
        }
        if (activityResumed) {
            mLayout.post(perfOverlayRunnable);
        }
    }

    private void refreshSettingsMedallion() {
        if (settingsButton == null || iconRenderer == null) return;
        int sz = settingsButton.getLayoutParams() != null
                ? settingsButton.getLayoutParams().width
                : Math.round(44 * getResources().getDisplayMetrics().density);
        settingsButton.setImageBitmap(iconRenderer.renderSettingsMedallion(Math.max(48, sz)));
    }

    private LinearLayout buildEditorToolbar(final float d) {
        LinearLayout bar = new LinearLayout(this);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        int hPad = Math.round(8 * d);
        int vPad = Math.round(5 * d);
        bar.setPadding(hPad, vPad, hPad, vPad);

        GradientDrawable bg = new GradientDrawable();
        bg.setCornerRadius(14 * d);
        bg.setColor(Color.argb(232, 24, 19, 14));
        bg.setStroke(Math.max(1, Math.round(1.5f * d)), Color.rgb(218, 174, 82));
        bar.setBackground(bg);

        editorSelLabel = makeToolbarText(d, "Jump 118%", Color.rgb(248, 224, 158));
        editorSelLabel.setPadding(Math.round(6 * d), 0, Math.round(8 * d), 0);
        bar.addView(editorSelLabel);

        bar.addView(makeToolbarBtn(d, "\u2212", false, v -> {
            if (touchOverlay != null) touchOverlay.adjustSelectedSize(-0.08f);
        }));
        bar.addView(makeToolbarBtn(d, "+", false, v -> {
            if (touchOverlay != null) touchOverlay.adjustSelectedSize(0.08f);
        }));

        editorDupBtn = makeToolbarBtn(d, "Dup", false, v -> {
            if (touchOverlay != null) touchOverlay.duplicateSelected();
        });
        bar.addView(editorDupBtn);

        bar.addView(makeToolbarBtn(d, "+ Add", false, v -> showAddControlDialog()));

        editorToggleBtn = makeToolbarBtn(d, "Toggle", false, v -> {
            if (touchOverlay != null) touchOverlay.toggleSelectedLatchMode();
        });
        bar.addView(editorToggleBtn);

        editorDelBtn = makeToolbarBtn(d, "Del", false, v -> {
            if (touchOverlay != null) touchOverlay.deleteSelected();
        });
        bar.addView(editorDelBtn);

        bar.addView(makeToolbarBtn(d, "Reset", false, v -> {
            if (touchOverlay != null) touchOverlay.resetLayout();
        }));

        bar.addView(makeToolbarBtn(d, "Done", true, v -> {
            if (touchOverlay != null) touchOverlay.setEditMode(false);
            exitEditModeUi();
        }));
        return bar;
    }

    private TextView makeToolbarText(float d, String text, int color) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextSize(12f);
        tv.setTextColor(color);
        return tv;
    }

    private TextView makeToolbarBtn(float d, String label, boolean primary, View.OnClickListener onClick) {
        TextView tv = new TextView(this);
        tv.setText(label);
        tv.setTextSize(12f);
        tv.setGravity(Gravity.CENTER);
        tv.setTextColor(primary ? Color.rgb(24, 18, 10) : Color.rgb(248, 232, 196));
        int hp = Math.round(9 * d);
        int vp = Math.round(6 * d);
        tv.setPadding(hp, vp, hp, vp);

        GradientDrawable bg = new GradientDrawable();
        bg.setCornerRadius(8 * d);
        bg.setColor(primary ? Color.rgb(232, 184, 72) : Color.rgb(48, 38, 28));
        bg.setStroke(Math.max(1, Math.round(1f * d)),
                primary ? Color.rgb(255, 226, 140) : Color.rgb(168, 132, 62));
        tv.setBackground(bg);

        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.leftMargin = Math.round(4 * d);
        tv.setLayoutParams(lp);
        tv.setOnClickListener(onClick);
        return tv;
    }

    private void refreshEditorToolbar(TouchControl sel) {
        if (editorToolbar == null) return;
        final float d = getResources().getDisplayMetrics().density;
        if (sel == null) {
            editorSelLabel.setText("Tap a control");
            editorDupBtn.setEnabled(false);
            editorToggleBtn.setEnabled(false);
            editorDelBtn.setEnabled(false);
            return;
        }
        int pct = Math.round(sel.sizeScale * 100f);
        editorSelLabel.setText(sel.type.displayName + " " + pct + "%");
        boolean isStick = (sel.type == ControlType.STICK);
        editorDupBtn.setEnabled(!isStick);
        editorDupBtn.setAlpha(isStick ? 0.4f : 1.0f);
        editorToggleBtn.setEnabled(!isStick);
        editorToggleBtn.setAlpha(isStick ? 0.4f : 1.0f);
        editorDelBtn.setEnabled(!isStick);
        editorDelBtn.setAlpha(isStick ? 0.4f : 1.0f);

        GradientDrawable tBg = new GradientDrawable();
        tBg.setCornerRadius(8 * d);
        if (!isStick && sel.toggleMode) {
            tBg.setColor(Color.rgb(52, 136, 92));
            tBg.setStroke(Math.max(1, Math.round(1.2f * d)), Color.rgb(138, 238, 184));
        } else {
            tBg.setColor(Color.rgb(48, 38, 28));
            tBg.setStroke(Math.max(1, Math.round(1f * d)), Color.rgb(168, 132, 62));
        }
        editorToggleBtn.setBackground(tBg);
    }

    private void showAddControlDialog() {
        final List<ControlType> addable = new ArrayList<>();
        for (ControlType t : ControlType.values()) {
            if (t != ControlType.STICK) addable.add(t);
        }
        String[] labels = new String[addable.size()];
        for (int i = 0; i < addable.size(); i++) {
            labels[i] = addable.get(i).displayName;
        }
        new AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert)
                .setTitle("Add Touch Button")
                .setItems(labels, (dlg, which) -> {
                    if (touchOverlay != null && which >= 0 && which < addable.size()) {
                        touchOverlay.addControl(addable.get(which));
                    }
                })
                .setNegativeButton("Cancel", null)
                .show();
    }

    private void exitEditModeUi() {
        if (editorToolbar != null) editorToolbar.setVisibility(View.GONE);
        refreshSettingsMedallion();
        if (settingsButton != null) settingsButton.setVisibility(View.VISIBLE);
        updateTouchOverlayVisibility();
    }

    private void openSettingsDialog() {
        if (touchOverlay != null) touchOverlay.clearInputs();
        SettingsDialog.show(this, prefs, true, new SettingsDialog.Callbacks() {
            @Override
            public void onSettingsChanged() {
                applySafeAreaMode();
                if (touchOverlay != null) touchOverlay.reloadPrefs();
                refreshSettingsMedallion();
                updateTouchOverlayVisibility();
                updatePerfOverlaySchedule();
            }

            @Override
            public void onRequestEditLayout() {
                if (touchOverlay == null) return;
                touchOverlay.setVisibility(View.VISIBLE);
                touchOverlay.reloadPrefs();
                refreshSettingsMedallion();
                touchOverlay.setEditMode(true);
                NativeBridge.setTouchEnabled(false);
                if (settingsButton != null) settingsButton.setVisibility(View.GONE);
                if (editorToolbar != null) {
                    editorToolbar.setVisibility(View.VISIBLE);
                    refreshEditorToolbar(touchOverlay.getSelectedControl());
                }
            }

            @Override
            public void onRequestResetLayout() {
                if (touchOverlay != null) touchOverlay.resetLayout();
                Toast.makeText(GameActivity.this, "Touch layout reset", Toast.LENGTH_SHORT).show();
            }

            @Override
            public void onRequestImportSkin() {
                Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
                startActivityForResult(intent, REQ_IMPORT_SKIN_DIR);
            }

            @Override
            public void onRequestClearSkin() {
                clearInternalSkin(GameActivity.this);
                if (touchOverlay != null) touchOverlay.reloadPrefs();
                refreshSettingsMedallion();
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

    private boolean isRealAndroidGamepad(InputDevice dev) {
        if (dev == null || dev.isVirtual() || dev.getId() < 0) return false;
        String name = dev.getName();
        String lower = (name != null) ? name.toLowerCase(Locale.US) : "";
        for (String tok : NON_GAMEPAD_NAME_TOKENS) {
            if (lower.contains(tok)) return false;
        }
        int src = dev.getSources();
        boolean hasTouch = (src & InputDevice.SOURCE_TOUCHSCREEN) == InputDevice.SOURCE_TOUCHSCREEN;
        boolean hasGamepad = (src & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD;
        boolean hasJoystick = (src & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
        if (hasTouch && !hasGamepad) return false;
        if (!hasGamepad && !hasJoystick) return false;

        boolean[] keys = dev.hasKeys(GAMEPAD_PROBE_KEYS);
        int keyCount = 0;
        for (boolean present : keys) {
            if (present && ++keyCount >= 2) {
                return true;
            }
        }
        return false;
    }

    private boolean hasRealAndroidGamepad(StringBuilder foundName) {
        int[] ids = InputDevice.getDeviceIds();
        for (int id : ids) {
            InputDevice dev = InputDevice.getDevice(id);
            if (isRealAndroidGamepad(dev)) {
                if (foundName != null) foundName.append(dev.getName());
                return true;
            }
        }
        return false;
    }

    private boolean isPhysicalGamepadConnected() {
        StringBuilder name = new StringBuilder();
        boolean androidPad = hasRealAndroidGamepad(name);
        boolean sdlPad = nativeGamepadConnected || NativeBridge.hasPhysicalGamepad();
        if (!loggedGamepadState || androidPad != lastAndroidGamepadState || sdlPad != lastNativeGamepadState) {
            loggedGamepadState = true;
            lastAndroidGamepadState = androidPad;
            lastNativeGamepadState = sdlPad;
            if (debugLogging) {
                Log.i(TAG, "[input] gamepad auto-detect: android=" + androidPad
                        + (name.length() > 0 ? " (" + name + ")" : "")
                        + " sdl=" + sdlPad);
            }
        }
        return androidPad || sdlPad;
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
        } else if (requestCode == REQ_IMPORT_SKIN_DIR) {
            int n = importSkinFromTreeUri(this, uri);
            if (n > 0) {
                prefs.setString(AppPrefs.KEY_TOUCH_THEME, "custom");
                prefs.save();
                if (touchOverlay != null) touchOverlay.reloadPrefs();
                refreshSettingsMedallion();
            }
        }
    }

    static int importSkinFromTreeUri(Context ctx, Uri treeUri) {
        File dstDir = AppPrefs.getInternalSkinDir(ctx);
        dstDir.mkdirs();
        String treeDocId;
        try {
            treeDocId = DocumentsContract.getTreeDocumentId(treeUri);
        } catch (Exception e) {
            Log.e(TAG, "Invalid skin folder URI", e);
            Toast.makeText(ctx, "Invalid skin folder selected", Toast.LENGTH_LONG).show();
            return 0;
        }
        Uri childrenUri = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, treeDocId);
        String[] proj = {
                DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_SIZE
        };
        int imported = 0;
        final long maxBytes = 4L * 1024L * 1024L;
        try (Cursor cursor = ctx.getContentResolver().query(childrenUri, proj, null, null, null)) {
            if (cursor == null) {
                Toast.makeText(ctx, "Could not read selected folder", Toast.LENGTH_LONG).show();
                return 0;
            }
            byte[] buf = new byte[16 * 1024];
            while (cursor.moveToNext()) {
                String docId = cursor.getString(0);
                String name = cursor.getString(1);
                long size = cursor.getLong(2);
                if (name == null || !name.toLowerCase(Locale.US).endsWith(".png")) continue;
                if (size > maxBytes) continue;
                String safeName = new File(name).getName();
                Uri docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId);
                File outFile = new File(dstDir, safeName);
                try (InputStream in = ctx.getContentResolver().openInputStream(docUri);
                     OutputStream out = new FileOutputStream(outFile)) {
                    if (in == null) continue;
                    long total = 0;
                    int n;
                    while ((n = in.read(buf)) >= 0) {
                        total += n;
                        if (total > maxBytes) {
                            throw new IllegalStateException("PNG exceeds 4 MiB limit");
                        }
                        out.write(buf, 0, n);
                    }
                    imported++;
                } catch (Exception e) {
                    outFile.delete();
                    Log.w(TAG, "Skipped skin file " + name + ": " + e.getMessage());
                }
            }
        } catch (Exception e) {
            Log.e(TAG, "Skin import failed", e);
            Toast.makeText(ctx, "Skin import failed: " + e.getMessage(), Toast.LENGTH_LONG).show();
            return 0;
        }
        if (imported > 0) {
            Toast.makeText(ctx, "Imported " + imported + " skin PNG(s)", Toast.LENGTH_SHORT).show();
        } else {
            Toast.makeText(ctx, "No .png files found in selected folder", Toast.LENGTH_LONG).show();
        }
        return imported;
    }

    static void clearInternalSkin(Context ctx) {
        File dir = AppPrefs.getInternalSkinDir(ctx);
        int removed = 0;
        if (dir.isDirectory()) {
            File[] files = dir.listFiles();
            if (files != null) {
                for (File f : files) {
                    if (f.isFile() && f.getName().toLowerCase(Locale.US).endsWith(".png") && f.delete()) {
                        removed++;
                    }
                }
            }
        }
        File extDir = AppPrefs.getExternalSkinDir(ctx);
        boolean extHasPng = false;
        if (extDir != null && extDir.isDirectory()) {
            File[] files = extDir.listFiles();
            if (files != null) {
                for (File f : files) {
                    if (f.isFile() && f.getName().toLowerCase(Locale.US).endsWith(".png")) {
                        extHasPng = true;
                        break;
                    }
                }
            }
        }
        String msg = extHasPng
                ? ("Cleared " + removed + " imported PNG(s). External touch_skin/ files remain.")
                : ("Cleared " + removed + " custom skin PNG(s).");
        Toast.makeText(ctx, msg, Toast.LENGTH_SHORT).show();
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
                if (debugLogging) {
                    Log.i(TAG, "Requested display mode " + best.getPhysicalWidth() + "x"
                            + best.getPhysicalHeight() + "@" + best.getRefreshRate() + "Hz");
                }
            }
        } catch (Throwable t) {
            if (debugLogging) {
                Log.w(TAG, "Failed to request max refresh rate: " + t.getMessage());
            }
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
            if (debugLogging) Log.i(TAG, "org.fmod.FMOD.init() succeeded");
        } catch (Throwable t) {
            if (debugLogging) Log.w(TAG, "org.fmod.FMOD.init() unavailable: " + t.getMessage());
        }
    }

    private void closeFmod() {
        if (!fmodInitialized) return;
        try {
            Class<?> fmodCls = Class.forName("org.fmod.FMOD");
            Method closeMethod = fmodCls.getMethod("close");
            closeMethod.invoke(null);
        } catch (Throwable t) {
            if (debugLogging) Log.w(TAG, "org.fmod.FMOD.close() failed: " + t.getMessage());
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
            if (debugLogging) {
                Log.i(TAG, "Extracted dxbc_cache.bin (" + outFile.length() + " bytes) to " + outFile.getAbsolutePath());
            }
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
        if (!splashDismissed && splashOverlay != null && e != null) {
            int kc = e.getKeyCode();
            boolean isVolume = kc == KeyEvent.KEYCODE_VOLUME_UP
                    || kc == KeyEvent.KEYCODE_VOLUME_DOWN
                    || kc == KeyEvent.KEYCODE_VOLUME_MUTE;
            if (!isVolume && e.getAction() == KeyEvent.ACTION_DOWN) {
                dismissSplashOverlay();
                return true;
            }
        }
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
                exitEditModeUi();
                return true;
            }
            openSettingsDialog();
            return true;
        }
        if (e != null && KeyEvent.isGamepadButton(e.getKeyCode())
                && isRealAndroidGamepad(e.getDevice())
                && touchOverlay != null && touchOverlay.getVisibility() == View.VISIBLE
                && prefs != null && "auto".equalsIgnoreCase(prefs.getTouchMode())) {
            updateTouchOverlayVisibility();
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
            if (debugLogging) {
                Log.w(TAG, "Failed to query real display metrics, defaulting to 1280x720", t);
            }
        }

        List<String> args = new ArrayList<>();
        args.add("--game-dir");
        args.add(gameDir);
        args.add("--exe");
        args.add(exePath);
        args.add("--data-dir");
        args.add(dataDir.getAbsolutePath());
        args.add("--dxbc-cache");
        args.add(dxbcCachePath);
        args.add("--desktop");
        args.add(targetW + "x" + targetH);
        args.add("--vsync");
        args.add(prefs.getVsyncMode());
        args.add("--deadzone");
        args.add(String.valueOf(prefs.getDeadzonePercent()));
        if (prefs.getDebugLogging()) {
            args.add("--debug");
        }
        return args.toArray(new String[0]);
    }

    @Override
    protected void onDestroy() {
        activityResumed = false;
        if (mLayout != null) {
            mLayout.removeCallbacks(recheckGamepadRunnable);
            mLayout.removeCallbacks(perfOverlayRunnable);
            mLayout.removeCallbacks(dismissSplashRunnable);
        }
        splashOverlay = null;
        NativeBridge.setAudioSuspended(true);
        NativeBridge.unregisterActivity();
        if (iconRenderer != null) {
            iconRenderer.release();
        }
        closeFmod();
        super.onDestroy();
        if (isFinishing()) {
            Process.killProcess(Process.myPid());
        }
    }
}

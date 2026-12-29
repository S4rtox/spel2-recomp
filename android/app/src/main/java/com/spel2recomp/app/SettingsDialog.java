package com.spel2recomp.app;

import android.app.Activity;
import android.app.AlertDialog;
import android.graphics.Color;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Switch;
import android.widget.TextView;

import java.io.File;

/**
 * Pure Android SDK settings dialog shared by LauncherActivity and GameActivity.
 * Zero per-frame cost when closed; updates NativeBridge immediately for live options.
 */
public final class SettingsDialog {
    public interface Callbacks {
        void onSettingsChanged();
        void onRequestEditLayout();
        void onRequestResetLayout();
        void onRequestImportSkin();
        void onRequestClearSkin();
        void onRequestExportSave();
        void onRequestImportSave();
        void onRequestOpenLauncher();
    }

    private SettingsDialog() {}

    public static void show(final Activity activity, final AppPrefs prefs,
                            final boolean inGame, final Callbacks cb) {
        prefs.reload();
        final float d = activity.getResources().getDisplayMetrics().density;
        int pad = Math.round(16 * d);

        ScrollView scroll = new ScrollView(activity);
        LinearLayout root = new LinearLayout(activity);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(pad, pad / 2, pad, pad);
        root.setBackgroundColor(Color.parseColor("#161A22"));
        scroll.addView(root);

        // --- Touch Overlay ---
        addSectionHeader(activity, root, "Touch Controls", d);
        addRadioGroup(activity, root,
                new String[]{"Auto (Hide with Controller)", "Always On", "Always Off"},
                new String[]{"auto", "on", "off"},
                prefs.getTouchMode(),
                val -> {
                    prefs.setString(AppPrefs.KEY_TOUCH_MODE, val);
                    prefs.save();
                    if (cb != null) cb.onSettingsChanged();
                });

        final TextView opacityLabel = addLabel(activity, root,
                "Button Opacity: " + prefs.getTouchOpacity() + "%", d);
        addSeekBar(activity, root, 85, prefs.getTouchOpacity() - 15, progress -> {
            int val = progress + 15;
            opacityLabel.setText("Button Opacity: " + val + "%");
            prefs.setInt(AppPrefs.KEY_TOUCH_OPACITY, val);
            prefs.save();
            if (cb != null) cb.onSettingsChanged();
        });

        final TextView scaleLabel = addLabel(activity, root,
                "Button Scale: " + prefs.getTouchScale() + "%", d);
        addSeekBar(activity, root, 90, prefs.getTouchScale() - 60, progress -> {
            int val = progress + 60;
            scaleLabel.setText("Button Scale: " + val + "%");
            prefs.setInt(AppPrefs.KEY_TOUCH_SCALE, val);
            prefs.save();
            if (cb != null) cb.onSettingsChanged();
        });

        Switch hapticsSwitch = new Switch(activity);
        hapticsSwitch.setText("Touch Haptic Feedback");
        hapticsSwitch.setTextColor(Color.parseColor("#E4E9F2"));
        hapticsSwitch.setChecked(prefs.getTouchHaptics());
        hapticsSwitch.setPadding(0, Math.round(8 * d), 0, Math.round(8 * d));
        hapticsSwitch.setOnCheckedChangeListener((btn, checked) -> {
            prefs.setBoolean(AppPrefs.KEY_TOUCH_HAPTICS, checked);
            prefs.save();
            if (cb != null) cb.onSettingsChanged();
        });
        root.addView(hapticsSwitch);

        // Icon theme selector
        boolean hasSprites = TouchIconRenderer.hasBundledSprites(activity);
        boolean hasCustom = TouchIconRenderer.hasCustomSkin(activity);
        addLabel(activity, root, "Icon Theme", d);
        addRadioGroup(activity, root,
                new String[]{
                        hasSprites ? "Spelunky 2 Sprites" : "Spelunky 2 Sprites (not bundled)",
                        "Temple Gold (Vector)",
                        hasCustom ? "Custom / Modded Skin (detected)" : "Custom / Modded Skin"
                },
                new String[]{"sprites", "vector", "custom"},
                prefs.getTouchTheme(),
                val -> {
                    prefs.setString(AppPrefs.KEY_TOUCH_THEME, val);
                    prefs.save();
                    if (cb != null) cb.onSettingsChanged();
                });

        // Joystick style selector
        addLabel(activity, root, "Joystick Style", d);
        addRadioGroup(activity, root,
                new String[]{"Floating on Tap (Recommended)", "Fixed Position"},
                new String[]{"floating", "fixed"},
                prefs.getTouchStickMode(),
                val -> {
                    prefs.setString(AppPrefs.KEY_TOUCH_STICK_MODE, val);
                    prefs.save();
                    if (cb != null) cb.onSettingsChanged();
                });

        // Custom skin pack import / clear
        TextView skinNote = addLabel(activity, root,
                "Modded PNG skin folder: /Android/data/" + activity.getPackageName()
                        + "/files/touch_skin/ (or import below)", d);
        skinNote.setTextSize(11.5f);
        skinNote.setTextColor(Color.parseColor("#9DA8BD"));

        LinearLayout skinRow = makeButtonRow(activity, d);
        Button importSkinBtn = makeButton(activity, "Import Skin Folder");
        Button clearSkinBtn = makeButton(activity, "Clear Skin");
        clearSkinBtn.setEnabled(hasCustom);
        skinRow.addView(importSkinBtn, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        skinRow.addView(clearSkinBtn, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        root.addView(skinRow);

        // --- Controller ---
        addSectionHeader(activity, root, "Controller", d);
        final TextView dzLabel = addLabel(activity, root,
                "Stick Deadzone: " + prefs.getDeadzonePercent() + "%", d);
        addSeekBar(activity, root, 50, prefs.getDeadzonePercent(), progress -> {
            dzLabel.setText("Stick Deadzone: " + progress + "%");
            prefs.setInt(AppPrefs.KEY_DEADZONE_PCT, progress);
            prefs.save();
            NativeBridge.setDeadzonePercent(progress);
            if (cb != null) cb.onSettingsChanged();
        });

        // --- Display & Performance ---
        addSectionHeader(activity, root, "Display & VSync", d);
        addLabel(activity, root, "VSync (live, no restart required)", d);
        addRadioGroup(activity, root,
                new String[]{"Game Default", "Force On (FIFO)", "Force Off (Tear-Free)"},
                new String[]{"auto", "on", "off"},
                prefs.getVsyncMode(),
                val -> {
                    prefs.setString(AppPrefs.KEY_VSYNC_MODE, val);
                    prefs.save();
                    NativeBridge.setVsyncMode(val);
                    if (cb != null) cb.onSettingsChanged();
                });

        addLabel(activity, root, "Display Cutout / Safe Area", d);
        addRadioGroup(activity, root,
                new String[]{"Edge-to-Edge", "Safe Area (Avoid Notch)"},
                new String[]{"full", "safe"},
                prefs.getSafeAreaMode(),
                val -> {
                    prefs.setString(AppPrefs.KEY_SAFE_AREA_MODE, val);
                    prefs.save();
                    if (cb != null) cb.onSettingsChanged();
                });

        addLabel(activity, root, "Default Render Resolution (next launch)", d);
        addRadioGroup(activity, root,
                new String[]{"720p Native Aspect (Recommended)", "Full Native Resolution"},
                new String[]{"720p", "native"},
                prefs.getRenderScaleMode(),
                val -> {
                    prefs.setString(AppPrefs.KEY_RENDER_SCALE, val);
                    prefs.save();
                    if (cb != null) cb.onSettingsChanged();
                });

        addLabel(activity, root, "Performance Overlay", d);
        addRadioGroup(activity, root,
                new String[]{"Off", "Basic FPS", "Verbose Stats"},
                new String[]{"off", "fps", "verbose"},
                prefs.getPerfOverlayMode(),
                val -> {
                    prefs.setString(AppPrefs.KEY_PERF_OVERLAY, val);
                    prefs.save();
                    if (cb != null) cb.onSettingsChanged();
                });

        Switch debugSwitch = new Switch(activity);
        debugSwitch.setText("Debug Logging (adb logcat, next launch)");
        debugSwitch.setTextColor(Color.parseColor("#E4E9F2"));
        debugSwitch.setChecked(prefs.getDebugLogging());
        debugSwitch.setPadding(0, Math.round(8 * d), 0, Math.round(4 * d));
        debugSwitch.setOnCheckedChangeListener((btn, checked) -> {
            prefs.setBoolean(AppPrefs.KEY_DEBUG_LOGGING, checked);
            prefs.save();
            if (cb != null) cb.onSettingsChanged();
        });
        root.addView(debugSwitch);

        // --- Save Data ---
        addSectionHeader(activity, root, "Save Data", d);
        File saveFile = AppPrefs.resolveSaveFile(activity);
        String saveStatus = saveFile.isFile()
                ? ("Found: savegame.sav (" + saveFile.length() + " bytes)")
                : "No savegame.sav yet";
        addLabel(activity, root, saveStatus, d);

        final AlertDialog dialog = new AlertDialog.Builder(activity,
                android.R.style.Theme_DeviceDefault_Dialog_Alert)
                .setTitle("Spelunky 2 Settings")
                .setView(scroll)
                .setPositiveButton("Close", null)
                .create();

        importSkinBtn.setOnClickListener(v -> {
            dialog.dismiss();
            if (cb != null) cb.onRequestImportSkin();
        });
        clearSkinBtn.setOnClickListener(v -> {
            if (cb != null) cb.onRequestClearSkin();
            clearSkinBtn.setEnabled(TouchIconRenderer.hasCustomSkin(activity));
        });

        if (inGame) {
            LinearLayout layoutRow = makeButtonRow(activity, d);
            Button editBtn = makeButton(activity, "Edit Touch Layout");
            editBtn.setOnClickListener(v -> {
                dialog.dismiss();
                if (cb != null) cb.onRequestEditLayout();
            });
            Button resetBtn = makeButton(activity, "Reset Layout");
            resetBtn.setOnClickListener(v -> {
                prefs.resetTouchLayout();
                if (cb != null) cb.onRequestResetLayout();
            });
            layoutRow.addView(editBtn, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
            layoutRow.addView(resetBtn, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
            // Insert right after the custom skin row (before Controller section)
            int insertIdx = root.indexOfChild(skinRow) + 1;
            root.addView(layoutRow, insertIdx);
        }

        LinearLayout saveRow = makeButtonRow(activity, d);
        Button exportBtn = makeButton(activity, "Export Save");
        exportBtn.setEnabled(saveFile.isFile());
        exportBtn.setOnClickListener(v -> {
            dialog.dismiss();
            if (cb != null) cb.onRequestExportSave();
        });
        Button importBtn = makeButton(activity, "Import Save");
        importBtn.setOnClickListener(v -> {
            dialog.dismiss();
            if (cb != null) cb.onRequestImportSave();
        });
        saveRow.addView(exportBtn, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        saveRow.addView(importBtn, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        root.addView(saveRow);

        if (inGame) {
            Button launcherBtn = makeButton(activity, "Open Launcher");
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            lp.topMargin = Math.round(10 * d);
            launcherBtn.setOnClickListener(v -> {
                dialog.dismiss();
                if (cb != null) cb.onRequestOpenLauncher();
            });
            root.addView(launcherBtn, lp);
        }

        TextView versionFooter = new TextView(activity);
        versionFooter.setText("spel2-recomp v" + BuildConfig.VERSION_NAME
                + (BuildConfig.SPEL2_DEBUG_DEFAULT ? " (debug)" : "")
                + "\ngithub.com/S4rtox/spel2-recomp");
        versionFooter.setTextSize(11.5f);
        versionFooter.setTextColor(Color.parseColor("#8C95A6"));
        versionFooter.setGravity(Gravity.CENTER);
        versionFooter.setPadding(0, Math.round(14 * d), 0, Math.round(4 * d));
        root.addView(versionFooter);

        dialog.show();
    }

    private interface StringConsumer {
        void accept(String value);
    }

    private interface IntConsumer {
        void accept(int value);
    }

    private static void addSectionHeader(Activity ctx, LinearLayout parent, String title, float d) {
        TextView tv = new TextView(ctx);
        tv.setText(title);
        tv.setTextSize(15f);
        tv.setTextColor(Color.parseColor("#F0B44A"));
        tv.setPadding(0, Math.round(14 * d), 0, Math.round(4 * d));
        parent.addView(tv);
    }

    private static TextView addLabel(Activity ctx, LinearLayout parent, String text, float d) {
        TextView tv = new TextView(ctx);
        tv.setText(text);
        tv.setTextSize(13f);
        tv.setTextColor(Color.parseColor("#CFD6E4"));
        tv.setPadding(0, Math.round(6 * d), 0, Math.round(2 * d));
        parent.addView(tv);
        return tv;
    }

    private static void addRadioGroup(Activity ctx, LinearLayout parent,
                                      String[] labels, String[] values,
                                      String current, StringConsumer onChange) {
        RadioGroup rg = new RadioGroup(ctx);
        rg.setOrientation(RadioGroup.VERTICAL);
        for (int i = 0; i < labels.length; i++) {
            final String v = values[i];
            RadioButton rb = new RadioButton(ctx);
            rb.setText(labels[i]);
            rb.setTextColor(Color.parseColor("#E4E9F2"));
            rb.setId(View.generateViewId());
            rg.addView(rb);
            if (v.equalsIgnoreCase(current)) {
                rb.setChecked(true);
            }
            rb.setOnCheckedChangeListener((buttonView, isChecked) -> {
                if (isChecked) onChange.accept(v);
            });
        }
        parent.addView(rg);
    }

    private static void addSeekBar(Activity ctx, LinearLayout parent,
                                   int max, int progress, IntConsumer onChange) {
        SeekBar sb = new SeekBar(ctx);
        sb.setMax(max);
        sb.setProgress(Math.max(0, Math.min(max, progress)));
        sb.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar seekBar, int value, boolean fromUser) {
                if (fromUser) onChange.accept(value);
            }
            @Override public void onStartTrackingTouch(SeekBar seekBar) {}
            @Override public void onStopTrackingTouch(SeekBar seekBar) {}
        });
        parent.addView(sb);
    }

    private static LinearLayout makeButtonRow(Activity ctx, float d) {
        LinearLayout row = new LinearLayout(ctx);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = Math.round(6 * d);
        row.setLayoutParams(lp);
        return row;
    }

    private static Button makeButton(Activity ctx, String label) {
        Button b = new Button(ctx);
        b.setText(label);
        b.setAllCaps(false);
        return b;
    }
}

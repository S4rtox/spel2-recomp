package com.spel2recomp.app;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.net.Uri;
import android.os.Bundle;
import android.util.Log;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Arrays;

public class LauncherActivity extends Activity {
    private static final String TAG = "spel2";
    public static final String EXTRA_OPEN_LAUNCHER = "open_launcher";

    private static final int REQ_PICK_EXE = 1001;
    private static final int REQ_EXPORT_SAVE = 1002;
    private static final int REQ_IMPORT_SAVE = 1003;
    private static final int REQ_IMPORT_SKIN_DIR = 1004;

    private AppPrefs prefs;
    private TextView statusText;
    private Button importButton;
    private volatile boolean busy = false;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        prefs = new AppPrefs(this);

        boolean stayOpen = getIntent().getBooleanExtra(EXTRA_OPEN_LAUNCHER, false);
        if (!isTaskRoot() && !stayOpen) {
            finish();
            return;
        }
        File exe = findInstalledExe();
        if (exe != null && !stayOpen) {
            launchGame(exe);
            return;
        }

        buildUi(getExternalFilesDir(null), exe);

        if (exe == null && hasAsset("Spel2.exe")) {
            File internalExe = new File(new File(getFilesDir(), "game"), "Spel2.exe");
            copyBundledAsset(internalExe);
        }
    }

    private File findInstalledExe() {
        File internalExe = new File(new File(getFilesDir(), "game"), "Spel2.exe");
        if (isValidExe(internalExe)) return internalExe;
        File extDir = getExternalFilesDir(null);
        if (extDir != null) {
            File extExe = new File(extDir, "Spel2.exe");
            if (isValidExe(extExe)) return extExe;
        }
        return null;
    }

    private void buildUi(File extDir, final File existingExe) {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setGravity(Gravity.CENTER);
        root.setBackgroundColor(Color.parseColor("#111318"));
        int pad = (int) (28 * getResources().getDisplayMetrics().density);
        root.setPadding(pad, pad, pad, pad);

        TextView title = new TextView(this);
        title.setText("Spelunky 2 (Recomp)");
        title.setTextSize(26f);
        title.setTextColor(Color.WHITE);
        title.setGravity(Gravity.CENTER);
        root.addView(title);

        String pushPath = (extDir != null)
                ? new File(extDir, "Spel2.exe").getAbsolutePath()
                : "/sdcard/Android/data/" + getPackageName() + "/files/Spel2.exe";

        statusText = new TextView(this);
        if (existingExe != null) {
            statusText.setText("Game ready: " + existingExe.getName());
        } else {
            statusText.setText(
                    "No Spel2.exe found.\n\n"
                            + "Option 1: Push via ADB:\n"
                            + "  adb push Spel2.exe \"" + pushPath + "\"\n\n"
                            + "Option 2: Import Spel2.exe from device storage below.");
        }
        statusText.setTextSize(14f);
        statusText.setTextColor(Color.parseColor("#CFD6E4"));
        statusText.setGravity(Gravity.CENTER);
        statusText.setPadding(0, pad / 2, 0, pad / 2);
        root.addView(statusText);

        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER);

        if (existingExe != null) {
            Button playBtn = new Button(this);
            playBtn.setText("Play");
            playBtn.setOnClickListener(v -> launchGame(existingExe));
            row.addView(playBtn);
        }

        Button settingsBtn = new Button(this);
        settingsBtn.setText("Settings");
        settingsBtn.setOnClickListener(v -> openSettings());
        row.addView(settingsBtn);

        importButton = new Button(this);
        importButton.setText(existingExe != null ? "Replace Spel2.exe" : "Import Spel2.exe");
        importButton.setOnClickListener(v -> {
            if (busy) return;
            Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            intent.addCategory(Intent.CATEGORY_OPENABLE);
            intent.setType("*/*");
            startActivityForResult(intent, REQ_PICK_EXE);
        });
        row.addView(importButton);
        root.addView(row);

        LinearLayout saveRow = new LinearLayout(this);
        saveRow.setOrientation(LinearLayout.HORIZONTAL);
        saveRow.setGravity(Gravity.CENTER);
        saveRow.setPadding(0, pad / 3, 0, 0);

        Button exportSaveBtn = new Button(this);
        exportSaveBtn.setText("Export Save");
        exportSaveBtn.setEnabled(AppPrefs.resolveSaveFile(this).isFile());
        exportSaveBtn.setOnClickListener(v -> launchSaveExport());
        saveRow.addView(exportSaveBtn);

        Button importSaveBtn = new Button(this);
        importSaveBtn.setText("Import Save");
        importSaveBtn.setOnClickListener(v -> launchSaveImport());
        saveRow.addView(importSaveBtn);
        root.addView(saveRow);

        setContentView(root);
    }

    private void openSettings() {
        SettingsDialog.show(this, prefs, false, new SettingsDialog.Callbacks() {
            @Override public void onSettingsChanged() {}
            @Override public void onRequestEditLayout() {}
            @Override public void onRequestResetLayout() {}
            @Override public void onRequestImportSkin() { launchSkinImport(); }
            @Override public void onRequestClearSkin() { GameActivity.clearInternalSkin(LauncherActivity.this); }
            @Override public void onRequestExportSave() { launchSaveExport(); }
            @Override public void onRequestImportSave() { launchSaveImport(); }
            @Override public void onRequestOpenLauncher() {}
        });
    }

    private void launchSkinImport() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
        startActivityForResult(intent, REQ_IMPORT_SKIN_DIR);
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

    private boolean isValidExe(File f) {
        return f != null && f.isFile() && f.length() > 1024;
    }

    private boolean hasAsset(String name) {
        try {
            String[] list = getAssets().list("");
            return list != null && Arrays.asList(list).contains(name);
        } catch (Exception e) {
            return false;
        }
    }

    private void copyBundledAsset(final File dst) {
        busy = true;
        importButton.setEnabled(false);
        statusText.setText("Extracting bundled Spel2.exe...");
        new Thread(() -> {
            try {
                File parent = dst.getParentFile();
                if (parent != null) parent.mkdirs();
                try (InputStream in = getAssets().open("Spel2.exe");
                     OutputStream out = new FileOutputStream(dst)) {
                    copyWithMzCheck(in, out);
                }
                runOnUiThread(() -> launchGame(dst));
            } catch (final Exception e) {
                Log.e(TAG, "Failed to extract bundled Spel2.exe", e);
                dst.delete();
                runOnUiThread(() -> {
                    busy = false;
                    importButton.setEnabled(true);
                    statusText.setText("Extraction failed: " + e.getMessage());
                });
            }
        }, "spel2-extract").start();
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (resultCode != RESULT_OK || data == null || data.getData() == null) return;
        final Uri uri = data.getData();

        if (requestCode == REQ_EXPORT_SAVE) {
            GameActivity.exportSaveToUri(this, uri);
            return;
        }
        if (requestCode == REQ_IMPORT_SAVE) {
            GameActivity.importSaveFromUri(this, uri, false);
            return;
        }
        if (requestCode == REQ_IMPORT_SKIN_DIR) {
            int n = GameActivity.importSkinFromTreeUri(this, uri);
            if (n > 0) {
                prefs.setString(AppPrefs.KEY_TOUCH_THEME, "custom");
                prefs.save();
            }
            return;
        }
        if (requestCode != REQ_PICK_EXE) return;

        busy = true;
        importButton.setEnabled(false);
        statusText.setText("Importing Spel2.exe...");

        final File dst = new File(new File(getFilesDir(), "game"), "Spel2.exe");
        new Thread(() -> {
            try {
                File parent = dst.getParentFile();
                if (parent != null) parent.mkdirs();
                try (InputStream in = getContentResolver().openInputStream(uri);
                     OutputStream out = new FileOutputStream(dst)) {
                    if (in == null) throw new IllegalStateException("Cannot open selected file");
                    copyWithMzCheck(in, out);
                }
                runOnUiThread(() -> launchGame(dst));
            } catch (final Exception e) {
                Log.e(TAG, "Failed to import Spel2.exe", e);
                dst.delete();
                runOnUiThread(() -> {
                    busy = false;
                    importButton.setEnabled(true);
                    statusText.setText("Import failed: " + e.getMessage());
                });
            }
        }, "spel2-import").start();
    }

    private static void copyWithMzCheck(InputStream in, OutputStream out) throws Exception {
        byte[] buf = new byte[1024 * 1024];
        int n = in.read(buf);
        if (n < 2 || buf[0] != 'M' || buf[1] != 'Z') {
            throw new IllegalArgumentException("Selected file is not a valid Windows PE executable (missing MZ header)");
        }
        out.write(buf, 0, n);
        while ((n = in.read(buf)) >= 0) {
            out.write(buf, 0, n);
        }
    }

    private void launchGame(File exe) {
        Intent intent = new Intent(this, GameActivity.class);
        intent.putExtra(GameActivity.EXTRA_EXE_PATH, exe.getAbsolutePath());
        intent.putExtra(GameActivity.EXTRA_GAME_DIR, exe.getParent());
        intent.addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP);
        startActivity(intent);
        finish();
    }
}

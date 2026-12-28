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

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.Arrays;

public class LauncherActivity extends Activity {
    private static final String TAG = "spel2";
    private static final int REQ_PICK_EXE = 1001;

    private TextView statusText;
    private Button importButton;
    private volatile boolean busy = false;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        File internalExe = new File(new File(getFilesDir(), "game"), "Spel2.exe");
        if (isValidExe(internalExe)) {
            launchGame(internalExe);
            return;
        }

        File extDir = getExternalFilesDir(null);
        if (extDir != null) {
            File extExe = new File(extDir, "Spel2.exe");
            if (isValidExe(extExe)) {
                launchGame(extExe);
                return;
            }
        }

        buildUi(extDir);

        if (hasAsset("Spel2.exe")) {
            copyBundledAsset(internalExe);
        }
    }

    private void buildUi(File extDir) {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setGravity(Gravity.CENTER);
        root.setBackgroundColor(Color.parseColor("#111318"));
        int pad = (int) (32 * getResources().getDisplayMetrics().density);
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
        statusText.setText(
                "No Spel2.exe found.\n\n"
                        + "Option 1: Push via ADB:\n"
                        + "  adb push Spel2.exe \"" + pushPath + "\"\n\n"
                        + "Option 2: Import Spel2.exe from device storage below.");
        statusText.setTextSize(15f);
        statusText.setTextColor(Color.parseColor("#CFD6E4"));
        statusText.setPadding(0, pad / 2, 0, pad / 2);
        root.addView(statusText);

        importButton = new Button(this);
        importButton.setText("Import Spel2.exe");
        importButton.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                if (busy) return;
                Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                intent.setType("*/*");
                startActivityForResult(intent, REQ_PICK_EXE);
            }
        });
        root.addView(importButton);

        setContentView(root);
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
        new Thread(new Runnable() {
            @Override
            public void run() {
                try {
                    File parent = dst.getParentFile();
                    if (parent != null) parent.mkdirs();
                    try (InputStream in = getAssets().open("Spel2.exe");
                         OutputStream out = new FileOutputStream(dst)) {
                        copyWithMzCheck(in, out);
                    }
                    runOnUiThread(new Runnable() {
                        @Override
                        public void run() {
                            launchGame(dst);
                        }
                    });
                } catch (final Exception e) {
                    Log.e(TAG, "Failed to extract bundled Spel2.exe", e);
                    dst.delete();
                    runOnUiThread(new Runnable() {
                        @Override
                        public void run() {
                            busy = false;
                            importButton.setEnabled(true);
                            statusText.setText("Extraction failed: " + e.getMessage());
                        }
                    });
                }
            }
        }, "spel2-extract").start();
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQ_PICK_EXE || resultCode != RESULT_OK || data == null) return;
        final Uri uri = data.getData();
        if (uri == null) return;

        busy = true;
        importButton.setEnabled(false);
        statusText.setText("Importing Spel2.exe...");

        final File dst = new File(new File(getFilesDir(), "game"), "Spel2.exe");
        new Thread(new Runnable() {
            @Override
            public void run() {
                try {
                    File parent = dst.getParentFile();
                    if (parent != null) parent.mkdirs();
                    try (InputStream in = getContentResolver().openInputStream(uri);
                         OutputStream out = new FileOutputStream(dst)) {
                        if (in == null) throw new IllegalStateException("Cannot open selected file");
                        copyWithMzCheck(in, out);
                    }
                    runOnUiThread(new Runnable() {
                        @Override
                        public void run() {
                            launchGame(dst);
                        }
                    });
                } catch (final Exception e) {
                    Log.e(TAG, "Failed to import Spel2.exe", e);
                    dst.delete();
                    runOnUiThread(new Runnable() {
                        @Override
                        public void run() {
                            busy = false;
                            importButton.setEnabled(true);
                            statusText.setText("Import failed: " + e.getMessage());
                        }
                    });
                }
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
        startActivity(intent);
        finish();
    }
}

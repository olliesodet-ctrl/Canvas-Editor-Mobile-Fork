package io.github.canvaseditor.mobile;

import android.app.Activity;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Intent;
import android.os.Bundle;
import android.view.Gravity;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;

public class SetupActivity extends Activity {
    private TextView status;
    private LinearLayout root;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setGravity(Gravity.CENTER);
        root.setPadding(48, 48, 48, 48);
        status = new TextView(this);
        status.setGravity(Gravity.CENTER);
        status.setTextSize(18);
        status.setText("Setting up Canvas Editor…");
        root.addView(status);
        setContentView(root);

        new Thread(() -> {
            try {
                unpack();
                runOnUiThread(this::continueStart);
            } catch (IOException e) {
                runOnUiThread(() -> status.setText("Setup failed: " + e.getMessage()));
            }
        }).start();
    }

    /** Copies the bundled files to the app's folder once per installed build. */
    private void unpack() throws IOException {
        File dir = getFilesDir();
        File stamp = new File(dir, "unpacked.txt");
        String wanted;
        try {
            wanted = String.valueOf(getPackageManager().getPackageInfo(getPackageName(), 0).lastUpdateTime);
        } catch (Exception e) {
            throw new IOException(e);
        }
        if (stamp.exists() && wanted.equals(read(stamp, 100))) return;

        try (BufferedReader list = new BufferedReader(
                new InputStreamReader(getAssets().open("files.txt"), StandardCharsets.UTF_8))) {
            byte[] buffer = new byte[65536];
            String name;
            while ((name = list.readLine()) != null) {
                if (name.isEmpty()) continue;
                File target = new File(dir, name);
                File parent = target.getParentFile();
                if (parent != null) parent.mkdirs();
                try (InputStream in = getAssets().open(name); OutputStream out = new FileOutputStream(target)) {
                    int n;
                    while ((n = in.read(buffer)) > 0) out.write(buffer, 0, n);
                }
            }
        }
        try (OutputStream out = new FileOutputStream(stamp)) {
            out.write(wanted.getBytes(StandardCharsets.UTF_8));
        }
    }

    /** The last {@code max} bytes of a file, "" if it cannot be read. */
    private static String read(File file, int max) {
        try (RandomAccessFile in = new RandomAccessFile(file, "r")) {
            long start = Math.max(0, in.length() - max);
            byte[] data = new byte[(int) (in.length() - start)];
            in.seek(start);
            in.readFully(data);
            return new String(data, StandardCharsets.UTF_8);
        } catch (IOException e) {
            return "";
        }
    }

    private void continueStart() {
        File error = new File(getFilesDir(), "last_error.txt");
        if (!error.exists()) {
            openEditor();
            return;
        }
        final String report = "Canvas Editor mobile error\n" + read(error, 2000)
                + "\n--- log ---\n" + read(new File(getFilesDir(), "log.txt"), 4000);
        error.delete();

        root.removeAllViews();
        status.setText("The editor stopped with an error last time.\nCopy it and send it to whoever is fixing the app.");
        root.addView(status);
        Button copy = new Button(this);
        copy.setText("Copy error");
        copy.setOnClickListener(v -> {
            ((ClipboardManager) getSystemService(CLIPBOARD_SERVICE))
                    .setPrimaryClip(ClipData.newPlainText("error", report));
            copy.setText("Copied");
        });
        root.addView(copy);
        Button open = new Button(this);
        open.setText("Open the editor");
        open.setOnClickListener(v -> openEditor());
        root.addView(open);
        TextView text = new TextView(this);
        text.setText(report);
        text.setTextSize(11);
        ScrollView scroll = new ScrollView(this);
        scroll.addView(text);
        root.addView(scroll);
    }

    private void openEditor() {
        startActivity(new Intent(this, EditorActivity.class));
        finish();
    }
}

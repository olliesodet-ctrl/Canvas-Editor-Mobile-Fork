package io.github.canvaseditor.mobile;

import android.app.AlertDialog;
import android.app.NativeActivity;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.provider.OpenableColumns;
import android.view.View;
import android.view.WindowManager;
import android.widget.Toast;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.Map;

/**
 * The editor works with ordinary file paths, Android hands out "content" links. So a chosen file is
 * copied into the app's own folder, and whenever the editor changes that copy it is written back.
 */
public class EditorActivity extends NativeActivity {
    private static final int OPEN = 1, SAVE = 2;

    private volatile byte[] answer;              // null while the person is still choosing
    private String saveExtension = "";

    private static final class Linked {
        Uri uri;
        String written;                          // state of the copy when it last matched the file
        String seen;                             // state at the previous look: wait until it settles
    }

    private final Map<String, Linked> linked = new HashMap<>();
    private final Handler timer = new Handler(Looper.getMainLooper());
    private final Runnable watch = new Runnable() {
        @Override
        public void run() {
            writeBack(false);
            timer.postDelayed(this, 1000);
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        // remembered so that "Save" on a recent chart still reaches the original file
        for (Map.Entry<String, ?> entry : getSharedPreferences("files", MODE_PRIVATE).getAll().entrySet()) {
            Linked link = new Linked();
            link.uri = Uri.parse(String.valueOf(entry.getValue()));
            link.written = link.seen = state(new File(entry.getKey()));
            linked.put(entry.getKey(), link);
        }
        super.onCreate(savedInstanceState);
        timer.postDelayed(watch, 1000);
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (!hasFocus) return;
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        getWindow().getDecorView().setSystemUiVisibility(
                View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_FULLSCREEN
                        | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                        | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
    }

    // ---- called from the C++ side ------------------------------------------------------------

    public byte[] takeAnswer() {
        byte[] result = answer;
        if (result != null) answer = null;
        return result;
    }

    public void showMessage(byte[] title, byte[] message, int buttons) {
        if (buttons >= 0) answer = null;          // -1: nobody is waiting for this one
        String heading = new String(title, StandardCharsets.UTF_8);
        String text = new String(message, StandardCharsets.UTF_8);
        runOnUiThread(() -> {
            AlertDialog.Builder box = new AlertDialog.Builder(this).setTitle(heading).setMessage(text)
                    .setOnCancelListener(d -> { if (buttons >= 0) reply("2"); });
            if (buttons < 0) {
                box.setPositiveButton("OK", null).show();
                return;
            }
            // the order of MessageBoxButtons: Ok, OkCancel, YesNo, YesNoCancel
            box.setPositiveButton(buttons >= 2 ? "Yes" : "OK", (d, w) -> reply("0"));
            if (buttons == 1) box.setNegativeButton("Cancel", (d, w) -> reply("1"));
            if (buttons >= 2) box.setNegativeButton("No", (d, w) -> reply("1"));
            if (buttons == 3) box.setNeutralButton("Cancel", (d, w) -> reply("2"));
            box.show();
        });
    }

    public void pickFile(boolean save, byte[] name, byte[] extension) {
        answer = null;
        String wanted = new String(name, StandardCharsets.UTF_8);
        String ending = new String(extension, StandardCharsets.UTF_8);
        runOnUiThread(() -> {
            Intent intent = new Intent(save ? Intent.ACTION_CREATE_DOCUMENT : Intent.ACTION_OPEN_DOCUMENT);
            intent.addCategory(Intent.CATEGORY_OPENABLE);
            // any type: Android does not know most chart formats
            intent.setType(save ? "application/octet-stream" : "*/*");
            saveExtension = ending;
            if (save) intent.putExtra(Intent.EXTRA_TITLE, withEnding(wanted.isEmpty() ? "chart" : wanted, ending));
            try {
                startActivityForResult(intent, save ? SAVE : OPEN);
            } catch (Exception e) {
                toast("No file app found: " + e.getMessage());
                reply("");
            }
        });
    }

    public void flushFiles() {
        writeBack(true);
    }

    // ---------------------------------------------------------------------------------------------

    private void reply(String text) {
        answer = text.getBytes(StandardCharsets.UTF_8);
    }

    private void toast(String text) {
        runOnUiThread(() -> Toast.makeText(this, text, Toast.LENGTH_LONG).show());
    }

    private static String withEnding(String name, String ending) {
        if (ending.isEmpty() || name.toLowerCase().endsWith("." + ending.toLowerCase())) return name;
        return name + "." + ending;
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        if (result != RESULT_OK || data == null || data.getData() == null) {
            reply("");
            return;
        }
        Uri uri = data.getData();
        try {
            int flags = data.getFlags()
                    & (Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            getContentResolver().takePersistableUriPermission(uri, flags);
        } catch (SecurityException ignored) {
            // some file apps only allow access until the app closes
        }
        new Thread(() -> {
            try {
                String name = displayName(uri);
                if (request == SAVE) name = withEnding(name, saveExtension);
                // one folder per file, so two files called "LevelData" do not overwrite each other
                File folder = new File(getFilesDir(), "documents/" + Integer.toHexString(uri.toString().hashCode()));
                folder.mkdirs();
                File copy = new File(folder, name);
                synchronized (linked) {
                    linked.remove(copy.getAbsolutePath());
                }
                if (request == OPEN) {
                    try (InputStream in = getContentResolver().openInputStream(uri);
                         OutputStream out = new FileOutputStream(copy)) {
                        pipe(in, out);
                    }
                } else {
                    copy.delete();
                }
                Linked link = new Linked();
                link.uri = uri;
                link.written = link.seen = state(copy);
                synchronized (linked) {
                    linked.put(copy.getAbsolutePath(), link);
                }
                getSharedPreferences("files", MODE_PRIVATE).edit()
                        .putString(copy.getAbsolutePath(), uri.toString()).apply();
                reply(copy.getAbsolutePath());
            } catch (Exception e) {
                toast("Could not open the file: " + e.getMessage());
                reply("");
            }
        }).start();
    }

    private String displayName(Uri uri) {
        String name = null;
        try (Cursor cursor = getContentResolver().query(uri,
                new String[] { OpenableColumns.DISPLAY_NAME }, null, null, null)) {
            if (cursor != null && cursor.moveToFirst()) name = cursor.getString(0);
        }
        if (name == null || name.isEmpty()) name = "chart";
        return name.replace('/', '_');
    }

    private static String state(File file) {
        return file.exists() ? file.lastModified() + ":" + file.length() : "none";
    }

    /** Writes changed copies back to where they came from. {@code now}: do not wait for them to settle. */
    private void writeBack(boolean now) {
        synchronized (linked) {
            for (Map.Entry<String, Linked> entry : linked.entrySet()) {
                File copy = new File(entry.getKey());
                Linked link = entry.getValue();
                String current = state(copy);
                boolean settled = current.equals(link.seen);
                link.seen = current;
                if (current.equals("none") || current.equals(link.written) || !(now || settled)) continue;
                try (InputStream in = new FileInputStream(copy);
                     OutputStream out = getContentResolver().openOutputStream(link.uri, "wt")) {
                    pipe(in, out);
                    link.written = current;
                } catch (Exception e) {
                    link.written = current;      // report once, not every second
                    toast("Could not save " + copy.getName() + ": " + e.getMessage());
                }
            }
        }
    }

    private static void pipe(InputStream in, OutputStream out) throws IOException {
        if (in == null || out == null) throw new IOException("the file is not available");
        byte[] buffer = new byte[65536];
        int n;
        while ((n = in.read(buffer)) > 0) out.write(buffer, 0, n);
    }
}

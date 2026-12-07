package com.beefnasty.rpg;

import android.app.DownloadManager;
import android.app.NativeActivity;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Toast;

import java.io.File;

/**
 * Runs the native (C++) game full screen with the system bars hidden.
 *
 * The Michigan world data (~350 MB) is too big to ship inside the app, so on first launch
 * this downloads it from the project's GitHub release into the app's own storage. The
 * native side waits for the file to appear, then loads it.
 */
public class GameActivity extends NativeActivity {
    // Keep in sync with kWorldFile in android_main.cpp.
    static final String WORLD_FILE = "michigan-v1.mwp";
    static final String WORLD_URL =
            "https://github.com/Beefnasty96/android-rpg/releases/download/world-v1/michigan-v1.mwp";

    private final Handler handler = new Handler(Looper.getMainLooper());
    private long downloadId = -1;
    private int lastToastPercent = -1;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        hideSystemBars();
        ensureWorld();
    }

    @Override
    protected void onDestroy() {
        handler.removeCallbacksAndMessages(null);
        super.onDestroy();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideSystemBars();
    }

    private void hideSystemBars() {
        getWindow().setDecorFitsSystemWindows(false);
        WindowInsetsController c = getWindow().getInsetsController();
        if (c != null) {
            c.hide(WindowInsets.Type.systemBars());
            c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        }
    }

    // ------------------------------------------------------------- world download

    private File worldFile() { return new File(getExternalFilesDir(null), WORLD_FILE); }
    private File partFile() { return new File(getExternalFilesDir(null), WORLD_FILE + ".part"); }

    private void ensureWorld() {
        if (worldFile().exists()) return;
        DownloadManager dm = getSystemService(DownloadManager.class);
        SharedPreferences prefs = getSharedPreferences("world", MODE_PRIVATE);
        downloadId = prefs.getLong("downloadId", -1);
        int status = downloadId == -1 ? -1 : status(dm, downloadId);
        if (status == DownloadManager.STATUS_SUCCESSFUL) {
            finishDownload();
            return;
        }
        if (status != DownloadManager.STATUS_RUNNING && status != DownloadManager.STATUS_PENDING
                && status != DownloadManager.STATUS_PAUSED) {
            if (downloadId != -1) dm.remove(downloadId);
            partFile().delete();
            DownloadManager.Request req = new DownloadManager.Request(Uri.parse(WORLD_URL))
                    .setTitle("Michigan world data")
                    .setDescription("Downloading the game world (about 350 MB)")
                    .setNotificationVisibility(DownloadManager.Request.VISIBILITY_VISIBLE)
                    .setAllowedOverMetered(true)
                    .setDestinationInExternalFilesDir(this, null, WORLD_FILE + ".part");
            downloadId = dm.enqueue(req);
            prefs.edit().putLong("downloadId", downloadId).apply();
            Toast.makeText(this, "Downloading Michigan (about 350 MB, one time only). "
                    + "Progress is in your notifications.", Toast.LENGTH_LONG).show();
        }
        handler.postDelayed(this::poll, 1000);
    }

    private int status(DownloadManager dm, long id) {
        try (Cursor c = dm.query(new DownloadManager.Query().setFilterById(id))) {
            if (c == null || !c.moveToFirst()) return -1;
            return c.getInt(c.getColumnIndexOrThrow(DownloadManager.COLUMN_STATUS));
        }
    }

    private void poll() {
        DownloadManager dm = getSystemService(DownloadManager.class);
        try (Cursor c = dm.query(new DownloadManager.Query().setFilterById(downloadId))) {
            if (c == null || !c.moveToFirst()) {
                Toast.makeText(this, "World download was cancelled. Reopen the game to retry.",
                        Toast.LENGTH_LONG).show();
                return;
            }
            int status = c.getInt(c.getColumnIndexOrThrow(DownloadManager.COLUMN_STATUS));
            if (status == DownloadManager.STATUS_SUCCESSFUL) {
                finishDownload();
                return;
            }
            if (status == DownloadManager.STATUS_FAILED) {
                getSharedPreferences("world", MODE_PRIVATE).edit().remove("downloadId").apply();
                Toast.makeText(this, "World download failed. Check your connection and reopen the game.",
                        Toast.LENGTH_LONG).show();
                return;
            }
            long done = c.getLong(c.getColumnIndexOrThrow(DownloadManager.COLUMN_BYTES_DOWNLOADED_SO_FAR));
            long total = c.getLong(c.getColumnIndexOrThrow(DownloadManager.COLUMN_TOTAL_SIZE_BYTES));
            if (total > 0) {
                int pct = (int) (done * 100 / total);
                if (pct / 25 != lastToastPercent / 25 && pct > 0 && pct < 100) {
                    lastToastPercent = pct;
                    Toast.makeText(this, "Downloading Michigan: " + pct + "%", Toast.LENGTH_SHORT).show();
                }
            }
        }
        handler.postDelayed(this::poll, 1000);
    }

    private void finishDownload() {
        File part = partFile();
        if (part.exists() && part.renameTo(worldFile())) {
            getSharedPreferences("world", MODE_PRIVATE).edit().remove("downloadId").apply();
            Toast.makeText(this, "Michigan is ready. Loading...", Toast.LENGTH_SHORT).show();
        }
    }
}

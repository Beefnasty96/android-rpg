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
 * The island world data (a few hundred MB) is too big to ship inside the app, so on first
 * launch this downloads it from the project's GitHub release into the app's own storage. The
 * native side waits for the file to appear, then loads it. Files of older worlds (the
 * Michigan preview) are deleted to free the space.
 */
public class GameActivity extends NativeActivity {
    // Keep in sync with kWorldFile in android_main.cpp.
    static final String WORLD_FILE = "island-v4.mwp";
    static final String WORLD_URL =
            "https://github.com/Beefnasty96/android-rpg/releases/download/island-v4/island-v4.mwp";
    // World files from earlier builds that are no longer used.
    static final String[] OLD_WORLD_FILES = {"michigan-v1.mwp", "michigan-v1.mwp.part", "island-v1.mwp", "island-v1.mwp.part", "island-v2.mwp", "island-v2.mwp.part", "island-v3.mwp", "island-v3.mwp.part"};
    static final String PREF_DOWNLOAD = "downloadId_" + WORLD_FILE;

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

    private void deleteOldWorlds() {
        for (String name : OLD_WORLD_FILES) {
            File f = new File(getExternalFilesDir(null), name);
            if (f.exists()) f.delete();
        }
        SharedPreferences prefs = getSharedPreferences("world", MODE_PRIVATE);
        long old = prefs.getLong("downloadId", -1);  // the Michigan download, if one was running
        if (old != -1) {
            getSystemService(DownloadManager.class).remove(old);
            prefs.edit().remove("downloadId").apply();
        }
        for (String oldIslandFile : new String[] {"island-v1.mwp", "island-v2.mwp", "island-v3.mwp"}) {  // earlier island builds
            long oldIsland = prefs.getLong("downloadId_" + oldIslandFile, -1);
            if (oldIsland != -1) {
                getSystemService(DownloadManager.class).remove(oldIsland);
                prefs.edit().remove("downloadId_" + oldIslandFile).apply();
            }
        }
    }

    private void ensureWorld() {
        deleteOldWorlds();
        if (worldFile().exists()) return;
        DownloadManager dm = getSystemService(DownloadManager.class);
        SharedPreferences prefs = getSharedPreferences("world", MODE_PRIVATE);
        downloadId = prefs.getLong(PREF_DOWNLOAD, -1);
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
                    .setTitle("Island world data")
                    .setDescription("Downloading the game world (about 430 MB)")
                    .setNotificationVisibility(DownloadManager.Request.VISIBILITY_VISIBLE)
                    .setAllowedOverMetered(true)
                    .setDestinationInExternalFilesDir(this, null, WORLD_FILE + ".part");
            downloadId = dm.enqueue(req);
            prefs.edit().putLong(PREF_DOWNLOAD, downloadId).apply();
            Toast.makeText(this, "Downloading the island world (about 430 MB, one time only). "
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
                getSharedPreferences("world", MODE_PRIVATE).edit().remove(PREF_DOWNLOAD).apply();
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
                    Toast.makeText(this, "Downloading the world: " + pct + "%", Toast.LENGTH_SHORT).show();
                }
            }
        }
        handler.postDelayed(this::poll, 1000);
    }

    private void finishDownload() {
        File part = partFile();
        if (part.exists() && part.renameTo(worldFile())) {
            getSharedPreferences("world", MODE_PRIVATE).edit().remove(PREF_DOWNLOAD).apply();
            Toast.makeText(this, "The island is ready. Loading...", Toast.LENGTH_SHORT).show();
        }
    }
}

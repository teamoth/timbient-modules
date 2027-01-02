package com.timbient.modules;

import android.content.ClipData;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.PowerManager;
import android.provider.OpenableColumns;
import android.provider.Settings;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import org.libsdl.app.SDLActivity;

// The window Android opens: the app itself (C++) draws everything in it
public class TimbientActivity extends SDLActivity {
    @Override protected String[] getLibraries() { return new String[] { "SDL3", "main" }; }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (state == null) take(getIntent());
        if (Build.VERSION.SDK_INT >= 33 && checkSelfPermission("android.permission.POST_NOTIFICATIONS") != PackageManager.PERMISSION_GRANTED)
            requestPermissions(new String[] { "android.permission.POST_NOTIFICATIONS" }, 7001);
        startForegroundService(new Intent(this, PlayService.class));
    }

    // sessions shared to the app, or opened with it, from Google Drive, Files and so on: kept until the app asks for them
    private final java.util.ArrayDeque<String> given = new java.util.ArrayDeque<>();
    @Override protected void onNewIntent(Intent i) { super.onNewIntent(i); take(i); }
    private void take(Intent i) {
        if (i == null || (i.getFlags() & Intent.FLAG_ACTIVITY_LAUNCHED_FROM_HISTORY) != 0) return;
        java.util.ArrayList<Uri> us = new java.util.ArrayList<>(); String a = i.getAction();
        try {
            if (Intent.ACTION_VIEW.equals(a)) us.add(i.getData());
            else if (Intent.ACTION_SEND.equals(a)) us.add((Uri) i.getParcelableExtra(Intent.EXTRA_STREAM));
            else if (Intent.ACTION_SEND_MULTIPLE.equals(a)) { java.util.ArrayList<Uri> l = i.getParcelableArrayListExtra(Intent.EXTRA_STREAM); if (l != null) us.addAll(l); }
            synchronized (given) { for (Uri u : us) if (u != null && "content".equals(u.getScheme())) given.add(u.toString()); }
        } catch (RuntimeException e) { }
    }
    public String takeFile(String x, String y) { synchronized (given) { return given.isEmpty() ? "" : given.poll(); } }

    private static boolean same(File a, File b) throws java.io.IOException {
        if (a.length() != b.length()) return false;
        try (InputStream x = new java.io.BufferedInputStream(new java.io.FileInputStream(a)); InputStream y = new java.io.BufferedInputStream(new java.io.FileInputStream(b))) { int c; while ((c = x.read()) >= 0) if (c != y.read()) return false; return true; }
    }

    // ---- asked for by the app (phone.h, phoneAsk), each with a number in and a number out ----

    static native void nativePhone(int what);   // told to the app: 1 the sound is ours (again), 2 another app is playing now, 3 dip for a moment, 4 a call, 10 PAUSE or PLAY in the notification

    // Audio focus: Android's way of letting one app play at a time. Asking for it pauses music apps
    private AudioFocusRequest focus;
    public int askFocus(int x) {
        AudioManager am = getSystemService(AudioManager.class);
        if (focus == null) focus = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
            .setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_MEDIA).setContentType(AudioAttributes.CONTENT_TYPE_MUSIC).build())
            .setOnAudioFocusChangeListener(c -> nativePhone(c == AudioManager.AUDIOFOCUS_LOSS ? 2 : c > 0 ? 1 : inCall(0) != 0 ? 4 : 3), new Handler(Looper.getMainLooper())).build();
        return am.requestAudioFocus(focus) == AudioManager.AUDIOFOCUS_REQUEST_GRANTED ? 1 : 0;
    }
    public int dropFocus(int x) { if (focus != null) getSystemService(AudioManager.class).abandonAudioFocusRequest(focus); return 0; }
    public int inCall(int x) { return getSystemService(AudioManager.class).getMode() == AudioManager.MODE_NORMAL ? 0 : 1; }
    public int setPaused(int p) { runOnUiThread(() -> PlayService.setPaused(p != 0)); return 0; }

    // what keeps it playing behind other apps: 1 notifications are allowed, 2 battery use is Unrestricted
    public int keepStatus(int x) {
        return (getSystemService(android.app.NotificationManager.class).areNotificationsEnabled() ? 1 : 0) | (getSystemService(PowerManager.class).isIgnoringBatteryOptimizations(getPackageName()) ? 2 : 0);
    }
    public int openKeep(int which) {
        try { startActivity(which == 1 ? new Intent(Settings.ACTION_APP_NOTIFICATION_SETTINGS).putExtra(Settings.EXTRA_APP_PACKAGE, getPackageName())
            : new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:" + getPackageName()))); return 1; } catch (Exception e) { return 0; }
    }

    // a file in files/share, sent wherever the share menu says
    public String shareFile(String name, String unused) {
        try {
            Uri u = new Uri.Builder().scheme("content").authority("com.timbient.modules.share").appendPath(name).build();
            Intent i = new Intent(Intent.ACTION_SEND).setType("application/octet-stream").putExtra(Intent.EXTRA_STREAM, u).putExtra(Intent.EXTRA_SUBJECT, name).putExtra(Intent.EXTRA_TITLE, name).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
            i.setClipData(ClipData.newRawUri(name, u)); startActivity(Intent.createChooser(i, null).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)); return "ok";
        } catch (Exception e) { return ""; }
    }

    // a file picked in the system's window, copied into dir under its own name: where it is now, or ""
    public String importFile(String uri, String dir) {
        try {
            Uri u = Uri.parse(uri); String name = null;
            try (Cursor c = getContentResolver().query(u, new String[] { OpenableColumns.DISPLAY_NAME }, null, null, null)) { if (c != null && c.moveToFirst()) name = c.getString(0); }
            if (name == null || name.isEmpty()) name = "file";
            name = name.replace('/', '-').replace('\\', '-'); while (name.startsWith(".")) name = name.substring(1);
            File d = new File(dir); d.mkdirs(); File tmp = new File(d, "." + name + ".part"), to = new File(d, name);
            try (InputStream in = getContentResolver().openInputStream(u); OutputStream out = new FileOutputStream(tmp)) { byte[] b = new byte[65536]; int n; while ((n = in.read(b)) > 0) out.write(b, 0, n); }
            // one of that name already, and not the same: this one is numbered, so nothing changed on the phone is lost
            int dot = name.lastIndexOf('.'); String stem = dot > 0 ? name.substring(0, dot) : name, ext = dot > 0 ? name.substring(dot) : "";
            for (int k = 2; to.exists() && !same(tmp, to); k++) to = new File(d, stem + " " + k + ext);
            return tmp.renameTo(to) ? to.getPath() : "";
        } catch (Exception e) { return ""; }
    }
}

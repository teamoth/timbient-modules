package com.timbient.modules;

import android.content.Intent;
import android.content.pm.PackageManager;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.OpenableColumns;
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
        if (Build.VERSION.SDK_INT >= 33 && checkSelfPermission("android.permission.POST_NOTIFICATIONS") != PackageManager.PERMISSION_GRANTED)
            requestPermissions(new String[] { "android.permission.POST_NOTIFICATIONS" }, 7001);
        startForegroundService(new Intent(this, PlayService.class));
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
            return tmp.renameTo(to) ? to.getPath() : "";
        } catch (Exception e) { return ""; }
    }
}

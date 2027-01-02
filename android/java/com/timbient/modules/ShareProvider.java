package com.timbient.modules;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import java.io.File;
import java.io.FileNotFoundException;

// Lets the app picked in the share menu read the one session being shared (files/share, and nothing else)
public class ShareProvider extends ContentProvider {
    private File file(Uri u) { return new File(new File(getContext().getFilesDir(), "share"), new File(String.valueOf(u.getLastPathSegment())).getName()); }
    @Override public boolean onCreate() { return true; }
    @Override public String getType(Uri u) { return "application/octet-stream"; }
    @Override public ParcelFileDescriptor openFile(Uri u, String mode) throws FileNotFoundException {
        if (!"r".equals(mode)) throw new FileNotFoundException("read only");
        return ParcelFileDescriptor.open(file(u), ParcelFileDescriptor.MODE_READ_ONLY);
    }
    @Override public Cursor query(Uri u, String[] cols, String sel, String[] args, String order) {
        if (cols == null) cols = new String[] { OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE };
        MatrixCursor c = new MatrixCursor(cols, 1); Object[] row = new Object[cols.length]; File f = file(u);
        for (int i = 0; i < cols.length; i++) row[i] = OpenableColumns.DISPLAY_NAME.equals(cols[i]) ? f.getName() : OpenableColumns.SIZE.equals(cols[i]) ? (Object) f.length() : null;
        c.addRow(row); return c;
    }
    @Override public Uri insert(Uri u, ContentValues v) { return null; }
    @Override public int delete(Uri u, String s, String[] a) { return 0; }
    @Override public int update(Uri u, ContentValues v, String s, String[] a) { return 0; }
}

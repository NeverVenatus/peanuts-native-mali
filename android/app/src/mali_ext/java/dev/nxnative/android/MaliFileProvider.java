package dev.nxnative.android;
// [MALI-EXT] The one file the system installer may read from this app: an APK the updater downloaded and checked, in cache/updates/mali/. The app has no AndroidX, so this is
// the small FileProvider the updater needs: read-only, one folder, plain file names, no listing, no writes. URI: content://<applicationId>.maliupdate/apk/<name>.apk

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.util.regex.Pattern;

public final class MaliFileProvider extends ContentProvider {
    static final String DIR = "updates/mali";
    private static final Pattern NAME = Pattern.compile("[A-Za-z0-9._-]{1,120}\\.apk");

    static Uri uri(Context c, File apk) {
        return new Uri.Builder().scheme("content").authority(c.getPackageName() + ".maliupdate").appendPath("apk").appendPath(apk.getName()).build();
    }

    /** The file a URI names, when it is a plain *.apk name directly in the folder (no path tricks, no links out of it); null otherwise */
    private File file(Uri u) {
        Context c = getContext();
        if (c == null || u.getPathSegments().size() != 2 || !"apk".equals(u.getPathSegments().get(0))) return null;
        String name = u.getPathSegments().get(1);
        if (!NAME.matcher(name).matches() || name.contains("..")) return null;
        try {
            File dir = new File(c.getCacheDir(), DIR).getCanonicalFile();
            File f = new File(dir, name).getCanonicalFile();
            return dir.equals(f.getParentFile()) && f.isFile() ? f : null;
        } catch (IOException e) { return null; }
    }

    @Override public boolean onCreate() { return true; }

    @Override public ParcelFileDescriptor openFile(Uri u, String mode) throws FileNotFoundException {
        File f = file(u);
        if (f == null || !"r".equals(mode)) throw new FileNotFoundException("not an update file");
        return ParcelFileDescriptor.open(f, ParcelFileDescriptor.MODE_READ_ONLY);
    }

    @Override public Cursor query(Uri u, String[] projection, String selection, String[] args, String order) {
        File f = file(u);
        if (f == null) return null;
        MatrixCursor m = new MatrixCursor(new String[] {OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE});
        m.addRow(new Object[] {f.getName(), f.length()});
        return m;
    }

    @Override public String getType(Uri u) { return file(u) != null ? "application/vnd.android.package-archive" : null; }
    @Override public Uri insert(Uri u, ContentValues v) { throw new UnsupportedOperationException("read only"); }
    @Override public int delete(Uri u, String s, String[] a) { throw new UnsupportedOperationException("read only"); }
    @Override public int update(Uri u, ContentValues v, String s, String[] a) { throw new UnsupportedOperationException("read only"); }
}

package org.homm5.port;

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

/** Hands the report ZIP to the app the player picks in the share sheet. Not exported: the receiving app gets
 *  read access to this one URI for this one share (FLAG_GRANT_READ_URI_PERMISSION). It serves nothing but
 *  the current report in the cache folder "report". */
public final class ReportProvider extends ContentProvider {
    static final String NAME = "heroes-v-report-\\d{8}-\\d{4}\\.zip";

    public static File folder(Context context) { return new File(context.getCacheDir(), "report"); }

    public static Uri uri(Context context, File report) {
        return new Uri.Builder().scheme("content").authority(context.getPackageName() + ".report").appendPath(report.getName()).build();
    }

    private File file(Uri uri) throws FileNotFoundException {
        String name = uri.getPathSegments().size() == 1 ? uri.getLastPathSegment() : null;
        File file = name != null && name.matches(NAME) ? new File(folder(getContext()), name) : null;
        if (file == null || !file.isFile()) throw new FileNotFoundException("no such report");
        return file;
    }

    @Override public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        if (!"r".equals(mode)) throw new FileNotFoundException("read only");
        return ParcelFileDescriptor.open(file(uri), ParcelFileDescriptor.MODE_READ_ONLY);
    }

    @Override public Cursor query(Uri uri, String[] projection, String selection, String[] arguments, String order) {
        File file;
        try { file = file(uri); }
        catch (FileNotFoundException e) { return null; }
        String[] columns = projection != null ? projection : new String[] {OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE};
        Object[] row = new Object[columns.length];
        for (int i = 0; i < columns.length; ++i)
            row[i] = OpenableColumns.DISPLAY_NAME.equals(columns[i]) ? file.getName()
                : OpenableColumns.SIZE.equals(columns[i]) ? (Object) file.length() : null;
        MatrixCursor cursor = new MatrixCursor(columns, 1);
        cursor.addRow(row);
        return cursor;
    }

    @Override public boolean onCreate() { return true; }
    @Override public String getType(Uri uri) { return "application/zip"; }
    @Override public Uri insert(Uri uri, ContentValues values) { throw new UnsupportedOperationException(); }
    @Override public int delete(Uri uri, String selection, String[] arguments) { throw new UnsupportedOperationException(); }
    @Override public int update(Uri uri, ContentValues values, String selection, String[] arguments) { throw new UnsupportedOperationException(); }
}

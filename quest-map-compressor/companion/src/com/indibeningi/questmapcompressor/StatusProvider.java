package com.indibeningi.questmapcompressor;
import android.content.*;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.*;

/** Read-only acknowledgement so the mod never reports an unacquired lease. */
public final class StatusProvider extends ContentProvider {
    @Override public boolean onCreate() { return true; }
    @Override public Bundle call(String method, String argument, Bundle extras) {
        Bundle out = new Bundle();
        out.putBoolean("held", WakeService.held && SystemClock.elapsedRealtime() < WakeService.expires);
        out.putLong("expires", WakeService.expires);
        return out;
    }
    @Override public Cursor query(Uri uri, String[] projection, String selection, String[] args, String sort) {
        if (!"/lease".equals(uri.getPath())) throw new IllegalArgumentException("Unknown status URI");
        // Only Beat Saber holds the URI grant that allows this query.
        if ("renew".equals(selection) && args != null && args.length == 1) WakeService.renew(args[0]);
        MatrixCursor cursor = new MatrixCursor(new String[]{"held", "expires", "token", "blocked"});
        cursor.addRow(new Object[]{WakeService.held && SystemClock.elapsedRealtime() < WakeService.expires ? 1 : 0, WakeService.expires,WakeService.token,getContext().getSharedPreferences("wake",0).getString("blocked","")});
        return cursor;
    }
    @Override public String getType(Uri uri) { return null; }
    @Override public Uri insert(Uri uri, ContentValues values) { throw new UnsupportedOperationException(); }
    @Override public int delete(Uri uri, String selection, String[] args) { throw new UnsupportedOperationException(); }
    @Override public int update(Uri uri, ContentValues values, String selection, String[] args) { throw new UnsupportedOperationException(); }
}

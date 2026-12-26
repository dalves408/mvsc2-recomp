package org.mvc2.recomp;

import android.content.ContentProvider;
import android.content.ContentProviderClient;
import android.content.ContentValues;
import android.content.Context;
import android.database.Cursor;
import android.net.Uri;

/* Holds nothing: asking for it starts the process it shares with GameService. Some tablets (an onn with Android 14) refuse
 * to start any process for a service ("process is bad"), but not for a provider, and bind to the service once it is up. */
public class GameStart extends ContentProvider {
    public static class Two extends GameStart { }

    /* Unstable: the end of that process must not take this one along. */
    static boolean start(Context c, boolean two) {
        ContentProviderClient p = null;
        try { p = c.getContentResolver().acquireUnstableContentProviderClient("org.mvc2.recomp.start" + (two ? "2" : "1")); }
        catch (RuntimeException e) { android.util.Log.w("mvc2", "start: " + e); }
        if (p == null) return false;
        p.close();
        return true;
    }

    @Override public boolean onCreate() { return true; }
    @Override public Cursor query(Uri u, String[] p, String s, String[] a, String o) { return null; }
    @Override public String getType(Uri u) { return null; }
    @Override public Uri insert(Uri u, ContentValues v) { return null; }
    @Override public int delete(Uri u, String s, String[] a) { return 0; }
    @Override public int update(Uri u, ContentValues v, String s, String[] a) { return 0; }
}

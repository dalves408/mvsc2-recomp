package org.mvc2.recomp;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.ClipData;
import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.Build;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.provider.MediaStore;
import android.provider.OpenableColumns;
import android.widget.Toast;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.text.SimpleDateFormat;
import java.util.Arrays;
import java.util.Date;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/* "Report a problem" in the menu: the last logs, the settings and what device this is, in one zip without names, addresses
 * and room keys (ReportText), handed to Android's share screen. It goes nowhere by itself: the player picks the app, and
 * sees the file there first. As a provider this class only lets the picked app read that one file. */
public class Report extends ContentProvider {
    private static final String AT = "org.mvc2.recomp.report", ISSUES = "https://github.com/dalves408/mvsc2-recomp/issues";
    private static final int LOGS = 10;
    private static final long MOST = 24L << 20;             /* of text, which packs to about a tenth */
    static Context sIn;                                     /* the window's process, or a room's game */
    private static boolean sBusy;

    static void send() {
        final Context c = sIn;
        synchronized (Report.class) {
            if (c == null || sBusy) return;
            sBusy = true;
        }
        say(c, "Collecting the logs...");
        new Thread(new Runnable() { public void run() {
            try { share(c, make(c)); }
            catch (Exception e) {
                android.util.Log.w("mvc2", "report", e);
                say(c, "The report could not be made: " + e.getMessage());
            }
            synchronized (Report.class) { sBusy = false; }
        } }, "report").start();
    }

    private static void say(final Context c, final String s) {
        new Handler(Looper.getMainLooper()).post(new Runnable() { public void run() { Toast.makeText(c, s, Toast.LENGTH_LONG).show(); } });
    }
    private static File dir(Context c) { return new File(c.getCacheDir(), "report"); }

    private static File make(Context c) throws IOException {
        File base = new File(GameActivity.base(c), "data"), out = dir(c);
        out.mkdirs();
        File[] was = out.listFiles();
        if (was != null) for (File f : was) f.delete();     /* the last report's */
        File zip = new File(out, "mvc2-report-" + new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(new Date()) + ".zip");
        File ini = new File(base, "settings.ini");
        ReportText t = new ReportText(name(ini));
        File[] logs = new File(base, "logs").listFiles((d, n) -> n.startsWith("mvc2-") && n.endsWith(".log"));
        if (logs == null) logs = new File[0];
        Arrays.sort(logs, (a, b) -> Long.compare(b.lastModified(), a.lastModified()));
        long left = MOST;
        try (ZipOutputStream z = new ZipOutputStream(new FileOutputStream(zip))) {
            z.putNextEntry(new ZipEntry("device.txt"));
            z.write(t.clean(about(c)).getBytes("UTF-8"));
            z.closeEntry();
            if (ini.exists()) put(z, ini, "settings.ini", t, true, 1 << 20);
            File net = new File(base, "netplay.log");
            if (net.exists()) left -= put(z, net, "netplay.log", t, false, 4 << 20);
            for (int i = 0; i < logs.length && i < LOGS && left > 0; i++) left -= put(z, logs[i], "logs/" + logs[i].getName(), t, false, left);
        }
        return zip;
    }
    /* Line by line; of a file that is too long, its end. */
    private static long put(ZipOutputStream z, File f, String as, ReportText t, boolean ini, long most) throws IOException {
        long n = 0;
        ZipEntry e = new ZipEntry(as);
        e.setTime(f.lastModified());
        z.putNextEntry(e);
        try (FileInputStream i = new FileInputStream(f); BufferedReader r = new BufferedReader(new InputStreamReader(i, "UTF-8"), 65536)) {
            if (f.length() > most) {
                i.getChannel().position(f.length() - most);
                r.readLine();
                z.write("[REPORT] the start was left out\n".getBytes());
            }
            for (String l; (l = r.readLine()) != null && n <= most; ) {
                byte[] b = ((ini ? t.setting(l) : t.clean(l)) + "\n").getBytes("UTF-8");
                z.write(b);
                n += b.length;
            }
        }
        z.closeEntry();
        return n;
    }
    private static String name(File ini) {
        try (BufferedReader r = new BufferedReader(new InputStreamReader(new FileInputStream(ini), "UTF-8"))) {
            for (String l; (l = r.readLine()) != null; ) if (l.startsWith("name=")) return l.substring(5);
        } catch (IOException e) { }
        return null;
    }

    private static String about(Context c) {
        StringBuilder b = new StringBuilder("MvC2 Recomp problem report\n\n");
        try {
            android.content.pm.PackageInfo p = c.getPackageManager().getPackageInfo(c.getPackageName(), 0);
            b.append("version: ").append(p.versionName).append(", installed ").append(new Date(p.lastUpdateTime)).append('\n');
        } catch (Exception e) { }
        b.append("device: ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL).append(" (").append(Build.DEVICE).append(")\n");
        b.append("Android: ").append(Build.VERSION.RELEASE).append(", ").append(Build.DISPLAY).append('\n');
        b.append("chip: ").append(Build.HARDWARE).append(' ').append(Build.BOARD);
        if (Build.VERSION.SDK_INT >= 31) b.append(", ").append(Build.SOC_MANUFACTURER).append(' ').append(Build.SOC_MODEL);
        ActivityManager am = (ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
        ActivityManager.MemoryInfo m = new ActivityManager.MemoryInfo();
        am.getMemoryInfo(m);
        b.append("\nmemory: ").append(m.totalMem >> 20).append(" MB, ").append(m.availMem >> 20).append(" MB free").append(m.lowMemory ? ", low" : "");
        b.append("\nstorage: ").append(new File(GameActivity.base(c)).getUsableSpace() >> 20).append(" MB free\n");
        android.util.DisplayMetrics d = c.getResources().getDisplayMetrics();
        b.append("screen: ").append(d.widthPixels).append(" x ").append(d.heightPixels).append('\n');
        if (Build.VERSION.SDK_INT >= 30) {                  /* what Android knows of how the last runs ended */
            b.append("\nhow the last runs ended:\n");
            try {
                for (ApplicationExitInfo x : am.getHistoricalProcessExitReasons(null, 0, 16))
                    b.append(new Date(x.getTimestamp())).append("  ").append(x.getProcessName()).append("  reason ").append(x.getReason()).append(why(x.getReason()))
                        .append(", status ").append(x.getStatus()).append(x.getDescription() != null ? ", " + x.getDescription() : "").append('\n');
            } catch (RuntimeException e) { b.append(e).append('\n'); }
        }
        return b.toString();
    }
    private static String why(int r) {
        switch (r) {
        case ApplicationExitInfo.REASON_EXIT_SELF: return " (ended itself)";
        case ApplicationExitInfo.REASON_SIGNALED: return " (stopped by a signal)";
        case ApplicationExitInfo.REASON_LOW_MEMORY: return " (out of memory)";
        case ApplicationExitInfo.REASON_CRASH: case ApplicationExitInfo.REASON_CRASH_NATIVE: return " (crashed)";
        case ApplicationExitInfo.REASON_ANR: return " (did not answer)";
        case ApplicationExitInfo.REASON_USER_REQUESTED: case ApplicationExitInfo.REASON_USER_STOPPED: return " (closed by the user)";
        default: return "";
        }
    }

    private static void share(Context c, File zip) throws IOException {
        Uri u = Uri.parse("content://" + AT + "/" + zip.getName());
        Intent i = new Intent(Intent.ACTION_SEND).setType("application/zip").putExtra(Intent.EXTRA_STREAM, u)
            .putExtra(Intent.EXTRA_SUBJECT, "MvC2 Recomp problem report")
            .putExtra(Intent.EXTRA_TEXT, "What happened, and what were you doing just before?\n\n\n(Problems are collected at " + ISSUES + ")")
            .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        i.setClipData(ClipData.newRawUri(zip.getName(), u));
        if (!c.getPackageManager().queryIntentActivities(i, 0).isEmpty())
            c.startActivity(Intent.createChooser(i, "Send the problem report").addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_GRANT_READ_URI_PERMISSION));
        else {                                              /* a TV box, say: nothing to share with */
            ContentValues v = new ContentValues();
            v.put(MediaStore.MediaColumns.DISPLAY_NAME, zip.getName());
            v.put(MediaStore.MediaColumns.MIME_TYPE, "application/zip");
            v.put(MediaStore.MediaColumns.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS);
            Uri to = c.getContentResolver().insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, v);
            if (to == null) throw new IOException("no place to save it");
            try (InputStream in = new FileInputStream(zip); OutputStream o = c.getContentResolver().openOutputStream(to)) {
                byte[] b = new byte[65536];
                for (int k; (k = in.read(b)) > 0; ) o.write(b, 0, k);
            }
            say(c, "Saved in Downloads: " + zip.getName());
        }
    }

    /* ---- the picked app reads the file ---- */
    private File file(Uri u) {
        String n = u.getLastPathSegment();
        return n != null && n.matches("mvc2-report-[0-9-]+\\.zip") ? new File(dir(getContext()), n) : null;
    }
    @Override public boolean onCreate() { return true; }
    @Override public String getType(Uri u) { return "application/zip"; }
    @Override public ParcelFileDescriptor openFile(Uri u, String mode) throws java.io.FileNotFoundException {
        File f = file(u);
        if (f == null || !"r".equals(mode)) throw new java.io.FileNotFoundException();
        return ParcelFileDescriptor.open(f, ParcelFileDescriptor.MODE_READ_ONLY);
    }
    @Override public Cursor query(Uri u, String[] want, String s, String[] a, String o) {
        File f = file(u);
        if (want == null) want = new String[] { OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE };
        MatrixCursor c = new MatrixCursor(want);
        if (f == null) return c;
        Object[] r = new Object[want.length];
        for (int i = 0; i < r.length; i++) r[i] = OpenableColumns.DISPLAY_NAME.equals(want[i]) ? f.getName() : OpenableColumns.SIZE.equals(want[i]) ? (Object) f.length() : null;
        c.addRow(r);
        return c;
    }
    @Override public Uri insert(Uri u, ContentValues v) { return null; }
    @Override public int delete(Uri u, String s, String[] a) { return 0; }
    @Override public int update(Uri u, ContentValues v, String s, String[] a) { return 0; }
}

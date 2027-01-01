package org.mvc2.recomp;

import android.content.Context;
import android.content.Intent;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.CancellationSignal;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import android.provider.DocumentsContract.Root;
import android.provider.DocumentsProvider;
import android.webkit.MimeTypeMap;
import java.io.File;
import java.io.FileNotFoundException;
import java.io.IOException;

/* The player's music, border pictures and mods in Android's Files app: file managers may not look into Android/data (Android 11
 * and later). Only those three folders; a document's id is its path under the game's folder ("" for the top). */
public class Files extends DocumentsProvider {
    private static final String AT = "org.mvc2.recomp.files", NAME = "Marvel vs. Capcom 2";
    private static final String[] TOPS = { "music", "borders", "mods" };
    private static final String[] ROOT = { Root.COLUMN_ROOT_ID, Root.COLUMN_DOCUMENT_ID, Root.COLUMN_TITLE, Root.COLUMN_SUMMARY, Root.COLUMN_FLAGS, Root.COLUMN_ICON };
    private static final String[] DOC = { Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE, Document.COLUMN_FLAGS, Document.COLUMN_SIZE, Document.COLUMN_LAST_MODIFIED };

    /* The menu's buttons (port_android_folder): false when this Android has nothing to show it with. */
    static boolean open(String top) {
        Context c = Report.sIn;
        if (c == null) return false;
        new File(GameActivity.base(c), top).mkdirs();
        Intent[] tries = {
            new Intent(Intent.ACTION_VIEW).setDataAndType(DocumentsContract.buildDocumentUri(AT, top), Document.MIME_TYPE_DIR),
            new Intent(Intent.ACTION_VIEW).setDataAndType(DocumentsContract.buildRootUri(AT, "mvc2"), Root.MIME_TYPE_ITEM) };
        for (Intent i : tries) {
            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
            for (String p : new String[] { "com.google.android.documentsui", "com.android.documentsui", null })
                try { c.startActivity(i.setPackage(p)); return true; } catch (RuntimeException e) { }     /* not there, or not for this */
        }
        final String where = "Android/data/" + c.getPackageName() + "/files/" + top;
        final Context k = c;
        new android.os.Handler(android.os.Looper.getMainLooper()).post(new Runnable() { public void run() {
            android.widget.Toast.makeText(k, "No Files app here. The folder is " + where, android.widget.Toast.LENGTH_LONG).show(); } });
        return false;
    }

    private File base() { return new File(GameActivity.base(getContext())); }
    private File file(String id) throws FileNotFoundException {
        if (id.isEmpty() || id.equals("/")) return base();
        try {
            File f = new File(base(), id).getCanonicalFile();
            for (String t : TOPS) {
                File top = new File(base(), t).getCanonicalFile();
                if (f.equals(top) || f.getPath().startsWith(top.getPath() + "/")) return f;
            }
        } catch (IOException e) { }
        throw new FileNotFoundException(id);
    }
    private static boolean top(String id) { for (String t : TOPS) if (t.equals(id)) return true; return false; }
    private static String mime(File f) {
        if (f.isDirectory()) return Document.MIME_TYPE_DIR;
        int d = f.getName().lastIndexOf('.');
        String m = d < 0 ? null : MimeTypeMap.getSingleton().getMimeTypeFromExtension(f.getName().substring(d + 1).toLowerCase(java.util.Locale.US));
        return m != null ? m : "application/octet-stream";
    }
    private void row(MatrixCursor c, String id, File f) {
        boolean all = id.equals("/");
        int fl = f.isDirectory() ? all ? 0 : Document.FLAG_DIR_SUPPORTS_CREATE : Document.FLAG_SUPPORTS_WRITE;
        if (!all && !top(id)) fl |= Document.FLAG_SUPPORTS_DELETE | Document.FLAG_SUPPORTS_RENAME;
        c.newRow().add(Document.COLUMN_DOCUMENT_ID, id).add(Document.COLUMN_DISPLAY_NAME, all ? NAME : f.getName()).add(Document.COLUMN_MIME_TYPE, mime(f))
            .add(Document.COLUMN_FLAGS, fl).add(Document.COLUMN_SIZE, f.isDirectory() ? null : (Long) f.length()).add(Document.COLUMN_LAST_MODIFIED, f.lastModified());
    }
    private void changed(String parent) { getContext().getContentResolver().notifyChange(DocumentsContract.buildChildDocumentsUri(AT, parent), null); }
    private static String parent(String id) { return id.substring(0, id.lastIndexOf('/')); }
    private static String clean(String name) throws FileNotFoundException {
        if (name == null || name.isEmpty() || name.startsWith(".") || name.indexOf('/') >= 0) throw new FileNotFoundException(name);
        return name;
    }

    @Override public boolean onCreate() { return true; }
    @Override public Cursor queryRoots(String[] want) {
        MatrixCursor c = new MatrixCursor(want != null ? want : ROOT);
        c.newRow().add(Root.COLUMN_ROOT_ID, "mvc2").add(Root.COLUMN_DOCUMENT_ID, "/").add(Root.COLUMN_TITLE, NAME).add(Root.COLUMN_SUMMARY, "Music, borders and mods")
            .add(Root.COLUMN_FLAGS, Root.FLAG_SUPPORTS_CREATE | Root.FLAG_LOCAL_ONLY | Root.FLAG_SUPPORTS_IS_CHILD).add(Root.COLUMN_ICON, getContext().getApplicationInfo().icon);
        return c;
    }
    @Override public Cursor queryDocument(String id, String[] want) throws FileNotFoundException {
        MatrixCursor c = new MatrixCursor(want != null ? want : DOC);
        File f = file(id);
        if (!f.exists()) throw new FileNotFoundException(id);
        row(c, id, f);
        return c;
    }
    @Override public Cursor queryChildDocuments(String id, String[] want, String sort) throws FileNotFoundException {
        MatrixCursor c = new MatrixCursor(want != null ? want : DOC);
        if (id.equals("/")) for (String t : TOPS) { File f = new File(base(), t); f.mkdirs(); row(c, t, f); }
        else {
            File[] l = file(id).listFiles();
            if (l != null) for (File f : l) if (!f.getName().startsWith(".")) row(c, id + "/" + f.getName(), f);
        }
        c.setNotificationUri(getContext().getContentResolver(), DocumentsContract.buildChildDocumentsUri(AT, id));
        return c;
    }
    @Override public boolean isChildDocument(String p, String id) { return p.equals("/") || id.equals(p) || id.startsWith(p + "/"); }
    /* What the Files app asks to open a folder straight away. */
    @Override public DocumentsContract.Path findDocumentPath(String from, String id) throws FileNotFoundException {
        java.util.ArrayList<String> l = new java.util.ArrayList<>();
        file(id);
        if (from != null && !isChildDocument(from, id)) throw new FileNotFoundException(id);
        for (String k = id; ; k = k.indexOf('/') > 0 ? parent(k) : "/") {
            l.add(0, k);
            if (k.equals(from) || k.equals("/")) break;
        }
        return new DocumentsContract.Path(from == null ? "mvc2" : null, l);
    }
    @Override public ParcelFileDescriptor openDocument(String id, String mode, CancellationSignal s) throws FileNotFoundException {
        return ParcelFileDescriptor.open(file(id), ParcelFileDescriptor.parseMode(mode));
    }
    @Override public String createDocument(String p, String mime, String name) throws FileNotFoundException {
        File d = file(p), f = new File(d, clean(name));
        int dot = name.lastIndexOf('.');
        if (p.equals("/")) throw new FileNotFoundException(p);
        for (int i = 1; f.exists(); i++) f = new File(d, dot > 0 ? name.substring(0, dot) + " (" + i + ")" + name.substring(dot) : name + " (" + i + ")");
        try { if (Document.MIME_TYPE_DIR.equals(mime) ? !f.mkdir() : !f.createNewFile()) throw new FileNotFoundException(name); }
        catch (IOException e) { throw new FileNotFoundException(name + ": " + e.getMessage()); }
        changed(p);
        return p + "/" + f.getName();
    }
    @Override public String renameDocument(String id, String name) throws FileNotFoundException {
        if (id.equals("/") || top(id)) throw new FileNotFoundException(id);
        File f = file(id), to = new File(f.getParentFile(), clean(name));
        if (to.exists() || !f.renameTo(to)) throw new FileNotFoundException(name);
        changed(parent(id));
        return parent(id) + "/" + name;
    }
    private static boolean gone(File f) { File[] l = f.listFiles(); if (l != null) for (File k : l) gone(k); return f.delete(); }
    @Override public void deleteDocument(String id) throws FileNotFoundException {
        if (id.equals("/") || top(id) || !gone(file(id))) throw new FileNotFoundException(id);
        changed(parent(id));
    }
}

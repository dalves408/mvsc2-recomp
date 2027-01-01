package org.mvc2.recomp;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.pm.ApplicationInfo;
import android.graphics.PixelFormat;
import android.net.wifi.WifiManager;
import android.os.Bundle;
import android.os.IBinder;
import android.os.Message;
import android.os.Messenger;
import android.os.ParcelFileDescriptor;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.WindowManager;
import java.io.File;
import org.libsdl.app.SDLActivity;

/* The game's window: SDL's activity running libmain.so (port/src). */
public class GameActivity extends SDLActivity {
    private static GameActivity sIt;
    private WifiManager.MulticastLock mBroadcasts;
    private WifiManager.WifiLock mFast;
    private int mTurn;

    @Override
    protected String[] getLibraries() { return new String[] { "SDL3", "main" }; }

    @Override
    protected String[] getArguments() {
        String[] a = getIntent().getStringArrayExtra("args");
        return a != null ? a : new String[0];
    }

    static String base(Context c) {
        File f = c.getExternalFilesDir(null);           /* where a file manager or a cable reaches it */
        return (f != null ? f : c.getFilesDir()).getAbsolutePath();
    }

    /* The SD card's folder for this app, for the game files when the player wants them there (port/src/storage.c). */
    private void card() {
        String at = null;
        for (File f : getExternalFilesDirs(null))
            try {
                if (at == null && f != null && android.os.Environment.isExternalStorageRemovable(f)
                    && android.os.Environment.MEDIA_MOUNTED.equals(android.os.Environment.getExternalStorageState(f))) at = f.getAbsolutePath();
            } catch (IllegalArgumentException e) { }        /* gone in between */
        try {
            if (at != null) android.system.Os.setenv("MVC2_CARD", at, true); else android.system.Os.unsetenv("MVC2_CARD");
        } catch (android.system.ErrnoException e) { android.util.Log.w("mvc2", "SD card: " + e); }
    }

    @Override
    protected void onCreate(Bundle state) {
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        getWindow().setAttributes(lp);
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        sIt = this;
        if (mBrokenLibraries) return;
        boolean ours = getIntent().getBooleanExtra("again", false) && !Intent.ACTION_MAIN.equals(getIntent().getAction());
        boolean debug = (getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0;
        Native.sound(this);
        Report.sIn = getApplicationContext();
        Native.setup(base(this), ours || debug ? getIntent().getStringArrayExtra("env") : null);
        card();
        if (mSurface != null) mSurface.setDefaultFocusHighlightEnabled(false);      /* no frame around the picture */
        if (android.os.Build.VERSION.SDK_INT >= 30)
            getWindow().getDecorView().setOnApplyWindowInsetsListener(new android.view.View.OnApplyWindowInsetsListener() {
                @Override public android.view.WindowInsets onApplyWindowInsets(android.view.View v, android.view.WindowInsets i) {
                    Native.keyboard(i.isVisible(android.view.WindowInsets.Type.ime()) ? i.getInsets(android.view.WindowInsets.Type.ime()).bottom : 0);
                    return v.onApplyWindowInsets(i);
                }
            });
        else Native.keyboard(-1);
        layer();
        ship("borders");
        ship("music");
        ship("mods");
        setScreenRate(60);
        online(true);
    }

    /* A room's game is another process, and shows its pictures itself: on a layer of its own under this window, which has
     * a hole there. (Sent over here instead, every picture is copied twice, and MediaTek's frame rate manager slows the
     * cores down, seeing no work behind them.) */
    private static Messenger sGame;
    private static SurfaceView sLayer;
    private static int sLayers, sLayerNow;
    private static boolean sSent;
    private boolean mRoom;

    @Override
    protected org.libsdl.app.SDLSurface createSDLSurface(Context c) {
        org.libsdl.app.SDLSurface s = super.createSDLSurface(c);
        if (java.util.Arrays.asList(getArguments()).contains("--lobby")) {
            s.setZOrderMediaOverlay(true);
            s.getHolder().setFormat(PixelFormat.TRANSLUCENT);
            mRoom = true;
        }
        s.getHolder().addCallback(new SurfaceHolder.Callback() {        /* window.c: port_window_fresh */
            @Override public void surfaceCreated(SurfaceHolder h) { if (!mBrokenLibraries) Native.fresh(); }
            @Override public void surfaceChanged(SurfaceHolder h, int f, int w, int t) { }
            @Override public void surfaceDestroyed(SurfaceHolder h) { }
        });
        return s;
    }
    /* Each game gets a new one: a surface stays taken when the process that drew on it ends. */
    private void layer() {
        if (!mRoom) return;
        if (sLayer != null) mLayout.removeView(sLayer);
        sLayer = new SurfaceView(this);
        sSent = false;
        sLayer.setFocusable(false);
        if (android.os.Build.VERSION.SDK_INT >= 26) sLayer.setDefaultFocusHighlightEnabled(false);
        sLayer.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override public void surfaceCreated(SurfaceHolder h) { }
            @Override public void surfaceChanged(SurfaceHolder h, int f, int w, int t) { sLayerNow = ++sLayers; Native.layer(sLayerNow); show(sGame); }
            @Override public void surfaceDestroyed(SurfaceHolder h) { sLayerNow = 0; Native.layer(0); }
        });
        mLayout.addView(sLayer, 0, new android.widget.RelativeLayout.LayoutParams(-1, -1));
    }
    private static void show(Messenger g) {
        if (g == null || sLayerNow == 0) return;
        Message m = Message.obtain(null, 1, sLayerNow, 0);
        Bundle b = new Bundle();
        b.putParcelable("surface", sLayer.getHolder().getSurface());
        m.setData(b);
        try { g.send(m); sSent = true; } catch (android.os.RemoteException e) { android.util.Log.w("mvc2", "layer: " + e); }
    }

    /* Before SDL hears of it, and before the surface goes. */
    @Override
    protected void onPause() {
        if (!mBrokenLibraries) Native.pausing();
        super.onPause();
    }

    /* What comes with the game and belongs in the player's folder: put there at the first start of each version. */
    private void ship(String name) {
        File dir = new File(base(this), name), mark = new File(dir, ".shipped");
        try {
            String now = String.valueOf(getPackageManager().getPackageInfo(getPackageName(), 0).lastUpdateTime), was = "";
            byte[] b = new byte[65536];
            if (mark.exists()) try (java.io.FileInputStream i = new java.io.FileInputStream(mark)) { was = new String(b, 0, Math.max(0, i.read(b))); }
            String[] files = getAssets().list(name);
            if (was.equals(now) || files == null || files.length == 0) return;
            dir.mkdirs();
            for (String f : files)
                try (java.io.InputStream i = getAssets().open(name + "/" + f); java.io.FileOutputStream o = new java.io.FileOutputStream(new File(dir, f))) {
                    for (int k; (k = i.read(b)) > 0; ) o.write(b, 0, k);
                }
            try (java.io.FileOutputStream o = new java.io.FileOutputStream(mark)) { o.write(now.getBytes()); }
        } catch (Exception e) { android.util.Log.w("mvc2", "shipped files: " + e); }
    }

    /* The game makes 60 pictures a second: a 90 or 120 Hz screen shows each for the same time at 60, on less power. */
    private void setScreenRate(int hz) {
        android.view.Display d = getWindowManager().getDefaultDisplay();
        android.view.Display.Mode now = d.getMode();
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        for (android.view.Display.Mode m : d.getSupportedModes())
            if (m.getPhysicalWidth() == now.getPhysicalWidth() && m.getPhysicalHeight() == now.getPhysicalHeight()
                && Math.abs(m.getRefreshRate() - hz) < 0.6f)
                lp.preferredDisplayModeId = m.getModeId();
        getWindow().setAttributes(lp);
    }

    /* Wi-Fi drops the broadcasts rooms are found by, and naps between packets, unless asked not to. */
    static void online(boolean on) {
        GameActivity a = sIt;
        if (a == null) return;
        try {
            if (a.mBroadcasts == null) {
                WifiManager w = (WifiManager) a.getApplicationContext().getSystemService(Context.WIFI_SERVICE);
                a.mBroadcasts = w.createMulticastLock("mvc2:online");
                a.mBroadcasts.setReferenceCounted(false);
                a.mFast = w.createWifiLock(WifiManager.WIFI_MODE_FULL_LOW_LATENCY, "mvc2:online");
                a.mFast.setReferenceCounted(false);
            }
            if (on) { a.mBroadcasts.acquire(); a.mFast.acquire(); }
            else { a.mBroadcasts.release(); a.mFast.release(); }
        } catch (RuntimeException e) {
            android.util.Log.w("mvc2", "Wi-Fi locks: " + e);
        }
    }

    /* This app again with other arguments, once this process has ended (it ends itself). */
    static boolean again(String[] args, String[] env) {
        GameActivity a = sIt;
        if (a == null) return false;
        a.startActivity(new Intent(a, RestartActivity.class).putExtra("pid", android.os.Process.myPid())
            .putExtra("args", args).putExtra("env", env).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        return true;
    }

    /* A room's game in a process of its own. fds are the caller's to close, so copies travel. */
    static boolean game(final String[] args, final String[] env, int[] fds) {
        final GameActivity a = sIt;
        if (a == null) return false;
        final Bundle b = new Bundle();
        b.putStringArray("args", args);
        b.putStringArray("env", env);
        b.putString("base", base(a));
        final ParcelFileDescriptor[] p = new ParcelFileDescriptor[fds.length];
        try {
            for (int i = 0; i < fds.length; i++) p[i] = fds[i] >= 0 ? ParcelFileDescriptor.fromFd(fds[i]) : null;
        } catch (java.io.IOException e) {
            android.util.Log.w("mvc2", "game: " + e);
            return false;
        }
        b.putParcelableArray("fds", p);
        /* A refused bind is told of its "death" as well, later: only the one that was taken may close the pipes. */
        class Link implements ServiceConnection {
            private boolean done, gone;
            volatile boolean taken;
            @Override public void onServiceConnected(ComponentName n, IBinder s) {
                if (done) return;
                done = true;
                try {
                    Message m = Message.obtain();
                    m.setData(b);
                    Messenger g = new Messenger(s);
                    g.send(m);
                    sGame = g;
                    if (sSent) a.layer(); else show(g);
                } catch (android.os.RemoteException e) { android.util.Log.w("mvc2", "game: " + e); }
                shut();
            }
            @Override public void onServiceDisconnected(ComponentName n) { leave(); }
            @Override public void onBindingDied(ComponentName n) { leave(); }
            private void shut() { for (ParcelFileDescriptor f : p) if (f != null) try { f.close(); } catch (java.io.IOException e) { } }
            private void leave() {
                if (gone || !taken) return;
                gone = true;
                if (!done) { done = true; shut(); }
                try { a.unbindService(this); } catch (RuntimeException e) { }
            }
            boolean bind(Intent k) {
                if (a.bindService(k, this, BIND_AUTO_CREATE | BIND_IMPORTANT | BIND_ABOVE_CLIENT)) return taken = true;
                try { a.unbindService(this); } catch (RuntimeException e) { }
                return false;
            }
        }
        boolean two = (a.mTurn++ & 1) != 0;
        Intent k = new Intent(a, two ? GameService2.class : GameService.class);
        return new Link().bind(k) || GameStart.start(a, two) && new Link().bind(k);
    }

    /* The game starts sideways. how: 0 it stays so; 1 it follows the device from the time that is held sideways itself, so a
     * start with the device upright does not turn it at once; 2 it follows now (chosen in the menu). */
    private static boolean sAny;
    private android.view.OrientationEventListener mHeld;
    static void turn(final int how) {
        final GameActivity a = sIt;
        if (a != null) a.runOnUiThread(new Runnable() { public void run() {
            if (a.mHeld != null) { a.mHeld.disable(); a.mHeld = null; }
            sAny = how == 2 || how == 1 && sAny;
            if (how == 1 && !sAny) a.watch();
            a.setOrientationBis(0, 0, true, "");
        } });
    }
    private void watch() {
        final boolean wide = getNaturalOrientation() == SDL_ORIENTATION_LANDSCAPE;
        mHeld = new android.view.OrientationEventListener(this) {
            @Override public void onOrientationChanged(int deg) {
                if (deg < 0) return;                        /* flat on a table */
                int off = deg % 180;                        /* 0: as it was built, 90: on its side */
                if (wide ? off > 25 && off < 155 : off < 65 || off > 115) return;
                if (android.provider.Settings.System.getInt(getContentResolver(), android.provider.Settings.System.ACCELEROMETER_ROTATION, 0) == 0) return;
                sAny = true;
                disable();
                setOrientationBis(0, 0, true, "");
            }
        };
        if (mHeld.canDetectOrientation()) mHeld.enable();
    }
    @Override
    public void setOrientationBis(int w, int h, boolean resizable, String hint) {
        setRequestedOrientation(sAny ? android.content.pm.ActivityInfo.SCREEN_ORIENTATION_FULL_USER : android.content.pm.ActivityInfo.SCREEN_ORIENTATION_USER_LANDSCAPE);
    }

    static void immersive() {
        final GameActivity a = sIt;
        if (a == null) return;
        Runnable r = new Runnable() { public void run() {
            if (android.os.Build.VERSION.SDK_INT >= 30) {
                android.view.WindowInsetsController c = a.getWindow().getInsetsController();
                if (c != null) {
                    c.setSystemBarsBehavior(android.view.WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                    c.hide(android.view.WindowInsets.Type.systemBars());
                }
            }
            a.getWindow().getDecorView().setSystemUiVisibility(android.view.View.SYSTEM_UI_FLAG_FULLSCREEN
                | android.view.View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | android.view.View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                | android.view.View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | android.view.View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                | android.view.View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
            if (mSurface != null) {     /* the window's cut-out for the picture, at its full size again; no focus frame around it */
                if (android.os.Build.VERSION.SDK_INT >= 26) mSurface.setDefaultFocusHighlightEnabled(false);
                mSurface.requestLayout();
                mSurface.invalidate();
                a.getWindow().getDecorView().invalidate();
            }
        } };
        android.os.Handler h = new android.os.Handler(android.os.Looper.getMainLooper());
        h.postDelayed(r, 100);
        h.postDelayed(r, 700);
    }

    /* The chat box is open. A start while another keyboard was still closing left SDL's view known to the keyboard as
     * ordinary text (corrections, suggestions), and SDL does not tell it of the new kind: told here, after SDL's own task. */
    static void typing() {
        final GameActivity a = sIt;
        if (a != null) new android.os.Handler(android.os.Looper.getMainLooper()).post(new Runnable() { public void run() {
            android.view.View v = a.getCurrentFocus();
            if (v != null && v.onCheckIsTextEditor())
                ((android.view.inputmethod.InputMethodManager) a.getSystemService(INPUT_METHOD_SERVICE)).restartInput(v);
        } });
    }

    /* Something the player has to know when nothing can be drawn. */
    static void say(final String text) {
        final GameActivity a = sIt;
        if (a != null) a.runOnUiThread(new Runnable() { public void run() {
            android.widget.Toast.makeText(a, text, android.widget.Toast.LENGTH_LONG).show(); } });
    }

    @Override
    protected void onDestroy() {
        online(false);
        super.onDestroy();
    }
}

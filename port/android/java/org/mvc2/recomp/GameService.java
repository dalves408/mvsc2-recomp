package org.mvc2.recomp;

import android.app.Service;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Message;
import android.os.Messenger;
import android.os.ParcelFileDescriptor;
import android.os.Parcelable;
import org.libsdl.app.SDL;

/* A room's game: no window. Its pictures go on GameActivity's layer for it (message 1), or through shared memory (port/include/share.h). */
public class GameService extends Service {
    private boolean mRuns;

    private final Messenger mMsg = new Messenger(new Handler(Looper.getMainLooper()) {
        @Override public void handleMessage(Message m) {
            if (m.what == 1) {
                Bundle d = m.getData();
                d.setClassLoader(android.view.Surface.class.getClassLoader());
                android.view.Surface s = d.getParcelable("surface");
                if (mRuns && s != null) { Native.surface(s, m.arg1); s.release(); }
                return;
            }
            if (mRuns) return;
            mRuns = true;
            final Bundle b = m.getData();
            Parcelable[] p = b.getParcelableArray("fds");
            final int[] fds = new int[p.length];
            for (int i = 0; i < p.length; i++) fds[i] = p[i] != null ? ((ParcelFileDescriptor) p[i]).detachFd() : -1;
            System.loadLibrary("SDL3");
            System.loadLibrary("main");
            Native.sound(GameService.this);
            Report.sIn = getApplicationContext();
            SDL.setupJNI();
            SDL.initialize();
            new Thread(null, new Runnable() { public void run() {
                Native.runGame(b.getString("base"), b.getStringArray("args"), b.getStringArray("env"), fds);
            } }, "SDLThread", 8 << 20).start();
        }
    });

    @Override public IBinder onBind(Intent i) { return mMsg.getBinder(); }
}

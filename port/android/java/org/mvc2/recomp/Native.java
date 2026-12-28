package org.mvc2.recomp;

import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;

/* What Java and port/src/android.c call in each other. */
final class Native {
    /* before the game's main: its folder, and settings a test passes on */
    static native void setup(String base, String[] env);
    /* a room's game, in GameService's process; does not return */
    static native void runGame(String base, String[] args, String[] env, int[] fds);
    /* the window is about to lose its surface: no picture is on its way to it when this returns */
    static native void pausing();
    /* The window got a new surface. */
    static native void fresh();
    /* how much of the window's foot the keyboard covers, in pixels; -1: this Android does not tell */
    static native void keyboard(int px);
    /* the room's window: the layer its game shows on is number n; 0: it is going, and nothing uses it when this returns */
    static native void layer(int n);
    /* the room's game: that layer */
    static native void surface(android.view.Surface s, int n);
    static native boolean httpGot(long user, byte[] p, int n, int status);

    /* How many samples the device takes at once (main_posix.c, sound_size), before setup or runGame. */
    static void sound(android.content.Context c) {
        try {
            String n = ((android.media.AudioManager) c.getSystemService(android.content.Context.AUDIO_SERVICE))
                .getProperty(android.media.AudioManager.PROPERTY_OUTPUT_FRAMES_PER_BUFFER);
            if (n != null) android.system.Os.setenv("MVC2_AUDIO_FRAMES", n, true);
        } catch (Exception e) {
            android.util.Log.w("mvc2", "sound size: " + e);
        }
    }

    /* The texture pack's download: 0 done, 1 broken off. */
    static int http(String url, long from, long user) {
        HttpURLConnection c = null;
        try {
            c = (HttpURLConnection) new URL(url).openConnection();
            c.setConnectTimeout(15000);
            c.setReadTimeout(20000);
            c.setRequestProperty("User-Agent", "MvC2Recomp/1.0");
            c.setRequestProperty("Accept-Encoding", "identity");
            if (from > 0) c.setRequestProperty("Range", "bytes=" + from + "-");
            int status = c.getResponseCode();
            if (status >= 400 || !"https".equals(c.getURL().getProtocol())) return 1;
            byte[] b = new byte[1 << 17];
            try (InputStream in = c.getInputStream()) {
                for (int n; (n = in.read(b)) > 0; )
                    if (!httpGot(user, b, n, status)) return 1;
            }
            return 0;
        } catch (Exception e) {
            android.util.Log.w("mvc2", "download: " + e);
            return 1;
        } finally {
            if (c != null) c.disconnect();
        }
    }
}

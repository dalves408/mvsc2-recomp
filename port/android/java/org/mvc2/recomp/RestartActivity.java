package org.mvc2.recomp;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;

/* In a process of its own: waits for the game's to end, then starts it with its new arguments. */
public class RestartActivity extends Activity {
    /* Not by /proc: there a player build's processes are hidden, even from each other. */
    private static boolean alive(int pid) {
        try { android.system.Os.kill(pid, 0); return true; }
        catch (android.system.ErrnoException e) { return e.errno != android.system.OsConstants.ESRCH; }
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        final int pid = getIntent().getIntExtra("pid", 0);
        final Handler h = new Handler();
        h.post(new Runnable() {
            private int n;
            public void run() {
                if (n++ < 100 && alive(pid)) { h.postDelayed(this, 50); return; }
                startActivity(new Intent(RestartActivity.this, GameActivity.class).putExtra("again", true)
                    .putExtra("args", getIntent().getStringArrayExtra("args")).putExtra("env", getIntent().getStringArrayExtra("env"))
                    .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
                finish();
                h.postDelayed(new Runnable() { public void run() { System.exit(0); } }, 1000);
            }
        });
    }
}

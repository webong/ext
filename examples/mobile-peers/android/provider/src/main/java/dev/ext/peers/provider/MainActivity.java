package dev.ext.peers.provider;

import android.app.Activity;
import android.os.Bundle;
import android.util.Log;
import android.widget.TextView;

/**
 * What the user opens. Opening the provider registers it with the user's service and answers what
 * waits in its inbox. It is also the only thing that brings back a provider the user force-stopped:
 * Android delivers no push, and starts no service for a binding, until the user opens it again.
 */
public final class MainActivity extends Activity {
    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        TextView text = new TextView(this);
        text.setText("Ext echo provider");
        setContentView(text);
    }

    @Override
    protected void onResume() {
        super.onResume();
        new Thread(() -> {
            try {
                Wake.register(getApplicationContext());
                Log.i(Wake.TAG, "provider registered");
            } catch (Exception e) {
                Log.w(Wake.TAG, "provider could not register: " + e);
                return;
            }
            Wake.answerInbox(getApplicationContext(), "open");
        }, "ext-peers-open").start();
    }
}

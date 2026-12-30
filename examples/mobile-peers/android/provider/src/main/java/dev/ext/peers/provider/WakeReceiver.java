package dev.ext.peers.provider;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;

/**
 * Where a push wakes the provider. In an app with Firebase this is FirebaseMessagingService's
 * onMessageReceived, called for a high-priority data message: Android starts the app's process if it
 * isn't running, lets it use the network for a few seconds even in Doze, and gives it about ten
 * seconds to finish. The example's service plays FCM on the emulator with a broadcast to the
 * provider's package (relay-service/relay.py --adb), which this receives instead.
 *
 * <p>The push carries no request; it says only "look in your inbox". Anyone who can send it can make
 * the provider look, and nothing more: what the provider answers is in sealed envelopes.
 */
public final class WakeReceiver extends BroadcastReceiver {
    static final String ACTION = "dev.ext.relay.WAKE";

    @Override
    public void onReceive(Context context, Intent intent) {
        if (!ACTION.equals(intent.getAction())) return;
        // The work is network calls, which must not run on the main thread; goAsync keeps the
        // process alive until finish, within the broadcast's time limit.
        PendingResult result = goAsync();
        Context app = context.getApplicationContext();
        new Thread(() -> {
            try {
                Wake.answerInbox(app, "push");
            } finally {
                result.finish();
            }
        }, "ext-peers-wake").start();
    }
}

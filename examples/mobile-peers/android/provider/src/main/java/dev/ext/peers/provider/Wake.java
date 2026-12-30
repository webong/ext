package dev.ext.peers.provider;

import android.content.Context;
import android.util.Log;
import dev.ext.relay.AppKey;
import dev.ext.relay.RelayClient;
import io.ext.guest.Guest;
import io.ext.peer.HandoffCrypto;
import io.ext.peer.HandoffPeer;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.time.Instant;

/**
 * How the provider serves apps of other vendors. They share nothing with it on the device, and
 * Android lets them bind its peer service but not past its check of their signing certificate. What
 * they have in common is a service the user signed up to (RelayClient):
 *
 * <ol>
 *   <li>the provider registers its key and push token there (register);
 *   <li>a caller leaves a request sealed to that key in the provider's inbox, and the service wakes
 *       the provider with a high-priority push;
 *   <li>woken, the provider answers its inbox through the same service (answerInbox), within the
 *       few seconds a push allows.
 * </ol>
 */
final class Wake {
    static final String APP = "dev.ext.peers.provider";
    static final String TAG = "ext-peers";

    private Wake() {}

    /**
     * Registers with the service. An app with Firebase registers the token FirebaseMessagingService
     * gives it in onNewToken, and again whenever that changes; the example's service needs none, so
     * the provider makes up its own, once.
     */
    static synchronized RelayClient register(Context context) throws Exception {
        File file = new File(context.getNoBackupFilesDir(), "push-token");
        String token = readToken(file);
        if (token == null) {
            byte[] raw = new byte[16];
            new SecureRandom().nextBytes(raw);
            StringBuilder hex = new StringBuilder();
            for (byte b : raw) hex.append(String.format("%02x", b & 0xff));
            token = hex.toString();
            writeToken(file, token);
        }
        return RelayClient.register(context, APP, AppKey.identityKey(context, "provider").publicKeyBase64URL(), token);
    }

    /**
     * Answers each request waiting in the inbox and leaves the sealed answer in its caller's inbox.
     * Returns how many it answered.
     *
     * <p>Each wake may be a new process, so the record of the requests answered is a file: a request
     * delivered twice is answered once. The service hands out each message once, so a request taken
     * by a process that ends before answering it is not answered at all; a call runs at most once.
     */
    static synchronized int answerInbox(Context context, String woken) {
        int answered = 0;
        String failure = null;
        try {
            RelayClient relay = RelayClient.stored(context, APP);
            if (relay == null) relay = register(context);
            HandoffPeer.Responder responder = new HandoffPeer.Responder(
                    AppKey.identityKey(context, "provider"),
                    new HandoffCrypto.NonceReplayCache(new File(context.getNoBackupFilesDir(), "requests.seen.json")));
            try (Guest guest = Echo.guest()) {
                for (RelayClient.Message message : relay.inbox()) {
                    try {
                        HandoffPeer.SealedResponse answer = responder.handleSealedRequest(
                                message.envelope(), guest, Echo.IDENTITY,
                                // A provider admits the caller keys the user approved. The example
                                // admits any, and the caller is whoever signed the request.
                                caller -> {},
                                HandoffPeer.SEALED_MAXIMUM_LIFETIME_SECONDS, Instant.now());
                        relay.send(message.from(), answer.envelope());
                        answered++;
                    } catch (Exception e) {
                        failure = e.toString();
                    }
                }
            }
        } catch (Exception e) {
            failure = e.toString();
        }
        Log.i(TAG, "provider woken by " + woken + ": answered " + answered + (failure == null ? "" : ", " + failure));
        return answered;
    }

    private static String readToken(File file) {
        if (!file.exists()) return null;
        try (FileInputStream in = new FileInputStream(file)) {
            byte[] buf = new byte[64];
            int n = in.read(buf);
            return n > 0 ? new String(buf, 0, n, StandardCharsets.US_ASCII) : null;
        } catch (IOException e) {
            return null;
        }
    }

    private static void writeToken(File file, String token) throws IOException {
        try (FileOutputStream out = new FileOutputStream(file)) {
            out.write(token.getBytes(StandardCharsets.US_ASCII));
        }
    }
}

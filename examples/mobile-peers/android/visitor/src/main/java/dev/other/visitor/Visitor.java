package dev.other.visitor;

import android.content.Context;
import dev.ext.relay.AppKey;
import dev.ext.relay.RelayClient;
import io.ext.guest.ContractRef;
import io.ext.guest.Identity;
import io.ext.peer.HandoffCrypto;
import io.ext.peer.HandoffPeer;
import io.ext.peer.MobilePeerException;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.time.Instant;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * An app of another vendor that wants the echo provider's {@code example.echo/v1}. It is signed by
 * another developer, so the provider's peer service, which admits its own developer's apps only,
 * would turn it away, and nothing else on the device connects them. What they have in common is a
 * service the user signed up to (RelayClient). It:
 *
 * <ol>
 *   <li>gets the provider's key from the service;
 *   <li>seals a request to that key and leaves it in the provider's inbox at the service, which
 *       wakes the provider with a push;
 *   <li>waits a little while for the answer to come back to its own inbox, and opens it.
 * </ol>
 *
 * <p>The answer comes when the provider has been woken and has answered, a second or two later at
 * best, so a visitor that can't wait collects it later instead, within the envelope's life. What it
 * waits for is kept in files, so the process that collects an answer need not be the one that asked.
 */
public final class Visitor {
    public static final String APP = "dev.other.visitor";
    public static final String PROVIDER = "dev.ext.peers.provider";

    private final HandoffPeer.Client client;
    private final RelayClient relay;

    public Visitor(Context context) throws Exception {
        File dir = context.getNoBackupFilesDir();
        HandoffCrypto.IdentityKey key = AppKey.identityKey(context, "visitor");
        client = new HandoffPeer.Client(
                key,
                // Where an answer would go by App Link; here the service carries it.
                "https://visitor.example/ext/answer",
                new HandoffCrypto.NonceReplayCache(new File(dir, "answers.seen.json")),
                new File(dir, "pending.json"));
        // It can't be woken itself here: it waits while it is in front, or collects later.
        relay = RelayClient.register(context, APP, key.publicKeyBase64URL(), null);
    }

    /** Leaves a sealed echo request for the provider and returns its id. */
    public String ask(String text) throws Exception {
        HandoffPeer.SealedRequest sealed = client.makeSealedRequest(
                RelayClient.publicKey(PROVIDER),
                new Identity("dev.ext.peers/echo", "1"),
                new ContractRef("example.echo", "v1"),
                "echo",
                new JSONObject().put("text", text).toString().getBytes(StandardCharsets.UTF_8),
                null,
                240,
                Instant.now());
        relay.send(PROVIDER, sealed.envelope());
        return sealed.pending().id();
    }

    /** How many of its requests still wait for an answer. */
    public int waiting() throws MobilePeerException {
        return client.pending(Instant.now()).size();
    }

    /**
     * The first answer to a request this visitor left, waiting up to the given seconds for one: the
     * echoed text, or {@code error:<code>} when the provider refused. Null when none came. An envelope
     * the client cannot open as an answer to one of its requests is dropped.
     */
    public String collect(int seconds) throws Exception {
        for (int attempt = 0; attempt <= seconds; attempt++) {
            if (attempt > 0) Thread.sleep(1000);
            if (client.pending(Instant.now()).isEmpty()) return null;
            String result = null;
            for (RelayClient.Message message : relay.inbox()) {
                if (!PROVIDER.equals(message.from())) continue;
                try {
                    String opened = read(client.receiveSealedResponse(message.envelope(), Instant.now()));
                    if (result == null) result = opened;
                } catch (MobilePeerException e) {
                    // Not an answer to a request of ours, a replay, or expired.
                }
            }
            if (result != null) return result;
        }
        return null;
    }

    /** The response's payload, or the whole response when it carries an error. */
    private static String read(byte[] reply) throws IOException {
        try {
            JSONObject object = new JSONObject(new String(reply, StandardCharsets.UTF_8));
            if (object.has("text")) return object.getString("text");
            JSONObject error = object.optJSONObject("error");
            return "error:" + (error == null ? "unknown" : error.optString("code", "unknown"));
        } catch (JSONException e) {
            throw new IOException("answer is not JSON", e);
        }
    }
}

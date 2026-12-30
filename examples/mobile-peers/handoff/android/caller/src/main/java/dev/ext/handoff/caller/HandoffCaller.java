package dev.ext.handoff.caller;

import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import io.ext.guest.ContractRef;
import io.ext.guest.Identity;
import io.ext.peer.HandoffCrypto;
import io.ext.peer.HandoffPeer;
import io.ext.peer.MobilePeerException;
import io.ext.peer.MobilePeerServices;
import java.net.URI;
import java.nio.charset.StandardCharsets;
import java.time.Instant;
import java.util.List;
import java.util.concurrent.BlockingQueue;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * Calls a provider of {@code example.echo/v1} by handoff, given the provider's {@code universal_link}
 * binding: the link it answers at and the key it answers with.
 *
 * <ol>
 *   <li>validate the binding and let {@code mobile.peer.select} choose, allowing the foreground switch
 *       a handoff makes;
 *   <li>seal the request to the provider's key, in the fragment of a link to the provider's path;
 *   <li>open the link: Android opens the provider, which answers with a link to the caller's path;
 *   <li>open the answer with the caller's key, checking it comes from the pinned provider and the
 *       descriptor the binding recorded.
 * </ol>
 */
public final class HandoffCaller {
    /** The answers CallbackActivity receives. */
    static final BlockingQueue<URI> answers = new LinkedBlockingQueue<>();

    private final Context context;
    private final HandoffPeer.Client client;

    public HandoffCaller(Context context) throws MobilePeerException {
        this.context = context;
        // The caller's key: the provider answers to it. A caller that must find its answers after
        // a restart keeps it, as the provider does.
        this.client = new HandoffPeer.Client(new HandoffCrypto.IdentityKey(), callbackURL(context));
    }

    public static String callbackURL(Context context) {
        return "https://" + context.getString(R.string.handoff_domain) + "/caller/callback";
    }

    /** Step 1: the binding to use, or not_found, denied or ambiguous. */
    public JSONObject select(List<JSONObject> bindings) throws MobilePeerException, JSONException {
        List<byte[]> candidates = new java.util.ArrayList<>();
        for (JSONObject b : bindings) candidates.add(MobilePeerServices.validateBinding(utf8(b.toString())));
        JSONObject requirement = new JSONObject()
                .put("contract", new JSONObject().put("name", "example.echo").put("version", "v1"))
                .put("operation", "echo");
        // A handoff brings the provider to the front; the caller says that is acceptable.
        JSONObject policy = new JSONObject().put("allowForegroundSwitch", true);
        byte[] chosen = MobilePeerServices.selectPeer(candidates, utf8(requirement.toString()), utf8(policy.toString()));
        return new JSONObject(new String(chosen, StandardCharsets.UTF_8));
    }

    /** Steps 2 to 4: the provider's echo of the text, or timeout if no answer comes back in time. */
    public String echo(JSONObject binding, String text, long timeoutMillis) throws Exception {
        JSONObject transport = binding.getJSONObject("transport");
        JSONObject identity = binding.getJSONObject("identity");
        HandoffPeer.RequestURI request = client.makeRequestURI(
                transport.getString("url"),
                transport.getString("publicKey"),
                new Identity(identity.getString("id"), identity.getString("revision")),
                new ContractRef("example.echo", "v1"),
                "echo",
                utf8(new JSONObject().put("text", text).toString()),
                binding.getString("descriptorDigest"),
                60,
                Instant.now());
        answers.clear();
        Intent open = new Intent(Intent.ACTION_VIEW, Uri.parse(request.uri().toString()))
                .addCategory(Intent.CATEGORY_BROWSABLE)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        // The request goes to the provider's app or nowhere: with no app verified for the link,
        // Android would otherwise open it in a browser.
        if (Build.VERSION.SDK_INT >= 30) open.addFlags(Intent.FLAG_ACTIVITY_REQUIRE_NON_BROWSER);
        try {
            context.startActivity(open);
        } catch (ActivityNotFoundException e) {
            throw new MobilePeerException(MobilePeerException.NOT_FOUND);
        }
        URI answer = answers.poll(timeoutMillis, TimeUnit.MILLISECONDS);
        if (answer == null) throw new MobilePeerException(MobilePeerException.TIMEOUT);
        byte[] payload = client.receiveResponse(answer, Instant.now());
        return new JSONObject(new String(payload, StandardCharsets.UTF_8)).getString("text");
    }

    private static byte[] utf8(String s) {
        return s.getBytes(StandardCharsets.UTF_8);
    }
}

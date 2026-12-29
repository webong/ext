package dev.ext.peers.caller;

import android.content.Context;
import io.ext.peer.MobilePeerException;
import io.ext.peer.MobilePeerServices;
import io.ext.peer.android.ExtBinderDiscovery;
import io.ext.peer.android.ExtBinderPeerClient;
import io.ext.peer.android.PeerCaller;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.time.Instant;
import java.util.ArrayList;
import java.util.List;
import java.util.Set;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * Finds a provider of {@code example.echo/v1}, pins it and calls it, in the steps any caller takes:
 *
 * <ol>
 *   <li>discover the installed services that answer the peer action (an observation, no trust);
 *   <li>pin each one to a signing certificate the caller already trusts, and connect;
 *   <li>read its descriptor and record a {@code MobilePeerBinding} from what Android verified;
 *   <li>validate the bindings and let {@code mobile.peer.select} choose, failing closed;
 *   <li>call it, unary or over a streaming session.
 * </ol>
 *
 * The caller trusts certificates of its own developer, so the example needs no setup. A caller of
 * another developer's app gets the certificate from a binding it recorded first-hand (pairing,
 * configuration) or from a directory, never from discovery.
 */
public final class EchoCaller {
    public static final String CONTRACT = "example.echo";

    private final Context context;

    public EchoCaller(Context context) {
        this.context = context;
    }

    /** Steps 1 to 3: one binding for each provider of the contract signed by a trusted certificate. */
    public List<JSONObject> bindings() throws MobilePeerException, JSONException {
        Set<String> trusted = PeerCaller.signingCertDigests(context.getPackageManager(), context.getPackageName());
        List<JSONObject> out = new ArrayList<>();
        for (ExtBinderDiscovery.DiscoveredPeer peer : ExtBinderDiscovery.discover(context)) {
            String pin = null;
            for (String cert : peer.signingCertSha256s()) {
                if (trusted.contains(cert)) pin = cert;
            }
            if (pin == null) continue;
            byte[] descriptor;
            try (ExtBinderPeerClient client = connect(peer.packageName(), peer.serviceClass(), pin)) {
                descriptor = client.descriptor();
            } catch (ExtBinderPeerClient.ApprovalRequiredException e) {
                continue; // The user has not approved this caller there yet.
            }
            JSONObject binding = binding(peer, pin, descriptor);
            if (binding != null) out.add(binding);
        }
        return out;
    }

    /** Step 4: the one binding to use, or not_found, denied or ambiguous. */
    public JSONObject select(List<JSONObject> bindings, boolean streaming) throws MobilePeerException, JSONException {
        List<byte[]> candidates = new ArrayList<>();
        for (JSONObject b : bindings) {
            candidates.add(MobilePeerServices.validateBinding(utf8(b.toString())));
        }
        JSONObject requirement = new JSONObject()
                .put("contract", new JSONObject().put("name", CONTRACT).put("version", "v1"))
                .put("operation", "echo");
        JSONObject policy = new JSONObject().put("requireStreaming", streaming);
        byte[] chosen = MobilePeerServices.selectPeer(candidates, utf8(requirement.toString()), utf8(policy.toString()));
        return new JSONObject(new String(chosen, StandardCharsets.UTF_8));
    }

    /** Step 5, unary: one Binder transaction each way, up to 256 KiB. */
    public String echo(JSONObject binding, String text)
            throws MobilePeerException, ExtBinderPeerClient.ApprovalRequiredException, JSONException {
        return echo(binding, text, 1);
    }

    /**
     * The text back {@code times} over. A reply larger than one transaction is refused by the
     * provider with {@code too_large}: the caller's cue to use a session.
     */
    public String echo(JSONObject binding, String text, int times)
            throws MobilePeerException, ExtBinderPeerClient.ApprovalRequiredException, JSONException {
        try (ExtBinderPeerClient client = connect(binding)) {
            byte[] response = client.invoke(request(binding, "unary", text, times));
            return payload(response);
        }
    }

    /** Step 5, streaming: a socket pair Android passes over Binder, carrying JSON lines of any size up to the frame limit. */
    public String echoOverSession(JSONObject binding, String text) throws Exception {
        return echoOverSession(binding, text, 1);
    }

    public String echoOverSession(JSONObject binding, String text, int times) throws Exception {
        try (ExtBinderPeerClient client = connect(binding);
             ExtBinderPeerClient.BoundJsonLineSession session = client.openSession(new byte[0])) {
            return payload(session.invoke(request(binding, "session", text, times)));
        }
    }

    public ExtBinderPeerClient connect(JSONObject binding)
            throws MobilePeerException, ExtBinderPeerClient.ApprovalRequiredException, JSONException {
        JSONObject t = binding.getJSONObject("transport");
        return connect(t.getString("packageName"), t.getString("serviceClass"),
                t.getJSONArray("signingCertSha256").getString(0));
    }

    public ExtBinderPeerClient connect(String packageName, String serviceClass, String pin)
            throws MobilePeerException, ExtBinderPeerClient.ApprovalRequiredException {
        // Binding starts the provider's process if it is not running.
        return ExtBinderPeerClient.connect(context, packageName, serviceClass, pin, null, 5_000);
    }

    private static JSONObject binding(ExtBinderDiscovery.DiscoveredPeer peer, String pin, byte[] descriptor)
            throws JSONException {
        JSONObject d = new JSONObject(new String(descriptor, StandardCharsets.UTF_8));
        JSONArray contracts = new JSONArray();
        boolean serves = false;
        JSONArray declared = d.getJSONArray("contracts");
        for (int i = 0; i < declared.length(); i++) {
            JSONObject c = declared.getJSONObject(i);
            JSONArray ops = new JSONArray();
            JSONArray declaredOps = c.getJSONArray("operations");
            for (int j = 0; j < declaredOps.length(); j++) {
                ops.put(new JSONObject().put("name", declaredOps.getJSONObject(j).getString("name")));
            }
            contracts.put(new JSONObject()
                    .put("name", c.getString("name"))
                    .put("version", c.getString("version"))
                    .put("operations", ops));
            serves |= CONTRACT.equals(c.getString("name"));
        }
        if (!serves) return null;
        return new JSONObject()
                .put("version", 1)
                .put("identity", d.getJSONObject("identity"))
                .put("descriptorDigest", sha256(descriptor))
                .put("contracts", contracts)
                .put("transport", new JSONObject()
                        .put("kind", "android_binder")
                        .put("packageName", peer.packageName())
                        .put("serviceClass", peer.serviceClass())
                        .put("signingCertSha256", new JSONArray().put(pin))
                        .put("supportsFd", true));
    }

    private static byte[] request(JSONObject binding, String id, String text, int times) throws JSONException {
        JSONObject identity = binding.getJSONObject("identity");
        return utf8(new JSONObject()
                .put("apiVersion", "ext.io.pc/v1")
                .put("id", id)
                .put("plugin", identity)
                .put("contract", new JSONObject().put("name", CONTRACT).put("version", "v1"))
                .put("operation", "echo")
                .put("deadline", Instant.now().plusSeconds(30).toString())
                .put("payload", new JSONObject().put("text", text).put("times", times))
                .toString());
    }

    private static String payload(byte[] response) throws JSONException {
        JSONObject r = new JSONObject(new String(response, StandardCharsets.UTF_8));
        if (r.has("error")) throw new IllegalStateException("peer error: " + r.get("error"));
        return r.getJSONObject("payload").getString("text");
    }

    private static String sha256(byte[] bytes) {
        try {
            StringBuilder hex = new StringBuilder();
            for (byte b : MessageDigest.getInstance("SHA-256").digest(bytes)) hex.append(String.format("%02x", b & 0xff));
            return hex.toString();
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    private static byte[] utf8(String s) {
        return s.getBytes(StandardCharsets.UTF_8);
    }
}

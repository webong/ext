package io.ext.peer;

import io.ext.guest.Contract;
import io.ext.guest.ContractRef;
import io.ext.guest.Descriptor;
import io.ext.guest.Guest;
import io.ext.guest.Identity;
import io.ext.guest.Operation;
import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.net.URI;
import java.nio.charset.StandardCharsets;
import java.time.Instant;
import java.util.List;
import java.util.Map;

/**
 * JSON-line driver for the cross-language mobile peer checks
 * ({@code scripts/check-mobile-peer-interop.py}). Each line is
 * {@code {"method":...,"input":{...}}}; each answer is {@code {"status":"ok","result":...}} or
 * {@code {"status":"<code>","error":"..."}}. The driver holds one identity key and serves the
 * {@code example.echo/v1} echo operation over handoff and paired sessions.
 */
public final class MobilePeerDriver {
    static final Identity IDENTITY = new Identity("example.echo/svc", "1");
    static final ContractRef CONTRACT = new ContractRef("example.echo", "v1");
    static final String CALLBACK = "https://caller.example/cb";
    static final String PROVIDER = "https://provider.example/ext";

    private final HandoffCrypto.IdentityKey key;
    private final HandoffPeer.Client client;
    private final HandoffPeer.Responder responder;
    private final Guest guest;
    private PairedSessionPeer.Server server;

    private MobilePeerDriver() throws Exception {
        key = new HandoffCrypto.IdentityKey();
        client = new HandoffPeer.Client(key, CALLBACK);
        responder = new HandoffPeer.Responder(key);
        guest = new Guest(
                new Descriptor(IDENTITY, List.of(new Contract("example.echo", "v1", List.of(new Operation("echo"))))),
                call -> call.payload());
    }

    public static void main(String[] args) throws Exception {
        MobilePeerDriver driver = new MobilePeerDriver();
        try {
            BufferedReader reader = new BufferedReader(new InputStreamReader(System.in, StandardCharsets.UTF_8));
            String line;
            while ((line = reader.readLine()) != null) {
                byte[] frame = line.getBytes(StandardCharsets.UTF_8);
                StringBuilder out = new StringBuilder();
                try {
                    String method = PeerJson.asString(PeerJson.asObject(PeerJson.parse(frame)).get("method"));
                    byte[] input = PeerJson.member(frame, "input");
                    String result = driver.run(method, input == null ? "{}".getBytes(StandardCharsets.UTF_8) : input);
                    out.append("{\"status\":\"ok\",\"result\":").append(result).append('}');
                } catch (MobilePeerException error) {
                    failure(out, MobilePeerException.codeName(error.status()), error.toString());
                } catch (Exception error) {
                    failure(out, "invalid", error.toString());
                }
                System.out.println(out);
                System.out.flush();
            }
        } finally {
            if (driver.server != null) driver.server.close();
            driver.guest.close();
        }
    }

    private String run(String method, byte[] input) throws Exception {
        Map<String, Object> values = PeerJson.asObject(PeerJson.parse(input));
        Instant now = Instant.now();
        switch (method) {
            case "key": {
                return object("publicKey", quoted(key.publicKeyBase64URL()));
            }
            case "handoff.request": {
                HandoffPeer.RequestURI request = client.makeRequestURI(
                        PROVIDER, text(values, "providerPublicKey"), IDENTITY, CONTRACT, "echo",
                        PeerJson.member(input, "payload"), null, 30, now);
                return object("url", quoted(request.uri().toString()));
            }
            case "handoff.respond": {
                String caller = text(values, "callerPublicKey");
                URI callback = responder.handleRequest(new URI(text(values, "url")), guest, IDENTITY, ctx -> {
                    if (!CALLBACK.equals(ctx.callbackURL()) || !caller.equals(ctx.publicKeyBase64URL())) {
                        throw new MobilePeerException(MobilePeerException.DENIED);
                    }
                }, 30, now);
                return object("url", quoted(callback.toString()));
            }
            case "handoff.receive": {
                byte[] payload = client.receiveResponse(new URI(text(values, "url")), now);
                return object("payload", new String(payload, StandardCharsets.UTF_8));
            }
            case "session.serve": {
                if (server != null) server.close();
                server = new PairedSessionPeer.Server(key, guest, text(values, "clientPublicKey"), 60);
                server.start();
                return object("endpoint", new String(server.endpointJSON(), StandardCharsets.UTF_8));
            }
            case "session.call": {
                try (PairedSessionPeer.Client session = PairedSessionPeer.Client.connect(
                        PeerJson.member(input, "endpoint"), text(values, "serverPublicKey"), key, now)) {
                    byte[] descriptor = session.descriptor();
                    String request = "{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"interop-1\","
                            + "\"plugin\":{\"id\":\"example.echo/svc\",\"revision\":\"1\"},"
                            + "\"contract\":{\"name\":\"example.echo\",\"version\":\"v1\"},"
                            + "\"operation\":\"echo\",\"deadline\":\"" + now.plusSeconds(30) + "\","
                            + "\"payload\":" + new String(PeerJson.member(input, "payload"), StandardCharsets.UTF_8) + "}";
                    byte[] response = session.call(request.getBytes(StandardCharsets.UTF_8));
                    byte[] payload = PeerJson.member(response, "payload");
                    return "{\"descriptor\":" + new String(descriptor, StandardCharsets.UTF_8)
                            + ",\"payload\":" + (payload == null ? "null" : new String(payload, StandardCharsets.UTF_8)) + "}";
                }
            }
            case "session.stop": {
                if (server != null) server.close();
                server = null;
                return "null";
            }
            default:
                throw new MobilePeerException(MobilePeerException.UNSUPPORTED);
        }
    }

    private static String text(Map<String, Object> values, String name) throws MobilePeerException {
        String value = PeerJson.asString(values.get(name));
        if (value == null) throw new MobilePeerException(MobilePeerException.INVALID);
        return value;
    }

    private static String quoted(String text) {
        return PeerJson.quote(new StringBuilder(), text).toString();
    }

    private static String object(String name, String json) {
        return "{" + quoted(name) + ":" + json + "}";
    }

    private static void failure(StringBuilder out, String code, String message) {
        out.append("{\"status\":");
        PeerJson.quote(out, code);
        out.append(",\"error\":");
        PeerJson.quote(out, message);
        out.append('}');
    }
}

package io.ext.peer;

import io.ext.guest.Contract;
import io.ext.guest.ContractRef;
import io.ext.guest.Descriptor;
import io.ext.guest.Guest;
import io.ext.guest.Identity;
import io.ext.guest.Operation;
import java.net.URI;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.time.Instant;
import java.util.List;
import java.util.Map;

/** Plain runner (run with {@code java -ea}) for {@code io.ext.peer} and cross-language interop. */
public final class MobilePeerTests {
    private static int failures;

    private static final Identity IDENTITY = new Identity("example.echo/svc", "1");
    private static final ContractRef CONTRACT = new ContractRef("example.echo", "v1");

    public static void main(String[] args) throws Exception {
        run("shared mobile-peer-cases.json fixture", MobilePeerTests::fixture);
        run("handoff roundtrip, replay, expiry, tamper, non-https", MobilePeerTests::handoff);
        run("paired session loopback roundtrip and auth failures", MobilePeerTests::pairedSession);
        run("mobile peer resolver fallback and ambiguity", MobilePeerTests::resolver);
        run("error codes cross a process by name", MobilePeerTests::codes);
        run("a kept P-256 key pair is an identity key; any other is invalid", MobilePeerTests::keptKey);
        System.out.println(failures == 0 ? "all Java mobile peer tests passed" : failures + " Java mobile peer tests FAILED");
        System.exit(failures == 0 ? 0 : 1);
    }

    private static Guest makeEchoGuest() throws Exception {
        Descriptor desc = new Descriptor(
                IDENTITY,
                List.of(new Contract("example.echo", "v1", List.of(new Operation("echo")))));
        return new Guest(desc, call -> call.payload());
    }

    private static void fixture() throws Exception {
        Path path = Path.of("lib/pledge/testdata/v1/mobile-peer-cases.json");
        if (!Files.exists(path)) {
            throw new AssertionError("missing fixture " + path);
        }
        Map<String, Object> doc = PeerJson.asObject(PeerJson.parse(Files.readAllBytes(path)));
        List<Object> cases = PeerJson.asArray(doc.get("cases"));
        if (cases == null || cases.size() < 50) {
            throw new AssertionError("expected >= 50 cases");
        }
        for (Object item : cases) {
            Map<String, Object> c = PeerJson.asObject(item);
            String name = PeerJson.asString(c.get("name"));
            String op = PeerJson.asString(c.get("operation"));
            String want = PeerJson.asString(c.get("status"));
            byte[] input = PeerJson.encodeBytes(c.get("input"));
            String got;
            try {
                byte[] out = MobilePeerServices.call(op, input);
                got = "ok";
                if ("ok".equals(want) && c.containsKey("result")) {
                    Object gotVal = PeerJson.parse(out);
                    if (!c.get("result").equals(gotVal)) {
                        throw new AssertionError(name + ": result mismatch");
                    }
                }
            } catch (MobilePeerException e) {
                got = MobilePeerException.codeName(e.status());
            }
            if (!want.equals(got)) {
                throw new AssertionError(name + ": want " + want + ", got " + got);
            }
        }
    }

    private static void handoff() throws Exception {
        HandoffCrypto.IdentityKey callerKey = new HandoffCrypto.IdentityKey();
        HandoffCrypto.IdentityKey providerKey = new HandoffCrypto.IdentityKey();
        HandoffPeer.Client client = new HandoffPeer.Client(callerKey, "https://caller.example/cb");
        HandoffPeer.Responder responder = new HandoffPeer.Responder(providerKey);
        Instant now = Instant.ofEpochSecond(1_900_000_000L);
        try (Guest guest = makeEchoGuest()) {
            HandoffPeer.RequestURI req = client.makeRequestURI(
                    "https://provider.example/ext",
                    providerKey.publicKeyBase64URL(),
                    IDENTITY,
                    CONTRACT,
                    "echo",
                    "{\"hello\":\"android\"}".getBytes(StandardCharsets.UTF_8),
                    null,
                    30,
                    now);
            if (!req.uri().toString().startsWith("https://provider.example/ext#ext=")) {
                throw new AssertionError("expected #ext= fragment");
            }
            if (req.uri().getRawQuery() != null) {
                throw new AssertionError("query must be null");
            }
            URI cb = responder.handleRequest(req.uri(), guest, IDENTITY, ctx -> {
                if (!"https://caller.example/cb".equals(ctx.callbackURL())) {
                    throw new MobilePeerException(MobilePeerException.DENIED);
                }
            }, 30, now);
            byte[] reply = client.receiveResponse(cb, now);
            Map<String, Object> obj = PeerJson.asObject(PeerJson.parse(reply));
            if (!"android".equals(PeerJson.asString(obj.get("hello")))) {
                throw new AssertionError("unexpected reply: " + new String(reply, StandardCharsets.UTF_8));
            }

            // Replay denied
            expectStatus(MobilePeerException.DENIED, () -> responder.handleRequest(req.uri(), guest, IDENTITY, ctx -> {}, 30, now), "replay");
            // Expired rejected
            HandoffPeer.Responder fresh = new HandoffPeer.Responder(providerKey);
            expectStatus(MobilePeerException.EXPIRED, () -> fresh.handleRequest(req.uri(), guest, IDENTITY, ctx -> {}, 30, now.plusSeconds(60)), "expired");
            // Tamper denied
            HandoffCrypto.OuterEnvelope env = HandoffCrypto.decodeURL(req.uri());
            String reversed = new StringBuilder(env.ciphertext()).reverse().toString();
            HandoffCrypto.OuterEnvelope bad = new HandoffCrypto.OuterEnvelope(
                    env.v(), env.kind(), env.id(), env.nonce(), env.expiresAt(),
                    env.callback(), env.senderPub(), env.epk(), reversed, env.sig());
            URI badURI = HandoffCrypto.encodeURL("https://provider.example/ext", bad);
            expectStatus(MobilePeerException.DENIED, () -> new HandoffPeer.Responder(providerKey).handleRequest(badURI, guest, IDENTITY, ctx -> {}, 30, now), "tamper");
            // Non-HTTPS denied
            expectStatus(MobilePeerException.DENIED, () -> HandoffCrypto.encodeURL("http://provider.example/ext", env), "non-https");
        }
    }

    private static void pairedSession() throws Exception {
        HandoffCrypto.IdentityKey serverKey = new HandoffCrypto.IdentityKey();
        HandoffCrypto.IdentityKey clientKey = new HandoffCrypto.IdentityKey();
        HandoffCrypto.IdentityKey wrongKey = new HandoffCrypto.IdentityKey();
        try (Guest guest = makeEchoGuest();
             PairedSessionPeer.Server server = new PairedSessionPeer.Server(
                     serverKey, guest, clientKey.publicKeyBase64URL(), 60)) {
            server.start();
            byte[] ep = server.endpointJSON();
            try (PairedSessionPeer.Client client = PairedSessionPeer.Client.connect(
                    ep, serverKey.publicKeyBase64URL(), clientKey, Instant.now())) {
                byte[] liveDesc = client.descriptor();
                if (!java.util.Arrays.equals(liveDesc, guest.descriptorJson())) {
                    throw new AssertionError("descriptor mismatch");
                }
                String deadline = Instant.now().plusSeconds(30).toString();
                byte[] req = ("{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"ps-1\","
                        + "\"plugin\":{\"id\":\"example.echo/svc\",\"revision\":\"1\"},"
                        + "\"contract\":{\"name\":\"example.echo\",\"version\":\"v1\"},"
                        + "\"operation\":\"echo\",\"deadline\":\"" + deadline + "\","
                        + "\"payload\":{\"n\":99}}").getBytes(StandardCharsets.UTF_8);
                byte[] resp = client.call(req);
                Map<String, Object> obj = PeerJson.asObject(PeerJson.parse(resp));
                Map<String, Object> payload = PeerJson.asObject(obj.get("payload"));
                if (!(payload.get("n") instanceof PeerJson.Raw rawN) || !"99".equals(rawN.text())) {
                    throw new AssertionError("unexpected paired payload: " + new String(resp, StandardCharsets.UTF_8));
                }
            }
            // Wrong server key fails closed during mutual auth (server drops msg1 before msg2).
            try {
                PairedSessionPeer.Client c = PairedSessionPeer.Client.connect(
                        ep, wrongKey.publicKeyBase64URL(), clientKey, Instant.now());
                c.close();
                throw new AssertionError("wrong key: expected mutual auth rejection");
            } catch (MobilePeerException e) {
                if (e.status() != MobilePeerException.MISMATCH
                        && e.status() != MobilePeerException.IO
                        && e.status() != MobilePeerException.CLOSED
                        && e.status() != MobilePeerException.DENIED) {
                    throw new AssertionError("wrong key: unexpected status " + e.status());
                }
            }
            // Expired endpoint
            byte[] expired = PeerJson.encodeBytes(Map.of(
                    "scheme", "tcp",
                    "address", "127.0.0.1:" + server.port(),
                    "token", server.token(),
                    "expiresAt", "2020-01-01T00:00:00Z"));
            expectStatus(MobilePeerException.EXPIRED, () -> {
                PairedSessionPeer.Client c = PairedSessionPeer.Client.connect(
                        expired, serverKey.publicKeyBase64URL(), clientKey, Instant.now());
                c.close();
            }, "expired endpoint");
        }
    }

    private static void resolver() throws Exception {
        String digest = "a".repeat(64);
        String pub = new HandoffCrypto.IdentityKey().publicKeyBase64URL();
        byte[] link = PeerJson.encodeBytes(Map.of(
                "version", 1,
                "identity", Map.of("id", "example.link/svc", "revision", "1"),
                "descriptorDigest", digest,
                "contracts", List.of(Map.of("name", "example.echo", "version", "v1", "operations", List.of(Map.of("name", "echo")))),
                "transport", Map.of("kind", "universal_link", "url", "https://peer.example/ext", "publicKey", pub)));
        byte[] wasmA = PeerJson.encodeBytes(Map.of(
                "version", 1,
                "identity", Map.of("id", "example.a/wasm", "revision", "1"),
                "descriptorDigest", digest,
                "contracts", List.of(Map.of("name", "example.echo", "version", "v1", "operations", List.of(Map.of("name", "echo")))),
                "transport", Map.of("kind", "wasm_local", "packageId", "example.a/wasm", "runtime", "webview")));
        byte[] wasmB = PeerJson.encodeBytes(Map.of(
                "version", 1,
                "identity", Map.of("id", "example.b/wasm", "revision", "1"),
                "descriptorDigest", digest,
                "contracts", List.of(Map.of("name", "example.echo", "version", "v1", "operations", List.of(Map.of("name", "echo")))),
                "transport", Map.of("kind", "wasm_local", "packageId", "example.b/wasm", "runtime", "wamr")));
        byte[] req = PeerJson.encodeBytes(Map.of(
                "contract", Map.of("name", "example.echo", "version", "v1"),
                "operation", "echo"));
        byte[] noFG = PeerJson.encodeBytes(Map.of("allowForegroundSwitch", false));
        byte[] picked = MobilePeerResolver.resolve(List.of(link, wasmA), req, noFG);
        Map<String, Object> pickedObj = PeerJson.asObject(PeerJson.parse(picked));
        Map<String, Object> pickedTransport = PeerJson.asObject(pickedObj.get("transport"));
        if (!"wasm_local".equals(PeerJson.asString(pickedTransport.get("kind")))) {
            throw new AssertionError("expected wasm_local fallback");
        }
        expectStatus(MobilePeerException.AMBIGUOUS, () -> MobilePeerResolver.resolve(List.of(wasmA, wasmB), req, null), "ambiguous");
    }

    private static void codes() {
        int[] named = {
            MobilePeerException.INVALID, MobilePeerException.DENIED, MobilePeerException.MISMATCH,
            MobilePeerException.UNSUPPORTED, MobilePeerException.CLOSED, MobilePeerException.TIMEOUT,
            MobilePeerException.IO, MobilePeerException.NOT_FOUND, MobilePeerException.AMBIGUOUS,
            MobilePeerException.CANCELED, MobilePeerException.EXPIRED, MobilePeerException.CRYPTO,
            MobilePeerException.BUSY, MobilePeerException.TOO_LARGE,
        };
        for (int status : named) {
            String code = MobilePeerException.codeName(status);
            if (code.startsWith("status_") || MobilePeerException.fromCode(code) != status) {
                throw new AssertionError(status + " does not round-trip through " + code);
            }
        }
        if (MobilePeerException.fromCode("operation_failed") != MobilePeerException.IO
                || MobilePeerException.fromCode(null) != MobilePeerException.IO) {
            throw new AssertionError("a code outside the vocabulary must be io");
        }
        int[][] engine = {
            {1, MobilePeerException.INVALID}, {2, MobilePeerException.DENIED}, {6, MobilePeerException.TIMEOUT},
            {8, MobilePeerException.IO}, {9, MobilePeerException.BUSY}, {12, MobilePeerException.CANCELED},
            {14, MobilePeerException.BUSY}, {16, MobilePeerException.IO}, {17, MobilePeerException.EXPIRED},
            {-1, MobilePeerException.IO},
        };
        for (int[] e : engine) {
            if (MobilePeerException.fromEngineStatus(e[0]) != e[1]) {
                throw new AssertionError("engine status " + e[0] + ": want " + e[1]
                        + ", got " + MobilePeerException.fromEngineStatus(e[0]));
            }
        }
    }

    private static void keptKey() throws Exception {
        java.security.KeyPairGenerator ec = java.security.KeyPairGenerator.getInstance("EC");
        ec.initialize(new java.security.spec.ECGenParameterSpec("secp256r1"));
        java.security.KeyPair pair = ec.generateKeyPair();
        // Stored as PKCS#8 and X.509, and read back, as an app would across restarts.
        java.security.KeyFactory factory = java.security.KeyFactory.getInstance("EC");
        java.security.KeyPair restored = new java.security.KeyPair(
                factory.generatePublic(new java.security.spec.X509EncodedKeySpec(pair.getPublic().getEncoded())),
                factory.generatePrivate(new java.security.spec.PKCS8EncodedKeySpec(pair.getPrivate().getEncoded())));
        HandoffCrypto.IdentityKey first = new HandoffCrypto.IdentityKey(pair);
        HandoffCrypto.IdentityKey again = new HandoffCrypto.IdentityKey(restored);
        if (!first.publicKeyBase64URL().equals(again.publicKeyBase64URL()) || first.publicKeyBase64URL().length() != 87) {
            throw new AssertionError("a restored key must keep its public key");
        }
        // It seals and opens like a generated one.
        HandoffCrypto.IdentityKey sender = new HandoffCrypto.IdentityKey();
        String expires = Instant.now().plusSeconds(30).truncatedTo(java.time.temporal.ChronoUnit.SECONDS).toString();
        HandoffCrypto.OuterEnvelope env = HandoffCrypto.seal("request", "kept-1", HandoffCrypto.randomToken(18), expires,
                "https://caller.example/cb", "{}".getBytes(StandardCharsets.UTF_8), sender, again.publicKeyBase64URL());
        byte[] opened = HandoffCrypto.open(env, first, sender.publicKeyBase64URL(), null, null);
        if (!"{}".equals(new String(opened, StandardCharsets.UTF_8))) throw new AssertionError("restored key must open");
        java.security.KeyPairGenerator rsa = java.security.KeyPairGenerator.getInstance("RSA");
        rsa.initialize(2048);
        expectStatus(MobilePeerException.INVALID, () -> new HandoffCrypto.IdentityKey(rsa.generateKeyPair()), "RSA pair");
        expectStatus(MobilePeerException.INVALID, () -> new HandoffCrypto.IdentityKey((java.security.KeyPair) null), "null pair");
    }

    @FunctionalInterface
    interface Check {
        void run() throws Exception;
    }

    private static void expectStatus(int want, Check check, String label) throws Exception {
        try {
            check.run();
            throw new AssertionError(label + ": expected status " + want + ", got ok");
        } catch (MobilePeerException e) {
            if (e.status() != want) {
                throw new AssertionError(label + ": want " + want + ", got " + e.status());
            }
        }
    }

    private static void run(String name, Check check) {
        try {
            check.run();
            System.out.println("ok " + name);
        } catch (Throwable t) {
            failures++;
            System.err.println("FAIL " + name + ": " + t);
        }
    }
}

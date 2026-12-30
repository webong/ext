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
        run("a sealed call outlives the processes on each side", MobilePeerTests::sealedCall);
        run("paired session loopback roundtrip and auth failures", MobilePeerTests::pairedSession);
        run("mobile peer resolver fallback and ambiguity", MobilePeerTests::resolver);
        run("error codes cross a process by name", MobilePeerTests::codes);
        run("a kept P-256 key pair is an identity key; any other is invalid", MobilePeerTests::keptKey);
        run("ext.peer.directory/v1 contract fixtures", MobilePeerTests::directoryFixtures);
        run("a directory introduces peers and select keeps first-hand ones", MobilePeerTests::directory);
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

    private static void sealedCall() throws Exception {
        Path dir = Files.createTempDirectory("ext-sealed");
        HandoffCrypto.IdentityKey callerKey = new HandoffCrypto.IdentityKey();
        HandoffCrypto.IdentityKey providerKey = new HandoffCrypto.IdentityKey();
        Instant now = Instant.ofEpochSecond(1_900_000_000L);
        // Each process of an app makes its client or responder again, over the same files.
        java.util.function.Supplier<HandoffPeer.Client> client = () -> new HandoffPeer.Client(
                callerKey, "https://caller.example/inbox",
                new HandoffCrypto.NonceReplayCache(dir.resolve("caller.seen.json").toFile()), dir.resolve("caller.pending.json").toFile());
        java.util.function.Supplier<HandoffPeer.Responder> responder = () -> new HandoffPeer.Responder(
                providerKey, new HandoffCrypto.NonceReplayCache(dir.resolve("provider.seen.json").toFile()));
        try (Guest guest = makeEchoGuest()) {
            // A sealed request lives up to 290 seconds; a link stays at one minute.
            HandoffPeer.SealedRequest sealed = client.get().makeSealedRequest(
                    providerKey.publicKeyBase64URL(), IDENTITY, CONTRACT, "echo",
                    "{\"hello\":\"later\"}".getBytes(StandardCharsets.UTF_8), null, 600, now);
            check(sealed.pending().expiresAt().equals(now.plusSeconds(290)), "sealed lifetime is 290 s");
            HandoffPeer.RequestURI link = new HandoffPeer.Client(callerKey, "https://caller.example/cb").makeRequestURI(
                    "https://provider.example/ext", providerKey.publicKeyBase64URL(), IDENTITY, CONTRACT, "echo",
                    null, null, 600, now);
            check(link.pending().expiresAt().equals(now.plusSeconds(60)), "link lifetime is 60 s");
            check(!new String(sealed.envelope(), StandardCharsets.UTF_8).contains("later"), "the carrier sees only ciphertext");

            // The provider answers it more than a minute later, in a process of its own.
            HandoffPeer.SealedResponse answer = responder.get().handleSealedRequest(
                    sealed.envelope(), guest, IDENTITY, ctx -> {
                        if (!callerKey.publicKeyBase64URL().equals(ctx.publicKeyBase64URL())) {
                            throw new MobilePeerException(MobilePeerException.DENIED);
                        }
                    }, 240, now.plusSeconds(200));
            check("https://caller.example/inbox".equals(answer.callbackURL()), "answer goes to the caller's inbox");
            // Delivered again, to the next process, it is refused.
            expectStatus(MobilePeerException.DENIED, () -> responder.get().handleSealedRequest(
                    sealed.envelope(), guest, IDENTITY, ctx -> {}, 240, now.plusSeconds(210)), "replay in a new process");

            // A caller started again knows what it waits for. An answer it cannot open, here sealed
            // by another key under the same id, leaves the request waiting for the real one.
            check(client.get().pending(now.plusSeconds(300)).size() == 1, "one request waits");
            HandoffCrypto.OuterEnvelope outer = HandoffCrypto.OuterEnvelope.fromJsonBytes(answer.envelope());
            HandoffCrypto.OuterEnvelope forged = HandoffCrypto.seal("response", outer.id(), outer.nonce(), outer.expiresAt(),
                    null, "{}".getBytes(StandardCharsets.UTF_8), new HandoffCrypto.IdentityKey(), callerKey.publicKeyBase64URL());
            expectStatus(MobilePeerException.MISMATCH, () -> client.get().receiveSealedResponse(
                    forged.toJsonBytes(), now.plusSeconds(300)), "forged answer");
            byte[] reply = client.get().receiveSealedResponse(answer.envelope(), now.plusSeconds(400));
            check("later".equals(PeerJson.asString(PeerJson.asObject(PeerJson.parse(reply)).get("hello"))), "reply");
            check(client.get().pending(now.plusSeconds(400)).isEmpty(), "nothing waits once answered");
            expectStatus(MobilePeerException.NOT_FOUND, () -> client.get().receiveSealedResponse(
                    answer.envelope(), now.plusSeconds(401)), "answer opened twice");

            // A request nobody answered is dropped once its answer could no longer come.
            HandoffPeer.SealedRequest unanswered = client.get().makeSealedRequest(
                    providerKey.publicKeyBase64URL(), IDENTITY, CONTRACT, "echo", null, null, 240, now);
            check(client.get().pending(now.plusSeconds(10)).size() == 1, "the unanswered request waits");
            check(client.get().pending(unanswered.pending().answerBy()).isEmpty(), "then it is dropped");

            // A state file that is not what the SDK wrote refuses everything rather than forget.
            Path corrupt = dir.resolve("corrupt.seen.json");
            Files.writeString(corrupt, "not json");
            check(!new HandoffCrypto.NonceReplayCache(corrupt.toFile()).checkAndInsert("k", "n", Instant.MAX, Instant.now()),
                    "a corrupt file refuses");
            check(new HandoffCrypto.NonceReplayCache(dir.resolve("fresh.seen.json").toFile())
                    .checkAndInsert("k", "n", Instant.parse("2100-01-01T00:00:00Z"), Instant.now()), "a fresh file admits");
        }
    }

    private static void check(boolean ok, String what) {
        if (!ok) throw new AssertionError(what);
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

    private static void directoryFixtures() throws Exception {
        Path path = Path.of("tests/fixtures/peer/directory/v1/cases.json");
        Map<String, Object> doc = PeerJson.asObject(PeerJson.parse(Files.readAllBytes(path)));
        byte[] directory = PeerJson.encodeBytes(doc.get("directory"));
        int n = 0;
        for (Object item : PeerJson.asArray(doc.get("request"))) {
            Map<String, Object> c = PeerJson.asObject(item);
            directoryCase(c, () -> MobilePeerServices.validateDirectoryRequest(PeerJson.encodeBytes(c.get("request"))));
            n++;
        }
        for (Object item : PeerJson.asArray(doc.get("result"))) {
            Map<String, Object> c = PeerJson.asObject(item);
            directoryCase(c, () -> PeerDirectory.introductions(
                    PeerJson.encodeBytes(c.get("result")), directory, PeerJson.encodeBytes(c.get("request"))));
            n++;
        }
        if (n < 20) throw new AssertionError("expected >= 20 directory cases, got " + n);
    }

    private static void directoryCase(Map<String, Object> c, Check check) throws Exception {
        String code = PeerJson.asString(c.get("code"));
        String want = code == null ? "ok" : code;
        String got = "ok";
        try {
            check.run();
        } catch (MobilePeerException e) {
            got = MobilePeerException.codeName(e.status());
        }
        if (!want.equals(got)) {
            throw new AssertionError(c.get("name") + ": want " + want + ", got " + got);
        }
    }

    private static byte[] utf8(String s) {
        return s.getBytes(StandardCharsets.UTF_8);
    }

    private static String binderBinding(String id, String cert, String introducedBy) {
        return "{\"version\":1,\"identity\":{\"id\":\"" + id + "\",\"revision\":\"1\"},"
                + "\"descriptorDigest\":\"" + "a".repeat(64) + "\","
                + "\"contracts\":[{\"name\":\"example.echo\",\"version\":\"v1\",\"operations\":[{\"name\":\"echo\"}]}],"
                + "\"transport\":{\"kind\":\"android_binder\",\"packageName\":\"org.example.peer\","
                + "\"serviceClass\":\"org.example.peer.ExtService\",\"signingCertSha256\":[\"" + cert + "\"]}"
                + (introducedBy == null ? "" : ",\"introducedBy\":" + introducedBy) + "}";
    }

    private static Map<String, Object> listOver(Guest guest, String payload) throws Exception {
        String deadline = Instant.now().plusSeconds(30).toString();
        byte[] req = utf8("{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"dir-1\","
                + "\"plugin\":{\"id\":\"example.dir/host\",\"revision\":\"2\"},"
                + "\"contract\":{\"name\":\"ext.peer.directory\",\"version\":\"v1\"},"
                + "\"operation\":\"list\",\"deadline\":\"" + deadline + "\",\"payload\":" + payload + "}");
        return PeerJson.asObject(PeerJson.parse(guest.invoke(req)));
    }

    private static void directory() throws Exception {
        String self = "{\"id\":\"example.dir/host\",\"revision\":\"2\"}";
        // The directory knows one peer, recorded by someone else: it introduces it in its own name.
        List<byte[]> known = List.of(utf8(binderBinding("example.alpha/svc", "d".repeat(64),
                "{\"id\":\"example.other/dir\",\"revision\":\"1\"}")));
        Guest guest = new Guest(
                new Descriptor(new Identity("example.dir/host", "2"), List.of(PeerDirectory.contract())),
                PeerDirectory.handler(utf8(self), null, () -> known));
        try {
            String request = "{\"contract\":{\"name\":\"example.echo\",\"version\":\"v1\"},\"operation\":\"echo\"}";
            Map<String, Object> response = listOver(guest, request);
            if (response.containsKey("error")) throw new AssertionError("list failed: " + response.get("error"));
            byte[] result = PeerJson.encodeBytes(response.get("payload"));
            // The consumer's own binding to the directory names it; that identity is what it checks.
            PeerDirectory.Introductions got = PeerDirectory.introductions(result, utf8(self), utf8(request));
            if (got.records().size() != 1 || got.truncated()) throw new AssertionError("want one record, not truncated");
            Map<String, Object> introduced = PeerJson.asObject(PeerJson.parse(got.records().get(0)));
            if (!PeerJson.asObject(PeerJson.parse(utf8(self))).equals(introduced.get("introducedBy"))) {
                throw new AssertionError("not introduced in the directory's name: " + introduced.get("introducedBy"));
            }
            // Asked about another directory's answer, the same result is refused.
            expectStatus(MobilePeerException.MISMATCH, () -> PeerDirectory.introductions(
                    result, utf8("{\"id\":\"example.dir/other\",\"revision\":\"1\"}"), utf8(request)), "another directory");
            // Beside a first-hand binding of the same peer with other pins, select refuses to choose.
            byte[] requirement = utf8("{\"contract\":{\"name\":\"example.echo\",\"version\":\"v1\"},\"operation\":\"echo\"}");
            byte[] firstHand = utf8(binderBinding("example.alpha/svc", "c".repeat(64), null));
            expectStatus(MobilePeerException.MISMATCH,
                    () -> MobilePeerServices.selectPeer(List.of(firstHand, got.records().get(0)), requirement, null), "rival pins");
            // Alone, the introduction can be chosen once the consumer has checked it first-hand.
            MobilePeerServices.selectPeer(List.of(got.records().get(0)), requirement, null);
            // The directory refuses a request too large or malformed, and the consumer sees why.
            String big = "{\"identity\":{\"id\":\"" + "x".repeat(5000) + "\",\"revision\":\"1\"}}";
            for (String[] c : new String[][] {{big, "too_large"}, {"{\"limit\":0}", "invalid"}}) {
                Map<String, Object> error = PeerJson.asObject(listOver(guest, c[0]).get("error"));
                if (error == null || !c[1].equals(error.get("code"))) {
                    throw new AssertionError("want " + c[1] + ", got " + error);
                }
            }
        } finally {
            guest.close();
        }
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

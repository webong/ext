package io.ext.peer;

import io.ext.guest.ContractRef;
import io.ext.guest.Guest;
import io.ext.guest.GuestException;
import io.ext.guest.Identity;
import java.net.URI;
import java.nio.charset.StandardCharsets;
import java.time.Instant;
import java.time.temporal.ChronoUnit;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.UUID;

/** High-level HTTPS App Link / Universal Link handoff client and responder. */
public final class HandoffPeer {
    private HandoffPeer() {}

    public record Pending(
            String id,
            String nonce,
            String providerPublicKey,
            String expectedDescriptorDigest,
            Instant expiresAt) {}

    public record RequestURI(URI uri, Pending pending) {}

    public record CallerContext(
            String callbackURL,
            String publicKeyBase64URL,
            String id,
            String nonce,
            String operation,
            String contractName,
            String contractVersion) {}

    @FunctionalInterface
    public interface CallerAuthorizer {
        void authorize(CallerContext caller) throws MobilePeerException;
    }

    public static final class Client {
        private final HandoffCrypto.IdentityKey identityKey;
        private final String callbackURL;
        private final HandoffCrypto.NonceReplayCache replayCache;
        private final Map<String, Pending> pendingByID = new LinkedHashMap<>();

        public Client(HandoffCrypto.IdentityKey identityKey, String callbackURL) {
            this(identityKey, callbackURL, new HandoffCrypto.NonceReplayCache());
        }

        public Client(
                HandoffCrypto.IdentityKey identityKey,
                String callbackURL,
                HandoffCrypto.NonceReplayCache replayCache) {
            this.identityKey = identityKey;
            this.callbackURL = callbackURL;
            this.replayCache = replayCache;
        }

        public RequestURI makeRequestURI(
                String providerURL,
                String providerPublicKey,
                Identity targetIdentity,
                ContractRef contract,
                String operation,
                byte[] payload,
                String expectedDescriptorDigest,
                long lifetimeSeconds,
                Instant now) throws MobilePeerException {
            String id = UUID.randomUUID().toString().toLowerCase(java.util.Locale.ROOT);
            String nonce = HandoffCrypto.randomToken(18);
            long clamped = Math.max(1L, Math.min(60L, lifetimeSeconds));
            Instant expiry = now.truncatedTo(ChronoUnit.SECONDS).plusSeconds(clamped);
            String expiresAt = expiry.toString();
            String reqPayload = (payload == null || payload.length == 0)
                    ? "null" : new String(payload, StandardCharsets.UTF_8);

            Map<String, Object> idObj = identityMap(targetIdentity);
            Map<String, Object> contractObj = contractMap(contract);
            Map<String, Object> target = new LinkedHashMap<>();
            target.put("identity", idObj);
            target.put("contract", contractObj);
            target.put("operation", operation);
            if (expectedDescriptorDigest != null) {
                target.put("descriptorDigest", expectedDescriptorDigest);
            }

            Map<String, Object> wireReq = new LinkedHashMap<>();
            wireReq.put("apiVersion", "ext.io.pc/v1");
            wireReq.put("id", id);
            wireReq.put("plugin", idObj);
            wireReq.put("contract", contractObj);
            wireReq.put("operation", operation);
            wireReq.put("deadline", expiresAt);
            wireReq.put("payload", new PeerJson.Raw(reqPayload));

            Map<String, Object> caller = new LinkedHashMap<>();
            caller.put("callback", callbackURL);
            caller.put("publicKey", identityKey.publicKeyBase64URL());

            Map<String, Object> inner = new LinkedHashMap<>();
            inner.put("version", 1);
            inner.put("id", id);
            inner.put("nonce", nonce);
            inner.put("expiresAt", expiresAt);
            inner.put("caller", caller);
            inner.put("target", target);
            inner.put("payload", wireReq);

            byte[] innerJSON = PeerJson.encodeBytes(inner);
            byte[] policy = PeerJson.encodeBytes(Map.of("now", now.truncatedTo(ChronoUnit.SECONDS).toString()));
            MobilePeerServices.validateHandoffRequest(innerJSON, null, policy);

            HandoffCrypto.OuterEnvelope outer = HandoffCrypto.seal(
                    "request", id, nonce, expiresAt, callbackURL, innerJSON, identityKey, providerPublicKey);
            URI uri = HandoffCrypto.encodeURL(providerURL, outer);
            Pending pending = new Pending(id, nonce, providerPublicKey, expectedDescriptorDigest, expiry);
            synchronized (pendingByID) {
                pendingByID.put(id, pending);
            }
            return new RequestURI(uri, pending);
        }

        public byte[] receiveResponse(URI uri, Instant now) throws MobilePeerException {
            HandoffCrypto.OuterEnvelope outer = HandoffCrypto.decodeURL(uri);
            if (!"response".equals(outer.kind())) {
                throw new MobilePeerException(MobilePeerException.INVALID);
            }
            Pending pending;
            synchronized (pendingByID) {
                pending = pendingByID.remove(outer.id());
            }
            if (pending == null) {
                throw new MobilePeerException(MobilePeerException.NOT_FOUND);
            }
            byte[] policy = PeerJson.encodeBytes(Map.of("now", now.truncatedTo(ChronoUnit.SECONDS).toString()));
            byte[] plaintext = HandoffCrypto.open(
                    outer, identityKey, pending.providerPublicKey(), replayCache, policy);
            byte[] validated = MobilePeerServices.validateHandoffResponse(
                    plaintext, pending.id(), pending.nonce(), pending.expectedDescriptorDigest(), policy);
            Map<String, Object> obj = PeerJson.asObject(PeerJson.parse(validated));
            Map<String, Object> wireResp = obj == null ? null : PeerJson.asObject(obj.get("payload"));
            if (wireResp == null) {
                throw new MobilePeerException(MobilePeerException.INVALID);
            }
            if (wireResp.containsKey("error")) {
                return PeerJson.encodeBytes(wireResp);
            }
            Object payload = wireResp.get("payload");
            return payload == null ? "null".getBytes(StandardCharsets.UTF_8) : PeerJson.encodeBytes(payload);
        }
    }

    public static final class Responder {
        private final HandoffCrypto.IdentityKey identityKey;
        private final HandoffCrypto.NonceReplayCache replayCache;

        public Responder(HandoffCrypto.IdentityKey identityKey) {
            this(identityKey, new HandoffCrypto.NonceReplayCache());
        }

        public Responder(HandoffCrypto.IdentityKey identityKey, HandoffCrypto.NonceReplayCache replayCache) {
            this.identityKey = identityKey;
            this.replayCache = replayCache;
        }

        public URI handleRequest(
                URI uri,
                Guest guest,
                Identity providerIdentity,
                CallerAuthorizer authorizer,
                long lifetimeSeconds,
                Instant now) throws MobilePeerException {
            HandoffCrypto.OuterEnvelope outer = HandoffCrypto.decodeURL(uri);
            if (!"request".equals(outer.kind())) {
                throw new MobilePeerException(MobilePeerException.INVALID);
            }
            byte[] policy = PeerJson.encodeBytes(Map.of("now", now.truncatedTo(ChronoUnit.SECONDS).toString()));
            byte[] plaintext = HandoffCrypto.open(outer, identityKey, null, replayCache, policy);
            byte[] descJSON;
            try {
                descJSON = guest.descriptorJson();
            } catch (GuestException e) {
                throw new MobilePeerException(e.status());
            }
            byte[] validated = MobilePeerServices.validateHandoffRequest(plaintext, descJSON, policy);
            Map<String, Object> obj = PeerJson.asObject(PeerJson.parse(validated));
            if (obj == null) throw new MobilePeerException(MobilePeerException.INVALID);
            String id = PeerJson.asString(obj.get("id"));
            String nonce = PeerJson.asString(obj.get("nonce"));
            Map<String, Object> caller = PeerJson.asObject(obj.get("caller"));
            Map<String, Object> target = PeerJson.asObject(obj.get("target"));
            Map<String, Object> payloadObj = PeerJson.asObject(obj.get("payload"));
            if (id == null || nonce == null || caller == null || target == null || payloadObj == null) {
                throw new MobilePeerException(MobilePeerException.INVALID);
            }
            String callerCB = PeerJson.asString(caller.get("callback"));
            String callerPub = PeerJson.asString(caller.get("publicKey"));
            String op = PeerJson.asString(target.get("operation"));
            Map<String, Object> contract = PeerJson.asObject(target.get("contract"));
            if (callerCB == null || callerPub == null || op == null || contract == null) {
                throw new MobilePeerException(MobilePeerException.INVALID);
            }
            if (!callerCB.equals(outer.callback()) || !callerPub.equals(outer.senderPub())
                    || !id.equals(outer.id()) || !nonce.equals(outer.nonce())) {
                throw new MobilePeerException(MobilePeerException.MISMATCH);
            }
            authorizer.authorize(new CallerContext(
                    callerCB, callerPub, id, nonce, op,
                    PeerJson.asString(contract.get("name")),
                    PeerJson.asString(contract.get("version"))));

            byte[] wireReq = PeerJson.encodeBytes(payloadObj);
            byte[] wireResp;
            try {
                wireResp = guest.invoke(wireReq, 5_000);
            } catch (GuestException e) {
                throw new MobilePeerException(e.status());
            }
            String descDigest = HandoffCrypto.sha256Hex(descJSON);
            long clamped = Math.max(1L, Math.min(60L, lifetimeSeconds));
            String expiresAt = now.truncatedTo(ChronoUnit.SECONDS).plusSeconds(clamped).toString();

            Map<String, Object> provider = new LinkedHashMap<>();
            provider.put("identity", identityMap(providerIdentity));
            provider.put("descriptorDigest", descDigest);

            Map<String, Object> resp = new LinkedHashMap<>();
            resp.put("version", 1);
            resp.put("id", id);
            resp.put("nonce", nonce);
            resp.put("expiresAt", expiresAt);
            resp.put("provider", provider);
            resp.put("payload", new PeerJson.Raw(new String(wireResp, StandardCharsets.UTF_8)));

            byte[] respJSON = PeerJson.encodeBytes(resp);
            MobilePeerServices.validateHandoffResponse(respJSON, id, nonce, descDigest, policy);
            HandoffCrypto.OuterEnvelope responseOuter = HandoffCrypto.seal(
                    "response", id, nonce, expiresAt, null, respJSON, identityKey, callerPub);
            return HandoffCrypto.encodeURL(callerCB, responseOuter);
        }
    }

    private static Map<String, Object> identityMap(Identity id) {
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("id", id.id());
        m.put("revision", id.revision());
        if (id.version() != null && !id.version().isEmpty()) {
            m.put("version", id.version());
        }
        return m;
    }

    private static Map<String, Object> contractMap(ContractRef ref) {
        Map<String, Object> m = new LinkedHashMap<>();
        m.put("name", ref.name());
        m.put("version", ref.version());
        return m;
    }
}

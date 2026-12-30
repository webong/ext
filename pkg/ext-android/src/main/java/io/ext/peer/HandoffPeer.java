package io.ext.peer;

import io.ext.guest.ContractRef;
import io.ext.guest.Guest;
import io.ext.guest.GuestException;
import io.ext.guest.Identity;
import java.net.URI;
import java.nio.charset.StandardCharsets;
import java.io.File;
import java.time.Instant;
import java.time.temporal.ChronoUnit;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.UUID;

/**
 * Handoff client and responder: by HTTPS App Link or Universal Link ({@code makeRequestURI}), or as
 * sealed calls that anything may carry, such as a service the user signed up to that holds a
 * request for a provider that is not running and wakes it with a push ({@code makeSealedRequest}).
 */
public final class HandoffPeer {
    private HandoffPeer() {}

    /**
     * The longest a sealed call's envelope may live: the engine refuses one that lives longer than
     * five minutes ({@code handoff.outer.validate}), less a margin for the two devices' clocks.
     */
    public static final long SEALED_MAXIMUM_LIFETIME_SECONDS = 290;

    /** The longest a link's envelope may live: it is in flight only while one app opens the other. */
    public static final long LINK_MAXIMUM_LIFETIME_SECONDS = 60;

    /**
     * A request waiting for its answer. {@code expiresAt} is when the request expires, by which the
     * provider must have answered; {@code answerBy} is when the client stops waiting, the request's
     * expiry plus the longest the answer may live.
     */
    public record Pending(
            String id,
            String nonce,
            String providerPublicKey,
            String expectedDescriptorDigest,
            Instant expiresAt,
            Instant answerBy) {}

    public record RequestURI(URI uri, Pending pending) {}

    /** A sealed request: {@code envelope} is the JSON of a handoff envelope, for whatever carries it. */
    public record SealedRequest(byte[] envelope, Pending pending) {}

    /**
     * A sealed answer: {@code envelope} is the JSON of a handoff envelope sealed to the caller's key,
     * for whatever carries it back to {@code callbackURL}, the address the caller gave.
     */
    public record SealedResponse(byte[] envelope, String callbackURL) {}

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

    /**
     * The caller's side. A sealed call's answer may come long after the request, to a process the
     * system has started again since: give the client a pending file and a replay cache with a file,
     * and the answer can be opened by whichever process of the app collects it.
     */
    public static final class Client {
        private final HandoffCrypto.IdentityKey identityKey;
        private final String callbackURL;
        private final HandoffCrypto.NonceReplayCache replayCache;
        private final HandoffStateFile file;
        private final Map<String, Pending> pendingByID = new LinkedHashMap<>();

        public Client(HandoffCrypto.IdentityKey identityKey, String callbackURL) {
            this(identityKey, callbackURL, new HandoffCrypto.NonceReplayCache());
        }

        public Client(
                HandoffCrypto.IdentityKey identityKey,
                String callbackURL,
                HandoffCrypto.NonceReplayCache replayCache) {
            this(identityKey, callbackURL, replayCache, null);
        }

        /**
         * @param pendingFile where the requests waiting for an answer are kept, so that one made by a
         *     process that has since ended can still be answered; {@code null} keeps them in memory
         */
        public Client(
                HandoffCrypto.IdentityKey identityKey,
                String callbackURL,
                HandoffCrypto.NonceReplayCache replayCache,
                File pendingFile) {
            this.identityKey = identityKey;
            this.callbackURL = callbackURL;
            this.replayCache = replayCache;
            this.file = pendingFile == null ? null : new HandoffStateFile(pendingFile);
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
            Sealed sealed = seal(providerPublicKey, targetIdentity, contract, operation, payload,
                    expectedDescriptorDigest, Math.max(1L, Math.min(LINK_MAXIMUM_LIFETIME_SECONDS, lifetimeSeconds)),
                    LINK_MAXIMUM_LIFETIME_SECONDS, now);
            URI uri = HandoffCrypto.encodeURL(providerURL, sealed.outer());
            keep(sealed.pending(), now);
            return new RequestURI(uri, sealed.pending());
        }

        /**
         * Seals a request to the provider's key, to be carried by anything: the carrier sees only
         * ciphertext and can neither read nor change it. The answer comes back to the client's
         * callback URL, which for a sealed call names where the carrier leaves it.
         */
        public SealedRequest makeSealedRequest(
                String providerPublicKey,
                Identity targetIdentity,
                ContractRef contract,
                String operation,
                byte[] payload,
                String expectedDescriptorDigest,
                long lifetimeSeconds,
                Instant now) throws MobilePeerException {
            Sealed sealed = seal(providerPublicKey, targetIdentity, contract, operation, payload,
                    expectedDescriptorDigest, Math.max(1L, Math.min(SEALED_MAXIMUM_LIFETIME_SECONDS, lifetimeSeconds)),
                    SEALED_MAXIMUM_LIFETIME_SECONDS, now);
            keep(sealed.pending(), now);
            return new SealedRequest(sealed.outer().toJsonBytes(), sealed.pending());
        }

        public byte[] receiveResponse(URI uri, Instant now) throws MobilePeerException {
            return receive(HandoffCrypto.decodeURL(uri), LINK_MAXIMUM_LIFETIME_SECONDS, now);
        }

        /**
         * Opens a sealed answer: the {@code ext.io.pc/v1} response's payload, or the whole response
         * when it carries an error. The answer must be to a request this client (or another with the
         * same pending file) made, sealed by the provider it was sent to, and not seen before.
         */
        public byte[] receiveSealedResponse(byte[] envelope, Instant now) throws MobilePeerException {
            return receive(HandoffCrypto.OuterEnvelope.fromJsonBytes(envelope), SEALED_MAXIMUM_LIFETIME_SECONDS, now);
        }

        /** The requests still waiting for an answer, for a caller started again to know what to collect. */
        public List<Pending> pending(Instant now) throws MobilePeerException {
            List<Pending> out = new ArrayList<>();
            if (file != null) {
                file.update(object -> {
                    prune(object, now);
                    for (Object value : object.values()) {
                        Pending p = pendingFrom(value);
                        if (p != null) out.add(p);
                    }
                    return null;
                });
            } else {
                synchronized (pendingByID) {
                    pendingByID.values().removeIf(p -> !p.answerBy().isAfter(now));
                    out.addAll(pendingByID.values());
                }
            }
            out.sort(Comparator.comparing(Pending::expiresAt));
            return out;
        }

        private record Sealed(HandoffCrypto.OuterEnvelope outer, Pending pending) {}

        private Sealed seal(
                String providerPublicKey,
                Identity targetIdentity,
                ContractRef contract,
                String operation,
                byte[] payload,
                String expectedDescriptorDigest,
                long lifetimeSeconds,
                long answerLifetimeSeconds,
                Instant now) throws MobilePeerException {
            String id = UUID.randomUUID().toString().toLowerCase(java.util.Locale.ROOT);
            String nonce = HandoffCrypto.randomToken(18);
            Instant expiry = now.truncatedTo(ChronoUnit.SECONDS).plusSeconds(lifetimeSeconds);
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
            MobilePeerServices.validateHandoffRequest(innerJSON, null, policy(now, lifetimeSeconds));

            HandoffCrypto.OuterEnvelope outer = HandoffCrypto.seal(
                    "request", id, nonce, expiresAt, callbackURL, innerJSON, identityKey, providerPublicKey);
            Pending pending = new Pending(id, nonce, providerPublicKey, expectedDescriptorDigest, expiry,
                    expiry.plusSeconds(answerLifetimeSeconds));
            return new Sealed(outer, pending);
        }

        private void keep(Pending pending, Instant now) throws MobilePeerException {
            if (file != null) {
                file.update(object -> {
                    prune(object, now);
                    object.put(pending.id(), pendingJson(pending));
                    return null;
                });
                return;
            }
            synchronized (pendingByID) {
                pendingByID.put(pending.id(), pending);
            }
        }

        /** The request an answer is for; {@code remove} takes it, so that it is answered once. */
        private Pending find(String id, boolean remove, Instant now) throws MobilePeerException {
            if (file != null) {
                return file.update(object -> {
                    prune(object, now);
                    return pendingFrom(remove ? object.remove(id) : object.get(id));
                });
            }
            synchronized (pendingByID) {
                return remove ? pendingByID.remove(id) : pendingByID.get(id);
            }
        }

        private byte[] receive(HandoffCrypto.OuterEnvelope outer, long maximumLifetimeSeconds, Instant now)
                throws MobilePeerException {
            if (!"response".equals(outer.kind())) {
                throw new MobilePeerException(MobilePeerException.INVALID);
            }
            // The request is taken only once its answer has opened, so an envelope that merely names
            // it (from whoever carries the answers) leaves it waiting for the real one.
            Pending pending = find(outer.id(), false, now);
            if (pending == null) {
                throw new MobilePeerException(MobilePeerException.NOT_FOUND);
            }
            byte[] policy = policy(now, maximumLifetimeSeconds);
            byte[] plaintext = HandoffCrypto.open(
                    outer, identityKey, pending.providerPublicKey(), replayCache, policy);
            byte[] validated = MobilePeerServices.validateHandoffResponse(
                    plaintext, pending.id(), pending.nonce(), pending.expectedDescriptorDigest(), policy);
            if (find(outer.id(), true, now) == null) {
                throw new MobilePeerException(MobilePeerException.NOT_FOUND);
            }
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

        private static void prune(Map<String, Object> object, Instant now) {
            object.values().removeIf(value -> {
                Pending p = pendingFrom(value);
                return p == null || !p.answerBy().isAfter(now);
            });
        }

        private static Map<String, Object> pendingJson(Pending p) {
            Map<String, Object> m = new LinkedHashMap<>();
            m.put("id", p.id());
            m.put("nonce", p.nonce());
            m.put("providerPublicKey", p.providerPublicKey());
            if (p.expectedDescriptorDigest() != null) {
                m.put("expectedDescriptorDigest", p.expectedDescriptorDigest());
            }
            m.put("expiresAt", p.expiresAt().toString());
            m.put("answerBy", p.answerBy().toString());
            return m;
        }

        private static Pending pendingFrom(Object value) {
            Map<String, Object> m = PeerJson.asObject(value);
            if (m == null) return null;
            String id = PeerJson.asString(m.get("id"));
            String nonce = PeerJson.asString(m.get("nonce"));
            String key = PeerJson.asString(m.get("providerPublicKey"));
            String expiresAt = PeerJson.asString(m.get("expiresAt"));
            String answerBy = PeerJson.asString(m.get("answerBy"));
            if (id == null || nonce == null || key == null || expiresAt == null || answerBy == null) return null;
            try {
                return new Pending(id, nonce, key, PeerJson.asString(m.get("expectedDescriptorDigest")),
                        Instant.parse(expiresAt), Instant.parse(answerBy));
            } catch (RuntimeException e) {
                return null;
            }
        }
    }

    /**
     * The provider's side. A provider woken to answer sealed calls is often a new process each time:
     * give it a replay cache with a file, so a request delivered twice is answered once. A request
     * is recorded as seen before it runs, so if the process ends while it runs it is not run again.
     */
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
            Answer answer = answer(HandoffCrypto.decodeURL(uri), guest, providerIdentity, authorizer,
                    Math.max(1L, Math.min(LINK_MAXIMUM_LIFETIME_SECONDS, lifetimeSeconds)),
                    LINK_MAXIMUM_LIFETIME_SECONDS, now);
            return HandoffCrypto.encodeURL(answer.callbackURL(), answer.outer());
        }

        /**
         * Opens a sealed request, checks it against the guest's descriptor, asks {@code authorizer}
         * whether to answer the key that signed it, runs it through the guest as a socket call would
         * be, and seals the answer to the caller's key.
         */
        public SealedResponse handleSealedRequest(
                byte[] envelope,
                Guest guest,
                Identity providerIdentity,
                CallerAuthorizer authorizer,
                long lifetimeSeconds,
                Instant now) throws MobilePeerException {
            Answer answer = answer(HandoffCrypto.OuterEnvelope.fromJsonBytes(envelope), guest, providerIdentity,
                    authorizer, Math.max(1L, Math.min(SEALED_MAXIMUM_LIFETIME_SECONDS, lifetimeSeconds)),
                    SEALED_MAXIMUM_LIFETIME_SECONDS, now);
            return new SealedResponse(answer.outer().toJsonBytes(), answer.callbackURL());
        }

        private record Answer(HandoffCrypto.OuterEnvelope outer, String callbackURL) {}

        private Answer answer(
                HandoffCrypto.OuterEnvelope outer,
                Guest guest,
                Identity providerIdentity,
                CallerAuthorizer authorizer,
                long lifetimeSeconds,
                long maximumLifetimeSeconds,
                Instant now) throws MobilePeerException {
            if (!"request".equals(outer.kind())) {
                throw new MobilePeerException(MobilePeerException.INVALID);
            }
            byte[] policy = policy(now, maximumLifetimeSeconds);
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
            String expiresAt = now.truncatedTo(ChronoUnit.SECONDS).plusSeconds(lifetimeSeconds).toString();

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
            return new Answer(responseOuter, callerCB);
        }
    }

    /**
     * The engine's handoff policy at {@code now}: the default lifetime bound (one minute) for a
     * link, or a longer one, up to the engine's five minutes, for a sealed call.
     */
    private static byte[] policy(Instant now, long maximumLifetimeSeconds) {
        Map<String, Object> policy = new LinkedHashMap<>();
        policy.put("now", now.truncatedTo(ChronoUnit.SECONDS).toString());
        if (maximumLifetimeSeconds > LINK_MAXIMUM_LIFETIME_SECONDS) {
            policy.put("maxLifetimeMilliseconds", 300_000);
        }
        return PeerJson.encodeBytes(policy);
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

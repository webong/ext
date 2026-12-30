package io.ext.peer;

import java.math.BigInteger;
import java.net.URI;
import java.nio.charset.StandardCharsets;
import java.security.AlgorithmParameters;
import java.security.KeyFactory;
import java.security.KeyPair;
import java.security.KeyPairGenerator;
import java.security.MessageDigest;
import java.security.PrivateKey;
import java.security.PublicKey;
import java.security.SecureRandom;
import java.security.Signature;
import java.security.interfaces.ECPublicKey;
import java.security.spec.ECGenParameterSpec;
import java.security.spec.ECParameterSpec;
import java.security.spec.ECPoint;
import java.security.spec.ECPublicKeySpec;
import java.time.Instant;
import java.util.Arrays;
import java.util.Base64;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.Map;
import javax.crypto.Cipher;
import javax.crypto.KeyAgreement;
import javax.crypto.Mac;
import javax.crypto.spec.GCMParameterSpec;
import javax.crypto.spec.SecretKeySpec;

/**
 * Wire-compatible P-256 ECDH + ECDSA-SHA256 (DER) + RFC 5869 HKDF-SHA256 + AES-256-GCM
 * codec matching Apple {@code ExtPeerMobile.HandoffCrypto} byte-for-byte.
 * Uses only standard JCA APIs available on JDK 17 and Android API 24+.
 */
public final class HandoffCrypto {
    private static final SecureRandom RANDOM = new SecureRandom();
    private static final Base64.Encoder B64_ENC = Base64.getUrlEncoder().withoutPadding();
    private static final Base64.Decoder B64_DEC = Base64.getUrlDecoder();

    private HandoffCrypto() {}

    /** P-256 identity keypair usable for both ECDSA-SHA256 signing and ECDH agreement. */
    public static final class IdentityKey {
        private final KeyPair keyPair;
        private final String publicKeyBase64URL;

        public IdentityKey() throws MobilePeerException {
            this.keyPair = generateP256KeyPair();
            this.publicKeyBase64URL = encodePublicKey(keyPair.getPublic());
        }

        /**
         * A P-256 key pair the app keeps itself, so its public key, which callers pin, outlives
         * the process: one restored from the app's storage, or one a KeyStore holds. Any other
         * key is {@code invalid}.
         */
        public IdentityKey(KeyPair keyPair) throws MobilePeerException {
            if (keyPair == null || keyPair.getPrivate() == null
                    || !(keyPair.getPublic() instanceof ECPublicKey ec) || !isP256(ec.getParams())) {
                throw new MobilePeerException(MobilePeerException.INVALID);
            }
            this.keyPair = keyPair;
            this.publicKeyBase64URL = encodePublicKey(ec);
        }

        public PrivateKey privateKey() {
            return keyPair.getPrivate();
        }

        public PublicKey publicKey() {
            return keyPair.getPublic();
        }

        public String publicKeyBase64URL() {
            return publicKeyBase64URL;
        }
    }

    /** Outer encrypted and signed envelope transported in {@code #ext=<base64url>}. */
    public record OuterEnvelope(
            int v,
            String kind,
            String id,
            String nonce,
            String expiresAt,
            String callback,
            String senderPub,
            String epk,
            String ciphertext,
            String sig) {

        public byte[] toJsonBytes() {
            Map<String, Object> map = new LinkedHashMap<>();
            map.put("v", v);
            map.put("kind", kind);
            map.put("id", id);
            map.put("nonce", nonce);
            map.put("expiresAt", expiresAt);
            if (callback != null) {
                map.put("callback", callback);
            }
            map.put("senderPub", senderPub);
            map.put("epk", epk);
            map.put("ciphertext", ciphertext);
            map.put("sig", sig);
            return PeerJson.encodeBytes(map);
        }

        public static OuterEnvelope fromJsonBytes(byte[] bytes) throws MobilePeerException {
            Map<String, Object> map;
            try {
                map = PeerJson.asObject(PeerJson.parse(bytes));
            } catch (IllegalArgumentException e) {
                throw new MobilePeerException(MobilePeerException.INVALID);
            }
            if (map == null || !(map.get("v") instanceof PeerJson.Raw rawV)) {
                throw new MobilePeerException(MobilePeerException.INVALID);
            }
            int v;
            try {
                v = Integer.parseInt(rawV.text());
            } catch (NumberFormatException e) {
                throw new MobilePeerException(MobilePeerException.INVALID);
            }
            String kind = PeerJson.asString(map.get("kind"));
            String id = PeerJson.asString(map.get("id"));
            String nonce = PeerJson.asString(map.get("nonce"));
            String expiresAt = PeerJson.asString(map.get("expiresAt"));
            String callback = map.get("callback") == null || map.get("callback") == PeerJson.NULL
                    ? null : PeerJson.asString(map.get("callback"));
            String senderPub = PeerJson.asString(map.get("senderPub"));
            String epk = PeerJson.asString(map.get("epk"));
            String ciphertext = PeerJson.asString(map.get("ciphertext"));
            String sig = PeerJson.asString(map.get("sig"));
            if (kind == null || id == null || nonce == null || expiresAt == null
                    || senderPub == null || epk == null || ciphertext == null || sig == null) {
                throw new MobilePeerException(MobilePeerException.INVALID);
            }
            return new OuterEnvelope(v, kind, id, nonce, expiresAt, callback, senderPub, epk, ciphertext, sig);
        }
    }

    /**
     * Thread-safe bounded replay cache rejecting reused {@code (senderPub, nonce)} tuples.
     *
     * <p>By default it lives in memory, so it forgets what it saw when the process ends. Give it a
     * file ({@link #NonceReplayCache(java.io.File)}) and a replayed envelope is refused by the
     * next process too, and by every process sharing the file. A file that cannot be read or
     * written refuses every envelope rather than let one through twice.
     */
    public static final class NonceReplayCache {
        private final int capacity;
        private final HandoffStateFile file;
        private final Map<String, Instant> entries = new LinkedHashMap<>();

        public NonceReplayCache() {
            this(1024);
        }

        public NonceReplayCache(int capacity) {
            this.capacity = Math.max(16, capacity);
            this.file = null;
        }

        /** A replay cache kept in {@code file}, such as one in the app's files directory ({@code getFilesDir()}). */
        public NonceReplayCache(java.io.File file) {
            this(file, 1024);
        }

        public NonceReplayCache(java.io.File file, int capacity) {
            this.capacity = Math.max(16, capacity);
            this.file = new HandoffStateFile(file);
        }

        public synchronized boolean checkAndInsert(String senderPub, String nonce, Instant expiresAt, Instant now) {
            String key = senderPub + "|" + nonce;
            if (file != null) {
                try {
                    return file.update(object -> {
                        // Each entry is the instant it expires.
                        Map<String, Instant> seen = new LinkedHashMap<>();
                        for (Map.Entry<String, Object> e : object.entrySet()) {
                            String at = PeerJson.asString(e.getValue());
                            Instant when;
                            try {
                                when = at == null ? null : Instant.parse(at);
                            } catch (RuntimeException ex) {
                                when = null;
                            }
                            if (when != null && when.isAfter(now)) seen.put(e.getKey(), when);
                        }
                        if (seen.containsKey(key)) return false;
                        // Full of entries still alive: the soonest to expire go first, as in memory.
                        java.util.List<Map.Entry<String, Instant>> byExpiry = new java.util.ArrayList<>(seen.entrySet());
                        byExpiry.sort(Map.Entry.comparingByValue());
                        int drop = Math.max(0, seen.size() - capacity + 1);
                        for (int i = 0; i < drop; i++) {
                            seen.remove(byExpiry.get(i).getKey());
                        }
                        seen.put(key, expiresAt);
                        object.clear();
                        seen.forEach((k, v) -> object.put(k, v.toString()));
                        return true;
                    });
                } catch (MobilePeerException e) {
                    return false;
                }
            }
            if (entries.size() >= capacity) {
                entries.entrySet().removeIf(e -> !e.getValue().isAfter(now));
            }
            Instant existing = entries.get(key);
            if (existing != null && existing.isAfter(now)) {
                return false;
            }
            while (entries.size() >= capacity) {
                Iterator<String> it = entries.keySet().iterator();
                if (!it.hasNext()) break;
                it.next();
                it.remove();
            }
            entries.put(key, expiresAt);
            return true;
        }
    }

    public static OuterEnvelope seal(
            String kind,
            String id,
            String nonce,
            String expiresAt,
            String callback,
            byte[] plaintext,
            IdentityKey sender,
            String recipientPublicKeyBase64URL) throws MobilePeerException {
        PublicKey recipientPub = decodePublicKey(recipientPublicKeyBase64URL);
        KeyPair ephemeral = generateP256KeyPair();
        String epkB64 = encodePublicKey(ephemeral.getPublic());
        byte[] derived = deriveKeyAndNonce(
                ephemeral.getPrivate(), recipientPub, kind, id, nonce, epkB64, recipientPublicKeyBase64URL);
        byte[] key = Arrays.copyOfRange(derived, 0, 32);
        byte[] iv = Arrays.copyOfRange(derived, 32, 44);
        byte[] aad = aadBytes(kind, id, nonce, expiresAt, callback, epkB64, sender.publicKeyBase64URL());
        byte[] combined = aesGcmEncrypt(key, iv, aad, plaintext);
        String ciphertextB64 = base64URLEncode(combined);
        byte[] sigInput = signatureInput(aad, ciphertextB64);
        byte[] sigBytes = ecdsaSign(sender.privateKey(), sigInput);
        return new OuterEnvelope(
                1, kind, id, nonce, expiresAt, callback,
                sender.publicKeyBase64URL(), epkB64, ciphertextB64, base64URLEncode(sigBytes));
    }

    public static byte[] open(
            OuterEnvelope envelope,
            IdentityKey recipient,
            String expectedSenderPublicKeyBase64URL,
            NonceReplayCache replayCache,
            byte[] policy) throws MobilePeerException {
        MobilePeerServices.validateHandoffOuter(envelope.toJsonBytes(), policy);
        if (expectedSenderPublicKeyBase64URL != null && !expectedSenderPublicKeyBase64URL.equals(envelope.senderPub())) {
            throw new MobilePeerException(MobilePeerException.MISMATCH);
        }
        PublicKey senderPub = decodePublicKey(envelope.senderPub());
        PublicKey epkPub = decodePublicKey(envelope.epk());
        byte[] combined = base64URLDecode(envelope.ciphertext());
        byte[] sigBytes = base64URLDecode(envelope.sig());
        if (combined.length <= 16) {
            throw new MobilePeerException(MobilePeerException.INVALID);
        }
        byte[] aad = aadBytes(
                envelope.kind(), envelope.id(), envelope.nonce(), envelope.expiresAt(),
                envelope.callback(), envelope.epk(), envelope.senderPub());
        byte[] sigInput = signatureInput(aad, envelope.ciphertext());
        if (!ecdsaVerify(senderPub, sigInput, sigBytes)) {
            throw new MobilePeerException(MobilePeerException.DENIED);
        }
        byte[] derived = deriveKeyAndNonce(
                recipient.privateKey(), epkPub, envelope.kind(), envelope.id(),
                envelope.nonce(), envelope.epk(), recipient.publicKeyBase64URL());
        byte[] key = Arrays.copyOfRange(derived, 0, 32);
        byte[] iv = Arrays.copyOfRange(derived, 32, 44);
        byte[] plaintext = aesGcmDecrypt(key, iv, aad, combined);
        if (replayCache != null) {
            Instant expiry;
            try {
                expiry = Instant.parse(envelope.expiresAt());
            } catch (Exception e) {
                expiry = Instant.now().plusSeconds(60);
            }
            if (!replayCache.checkAndInsert(envelope.senderPub(), envelope.nonce(), expiry, Instant.now())) {
                throw new MobilePeerException(MobilePeerException.DENIED);
            }
        }
        return plaintext;
    }

    public static URI encodeURL(String baseURL, OuterEnvelope envelope) throws MobilePeerException {
        if (baseURL == null || baseURL.isEmpty()) {
            throw new MobilePeerException(MobilePeerException.INVALID);
        }
        if (!baseURL.startsWith("https://")) {
            throw new MobilePeerException(baseURL.contains("://") ? MobilePeerException.DENIED : MobilePeerException.INVALID);
        }
        if (baseURL.indexOf('?') >= 0 || baseURL.indexOf('#') >= 0) {
            throw new MobilePeerException(MobilePeerException.INVALID);
        }
        String fragment = base64URLEncode(envelope.toJsonBytes());
        try {
            return new URI(baseURL + "#ext=" + fragment);
        } catch (Exception e) {
            throw new MobilePeerException(MobilePeerException.INVALID);
        }
    }

    public static OuterEnvelope decodeURL(URI uri) throws MobilePeerException {
        if (uri == null || uri.getScheme() == null) {
            throw new MobilePeerException(MobilePeerException.INVALID);
        }
        if (!"https".equals(uri.getScheme())) {
            throw new MobilePeerException(MobilePeerException.DENIED);
        }
        if (uri.getRawQuery() != null) {
            throw new MobilePeerException(MobilePeerException.INVALID);
        }
        String fragment = uri.getRawFragment();
        if (fragment == null || !fragment.startsWith("ext=")) {
            throw new MobilePeerException(MobilePeerException.INVALID);
        }
        byte[] raw = base64URLDecode(fragment.substring(4));
        return OuterEnvelope.fromJsonBytes(raw);
    }

    static byte[] deriveKeyAndNonce(
            PrivateKey privateKey,
            PublicKey peerPublicKey,
            String kind,
            String id,
            String nonce,
            String epkB64,
            String recipientPubB64) throws MobilePeerException {
        byte[] shared = ecdh(privateKey, peerPublicKey);
        byte[] salt = nonce.getBytes(StandardCharsets.UTF_8);
        byte[] info = ("ext.handoff/v1|" + kind + "|" + id + "|" + epkB64 + "|" + recipientPubB64)
                .getBytes(StandardCharsets.UTF_8);
        return hkdfSha256(shared, salt, info, 44);
    }

    static byte[] aadBytes(
            String kind, String id, String nonce, String expiresAt,
            String callback, String epkB64, String senderPubB64) {
        String cb = callback == null ? "" : callback;
        return ("ext.handoff/v1|" + kind + "|" + id + "|" + nonce + "|" + expiresAt
                + "|" + cb + "|" + epkB64 + "|" + senderPubB64).getBytes(StandardCharsets.UTF_8);
    }

    static byte[] signatureInput(byte[] aad, String ciphertextB64) {
        byte[] prefix = "ext.handoff.sig/v1|".getBytes(StandardCharsets.UTF_8);
        byte[] ct = ciphertextB64.getBytes(StandardCharsets.UTF_8);
        byte[] out = new byte[prefix.length + aad.length + 1 + ct.length];
        System.arraycopy(prefix, 0, out, 0, prefix.length);
        System.arraycopy(aad, 0, out, prefix.length, aad.length);
        out[prefix.length + aad.length] = '|';
        System.arraycopy(ct, 0, out, prefix.length + aad.length + 1, ct.length);
        return out;
    }

    static boolean isP256(ECParameterSpec spec) {
        try {
            AlgorithmParameters params = AlgorithmParameters.getInstance("EC");
            params.init(new ECGenParameterSpec("secp256r1"));
            ECParameterSpec p256 = params.getParameterSpec(ECParameterSpec.class);
            return spec != null && spec.getCurve().equals(p256.getCurve())
                    && spec.getGenerator().equals(p256.getGenerator()) && spec.getOrder().equals(p256.getOrder());
        } catch (Exception e) {
            return false;
        }
    }

    static KeyPair generateP256KeyPair() throws MobilePeerException {
        try {
            KeyPairGenerator kpg = KeyPairGenerator.getInstance("EC");
            kpg.initialize(new ECGenParameterSpec("secp256r1"), RANDOM);
            return kpg.generateKeyPair();
        } catch (Exception e) {
            throw new MobilePeerException(MobilePeerException.CRYPTO);
        }
    }

    static String encodePublicKey(PublicKey key) throws MobilePeerException {
        if (!(key instanceof ECPublicKey ec)) {
            throw new MobilePeerException(MobilePeerException.CRYPTO);
        }
        ECPoint w = ec.getW();
        byte[] x = fixed32(w.getAffineX());
        byte[] y = fixed32(w.getAffineY());
        byte[] sec1 = new byte[65];
        sec1[0] = 0x04;
        System.arraycopy(x, 0, sec1, 1, 32);
        System.arraycopy(y, 0, sec1, 33, 32);
        return base64URLEncode(sec1);
    }

    static PublicKey decodePublicKey(String b64) throws MobilePeerException {
        byte[] raw = base64URLDecode(b64);
        if (raw.length != 65 || raw[0] != 0x04) {
            throw new MobilePeerException(MobilePeerException.INVALID);
        }
        try {
            BigInteger x = new BigInteger(1, Arrays.copyOfRange(raw, 1, 33));
            BigInteger y = new BigInteger(1, Arrays.copyOfRange(raw, 33, 65));
            AlgorithmParameters params = AlgorithmParameters.getInstance("EC");
            params.init(new ECGenParameterSpec("secp256r1"));
            ECParameterSpec spec = params.getParameterSpec(ECParameterSpec.class);
            KeyFactory kf = KeyFactory.getInstance("EC");
            return kf.generatePublic(new ECPublicKeySpec(new ECPoint(x, y), spec));
        } catch (Exception e) {
            throw new MobilePeerException(MobilePeerException.CRYPTO);
        }
    }

    static byte[] ecdh(PrivateKey privateKey, PublicKey publicKey) throws MobilePeerException {
        try {
            KeyAgreement ka = KeyAgreement.getInstance("ECDH");
            ka.init(privateKey);
            ka.doPhase(publicKey, true);
            return ka.generateSecret();
        } catch (Exception e) {
            throw new MobilePeerException(MobilePeerException.CRYPTO);
        }
    }

    static byte[] ecdsaSign(PrivateKey privateKey, byte[] message) throws MobilePeerException {
        try {
            Signature sig = Signature.getInstance("SHA256withECDSA");
            sig.initSign(privateKey, RANDOM);
            sig.update(message);
            return sig.sign();
        } catch (Exception e) {
            throw new MobilePeerException(MobilePeerException.CRYPTO);
        }
    }

    static boolean ecdsaVerify(PublicKey publicKey, byte[] message, byte[] signature) {
        try {
            Signature sig = Signature.getInstance("SHA256withECDSA");
            sig.initVerify(publicKey);
            sig.update(message);
            return sig.verify(signature);
        } catch (Exception e) {
            return false;
        }
    }

    static byte[] hkdfSha256(byte[] ikm, byte[] salt, byte[] info, int length) throws MobilePeerException {
        try {
            byte[] actualSalt = (salt == null || salt.length == 0) ? new byte[32] : salt;
            Mac mac = Mac.getInstance("HmacSHA256");
            mac.init(new SecretKeySpec(actualSalt, "HmacSHA256"));
            byte[] prk = mac.doFinal(ikm);

            byte[] okm = new byte[length];
            byte[] t = new byte[0];
            int offset = 0;
            for (int counter = 1; offset < length; counter++) {
                mac.init(new SecretKeySpec(prk, "HmacSHA256"));
                mac.update(t);
                mac.update(info);
                mac.update((byte) counter);
                t = mac.doFinal();
                int take = Math.min(t.length, length - offset);
                System.arraycopy(t, 0, okm, offset, take);
                offset += take;
            }
            return okm;
        } catch (Exception e) {
            throw new MobilePeerException(MobilePeerException.CRYPTO);
        }
    }

    static byte[] aesGcmEncrypt(byte[] key, byte[] iv, byte[] aad, byte[] plaintext) throws MobilePeerException {
        try {
            Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
            cipher.init(Cipher.ENCRYPT_MODE, new SecretKeySpec(key, "AES"), new GCMParameterSpec(128, iv));
            if (aad != null && aad.length > 0) cipher.updateAAD(aad);
            return cipher.doFinal(plaintext);
        } catch (Exception e) {
            throw new MobilePeerException(MobilePeerException.CRYPTO);
        }
    }

    static byte[] aesGcmDecrypt(byte[] key, byte[] iv, byte[] aad, byte[] combined) throws MobilePeerException {
        try {
            Cipher cipher = Cipher.getInstance("AES/GCM/NoPadding");
            cipher.init(Cipher.DECRYPT_MODE, new SecretKeySpec(key, "AES"), new GCMParameterSpec(128, iv));
            if (aad != null && aad.length > 0) cipher.updateAAD(aad);
            return cipher.doFinal(combined);
        } catch (Exception e) {
            throw new MobilePeerException(MobilePeerException.CRYPTO);
        }
    }

    static byte[] sha256(byte[] input) throws MobilePeerException {
        try {
            return MessageDigest.getInstance("SHA-256").digest(input);
        } catch (Exception e) {
            throw new MobilePeerException(MobilePeerException.CRYPTO);
        }
    }

    static String sha256Hex(byte[] input) throws MobilePeerException {
        byte[] digest = sha256(input);
        StringBuilder sb = new StringBuilder(64);
        for (byte b : digest) {
            sb.append(String.format("%02x", b & 0xff));
        }
        return sb.toString();
    }

    static String randomToken(int byteCount) {
        byte[] b = new byte[byteCount];
        RANDOM.nextBytes(b);
        return base64URLEncode(b);
    }

    static String base64URLEncode(byte[] data) {
        return B64_ENC.encodeToString(data);
    }

    static byte[] base64URLDecode(String text) throws MobilePeerException {
        if (text == null || text.isEmpty()) {
            throw new MobilePeerException(MobilePeerException.INVALID);
        }
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            boolean ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
                    || (c >= '0' && c <= '9') || c == '-' || c == '_';
            if (!ok) {
                throw new MobilePeerException(MobilePeerException.INVALID);
            }
        }
        try {
            return B64_DEC.decode(text);
        } catch (IllegalArgumentException e) {
            throw new MobilePeerException(MobilePeerException.INVALID);
        }
    }

    private static byte[] fixed32(BigInteger value) throws MobilePeerException {
        byte[] raw = value.toByteArray();
        if (raw.length == 32) return raw;
        if (raw.length == 33 && raw[0] == 0) {
            return Arrays.copyOfRange(raw, 1, 33);
        }
        if (raw.length < 32) {
            byte[] out = new byte[32];
            System.arraycopy(raw, 0, out, 32 - raw.length, raw.length);
            return out;
        }
        throw new MobilePeerException(MobilePeerException.CRYPTO);
    }
}

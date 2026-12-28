package io.ext.peer;

import io.ext.guest.Endpoint;
import io.ext.guest.Guest;
import io.ext.guest.GuestException;
import java.io.Closeable;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.EOFException;
import java.io.IOException;
import java.net.InetAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.security.KeyPair;
import java.security.PrivateKey;
import java.security.PublicKey;
import java.time.Instant;
import java.time.temporal.ChronoUnit;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Active-only paired loopback session server and client ({@code 127.0.0.1:0})
 * authenticated by a C-validated {@link Endpoint} token plus mutual P-256
 * handshake and monotonic-nonce AES-256-GCM length-prefixed framing.
 * Wire-compatible with Apple {@code ExtPeerMobile.PairedSessionPeer}.
 */
public final class PairedSessionPeer {
    private static final int MAX_FRAME = 24 * 1024 * 1024;

    private PairedSessionPeer() {}

    public static final class Server implements Closeable {
        private final HandoffCrypto.IdentityKey identityKey;
        private final Guest guest;
        private final String expectedClientPublicKey;
        private final String token;
        private final Instant expiresAt;
        private final ServerSocket serverSocket;
        private final byte[] endpointJSON;
        private final ExecutorService executor = Executors.newCachedThreadPool(r -> {
            Thread t = new Thread(r, "ext-paired-session");
            t.setDaemon(true);
            return t;
        });
        private volatile boolean closed;

        public Server(
                HandoffCrypto.IdentityKey identityKey,
                Guest guest,
                String expectedClientPublicKey,
                long lifetimeSeconds) throws MobilePeerException {
            this.identityKey = identityKey;
            this.guest = guest;
            this.expectedClientPublicKey = expectedClientPublicKey;
            this.token = HandoffCrypto.randomToken(24);
            long clamped = Math.max(5L, Math.min(3600L, lifetimeSeconds));
            this.expiresAt = Instant.now().truncatedTo(ChronoUnit.SECONDS).plusSeconds(clamped);
            try {
                this.serverSocket = new ServerSocket(0, 16, InetAddress.getByName("127.0.0.1"));
            } catch (IOException e) {
                throw new MobilePeerException(MobilePeerException.IO);
            }
            byte[] ep = PeerJson.encodeBytes(Map.of(
                    "scheme", "tcp",
                    "address", "127.0.0.1:" + serverSocket.getLocalPort(),
                    "token", token,
                    "expiresAt", expiresAt.toString()));
            byte[] policy = PeerJson.encodeBytes(Map.of(
                    "schemes", java.util.List.of("tcp"),
                    "maxLifetimeMilliseconds", 3_600_000));
            try {
                Endpoint.validate(ep, policy);
            } catch (GuestException e) {
                close();
                throw new MobilePeerException(e.status());
            }
            this.endpointJSON = ep;
        }

        public byte[] endpointJSON() {
            return endpointJSON.clone();
        }

        public int port() {
            return serverSocket.getLocalPort();
        }

        public String token() {
            return token;
        }

        public void start() {
            executor.submit(() -> {
                while (!closed) {
                    try {
                        Socket socket = serverSocket.accept();
                        executor.submit(() -> handle(socket));
                    } catch (IOException e) {
                        if (closed) return;
                    }
                }
            });
        }

        private void handle(Socket socket) {
            try (Socket s = socket;
                 DataInputStream in = new DataInputStream(s.getInputStream());
                 DataOutputStream out = new DataOutputStream(s.getOutputStream())) {
                if (!Instant.now().isBefore(expiresAt)) return;
                byte[] msg1Bytes = readFrame(in);
                Map<String, Object> msg1 = PeerJson.asObject(PeerJson.parse(msg1Bytes));
                if (msg1 == null || !(msg1.get("v") instanceof PeerJson.Raw rv) || !"1".equals(rv.text())) return;
                String clientToken = PeerJson.asString(msg1.get("token"));
                String clientPub = PeerJson.asString(msg1.get("clientPub"));
                String clientEpk = PeerJson.asString(msg1.get("clientEpk"));
                String clientNonce = PeerJson.asString(msg1.get("clientNonce"));
                String clientSig = PeerJson.asString(msg1.get("sig"));
                if (clientToken == null || clientPub == null || clientEpk == null
                        || clientNonce == null || clientSig == null) return;
                if (!constantTimeEquals(clientToken, token)) return;
                if (expectedClientPublicKey != null && !expectedClientPublicKey.equals(clientPub)) return;
                byte[] c2sInput = ("ext.session.c2s/v1|" + clientToken + "|" + clientPub
                        + "|" + clientEpk + "|" + clientNonce + "|" + identityKey.publicKeyBase64URL())
                        .getBytes(StandardCharsets.UTF_8);
                if (!HandoffCrypto.ecdsaVerify(
                        HandoffCrypto.decodePublicKey(clientPub), c2sInput, HandoffCrypto.base64URLDecode(clientSig))) {
                    return;
                }
                KeyPair serverEphemeral = HandoffCrypto.generateP256KeyPair();
                String serverEpk = HandoffCrypto.encodePublicKey(serverEphemeral.getPublic());
                String serverNonce = HandoffCrypto.randomToken(18);
                byte[] s2cInput = ("ext.session.s2c/v1|" + clientToken + "|" + clientPub
                        + "|" + clientEpk + "|" + clientNonce + "|" + identityKey.publicKeyBase64URL()
                        + "|" + serverEpk + "|" + serverNonce).getBytes(StandardCharsets.UTF_8);
                byte[] serverSig = HandoffCrypto.ecdsaSign(identityKey.privateKey(), s2cInput);
                Map<String, Object> msg2 = new LinkedHashMap<>();
                msg2.put("v", 1);
                msg2.put("serverPub", identityKey.publicKeyBase64URL());
                msg2.put("serverEpk", serverEpk);
                msg2.put("serverNonce", serverNonce);
                msg2.put("sig", HandoffCrypto.base64URLEncode(serverSig));
                writeFrame(out, PeerJson.encodeBytes(msg2));

                byte[][] keys = deriveKeys(serverEphemeral.getPrivate(), clientEpk, clientToken, clientNonce, serverNonce);
                SessionCipher cipher = new SessionCipher(keys[1], keys[0]);
                while (!closed) {
                    byte[] enc;
                    try {
                        enc = readFrame(in);
                    } catch (EOFException e) {
                        return;
                    }
                    byte[] plain = cipher.open(enc);
                    Map<String, Object> req = PeerJson.asObject(PeerJson.parse(plain));
                    if (req == null) return;
                    String op = PeerJson.asString(req.get("op"));
                    byte[] reply;
                    if ("descriptor".equals(op)) {
                        reply = guest.descriptorJson();
                    } else if ("call".equals(op) && req.containsKey("request")) {
                        reply = guest.invoke(PeerJson.encodeBytes(req.get("request")), 5_000);
                    } else {
                        return;
                    }
                    writeFrame(out, cipher.seal(reply));
                }
            } catch (Exception ignored) {
                // Close connection fail-closed without leaking handshake details.
            }
        }

        @Override
        public void close() {
            closed = true;
            try {
                serverSocket.close();
            } catch (IOException ignored) {}
            executor.shutdownNow();
        }
    }

    public static final class Client implements Closeable {
        private final Socket socket;
        private final DataInputStream in;
        private final DataOutputStream out;
        private final SessionCipher cipher;

        private Client(Socket socket, DataInputStream in, DataOutputStream out, SessionCipher cipher) {
            this.socket = socket;
            this.in = in;
            this.out = out;
            this.cipher = cipher;
        }

        public static Client connect(
                byte[] endpointJSON,
                String expectedServerPublicKey,
                HandoffCrypto.IdentityKey clientIdentityKey,
                Instant now) throws MobilePeerException {
            byte[] policy = PeerJson.encodeBytes(Map.of(
                    "schemes", java.util.List.of("tcp"),
                    "maxLifetimeMilliseconds", 3_600_000,
                    "now", now.truncatedTo(ChronoUnit.SECONDS).toString()));
            try {
                Endpoint.validate(endpointJSON, policy);
            } catch (GuestException e) {
                throw new MobilePeerException(e.status());
            }
            Map<String, Object> ep = PeerJson.asObject(PeerJson.parse(endpointJSON));
            String address = ep == null ? null : PeerJson.asString(ep.get("address"));
            String token = ep == null ? null : PeerJson.asString(ep.get("token"));
            if (address == null || token == null || token.isEmpty()) {
                throw new MobilePeerException(MobilePeerException.INVALID);
            }
            String[] hp = splitHostPort(address);
            if (hp == null) throw new MobilePeerException(MobilePeerException.INVALID);
            Socket socket = null;
            try {
                socket = new Socket(hp[0], Integer.parseInt(hp[1]));
                DataInputStream in = new DataInputStream(socket.getInputStream());
                DataOutputStream out = new DataOutputStream(socket.getOutputStream());
                KeyPair clientEphemeral = HandoffCrypto.generateP256KeyPair();
                String clientEpk = HandoffCrypto.encodePublicKey(clientEphemeral.getPublic());
                String clientNonce = HandoffCrypto.randomToken(18);
                byte[] c2sInput = ("ext.session.c2s/v1|" + token + "|" + clientIdentityKey.publicKeyBase64URL()
                        + "|" + clientEpk + "|" + clientNonce + "|" + expectedServerPublicKey)
                        .getBytes(StandardCharsets.UTF_8);
                byte[] clientSig = HandoffCrypto.ecdsaSign(clientIdentityKey.privateKey(), c2sInput);
                Map<String, Object> msg1 = new LinkedHashMap<>();
                msg1.put("v", 1);
                msg1.put("token", token);
                msg1.put("clientPub", clientIdentityKey.publicKeyBase64URL());
                msg1.put("clientEpk", clientEpk);
                msg1.put("clientNonce", clientNonce);
                msg1.put("sig", HandoffCrypto.base64URLEncode(clientSig));
                writeFrame(out, PeerJson.encodeBytes(msg1));

                byte[] msg2Bytes = readFrame(in);
                Map<String, Object> msg2 = PeerJson.asObject(PeerJson.parse(msg2Bytes));
                if (msg2 == null || !(msg2.get("v") instanceof PeerJson.Raw rv) || !"1".equals(rv.text())) {
                    throw new MobilePeerException(MobilePeerException.INVALID);
                }
                String serverPub = PeerJson.asString(msg2.get("serverPub"));
                String serverEpk = PeerJson.asString(msg2.get("serverEpk"));
                String serverNonce = PeerJson.asString(msg2.get("serverNonce"));
                String serverSig = PeerJson.asString(msg2.get("sig"));
                if (serverPub == null || serverEpk == null || serverNonce == null || serverSig == null) {
                    throw new MobilePeerException(MobilePeerException.INVALID);
                }
                if (!serverPub.equals(expectedServerPublicKey)) {
                    throw new MobilePeerException(MobilePeerException.MISMATCH);
                }
                byte[] s2cInput = ("ext.session.s2c/v1|" + token + "|" + clientIdentityKey.publicKeyBase64URL()
                        + "|" + clientEpk + "|" + clientNonce + "|" + serverPub
                        + "|" + serverEpk + "|" + serverNonce).getBytes(StandardCharsets.UTF_8);
                if (!HandoffCrypto.ecdsaVerify(
                        HandoffCrypto.decodePublicKey(serverPub), s2cInput, HandoffCrypto.base64URLDecode(serverSig))) {
                    throw new MobilePeerException(MobilePeerException.DENIED);
                }
                byte[][] keys = deriveKeys(clientEphemeral.getPrivate(), serverEpk, token, clientNonce, serverNonce);
                return new Client(socket, in, out, new SessionCipher(keys[0], keys[1]));
            } catch (MobilePeerException e) {
                closeQuietly(socket);
                throw e;
            } catch (IOException e) {
                closeQuietly(socket);
                throw new MobilePeerException(MobilePeerException.IO);
            }
        }

        public byte[] descriptor() throws MobilePeerException {
            return exchange(PeerJson.encodeBytes(Map.of("op", "descriptor")));
        }

        public byte[] call(byte[] request) throws MobilePeerException {
            Map<String, Object> env = new LinkedHashMap<>();
            env.put("op", "call");
            env.put("request", new PeerJson.Raw(new String(request, StandardCharsets.UTF_8)));
            return exchange(PeerJson.encodeBytes(env));
        }

        private synchronized byte[] exchange(byte[] plaintext) throws MobilePeerException {
            try {
                writeFrame(out, cipher.seal(plaintext));
                return cipher.open(readFrame(in));
            } catch (IOException e) {
                throw new MobilePeerException(MobilePeerException.IO);
            }
        }

        @Override
        public void close() {
            closeQuietly(socket);
        }
    }

    private static final class SessionCipher {
        private final byte[] sendKey;
        private final byte[] recvKey;
        private long sendSeq;
        private long recvSeq;

        SessionCipher(byte[] sendKey, byte[] recvKey) {
            this.sendKey = sendKey;
            this.recvKey = recvKey;
        }

        synchronized byte[] seal(byte[] plaintext) throws MobilePeerException {
            long seq = ++sendSeq;
            byte[] aad = ByteBuffer.allocate(8).putLong(seq).array();
            byte[] iv = new byte[12];
            System.arraycopy(aad, 0, iv, 4, 8);
            return HandoffCrypto.aesGcmEncrypt(sendKey, iv, aad, plaintext);
        }

        synchronized byte[] open(byte[] combined) throws MobilePeerException {
            if (combined.length <= 16) throw new MobilePeerException(MobilePeerException.INVALID);
            long seq = ++recvSeq;
            byte[] aad = ByteBuffer.allocate(8).putLong(seq).array();
            byte[] iv = new byte[12];
            System.arraycopy(aad, 0, iv, 4, 8);
            return HandoffCrypto.aesGcmDecrypt(recvKey, iv, aad, combined);
        }
    }

    private static byte[][] deriveKeys(
            PrivateKey privateKey, String peerEpkB64, String token, String clientNonce, String serverNonce)
            throws MobilePeerException {
        PublicKey peerEpk = HandoffCrypto.decodePublicKey(peerEpkB64);
        byte[] shared = HandoffCrypto.ecdh(privateKey, peerEpk);
        byte[] salt = HandoffCrypto.sha256(
                (token + "|" + clientNonce + "|" + serverNonce).getBytes(StandardCharsets.UTF_8));
        byte[] c2s = HandoffCrypto.hkdfSha256(shared, salt, "ext.session/v1|c2s".getBytes(StandardCharsets.UTF_8), 32);
        byte[] s2c = HandoffCrypto.hkdfSha256(shared, salt, "ext.session/v1|s2c".getBytes(StandardCharsets.UTF_8), 32);
        return new byte[][]{c2s, s2c};
    }

    private static void writeFrame(DataOutputStream out, byte[] body) throws IOException, MobilePeerException {
        if (body.length > MAX_FRAME) throw new MobilePeerException(MobilePeerException.INVALID);
        out.writeInt(body.length);
        out.write(body);
        out.flush();
    }

    private static byte[] readFrame(DataInputStream in) throws IOException, MobilePeerException {
        int len = in.readInt();
        if (len <= 0 || len > MAX_FRAME) throw new MobilePeerException(MobilePeerException.INVALID);
        byte[] buf = new byte[len];
        in.readFully(buf);
        return buf;
    }

    private static boolean constantTimeEquals(String a, String b) {
        byte[] ab = a.getBytes(StandardCharsets.UTF_8);
        byte[] bb = b.getBytes(StandardCharsets.UTF_8);
        return java.security.MessageDigest.isEqual(ab, bb);
    }

    private static String[] splitHostPort(String address) {
        if (address.startsWith("[")) {
            int close = address.indexOf(']');
            if (close < 0 || close + 2 >= address.length() || address.charAt(close + 1) != ':') return null;
            return new String[]{address.substring(1, close), address.substring(close + 2)};
        }
        int colon = address.lastIndexOf(':');
        if (colon <= 0 || colon + 1 >= address.length()) return null;
        return new String[]{address.substring(0, colon), address.substring(colon + 1)};
    }

    private static void closeQuietly(Closeable c) {
        if (c == null) return;
        try {
            c.close();
        } catch (IOException ignored) {}
    }
}

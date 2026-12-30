package dev.ext.handoff.provider;

import android.content.Context;
import io.ext.guest.Contract;
import io.ext.guest.Descriptor;
import io.ext.guest.Guest;
import io.ext.guest.Identity;
import io.ext.guest.Operation;
import io.ext.peer.HandoffCrypto;
import io.ext.peer.HandoffPeer;
import io.ext.peer.MobilePeerServices;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.security.KeyFactory;
import java.security.KeyPair;
import java.security.KeyPairGenerator;
import java.security.MessageDigest;
import java.security.spec.ECGenParameterSpec;
import java.security.spec.PKCS8EncodedKeySpec;
import java.security.spec.X509EncodedKeySpec;
import java.util.List;
import org.json.JSONArray;
import org.json.JSONObject;

/**
 * What the provider keeps for as long as it is installed: its handoff key, which callers pin, and the
 * echo guest it serves. One per process; the system may end the process between links, and the next
 * link starts it again.
 */
final class EchoProvider {
    static final Identity IDENTITY = new Identity("dev.ext.handoff/echo", "1");

    private static EchoProvider instance;

    final Guest guest;
    final HandoffPeer.Responder responder;
    final String url;
    final String publicKey;

    private EchoProvider(Context context) throws Exception {
        guest = new Guest(
                new Descriptor(IDENTITY, List.of(new Contract("example.echo", "v1", List.of(new Operation("echo"))))),
                call -> call.payload());
        HandoffCrypto.IdentityKey key = new HandoffCrypto.IdentityKey(keyPair(context));
        // The replay cache lives as long as the process, and an envelope for at most a minute.
        responder = new HandoffPeer.Responder(key);
        url = "https://" + context.getString(R.string.handoff_domain) + "/provider/handoff";
        publicKey = key.publicKeyBase64URL();
        writeBinding(context);
    }

    static synchronized EchoProvider get(Context context) throws Exception {
        if (instance == null) instance = new EchoProvider(context.getApplicationContext());
        return instance;
    }

    /**
     * The provider's key pair, made on first run and kept in the app's private files. An app shipping
     * this keeps it in the Android Keystore instead; HandoffCrypto.IdentityKey takes either.
     */
    private static KeyPair keyPair(Context context) throws Exception {
        File priv = new File(context.getFilesDir(), "handoff-key.pk8");
        File pub = new File(context.getFilesDir(), "handoff-key.x509");
        KeyFactory factory = KeyFactory.getInstance("EC");
        if (priv.exists() && pub.exists()) {
            return new KeyPair(
                    factory.generatePublic(new X509EncodedKeySpec(Files.readAllBytes(pub.toPath()))),
                    factory.generatePrivate(new PKCS8EncodedKeySpec(Files.readAllBytes(priv.toPath()))));
        }
        KeyPairGenerator generator = KeyPairGenerator.getInstance("EC");
        generator.initialize(new ECGenParameterSpec("secp256r1"));
        KeyPair pair = generator.generateKeyPair();
        write(priv, pair.getPrivate().getEncoded());
        write(pub, pair.getPublic().getEncoded());
        return pair;
    }

    /**
     * The universal_link binding a caller needs to reach this provider: where its links go and the key
     * it answers with. A caller gets it first-hand (pairing) or from a directory that introduces the
     * two; the example's test reads it from here, playing that part.
     */
    private void writeBinding(Context context) throws Exception {
        byte[] descriptor = guest.descriptorJson();
        JSONObject binding = new JSONObject()
                .put("version", 1)
                .put("identity", new JSONObject().put("id", IDENTITY.id()).put("revision", IDENTITY.revision()))
                .put("descriptorDigest", sha256(descriptor))
                .put("contracts", new JSONArray().put(new JSONObject()
                        .put("name", "example.echo").put("version", "v1")
                        .put("operations", new JSONArray().put(new JSONObject().put("name", "echo")))))
                .put("transport", new JSONObject()
                        .put("kind", "universal_link").put("url", url).put("publicKey", publicKey));
        byte[] json = binding.toString().getBytes(StandardCharsets.UTF_8);
        MobilePeerServices.validateBinding(json);
        write(new File(context.getFilesDir(), "handoff-binding.json"), json);
    }

    private static void write(File file, byte[] bytes) throws IOException {
        File tmp = new File(file.getPath() + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            out.write(bytes);
        }
        if (!tmp.renameTo(file)) throw new IOException("rename " + file);
    }

    private static String sha256(byte[] bytes) throws Exception {
        StringBuilder hex = new StringBuilder();
        for (byte b : MessageDigest.getInstance("SHA-256").digest(bytes)) hex.append(String.format("%02x", b & 0xff));
        return hex.toString();
    }

}

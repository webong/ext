package dev.ext.relay;

import android.content.Context;
import io.ext.peer.HandoffCrypto;
import java.io.File;
import java.io.FileInputStream;
import java.security.KeyFactory;
import java.security.KeyPair;
import java.security.KeyPairGenerator;
import java.security.spec.ECGenParameterSpec;
import java.security.spec.PKCS8EncodedKeySpec;
import java.security.spec.X509EncodedKeySpec;

/**
 * The app's identity key, the one its peers pin: made on first use and kept in the app's own files.
 * An app that ships keeps it in the Android Keystore instead, which HandoffCrypto.IdentityKey takes
 * as well; a key there that requires no user authentication can be used by a wake on a locked device.
 */
public final class AppKey {
    private AppKey() {}

    public static synchronized HandoffCrypto.IdentityKey identityKey(Context context, String name) throws Exception {
        File priv = new File(context.getNoBackupFilesDir(), name + ".pk8");
        File pub = new File(context.getNoBackupFilesDir(), name + ".x509");
        KeyFactory factory = KeyFactory.getInstance("EC");
        if (priv.exists() && pub.exists()) {
            return new HandoffCrypto.IdentityKey(new KeyPair(
                    factory.generatePublic(new X509EncodedKeySpec(bytes(pub))),
                    factory.generatePrivate(new PKCS8EncodedKeySpec(bytes(priv)))));
        }
        KeyPairGenerator generator = KeyPairGenerator.getInstance("EC");
        generator.initialize(new ECGenParameterSpec("secp256r1"));
        KeyPair pair = generator.generateKeyPair();
        RelayClient.write(priv, pair.getPrivate().getEncoded());
        RelayClient.write(pub, pair.getPublic().getEncoded());
        return new HandoffCrypto.IdentityKey(pair);
    }

    private static byte[] bytes(File file) throws Exception {
        try (FileInputStream in = new FileInputStream(file)) {
            return RelayClient.readAll(in);
        }
    }
}

package dev.ext.relay;

import android.content.Context;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * The SDK of the service the user signed up to, as each vendor's app would embed it. It speaks to
 * {@code relay-service/relay.py}, which scripts/mobile-peers-android.sh runs on the Mac. Nothing here
 * is Ext's: which service, and how an app reaches it, are the app's choice.
 *
 * <p>Calls block; make them off the main thread. Each waits at most a few seconds, since a woken
 * app has little time.
 */
public final class RelayClient {
    private static final int TIMEOUT_MS = 3000;

    /** A sealed envelope another app left in this app's inbox. */
    public record Message(String from, byte[] envelope) {}

    /** The service answered with a status other than success, or could not be reached (status 0). */
    public static final class Failure extends IOException {
        public final int status;

        Failure(int status, String message) {
            super(message);
            this.status = status;
        }
    }

    private final String app;
    private final String secret;

    private RelayClient(String app, String secret) {
        this.app = app;
        this.secret = secret;
    }

    /**
     * Registers the app's public key and, when it can be woken, its push token. Keeps the secret the
     * service hands out on first registration in the app's own files.
     */
    public static RelayClient register(Context context, String app, String publicKey, String pushToken)
            throws IOException {
        String stored = read(secretFile(context));
        JSONObject body = new JSONObject();
        try {
            body.put("app", app).put("publicKey", publicKey);
            if (pushToken != null) body.put("pushToken", pushToken);
        } catch (JSONException e) {
            throw new IOException(e);
        }
        String secret = request("POST", "register", body, stored).optString("secret", "");
        if (secret.isEmpty()) throw new Failure(0, "no secret in the service's answer");
        write(secretFile(context), secret.getBytes(StandardCharsets.UTF_8));
        return new RelayClient(app, secret);
    }

    /** The client for an app that registered before, from the secret it kept, or null. */
    public static RelayClient stored(Context context, String app) {
        String secret = read(secretFile(context));
        return secret == null || secret.isEmpty() ? null : new RelayClient(app, secret);
    }

    /**
     * Another app's public key, as the service knows it. A caller that must not trust the service
     * with keys gets them from a directory or first-hand pairing instead (docs/peer-directory.md).
     */
    public static String publicKey(String app) throws IOException {
        String key = request("GET", "apps/" + app + "/key", null, null).optString("publicKey", "");
        if (key.isEmpty()) throw new Failure(0, "no key in the service's answer");
        return key;
    }

    /** Leaves a sealed envelope in another app's inbox; the service wakes that app if it can. */
    public void send(String to, byte[] envelope) throws IOException {
        try {
            JSONObject body = new JSONObject()
                    .put("from", app)
                    .put("envelope", new JSONObject(new String(envelope, StandardCharsets.UTF_8)));
            request("POST", "apps/" + to + "/inbox", body, secret);
        } catch (JSONException e) {
            throw new IOException("envelope is not a JSON object", e);
        }
    }

    /** Takes the messages waiting in this app's inbox. The service keeps none it has handed out. */
    public List<Message> inbox() throws IOException {
        JSONArray messages = request("GET", "apps/" + app + "/inbox", null, secret).optJSONArray("messages");
        List<Message> out = new ArrayList<>();
        if (messages == null) return out;
        for (int i = 0; i < messages.length(); i++) {
            JSONObject m = messages.optJSONObject(i);
            JSONObject envelope = m == null ? null : m.optJSONObject("envelope");
            String from = m == null ? "" : m.optString("from", "");
            if (envelope == null || from.isEmpty()) continue;
            out.add(new Message(from, envelope.toString().getBytes(StandardCharsets.UTF_8)));
        }
        return out;
    }

    private static File secretFile(Context context) {
        return new File(context.getNoBackupFilesDir(), "relay-secret");
    }

    private static JSONObject request(String method, String path, JSONObject body, String secret) throws IOException {
        HttpURLConnection http = (HttpURLConnection) new URL(BuildConfig.RELAY_URL + path).openConnection();
        try {
            http.setRequestMethod(method);
            http.setConnectTimeout(TIMEOUT_MS);
            http.setReadTimeout(TIMEOUT_MS);
            if (secret != null) http.setRequestProperty("Authorization", "Bearer " + secret);
            if (body != null) {
                byte[] data = body.toString().getBytes(StandardCharsets.UTF_8);
                http.setDoOutput(true);
                http.setRequestProperty("Content-Type", "application/json");
                http.setFixedLengthStreamingMode(data.length);
                try (OutputStream out = http.getOutputStream()) {
                    out.write(data);
                }
            }
            int status;
            try {
                status = http.getResponseCode();
            } catch (IOException e) {
                throw new Failure(0, "unreachable: " + e.getMessage());
            }
            if (status < 200 || status >= 300) throw new Failure(status, method + " " + path + ": " + status);
            String text;
            try (InputStream in = http.getInputStream()) {
                text = new String(readAll(in), StandardCharsets.UTF_8);
            }
            try {
                return text.isEmpty() ? new JSONObject() : new JSONObject(text);
            } catch (JSONException e) {
                throw new Failure(status, "answer is not a JSON object");
            }
        } finally {
            http.disconnect();
        }
    }

    // InputStream.readAllBytes and java.nio.file need API 26 and 33; the apps run from API 24.
    static byte[] readAll(InputStream in) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[8192];
        for (int n; (n = in.read(buf)) > 0; ) out.write(buf, 0, n);
        return out.toByteArray();
    }

    static String read(File file) {
        if (!file.exists()) return null;
        try (FileInputStream in = new FileInputStream(file)) {
            return new String(readAll(in), StandardCharsets.UTF_8);
        } catch (IOException e) {
            return null;
        }
    }

    static void write(File file, byte[] bytes) throws IOException {
        File tmp = new File(file.getPath() + ".tmp");
        try (FileOutputStream out = new FileOutputStream(tmp)) {
            out.write(bytes);
            out.getFD().sync();
        }
        if (!tmp.renameTo(file)) throw new IOException("rename " + file);
    }
}

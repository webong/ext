package io.github.webong.ext.system.android;

import android.media.projection.MediaProjection;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.util.Base64;
import io.github.webong.ext.plugin.Call;
import io.github.webong.ext.plugin.Contract;
import io.github.webong.ext.plugin.Descriptor;
import io.github.webong.ext.plugin.Guest;
import io.github.webong.ext.plugin.GuestException;
import io.github.webong.ext.plugin.Identity;
import io.github.webong.ext.plugin.Operation;
import io.github.webong.ext.plugin.RemoteError;
import io.github.webong.ext.system.audio.AudioException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.EnumSet;
import java.util.Iterator;
import java.util.List;
import java.util.Objects;
import java.util.Set;
import java.util.UUID;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.function.Predicate;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * Ext media capabilities for one authenticated application host connection. The
 * app owns the connection, authorization, consent UI, foreground service and
 * audio focus. Invoke through the C-backed guest; close on connection loss.
 */
public final class SystemMediaGuest implements AutoCloseable {
    public enum SampleKind {
        VIDEO("video", ProjectionSamples.Kind.VIDEO),
        APP_AUDIO("appAudio", ProjectionSamples.Kind.APP_AUDIO),
        MICROPHONE("microphone", ProjectionSamples.Kind.MICROPHONE);

        private final String name;
        private final ProjectionSamples.Kind nativeKind;

        SampleKind(String name, ProjectionSamples.Kind nativeKind) {
            this.name = name;
            this.nativeKind = nativeKind;
        }
    }

    private static final String MEDIA = "ext.system.media";
    private static final String AUDIO = "ext.system.audio";
    private static final String SINK = "android.default-output";
    private static final int MAX_SAMPLE_BYTES = 262_144;
    private static final int MAX_DURATION_MS = 300_000;
    private static final int IDLE_TIMEOUT_MS = 2_000;
    private static final int MAX_REQUEST_BYTES = 8_192;
    private static final int MAX_CALL_MS = 5_000;

    private final Handler main = new Handler(Looper.getMainLooper());
    private final Guest guest;
    private final Predicate<Call> authorize;
    private final boolean mediaEnabled;
    private final boolean playbackEnabled;
    private final AtomicBoolean closed = new AtomicBoolean();
    // After construction, state below is confined to the Android main looper.
    private ProjectionGrant projection;
    private Capture capture;
    private Playback playback;
    private Call mediaCall;
    private Call audioCall;

    public SystemMediaGuest(Identity identity, boolean captureEnabled, boolean playbackEnabled,
                            Predicate<Call> authorize) throws GuestException {
        this.authorize = Objects.requireNonNull(authorize, "authorize");
        if (!captureEnabled && !playbackEnabled) throw new IllegalArgumentException("enable at least one capability");
        this.mediaEnabled = captureEnabled;
        this.playbackEnabled = playbackEnabled;
        List<Contract> contracts = new ArrayList<>();
        if (captureEnabled) {
            contracts.add(new Contract(MEDIA, "v1", List.of(
                    new Operation("endpoints", "observation"), new Operation("open", "action"),
                    new Operation("read", "action"), new Operation("stop", "action"))));
        }
        if (playbackEnabled) {
            contracts.add(new Contract(AUDIO, "v1", List.of(
                    new Operation("list", "observation"), new Operation("open_playback", "action"),
                    new Operation("write", "action"), new Operation("stop", "action"))));
        }
        guest = new Guest(new Descriptor(Objects.requireNonNull(identity, "identity"), contracts),
                MAX_CALL_MS, this::handle);
    }

    /**
     * Transfers a fresh, locally approved projection token to this connection.
     * Call on the Android main thread after the application's consent activity
     * and foreground service succeed. The endpoint disappears on stop.
     */
    public String approveProjection(MediaProjection token, Set<SampleKind> kinds,
                                    int displayWidth, int displayHeight, int densityDpi) {
        checkMain();
        if (closed.get() || !mediaEnabled) throw new IllegalStateException("capture is unavailable");
        if (token == null || kinds == null || kinds.isEmpty() || displayWidth < 1 || displayWidth > 8_192
                || displayHeight < 1 || displayHeight > 8_192 || densityDpi < 1) {
            throw new IllegalArgumentException("a projection, approved types and display geometry are required");
        }
        if (kinds.contains(SampleKind.APP_AUDIO) && Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) {
            throw new IllegalArgumentException("application audio capture requires Android 10");
        }
        revokeProjection();
        String id = UUID.randomUUID().toString();
        SystemMediaProjection owned = new SystemMediaProjection(token, () -> projectionEnded(id));
        projection = new ProjectionGrant(id, EnumSet.copyOf(kinds), displayWidth, displayHeight, densityDpi, owned);
        return id;
    }

    /** Releases the granted token, even if the host has not opened it. Call on main. */
    public void revokeProjection() {
        checkMain();
        ProjectionGrant grant = projection;
        if (grant == null) return;
        try {
            grant.nativeProjection().close();
        } finally {
            projectionEnded(grant.id());
        }
    }

    /** Stops playback and flushes the SDK's pending audio packet. Call on main. */
    public void revokePlayback() {
        checkMain();
        Playback current = playback;
        playback = null;
        if (current != null) current.close();
    }

    public byte[] descriptorJson() throws GuestException {
        return guest.descriptorJson();
    }

    /** Accepts a complete Ext request from the authenticated connection. */
    public byte[] invoke(byte[] request, int timeoutMs) throws GuestException {
        if (closed.get()) throw new GuestException(5);
        return guest.invoke(request, Math.min(timeoutMs, MAX_CALL_MS));
    }

    /** Rejects new calls and releases session resources on the Android main looper. */
    @Override public void close() {
        if (!closed.compareAndSet(false, true)) return;
        Runnable release = () -> {
            try {
                revokeProjection();
            } finally {
                revokePlayback();
            }
        };
        if (Looper.myLooper() == Looper.getMainLooper()) release.run();
        else main.post(release);
        // Do not wait for a worker invoking the guest while on the main looper.
        new Thread(guest::close, "Ext media guest close").start();
    }

    private byte[] handle(Call call) throws Exception {
        boolean media = MEDIA.equals(call.contract().name());
        if (!authorize.test(call)) {
            main.post(media ? this::revokeProjection : this::revokePlayback);
            throw new RemoteError("denied", "media operation denied");
        }
        byte[] payload = call.payload();
        if (payload.length > MAX_REQUEST_BYTES) throw new RemoteError("too_large", "request exceeds the media limit");
        JSONObject args;
        try {
            args = new JSONObject(new String(payload, StandardCharsets.UTF_8));
        } catch (JSONException failure) {
            throw new RemoteError("invalid", "expected a media request object");
        }
        if (Looper.myLooper() == Looper.getMainLooper()) return dispatch(call, media, args);
        FutureTask<byte[]> task = new FutureTask<>(() -> dispatch(call, media, args));
        main.post(task);
        try {
            return task.get(call.remainingMilliseconds(), TimeUnit.MILLISECONDS);
        } catch (TimeoutException failure) {
            task.cancel(false);
            main.post(() -> revokeTimedOut(call, media));
            throw new RemoteError("timeout", "media call timed out");
        } catch (InterruptedException failure) {
            task.cancel(false);
            main.post(() -> revokeTimedOut(call, media));
            Thread.currentThread().interrupt();
            throw new RemoteError("canceled", "media call interrupted");
        } catch (ExecutionException failure) {
            if (failure.getCause() instanceof Exception cause) throw cause;
            throw failure;
        }
    }

    private byte[] dispatch(Call call, boolean media, JSONObject args) throws Exception {
        if (closed.get() || call.connectionEnded()) throw new RemoteError("canceled", "media connection closed");
        if (call.remainingMilliseconds() == 0) throw new RemoteError("timeout", "media call timed out");
        if (media) mediaCall = call;
        else audioCall = call;
        JSONObject result = media ? mediaOperation(call.operation(), args) : audioOperation(call.operation(), args);
        if (closed.get() || call.connectionEnded() || call.remainingMilliseconds() == 0) {
            revokeTimedOut(call, media);
            throw new RemoteError(closed.get() || call.connectionEnded() ? "canceled" : "timeout", "media call ended");
        }
        return result.toString().getBytes(StandardCharsets.UTF_8);
    }

    private void revokeTimedOut(Call call, boolean media) {
        if (media && mediaCall == call) revokeProjection();
        if (!media && audioCall == call) revokePlayback();
    }

    private JSONObject mediaOperation(String operation, JSONObject args) throws JSONException, RemoteError {
        return switch (operation) {
            case "endpoints" -> {
                fields(args);
                JSONArray endpoints = new JSONArray();
                if (projection != null) {
                    JSONArray kinds = new JSONArray();
                    for (SampleKind kind : projection.kinds()) kinds.put(kind.name);
                    JSONArray formats = new JSONArray();
                    if (projection.kinds().contains(SampleKind.VIDEO)) formats.put("jpeg");
                    if (projection.kinds().stream().anyMatch(kind -> kind != SampleKind.VIDEO)) formats.put("pcm-s16le");
                    endpoints.put(new JSONObject().put("id", projection.id()).put("name", "Approved Android projection")
                            .put("kinds", kinds).put("formats", formats));
                }
                yield new JSONObject().put("endpoints", endpoints).put("maxSampleBytes", MAX_SAMPLE_BYTES)
                        .put("maxDurationMs", MAX_DURATION_MS).put("idleTimeoutMs", IDLE_TIMEOUT_MS);
            }
            case "open" -> openCapture(args);
            case "read" -> {
                fields(args, "session");
                Capture current = capture(args);
                current.touch();
                ProjectionSamples.Sample sample;
                try {
                    sample = current.samples.poll();
                } catch (IllegalStateException stopped) {
                    revokeProjection();
                    throw new RemoteError("unavailable", "Android capture ended");
                }
                yield sample == null ? new JSONObject()
                        : new JSONObject().put("sample", sampleJson(sample, ++current.sequence));
            }
            case "stop" -> {
                fields(args, "session");
                capture(args);
                revokeProjection();
                yield new JSONObject();
            }
            default -> throw new RemoteError("unsupported", "unsupported media operation");
        };
    }

    private JSONObject openCapture(JSONObject args) throws JSONException, RemoteError {
        fields(args, "endpoint", "kinds", "durationMs");
        String endpoint = string(args, "endpoint");
        int duration = duration(args, "durationMs");
        ProjectionGrant grant = projection;
        if (grant == null || !grant.id().equals(endpoint)) throw new RemoteError("denied", "projection source is not approved");
        JSONArray values = args.optJSONArray("kinds");
        if (values == null || values.length() == 0 || values.length() > SampleKind.values().length) {
            throw new RemoteError("invalid", "invalid projection sample types");
        }
        EnumSet<ProjectionSamples.Kind> kinds = EnumSet.noneOf(ProjectionSamples.Kind.class);
        for (int i = 0; i < values.length(); ++i) {
            Object value = values.opt(i);
            SampleKind kind = Arrays.stream(SampleKind.values()).filter(k -> k.name.equals(value)).findFirst().orElse(null);
            if (kind == null || !kinds.add(kind.nativeKind)) throw new RemoteError("invalid", "invalid projection sample type");
            if (!grant.kinds().contains(kind)) throw new RemoteError("denied", "projection sample type is not approved");
        }
        if (capture != null) throw new RemoteError("busy", "projection is already open");
        try {
            ProjectionSamples samples = new ProjectionSamples(kinds, grant.width(), grant.height(), MAX_SAMPLE_BYTES);
            Capture session = new Capture(samples, duration);
            capture = session;
            samples.start(grant.nativeProjection(), kinds, grant.densityDpi(), duration);
            session.touch();
            return new JSONObject().put("session", session.id);
        } catch (SecurityException denied) {
            revokeProjection();
            throw new RemoteError("denied", "Android denied the projection or recording permission");
        } catch (RuntimeException unavailable) {
            revokeProjection();
            throw new RemoteError("unavailable", "Android projection could not start");
        }
    }

    private static JSONObject sampleJson(ProjectionSamples.Sample sample, long sequence) throws JSONException {
        String kind = switch (sample.kind()) {
            case VIDEO -> "video";
            case APP_AUDIO -> "appAudio";
            case MICROPHONE -> "microphone";
        };
        JSONObject result = new JSONObject().put("kind", kind).put("sequence", sequence)
                .put("timestampUs", sample.timestampUs()).put("bytes", Base64.encodeToString(sample.bytes(), Base64.NO_WRAP));
        if (sample.kind() == ProjectionSamples.Kind.VIDEO) {
            return result.put("format", "jpeg").put("width", sample.width()).put("height", sample.height());
        }
        return result.put("format", "pcm-s16le").put("sampleRate", 48_000).put("channels", 1);
    }

    private Capture capture(JSONObject args) throws RemoteError {
        String id = string(args, "session");
        Capture current = capture;
        if (current != null && current.expired()) revokeProjection();
        if (capture == null || !capture.id.equals(id)) throw new RemoteError("canceled", "projection session ended");
        return capture;
    }

    private void projectionEnded(String id) {
        if (projection == null || !projection.id().equals(id)) return;
        projection = null;
        Capture current = capture;
        capture = null;
        if (current != null) current.close();
    }

    private JSONObject audioOperation(String operation, JSONObject args) throws JSONException, RemoteError {
        return switch (operation) {
            case "list" -> {
                fields(args);
                yield new JSONObject().put("endpoints", new JSONArray().put(new JSONObject().put("id", SINK)
                        .put("name", "Default Android output").put("direction", "playback")));
            }
            case "open_playback" -> openPlayback(args);
            case "write" -> {
                fields(args, "session_id", "pcm_base64");
                Playback current = playback(args);
                current.accept(string(args, "pcm_base64"));
                current.touch();
                yield new JSONObject();
            }
            case "stop" -> {
                fields(args, "session_id");
                playback(args);
                revokePlayback();
                yield new JSONObject();
            }
            default -> throw new RemoteError("unsupported", "unsupported audio operation");
        };
    }

    private JSONObject openPlayback(JSONObject args) throws JSONException, RemoteError {
        fields(args, "endpoint_id", "max_packet_bytes", "max_duration_ms");
        if (!SINK.equals(string(args, "endpoint_id"))) throw new RemoteError("denied", "playback endpoint is not approved");
        int packetBytes = integer(args, "max_packet_bytes");
        if (packetBytes < 4 || packetBytes > SystemAudioPlayback.MAX_PACKET_BYTES || packetBytes % 4 != 0) {
            throw new RemoteError("invalid", "playback packet size is out of range");
        }
        int duration = duration(args, "max_duration_ms");
        if (playback != null && playback.expired()) revokePlayback();
        if (playback != null) throw new RemoteError("busy", "playback is already open");
        try {
            playback = new Playback(new SystemAudioPlayback(), packetBytes, duration);
        } catch (SecurityException denied) {
            throw new RemoteError("denied", "Android denied audio playback");
        } catch (RuntimeException unavailable) {
            throw new RemoteError("unavailable", "Android playback could not start");
        }
        playback.touch();
        JSONObject format = new JSONObject().put("encoding", "pcm_s16le").put("sample_rate", 48_000).put("channels", 2);
        return new JSONObject().put("session_id", playback.id).put("format", format).put("max_packet_bytes", packetBytes)
                .put("max_duration_ms", duration).put("idle_timeout_ms", IDLE_TIMEOUT_MS);
    }

    private Playback playback(JSONObject args) throws RemoteError {
        String id = string(args, "session_id");
        if (playback != null && playback.expired()) revokePlayback();
        if (playback == null || !playback.id.equals(id)) throw new RemoteError("canceled", "playback session ended");
        return playback;
    }

    private static void fields(JSONObject args, String... allowed) throws RemoteError {
        for (Iterator<String> keys = args.keys(); keys.hasNext();) {
            String key = keys.next();
            if (!Arrays.asList(allowed).contains(key)) throw new RemoteError("invalid", "unexpected media request field");
        }
    }

    private static String string(JSONObject args, String key) throws RemoteError {
        Object value = args.opt(key);
        if (!(value instanceof String text) || text.isEmpty()) throw new RemoteError("invalid", "missing media request value");
        return text;
    }

    private static int integer(JSONObject args, String key) throws RemoteError {
        Object value = args.opt(key);
        if (!(value instanceof Integer number)) throw new RemoteError("invalid", "expected an integer media request value");
        return number;
    }

    private static int duration(JSONObject args, String key) throws RemoteError {
        int duration = integer(args, key);
        if (duration < 1 || duration > MAX_DURATION_MS) throw new RemoteError("invalid", "media duration is out of range");
        return duration;
    }

    private static void checkMain() {
        if (Looper.myLooper() != Looper.getMainLooper()) throw new IllegalStateException("use the Android main thread");
    }

    private record ProjectionGrant(String id, EnumSet<SampleKind> kinds, int width, int height, int densityDpi,
                                   SystemMediaProjection nativeProjection) {}

    private abstract class Session {
        final String id = UUID.randomUUID().toString();
        final long endsAt;
        long expiresAt;
        final Runnable expire = this::end;

        Session(int duration) {
            endsAt = nowMs() + duration;
            expiresAt = endsAt;
        }

        void touch() {
            long now = nowMs();
            expiresAt = Math.min(endsAt, now + IDLE_TIMEOUT_MS);
            main.removeCallbacks(expire);
            main.postDelayed(expire, Math.max(0, expiresAt - now));
        }

        boolean expired() { return nowMs() >= expiresAt; }
        abstract void end();

        void close() {
            main.removeCallbacks(expire);
        }
    }

    private static long nowMs() {
        return android.os.SystemClock.uptimeMillis();
    }

    private final class Capture extends Session {
        final ProjectionSamples samples;
        long sequence;

        Capture(ProjectionSamples samples, int duration) {
            super(duration);
            this.samples = samples;
        }

        @Override void end() { revokeProjection(); }

        @Override void close() {
            super.close();
            samples.close();
        }
    }

    private final class Playback extends Session {
        final SystemAudioPlayback sink;
        final int maxBytes;
        final Runnable drain = this::drain;
        byte[] pending;
        int offset;

        Playback(SystemAudioPlayback sink, int maxBytes, int duration) {
            super(duration);
            this.sink = sink;
            this.maxBytes = maxBytes;
        }

        void accept(String base64) throws RemoteError {
            if (base64.length() > 4 * ((maxBytes + 2) / 3)) throw new RemoteError("too_large", "PCM packet exceeds its grant");
            byte[] pcm;
            try {
                pcm = Base64.decode(base64, Base64.NO_WRAP);
            } catch (IllegalArgumentException badEncoding) {
                throw new RemoteError("invalid", "invalid PCM encoding");
            }
            if (pcm.length == 0 || pcm.length % 4 != 0
                    || !Base64.encodeToString(pcm, Base64.NO_WRAP).equals(base64)) {
                throw new RemoteError("invalid", "expected canonical base64 containing whole PCM frames");
            }
            if (pcm.length > maxBytes) throw new RemoteError("too_large", "PCM packet exceeds its grant");
            if (pending != null) throw new RemoteError("busy", "the playback packet buffer is full");
            pending = pcm;
            offset = 0;
            AudioException failure = flush();
            if (failure != null) throw new RemoteError(failure.code(), "Android audio playback failed");
        }

        private void drain() {
            if (expired()) end();
            else flush();
        }

        private AudioException flush() {
            try {
                offset += sink.write(pending, offset, pending.length - offset);
                if (offset == pending.length) {
                    pending = null;
                    return null;
                }
            } catch (AudioException failure) {
                if (!"busy".equals(failure.code())) {
                    end();
                    return failure;
                }
            }
            main.postDelayed(drain, 10);
            return null;
        }

        @Override void end() { revokePlayback(); }

        @Override void close() {
            super.close();
            main.removeCallbacks(drain);
            pending = null;
            sink.close();
        }
    }
}

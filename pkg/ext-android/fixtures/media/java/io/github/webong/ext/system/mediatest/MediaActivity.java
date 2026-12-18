package io.github.webong.ext.system.mediatest;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.media.projection.MediaProjection;
import android.media.projection.MediaProjectionManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Base64;
import android.util.Log;
import android.widget.TextView;
import io.github.webong.ext.plugin.Identity;
import io.github.webong.ext.system.android.SystemMediaGuest;
import java.nio.charset.StandardCharsets;
import java.util.Set;
import org.json.JSONObject;

public final class MediaActivity extends Activity {
    private static final String TAG = "EXTMEDIA";
    private static final String MEDIA = "ext.system.media";
    private static final String AUDIO = "ext.system.audio";
    private static final int PROJECTION = 21;
    private final Handler main = new Handler(Looper.getMainLooper());
    private MediaProjectionManager manager;
    private SystemMediaGuest guest;
    private int phase;
    private int calls;
    private TextView screen;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        screen = new TextView(this);
        screen.setTextColor(Color.WHITE);
        screen.setBackgroundColor(0xFF3819A8);
        screen.setTextSize(28);
        setContentView(screen);
        manager = getSystemService(MediaProjectionManager.class);
        run(() -> {
            guest = new SystemMediaGuest(new Identity("ext.test.media", "fixture"), true, true, call -> true);
            require(endpoints().length() == 0, "projection disclosed before consent");
            error(MEDIA, "open", open("missing", "video", 3000), "denied");
            testPlayback();
            requestConsent();
        });
    }

    private void testPlayback() throws Exception {
        String sink = result(AUDIO, "list", "{}").getJSONArray("endpoints").getJSONObject(0).getString("id");
        error(AUDIO, "open_playback", playback("unapproved", 3840), "denied");
        String session = result(AUDIO, "open_playback", playback(sink, 3840)).getString("session_id");
        byte[] tone = new byte[3840];
        for (int frame = 0; frame < tone.length / 4; ++frame) {
            short value = (short) (1200 * Math.sin(2 * Math.PI * 440 * frame / 48_000));
            tone[4 * frame] = tone[4 * frame + 2] = (byte) value;
            tone[4 * frame + 1] = tone[4 * frame + 3] = (byte) (value >> 8);
        }
        String write = "{\"session_id\":\"" + session + "\",\"pcm_base64\":\"";
        error(AUDIO, "write", write + Base64.encodeToString(new byte[3844], Base64.NO_WRAP) + "\"}", "too_large");
        result(AUDIO, "write", write + Base64.encodeToString(tone, Base64.NO_WRAP) + "\"}");
        result(AUDIO, "stop", "{\"session_id\":\"" + session + "\"}");
        error(AUDIO, "write", write + "AAAAAA==\"}", "canceled");
        Log.i(TAG, "PASS bounded playback path and stop");
    }

    private void requestConsent() {
        ++phase;
        String prompt = phase == 1 ? "Deny screen sharing" : "Approve sharing the entire screen";
        screen.setText(prompt + " (" + phase + "/5)");
        Log.i(TAG, "CONSENT " + phase + " " + (phase == 1 ? "deny" : "allow"));
        startActivityForResult(manager.createScreenCaptureIntent(), PROJECTION);
    }

    @Override protected void onActivityResult(int request, int code, Intent data) {
        super.onActivityResult(request, code, data);
        if (request != PROJECTION) return;
        run(() -> {
            if (phase == 1) {
                require(code != RESULT_OK, "first consent must be denied");
                require(endpoints().length() == 0, "denied consent offered a source");
                Log.i(TAG, "PASS denied Android consent");
                requestConsent();
                return;
            }
            require(code == RESULT_OK && data != null, "approve entire-screen sharing");
            ProjectionService.ready = () -> run(() -> exerciseProjection(manager.getMediaProjection(code, data)));
            startForegroundService(new Intent(this, ProjectionService.class));
        });
    }

    private void exerciseProjection(MediaProjection token) throws Exception {
        Set<SystemMediaGuest.SampleKind> kinds = phase == 5
                ? Set.of(SystemMediaGuest.SampleKind.MICROPHONE) : Set.of(SystemMediaGuest.SampleKind.VIDEO);
        String endpoint = guest.approveProjection(token, kinds, 720, 1280, 320);
        require(endpoint.equals(endpoints().getJSONObject(0).getString("id")), "approved source missing");
        if (phase == 5) {
            error(MEDIA, "open", open(endpoint, "microphone", 4000), "denied");
            require(endpoints().length() == 0, "denied recorder retained a projection");
            Log.i(TAG, "PASS Android recording permission denial and cleanup");
            finishFixture();
            return;
        }
        error(MEDIA, "open", open("wrong-endpoint", "video", 4000), "denied");
        error(MEDIA, "open", open(endpoint, "microphone", 4000), "denied");
        error(MEDIA, "open", open(endpoint, "video", 300001), "invalid");
        String session = result(MEDIA, "open", open(endpoint, "video", 6000)).getString("session");
        String handle = "{\"session\":\"" + session + "\"}";
        pollFrame(handle, "{" + "\"session\":\"wrong\"}", SystemClock.uptimeMillis() + 2500, token);
    }

    private void pollFrame(String session, String unapproved, long deadline, MediaProjection token) {
        run(() -> {
            require(SystemClock.uptimeMillis() < deadline, "no native JPEG sample");
            JSONObject sample = result(MEDIA, "read", session).optJSONObject("sample");
            if (sample == null) {
                main.postDelayed(() -> pollFrame(session, unapproved, deadline, token), 50);
                return;
            }
            byte[] jpeg = Base64.decode(sample.getString("bytes"), Base64.NO_WRAP);
            require(sample.getString("kind").equals("video") && sample.getString("format").equals("jpeg")
                    && sample.getInt("width") > 0 && sample.getInt("height") > 0
                    && sample.getLong("timestampUs") >= 0 && sample.getLong("sequence") == 1
                    && jpeg.length > 2 && jpeg.length <= 262144 && (jpeg[0] & 0xff) == 0xff
                    && (jpeg[1] & 0xff) == 0xd8, "invalid native video sample");
            android.graphics.Bitmap frame = android.graphics.BitmapFactory.decodeByteArray(jpeg, 0, jpeg.length);
            require(frame != null && frame.getWidth() == sample.getInt("width")
                    && frame.getHeight() == sample.getInt("height"), "JPEG dimensions do not match");
            frame.recycle();
            error(MEDIA, "read", unapproved, "canceled");
            if (phase == 2) {
                result(MEDIA, "stop", session);
                verifyEnded(session, "authorized native JPEG capture and explicit stop");
            } else if (phase == 3) {
                token.stop(); // Simulate a local app/OS stop independent of an Ext invocation.
                waitForNativeStop(session, SystemClock.uptimeMillis() + 1500);
            } else {
                main.postDelayed(() -> run(() -> verifyEnded(session, "idle timeout stopped native projection")), 2200);
            }
        });
    }

    private void waitForNativeStop(String session, long deadline) {
        run(() -> {
            if (endpoints().length() != 0) {
                require(SystemClock.uptimeMillis() < deadline, "OS stop callback did not withdraw source");
                main.postDelayed(() -> waitForNativeStop(session, deadline), 50);
                return;
            }
            verifyEnded(session, "native projection stop canceled the Ext session");
        });
    }

    private void verifyEnded(String session, String message) throws Exception {
        error(MEDIA, "read", session, "canceled");
        require(endpoints().length() == 0, "stopped projection is still advertised");
        Log.i(TAG, "PASS " + message);
        stopService(new Intent(this, ProjectionService.class));
        requestConsent();
    }

    private void finishFixture() throws Exception {
        guest.close();
        try {
            invoke(MEDIA, "endpoints", "{}");
            throw new AssertionError("closed guest accepted a host invocation");
        } catch (io.github.webong.ext.plugin.GuestException closed) {
            require(closed.status() == 5, "wrong closed guest status");
        }
        Log.i(TAG, "PASS disconnected guest refused new calls");
        Log.i(TAG, "DONE passed");
        finish();
    }

    private org.json.JSONArray endpoints() throws Exception {
        return result(MEDIA, "endpoints", "{}").getJSONArray("endpoints");
    }

    private static String open(String endpoint, String kind, int duration) {
        return "{\"endpoint\":\"" + endpoint + "\",\"kinds\":[\"" + kind + "\"],\"durationMs\":" + duration + "}";
    }

    private static String playback(String sink, int max) {
        return "{\"endpoint_id\":\"" + sink + "\",\"max_packet_bytes\":" + max + ",\"max_duration_ms\":3000}";
    }

    private JSONObject result(String contract, String op, String payload) throws Exception {
        JSONObject response = invoke(contract, op, payload);
        require(response.has("payload"), "expected " + op + " result: " + response);
        return response.getJSONObject("payload");
    }

    private void error(String contract, String op, String payload, String code) throws Exception {
        JSONObject response = invoke(contract, op, payload);
        require(response.has("error") && response.getJSONObject("error").getString("code").equals(code),
                "expected " + op + " " + code + ": " + response);
    }

    private JSONObject invoke(String contract, String op, String payload) throws Exception {
        String surface = op.equals("endpoints") || op.equals("list") ? "observation" : "action";
        String request = "{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"fixture-" + (++calls)
                + "\",\"plugin\":{\"id\":\"ext.test.media\",\"revision\":\"fixture\"},\"contract\":{\"name\":\""
                + contract + "\",\"version\":\"v1\"},\"operation\":\"" + op + "\",\"surface\":\"" + surface
                + "\",\"deadline\":\"2099-01-01T00:00:00Z\",\"payload\":" + payload + "}";
        return new JSONObject(new String(guest.invoke(request.getBytes(StandardCharsets.UTF_8), 1000),
                StandardCharsets.UTF_8));
    }

    private interface Checked { void run() throws Exception; }

    private void run(Checked callback) {
        try {
            callback.run();
        } catch (Exception | AssertionError failure) {
            Log.e(TAG, "DONE failed", failure);
            finish();
        }
    }

    private static void require(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }

    @Override protected void onDestroy() {
        super.onDestroy();
        main.removeCallbacksAndMessages(null);
        ProjectionService.ready = null;
        if (guest != null) guest.close();
        stopService(new Intent(this, ProjectionService.class));
    }
}

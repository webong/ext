package dev.ext.consumer;

import android.content.pm.PackageInfo;
import android.os.Build;
import android.util.Log;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.LinearLayout;
import io.github.webong.ext.plugin.Descriptor;
import io.github.webong.ext.plugin.Guest;
import io.github.webong.ext.plugin.Identity;
import io.github.webong.ext.plugin.webview.AppWebViewHost;
import java.nio.charset.StandardCharsets;
import java.time.Instant;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.UUID;
import java.util.concurrent.Callable;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicReference;
import org.json.JSONArray;
import org.json.JSONObject;
import org.json.JSONTokener;

/** The app supplies two views, an owner approval policy and its own framed connection. */
public final class WebViewPeerRoundtrip {
    private static final String TAG = "ExtWebViewPeerFixture";
    private static final String TARGET = "selected";
    private static final String SCRIPT = "set-marker";
    private static final String URL = "https://fixture.example/test";
    private static final Identity IDENTITY = new Identity("fixture/android-webview", "fixture-1");
    private static final Map<String, String> SCRIPTS = Map.of(SCRIPT, """
            const marker = document.querySelector('#marker');
            marker.textContent = 'approved';
            return marker.textContent;
            """);
    private static final int CALL_MILLISECONDS = 5_000;
    private static final int WAIT_SECONDS = 15;

    private WebViewPeerRoundtrip() {}

    public static void check(WebViewPeerActivity activity, boolean requireIsolated) throws Exception {
        Fixture fixture = onMain(activity, () -> new Fixture(activity));
        try (Guest service = fixture.guest; PeerClient peer = new PeerClient(service)) {
            fixture.load(fixture.selected, "selected");
            fixture.load(fixture.control, "control");
            boolean supported = onMain(activity, () -> AppWebViewHost.supportsIsolatedScripts(fixture.selected));
            JSONObject describe = object("target", TARGET);
            expectError(peer.call("view.describe", object("target", "control")), "not_found");
            if (!supported) {
                expectError(peer.call("view.describe", describe), "unsupported");
                fixture.verifyMarkers("selected", "control");
                String provider = onMain(activity, WebViewPeerRoundtrip::providerVersion);
                if (requireIsolated) throw new AssertionError("isolated scripts unsupported by " + provider);
                Log.i(TAG, "Typed unsupported verified on " + provider);
                return;
            }

            JSONObject selection = awaitSelection(peer, describe);
            String firstHandle = selection.getString("handle");
            JSONObject profile = selection.getJSONArray("profiles").getJSONObject(0);
            require("now".equals(profile.getString("timing"))
                    && "main".equals(profile.getString("frames"))
                    && "isolated".equals(profile.getString("world")), "unexpected execution profile " + profile);
            require(selection.getJSONArray("scriptIds").length() == 1
                    && SCRIPT.equals(selection.getJSONArray("scriptIds").getString(0)), "unexpected script IDs");
            JSONArray futureProfiles = selection.getJSONArray("futureProfiles");
            java.util.Set<String> advertisedProfiles = new java.util.HashSet<>();
            for (int i = 0; i < futureProfiles.length(); i++) {
                JSONObject future = futureProfiles.getJSONObject(i);
                String timing = future.getString("timing");
                String frames = future.getString("frames");
                require(("document-start".equals(timing) || "document-end".equals(timing)
                        || "document-idle".equals(timing))
                        && ("main".equals(frames) || "all".equals(frames))
                        && "page".equals(future.getString("world")), "unexpected future script profile " + future);
                require(advertisedProfiles.add(timing + "/" + frames), "duplicate future script profile " + future);
            }

            JSONObject request = object("handle", firstHandle).put("scriptId", SCRIPT);
            fixture.admit.set(false);
            expectError(peer.call("view.describe", describe), "denied");
            fixture.admit.set(true);
            expectError(peer.call("script.request", request), "denied");
            expectError(peer.call("script.run", new JSONObject(request.toString()).put("grant", "unknown")), "denied");
            fixture.verifyMarkers("selected", "control");

            String firstGrant = approval(fixture, peer, request);
            JSONObject run = new JSONObject(request.toString()).put("grant", firstGrant);
            require("approved".equals(payload(peer.call("script.run", run)).getString("result")), "unexpected script result");
            fixture.verifyMarkers("approved", "control");
            expectError(peer.call("script.run", run), "denied");

            String revoked = approval(fixture, peer, request);
            onMain(activity, () -> { fixture.host.revokeGrants(TARGET); return null; });
            expectError(peer.call("script.run", new JSONObject(request.toString()).put("grant", revoked)), "denied");

            String navigationGrant = approval(fixture, peer, request);
            fixture.load(fixture.selected, "navigated");
            expectError(peer.call("script.run", new JSONObject(request.toString()).put("grant", navigationGrant)), "stale_handle");
            fixture.verifyMarkers("navigated", "control");
            String secondHandle = awaitSelection(peer, describe).getString("handle");
            require(!firstHandle.equals(secondHandle), "same-URL navigation retained the old handle");
            JSONObject secondRequest = object("handle", secondHandle).put("scriptId", SCRIPT);
            String replacementGrant = approval(fixture, peer, secondRequest);

            WebView previous = fixture.selected;
            WebView replacement = onMain(activity, fixture::replace);
            fixture.load(replacement, "replacement");
            expectError(peer.call("script.run", new JSONObject(secondRequest.toString())
                    .put("grant", replacementGrant)), "stale_handle");
            require("navigated".equals(fixture.marker(previous)), "replacement changed the original view");
            fixture.verifyMarkers("replacement", "control");

            String finalHandle = awaitSelection(peer, describe).getString("handle");
            JSONObject finalRequest = object("handle", finalHandle).put("scriptId", SCRIPT);
            String finalGrant = approval(fixture, peer, finalRequest);
            onMain(activity, () -> { fixture.host.unregister(TARGET); return null; });
            expectError(peer.call("view.describe", describe), "not_found");
            expectError(peer.call("script.run", new JSONObject(finalRequest.toString()).put("grant", finalGrant)),
                    "stale_handle");

            peer.close();
            expectError(peer.call("view.describe", describe), "closed");
            fixture.verifyMarkers("replacement", "control");
            Log.i(TAG, "Approved script, control isolation, stale handles, revocation and detach verified on "
                    + onMain(activity, WebViewPeerRoundtrip::providerVersion));
        } finally {
            onMain(activity, () -> { fixture.close(); return null; });
        }
    }

    private static JSONObject awaitSelection(PeerClient peer, JSONObject describe) throws Exception {
        long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(5);
        while (true) {
            JSONObject response = peer.call("view.describe", describe);
            if (!response.has("error") || !"stale_handle".equals(response.getJSONObject("error").getString("code"))
                    || System.nanoTime() >= deadline) {
                return payload(response);
            }
            Thread.sleep(25);
        }
    }

    private static String approval(Fixture fixture, PeerClient peer, JSONObject request) throws Exception {
        fixture.approve.set(true);
        String grant = payload(peer.call("script.request", request)).getString("grant");
        require((TARGET + "|" + SCRIPT + "|" + URL).equals(fixture.prompt.get()), "approval described the wrong document");
        return grant;
    }

    private static JSONObject object(String key, String value) throws Exception {
        return new JSONObject().put(key, value);
    }

    private static JSONObject payload(JSONObject response) throws Exception {
        require(!response.has("error"), "unexpected peer response " + response);
        return response.getJSONObject("payload");
    }

    private static void expectError(JSONObject response, String code) throws Exception {
        require(response.has("error") && code.equals(response.getJSONObject("error").getString("code")),
                "expected " + code + ", got " + response);
    }

    private static void require(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }

    private static <T> T onMain(WebViewPeerActivity activity, Callable<T> action) throws Exception {
        FutureTask<T> task = new FutureTask<>(action);
        activity.runOnUiThread(task);
        return task.get(WAIT_SECONDS, TimeUnit.SECONDS);
    }

    private static String providerVersion() {
        if (Build.VERSION.SDK_INT >= 26) {
            PackageInfo provider = WebView.getCurrentWebViewPackage();
            if (provider != null) return provider.versionName;
        }
        return "unknown WebView provider";
    }

    private static final class Fixture {
        final WebViewPeerActivity activity;
        final LinearLayout layout;
        final AppWebViewHost host;
        final Guest guest;
        final WebView control;
        final List<WebView> views = new ArrayList<>();
        final AtomicBoolean approve = new AtomicBoolean();
        final AtomicBoolean admit = new AtomicBoolean(true);
        final AtomicReference<String> prompt = new AtomicReference<>();
        WebView selected;

        Fixture(WebViewPeerActivity activity) throws Exception {
            this.activity = activity;
            layout = new LinearLayout(activity);
            layout.setOrientation(LinearLayout.VERTICAL);
            activity.setContentView(layout);
            host = new AppWebViewHost(request -> {
                prompt.set(request.target() + "|" + request.scriptId() + "|" + request.documentUrl());
                return CompletableFuture.completedFuture(approve.getAndSet(false));
            });
            selected = addView();
            control = addView();
            host.register(selected, TARGET, SCRIPTS);
            guest = host.makeService(IDENTITY, call -> admit.get());
        }

        private WebView addView() {
            WebView view = new WebView(activity);
            view.getSettings().setJavaScriptEnabled(true);
            layout.addView(view, new LinearLayout.LayoutParams(-1, 0, 1));
            views.add(view);
            return view;
        }

        WebView replace() throws Exception {
            WebView replacement = addView();
            host.register(replacement, TARGET, SCRIPTS);
            selected = replacement;
            return replacement;
        }

        void load(WebView view, String marker) throws Exception {
            CompletableFuture<Void> done = new CompletableFuture<>();
            WebViewClient client = new WebViewClient() {
                @Override public void onPageStarted(WebView source, String url, android.graphics.Bitmap icon) {
                    if (source == selected) host.invalidateNavigation(TARGET);
                }
                @Override public void onPageFinished(WebView source, String url) { done.complete(null); }
            };
            onMain(activity, () -> {
                view.setWebViewClient(client);
                view.loadDataWithBaseURL(URL, "<p id='marker'>" + marker + "</p>", "text/html", "UTF-8", null);
                return null;
            });
            done.get(WAIT_SECONDS, TimeUnit.SECONDS);
            if (Build.VERSION.SDK_INT >= 26) {
                require(onMain(activity, view::getWebViewClient) == client, "the binding replaced the owner's WebViewClient");
            }
        }

        String marker(WebView view) throws Exception {
            CompletableFuture<String> result = new CompletableFuture<>();
            onMain(activity, () -> {
                view.evaluateJavascript("document.querySelector('#marker').textContent", result::complete);
                return null;
            });
            Object value = new JSONTokener(result.get(WAIT_SECONDS, TimeUnit.SECONDS)).nextValue();
            return String.valueOf(value);
        }

        void verifyMarkers(String expectedSelected, String expectedControl) throws Exception {
            require(expectedSelected.equals(marker(selected)), "selected view changed unexpectedly");
            require(expectedControl.equals(marker(control)), "control view changed unexpectedly");
        }

        void close() {
            host.close();
            for (WebView view : views) {
                layout.removeView(view);
                view.destroy();
            }
        }
    }

    /** The fixture's app-owned connection carries only descriptor and call frames. */
    private static final class PeerClient implements AutoCloseable {
        private final Guest service;
        private final JSONObject identity;
        private final JSONObject contract;
        private boolean closed;

        PeerClient(Guest service) throws Exception {
            this.service = service;
            JSONObject descriptor = new JSONObject(new String(service.descriptorJson(), StandardCharsets.UTF_8));
            require(Descriptor.API_VERSION.equals(descriptor.getString("apiVersion")), "unexpected peer protocol");
            identity = descriptor.getJSONObject("identity");
            require(IDENTITY.id().equals(identity.getString("id"))
                    && IDENTITY.revision().equals(identity.getString("revision")), "unexpected peer identity");
            JSONObject declared = descriptor.getJSONArray("contracts").getJSONObject(0);
            require("web.view".equals(declared.getString("name"))
                    && "v1".equals(declared.getString("version")), "unexpected peer contract");
            contract = object("name", "web.view").put("version", "v1");
        }

        JSONObject call(String operation, JSONObject input) throws Exception {
            if (closed) return new JSONObject().put("error", object("code", "closed"));
            String id = UUID.randomUUID().toString();
            JSONObject request = object("apiVersion", Descriptor.API_VERSION).put("id", id)
                    .put("plugin", identity).put("contract", contract).put("operation", operation)
                    .put("deadline", Instant.now().plusMillis(CALL_MILLISECONDS).toString()).put("payload", input);
            byte[] bytes = service.invoke(request.toString().getBytes(StandardCharsets.UTF_8), CALL_MILLISECONDS);
            JSONObject response = new JSONObject(new String(bytes, StandardCharsets.UTF_8));
            require(id.equals(response.getString("id")) && Descriptor.API_VERSION.equals(response.getString("apiVersion")),
                    "peer response does not match the call");
            return response;
        }

        @Override public void close() { closed = true; }
    }
}

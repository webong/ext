package io.github.webong.ext.plugin.webview;

import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.JsonReader;
import android.util.JsonToken;
import android.webkit.WebView;
import io.github.webong.ext.plugin.Call;
import io.github.webong.ext.plugin.Contract;
import io.github.webong.ext.plugin.Descriptor;
import io.github.webong.ext.plugin.Guest;
import io.github.webong.ext.plugin.GuestException;
import io.github.webong.ext.plugin.Identity;
import io.github.webong.ext.plugin.Operation;
import io.github.webong.ext.plugin.RemoteError;
import io.github.webong.ext.web.UserscriptException;
import io.github.webong.ext.web.UserscriptRecord;
import io.github.webong.ext.web.WebViewUserscripts;
import io.github.webong.ext.web.WorkspaceInput;
import io.github.webong.ext.web.android.AttachedWebView;
import io.github.webong.ext.web.android.AttachedWebView.ScriptDocument;
import io.github.webong.ext.web.android.AttachedWebView.ScriptFailure;
import java.io.IOException;
import java.io.StringReader;
import java.lang.ref.WeakReference;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Objects;
import java.util.TreeMap;
import java.util.UUID;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.CompletionException;
import java.util.concurrent.CompletionStage;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.TimeoutException;
import java.util.regex.Pattern;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

/**
 * Serves web.view/v1 for explicitly registered app-owned WebViews. The app owns
 * the views, navigation callbacks, and authenticated Ext frame transport.
 */
public final class AppWebViewHost implements AutoCloseable {
    private static final String DESCRIBE = "view.describe";
    private static final String REQUEST = "script.request";
    private static final String RUN = "script.run";
    private static final Pattern ID = Pattern.compile("[A-Za-z0-9._-]{1,128}");
    private static final int MAX_ITEMS = 64;

    private final Handler main = new Handler(Looper.getMainLooper());
    private final Map<String, Entry> entries = new HashMap<>();
    private final int grantLifetimeMilliseconds;
    private final Approval approval;
    private int pendingApprovals;
    private volatile boolean closed;

    /** The owner is shown one reviewed script ID and the bound document URL. */
    public record ApprovalRequest(String target, String scriptId, String documentUrl) {}

    @FunctionalInterface
    public interface Approval {
        /** Called on the UI thread. The decision may complete on any thread. */
        CompletionStage<Boolean> approve(ApprovalRequest request);
    }

    @FunctionalInterface
    public interface Authorization {
        /** Called on the transport worker before any view lookup, approval, or execution. */
        boolean authorize(Call call) throws Exception;
    }

    private record Selection(String handle, ScriptDocument document) {}
    private record Grant(String handle, String scriptId, long expires) {}

    private static final class Entry {
        final String target;
        final WeakReference<WebView> view;
        final AttachedWebView attachment;
        final Map<String, String> scripts;
        final Map<String, Grant> grants = new HashMap<>();
        Selection selection;
        long approvalEpoch;

        Entry(WebView view, String target, AttachedWebView attachment, Map<String, String> scripts) {
            this.target = target;
            this.view = new WeakReference<>(view);
            this.attachment = attachment;
            this.scripts = scripts;
        }

        void revoke() {
            approvalEpoch++;
            grants.clear();
        }

        void detach() {
            selection = null;
            revoke();
            attachment.close();
        }
    }

    public AppWebViewHost(Approval approval) {
        this(30_000, approval);
    }

    public AppWebViewHost(int grantLifetimeMilliseconds, Approval approval) {
        if (grantLifetimeMilliseconds < 1 || grantLifetimeMilliseconds > 60_000) {
            throw new IllegalArgumentException("script grant lifetime must be between 1 and 60000 milliseconds");
        }
        this.grantLifetimeMilliseconds = grantLifetimeMilliseconds;
        this.approval = Objects.requireNonNull(approval, "approval");
    }

    /** Call on the UI thread to check the installed provider and selected view's settings. */
    public static boolean supportsIsolatedScripts(WebView view) {
        return AttachedWebView.supportsIsolatedScripts(view);
    }

    /**
     * Register on the UI thread before loading the document. A repeat target
     * replaces its previous registration. Scripts are synchronous function bodies.
     */
    public void register(WebView view, String target, Map<String, String> scripts) {
        requireUI();
        if (closed) throw new IllegalStateException("view host is closed");
        Objects.requireNonNull(view, "view");
        if (!validId(target) || scripts == null || scripts.isEmpty() || scripts.size() > MAX_ITEMS) {
            throw new IllegalArgumentException("invalid view target or reviewed scripts");
        }
        Map<String, String> reviewed = new TreeMap<>();
        long size = 0;
        for (Map.Entry<String, String> script : scripts.entrySet()) {
            if (!validId(script.getKey())) throw new IllegalArgumentException("invalid reviewed script ID");
            WorkspaceInput.validateSource(script.getValue());
            size += script.getValue().getBytes(StandardCharsets.UTF_8).length;
            if (size > (1 << 20)) throw new IllegalArgumentException("reviewed scripts exceed 1 MiB");
            reviewed.put(script.getKey(), script.getValue());
        }
        if (!entries.containsKey(target) && entries.size() >= MAX_ITEMS) {
            throw new IllegalStateException("too many registered views");
        }
        for (Entry entry : entries.values()) {
            if (!entry.target.equals(target) && entry.view.get() == view) {
                throw new IllegalArgumentException("view already registered with a different target");
            }
        }
        AttachedWebView attachment = new AttachedWebView(view, target);
        if (supportsIsolatedScripts(view)) attachment.enableIsolatedScripts();
        Entry previous = entries.put(target, new Entry(view, target, attachment, reviewed));
        if (previous != null) previous.detach();
    }

    /** Forward main-frame navigation starts, reloads, and renderer termination on the UI thread. */
    public void invalidateNavigation(String target) {
        requireUI();
        Entry entry = entries.get(target);
        if (entry != null) {
            entry.selection = null;
            entry.revoke();
            entry.attachment.invalidateNavigation();
        }
    }

    /** Revoke all issued grants and invalidate outstanding approvals for this target on the UI thread. */
    public void revokeGrants(String target) {
        requireUI();
        Entry entry = entries.get(target);
        if (entry != null) entry.revoke();
    }

    /** Remove peer access and Ext's hooks, leaving the view, clients and settings with the app. */
    public void unregister(String target) {
        requireUI();
        Entry entry = entries.remove(target);
        if (entry != null) entry.detach();
    }

    /** Local UI-thread API for reviewed future-document profiles supported by this provider. */
    public void replaceFutureScripts(String target, List<UserscriptRecord> scripts) throws UserscriptException {
        requireUI();
        Entry entry = entries.get(target);
        if (entry == null) throw new IllegalArgumentException("view is not registered");
        entry.attachment.replaceProfiledUserscripts(scripts);
    }

    /** Call on the UI thread before destroying the views. Close the guest separately on a worker. */
    @Override public void close() {
        requireUI();
        closed = true;
        RuntimeException failure = null;
        for (String target : new ArrayList<>(entries.keySet())) {
            try {
                unregister(target);
            } catch (RuntimeException cleanup) {
                if (failure == null) failure = cleanup;
                else failure.addSuppressed(cleanup);
            }
        }
        if (failure != null) throw failure;
    }

    /**
     * The app's authenticated framing serves the verified descriptor and invokes
     * the returned guest on workers. Supply the app's admission policy for every call.
     */
    public Guest makeService(Identity identity, Authorization authorize) throws GuestException {
        if (closed) throw new IllegalStateException("view host is closed");
        Objects.requireNonNull(authorize, "authorization");
        Descriptor descriptor = new Descriptor(Objects.requireNonNull(identity, "identity"),
            Collections.singletonList(new Contract("web.view", "v1",
                List.of(new Operation(DESCRIBE), new Operation(REQUEST), new Operation(RUN)))));
        return new Guest(descriptor, call -> invoke(call, authorize));
    }

    private byte[] invoke(Call call, Authorization authorize) throws Exception {
        if (Looper.myLooper() == Looper.getMainLooper()) {
            throw error("invalid", "view service calls require a transport worker");
        }
        if (closed) throw error("closed", "view host is closed");
        checkDeadline(call);
        if (!authorize.authorize(call)) throw error("denied", "view service call was denied");
        checkDeadline(call);
        Map<String, String> fields = fields(call.payload());
        CompletableFuture<byte[]> result = new CompletableFuture<>();
        if (!main.post(() -> dispatch(call, fields, result))) throw error("closed", "view UI thread is closed");
        try {
            return result.get(Math.max(1, call.remainingMilliseconds()), TimeUnit.MILLISECONDS);
        } catch (TimeoutException timeout) {
            result.cancel(false);
            throw error("timeout", "view service deadline exceeded");
        } catch (ExecutionException failure) {
            throw remoteFailure(failure);
        } catch (InterruptedException stopped) {
            Thread.currentThread().interrupt();
            result.cancel(false);
            throw error("closed", "view service call was interrupted");
        }
    }

    private void dispatch(Call call, Map<String, String> fields, CompletableFuture<byte[]> result) {
        if (result.isDone()) return;
        try {
            if (closed) throw error("closed", "view host is closed");
            checkDeadline(call);
            CompletionStage<byte[]> response;
            switch (call.operation()) {
                case DESCRIBE:
                    response = describe(field(fields, "target", 1), call);
                    break;
                case REQUEST:
                    response = requestScript(field(fields, "handle", 2), field(fields, "scriptId", 2), call);
                    break;
                case RUN:
                    response = runScript(field(fields, "handle", 3), field(fields, "scriptId", 3),
                        field(fields, "grant", 3), call);
                    break;
                default:
                    throw error("unsupported", "unsupported view operation");
            }
            response.whenComplete((value, failure) -> {
                if (failure == null) result.complete(value);
                else result.completeExceptionally(failure);
            });
        } catch (Exception failure) {
            result.completeExceptionally(failure);
        }
    }

    private CompletionStage<byte[]> describe(String target, Call call) throws RemoteError {
        if (!validId(target)) throw invalid();
        Entry entry = entries.get(target);
        if (entry == null || entry.view.get() == null) throw error("not_found", "view is not registered");
        return entry.attachment.bindScriptDocument(call.remainingMilliseconds()).thenApply(document -> {
            try {
                checkDeadline(call);
                if (entries.get(target) != entry) throw stale();
                if (entry.selection == null || entry.selection.document != document) {
                    entry.revoke();
                    entry.selection = new Selection(UUID.randomUUID().toString(), document);
                }
                JSONArray futureProfiles = new JSONArray();
                for (WebViewUserscripts.Profile item : entry.attachment.userscriptProfiles()) {
                    futureProfiles.put(profile(item.timing.directive, item.frames.name().toLowerCase(Locale.ROOT), "page"));
                }
                return json(new JSONObject()
                    .put("handle", entry.selection.handle)
                    .put("scriptIds", new JSONArray(entry.scripts.keySet()))
                    .put("profiles", new JSONArray().put(profile("now", "main", "isolated")))
                    .put("futureProfiles", futureProfiles));
            } catch (JSONException | RemoteError failure) {
                throw new CompletionException(failure);
            }
        });
    }

    private CompletionStage<byte[]> requestScript(String handle, String scriptId, Call call) throws RemoteError {
        if (!validId(scriptId)) throw invalid();
        Entry entry = select(handle);
        if (!entry.scripts.containsKey(scriptId)) throw denied();
        if (pendingApprovals >= MAX_ITEMS) throw capacity();
        Selection selection = entry.selection;
        long epoch = entry.approvalEpoch;
        CompletableFuture<Void> checked = entry.attachment.checkScriptDocument(selection.document, call.remainingMilliseconds());
        pendingApprovals++;
        return checked.thenCompose(ignored -> {
                checkSelection(entry, selection, epoch, call);
                return decide(entry, selection, scriptId, call);
            })
            .thenCompose(approved -> {
                if (!Boolean.TRUE.equals(approved)) throw new CompletionException(denied());
                checkSelection(entry, selection, epoch, call);
                return entry.attachment.checkScriptDocument(selection.document, call.remainingMilliseconds());
            })
            .thenApply(ignored -> issueGrant(entry, selection, epoch, scriptId, call))
            .whenComplete((value, failure) -> pendingApprovals--);
    }

    private CompletableFuture<Boolean> decide(Entry entry, Selection selection, String scriptId, Call call) {
        CompletableFuture<Boolean> result = new CompletableFuture<>();
        Runnable timeout = () -> result.completeExceptionally(error("timeout", "view service deadline exceeded"));
        main.postDelayed(timeout, call.remainingMilliseconds());
        result.whenComplete((value, failure) -> main.removeCallbacks(timeout));
        try {
            approval.approve(new ApprovalRequest(entry.target, scriptId, selection.document.url()))
                .whenComplete((value, failure) -> main.post(() -> {
                    if (failure == null) result.complete(value);
                    else result.completeExceptionally(failure);
                }));
        } catch (RuntimeException failure) {
            result.completeExceptionally(failure);
        }
        return result;
    }

    private byte[] issueGrant(Entry entry, Selection selection, long epoch, String scriptId, Call call) {
        checkSelection(entry, selection, epoch, call);
        long now = SystemClock.elapsedRealtime();
        entry.grants.values().removeIf(grant -> grant.expires <= now);
        if (entry.grants.size() >= MAX_ITEMS) throw new CompletionException(capacity());
        String token = UUID.randomUUID().toString();
        entry.grants.put(token, new Grant(selection.handle, scriptId, now + grantLifetimeMilliseconds));
        try {
            return json(new JSONObject().put("grant", token));
        } catch (JSONException failure) {
            throw new CompletionException(failure);
        }
    }

    private CompletionStage<byte[]> runScript(String handle, String scriptId, String token, Call call) throws RemoteError {
        if (!validId(scriptId)) throw invalid();
        Entry entry = select(handle);
        Grant grant = entry.grants.get(token);
        String source = entry.scripts.get(scriptId);
        if (grant == null || !grant.handle.equals(handle) || !grant.scriptId.equals(scriptId) || source == null) {
            throw denied();
        }
        entry.grants.remove(token);
        if (grant.expires <= SystemClock.elapsedRealtime()) throw denied();
        checkDeadline(call);
        return entry.attachment.evaluateScriptDocument(entry.selection.document, source, call.remainingMilliseconds())
            .thenApply(value -> {
                try {
                    checkDeadline(call);
                    byte[] encoded = value.getBytes(StandardCharsets.UTF_8);
                    if (encoded.length > 65_536 || !new JSONObject(value).has("result")) {
                        throw error("operation_failed", "invalid WebView script result");
                    }
                    return encoded;
                } catch (RemoteError | JSONException failure) {
                    throw new CompletionException(failure);
                }
            });
    }

    private Entry select(String handle) throws RemoteError {
        for (Entry entry : entries.values()) {
            if (entry.selection != null && entry.selection.handle.equals(handle) && entry.view.get() != null) {
                return entry;
            }
        }
        throw stale();
    }

    private void checkSelection(Entry entry, Selection selection, long epoch, Call call) {
        try {
            checkDeadline(call);
            if (entry.selection != selection || entries.get(entry.target) != entry || entry.view.get() == null) {
                throw stale();
            }
            if (entry.approvalEpoch != epoch) throw denied();
        } catch (RemoteError failure) {
            throw new CompletionException(failure);
        }
    }

    private static JSONObject profile(String timing, String frames, String world) throws JSONException {
        return new JSONObject().put("timing", timing).put("frames", frames).put("world", world);
    }

    private static byte[] json(JSONObject value) {
        return value.toString().getBytes(StandardCharsets.UTF_8);
    }

    private static Map<String, String> fields(byte[] payload) throws RemoteError {
        if (payload.length > 1_024) throw invalid();
        Map<String, String> fields = new HashMap<>();
        try (JsonReader reader = new JsonReader(new StringReader(new String(payload, StandardCharsets.UTF_8)))) {
            reader.beginObject();
            while (reader.hasNext()) {
                String name = reader.nextName();
                if (reader.peek() != JsonToken.STRING || fields.put(name, reader.nextString()) != null) {
                    throw invalid();
                }
            }
            reader.endObject();
            if (reader.peek() != JsonToken.END_DOCUMENT) throw invalid();
        } catch (IOException | IllegalStateException malformed) {
            throw invalid();
        }
        return fields;
    }

    private static String field(Map<String, String> fields, String key, int count) throws RemoteError {
        String value = fields.get(key);
        if (fields.size() != count || value == null) throw invalid();
        return value;
    }

    private static boolean validId(String id) {
        return id != null && ID.matcher(id).matches();
    }

    private static void requireUI() {
        if (Looper.myLooper() != Looper.getMainLooper()) throw new IllegalStateException("view host requires the UI thread");
    }

    private static void checkDeadline(Call call) throws RemoteError {
        if (call.remainingMilliseconds() == 0) throw error("timeout", "view service deadline exceeded");
    }

    private static RemoteError remoteFailure(Throwable failure) {
        while ((failure instanceof CompletionException || failure instanceof ExecutionException)
                && failure.getCause() != null) {
            failure = failure.getCause();
        }
        if (failure instanceof RemoteError) return (RemoteError) failure;
        if (failure instanceof ScriptFailure script) {
            switch (script.code()) {
                case "capacity": return capacity();
                case "stale_handle": return stale();
                case "timeout": return error("timeout", "view service deadline exceeded");
                case "unsupported": return error("unsupported", "isolated scripts are unavailable on this view");
                default: break;
            }
        }
        return error("operation_failed", "WebView operation failed");
    }

    private static RemoteError invalid() {
        return error("invalid", "invalid view operation payload");
    }

    private static RemoteError stale() {
        return error("stale_handle", "view or document is no longer selected");
    }

    private static RemoteError denied() {
        return error("denied", "script grant was denied or is no longer valid");
    }

    private static RemoteError capacity() {
        return error("capacity", "too many pending view calls or grants");
    }

    private static RemoteError error(String code, String message) {
        return new RemoteError(code, message);
    }
}

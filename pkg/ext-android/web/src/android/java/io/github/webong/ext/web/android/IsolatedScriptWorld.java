package io.github.webong.ext.web.android;

import android.os.Handler;
import android.os.Looper;
import android.webkit.WebView;
import io.github.webong.ext.web.WorkspaceInput;
import java.lang.ref.WeakReference;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.ArrayList;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.UUID;
import java.util.concurrent.CompletableFuture;
import org.json.JSONException;
import org.json.JSONTokener;

/** Optional AndroidX WebKit bridge confined to the main frame of one selected document. */
final class IsolatedScriptWorld implements AutoCloseable {
    private static final String CHANNEL = "ExtScriptDocument";
    private static final String TOKEN = "__extScriptDocumentToken";
    private static final String BOOTSTRAP = """
        (() => {
            if (self !== top || globalThis.__extScriptDocumentToken) return;
            const token = Array.from(crypto.getRandomValues(new Uint8Array(16)),
                b => b.toString(16).padStart(2, "0")).join("");
            Object.defineProperty(globalThis, "__extScriptDocumentToken", {value: token});
            ExtScriptDocument.postMessage(token + "\\n" + location.href);
        })();
        """;

    private static final Api API = Api.load();
    private final WeakReference<WebView> view;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Object world;
    private final Object script;
    private final Map<CompletableFuture<String>, Runnable> pending = new LinkedHashMap<>();
    private AttachedWebView.ScriptDocument current;
    private boolean closed;

    static boolean supported(WebView view) {
        return API != null && view.getSettings().getJavaScriptEnabled()
            && Boolean.TRUE.equals(API.call(API.feature, null, "JS_INJECTION_IN_FRAME_AND_WORLD"));
    }

    IsolatedScriptWorld(WebView selected) {
        if (!supported(selected)) throw new UnsupportedOperationException("isolated WebView scripts are unavailable");
        view = new WeakReference<>(selected);
        world = API.call(API.world, null, selected, "ext.document." + UUID.randomUUID());
        Object listener = API.callback(API.listener, (name, values) -> {
            if (name.equals("onPostMessage") && Boolean.TRUE.equals(values[3]) && values[0] == view.get()) {
                receive((String) API.call(API.data, values[1]), values[4]);
            }
        });
        API.call(API.addListener, null, selected, CHANNEL, Collections.singleton("*"), world, listener);
        try {
            script = API.call(API.addScript, null, selected, BOOTSTRAP, API.startEvent,
                Collections.singleton("*"), world);
        } catch (RuntimeException failure) {
            try {
                API.call(API.removeListener, null, selected, world, CHANNEL);
            } catch (RuntimeException cleanup) {
                failure.addSuppressed(cleanup);
            }
            throw failure;
        }
    }

    private void receive(String message, Object reply) {
        if (closed || message == null || message.length() > 8_192 || message.length() <= 33
                || message.charAt(32) != '\n' || !message.substring(0, 32).matches("[0-9a-f]{32}")) {
            return;
        }
        String token = message.substring(0, 32);
        if (current != null && current.token.equals(token)) return;
        current = new AttachedWebView.ScriptDocument(message.substring(33), token, reply);
        abandon(AttachedWebView.ScriptFailure.stale());
    }

    CompletableFuture<AttachedWebView.ScriptDocument> bind(long timeoutMilliseconds) {
        AttachedWebView.ScriptDocument document = current;
        return check(document, timeoutMilliseconds).thenApply(ignored -> document);
    }

    CompletableFuture<Void> check(AttachedWebView.ScriptDocument document, long timeoutMilliseconds) {
        return evaluate(document, "return 'current';", timeoutMilliseconds).thenApply(ignored -> null);
    }

    CompletableFuture<String> run(AttachedWebView.ScriptDocument document, String source,
            long timeoutMilliseconds) {
        WorkspaceInput.validateSource(source);
        return evaluate(document, String.format(Locale.ROOT, """
            try {
                const value = (() => {
            %s
                })();
                if (value instanceof Promise) return 'error';
                const encoded = JSON.stringify({result: value === undefined ? null : value});
                return encoded.length <= 65536 ? encoded : 'error';
            } catch (_) {
                return 'error';
            }
            """, source), timeoutMilliseconds);
    }

    private boolean matches(AttachedWebView.ScriptDocument document) {
        WebView selected = view.get();
        return !closed && document != null && current == document && selected != null;
    }

    private CompletableFuture<String> evaluate(AttachedWebView.ScriptDocument document, String body,
            long timeoutMilliseconds) {
        CompletableFuture<String> result = new CompletableFuture<>();
        if (!matches(document)) {
            result.completeExceptionally(AttachedWebView.ScriptFailure.stale());
            return result;
        }
        if (timeoutMilliseconds <= 0) {
            result.completeExceptionally(AttachedWebView.ScriptFailure.timeout());
            return result;
        }
        if (pending.size() >= 64) {
            result.completeExceptionally(new AttachedWebView.ScriptFailure("capacity"));
            return result;
        }
        String js = "(() => { if (globalThis." + TOKEN + " !== " + WorkspaceInput.quote(document.token)
            + " || location.href !== " + WorkspaceInput.quote(document.url()) + ") return 'stale';\n"
            + body + "\n})()";
        Runnable timeout = () -> finish(result, null, AttachedWebView.ScriptFailure.timeout());
        pending.put(result, timeout);
        main.postDelayed(timeout, timeoutMilliseconds);
        Object callback = API.callback(API.outcome, (name, values) -> {
            if (name.equals("onResult")) {
                String value = values[0] instanceof String ? (String) values[0] : null;
                reply(() -> readResult(document, result, value));
            } else if (name.equals("onError")) {
                reply(() -> finish(result, null, error(document, values[0])));
            }
        });
        try {
            API.call(API.evaluate, document.reply, js, callback);
        } catch (RuntimeException failure) {
            finish(result, null, matches(document) ? new AttachedWebView.ScriptFailure("operation_failed")
                : AttachedWebView.ScriptFailure.stale());
        }
        return result;
    }

    private void reply(Runnable action) {
        if (Looper.myLooper() == Looper.getMainLooper()) action.run();
        else main.post(action);
    }

    private void readResult(AttachedWebView.ScriptDocument document, CompletableFuture<String> future, String reply) {
        if (!matches(document)) {
            finish(future, null, AttachedWebView.ScriptFailure.stale());
            return;
        }
        try {
            if (reply == null) throw new JSONException("missing script result");
            Object value = new JSONTokener(reply).nextValue();
            if ("stale".equals(value)) {
                finish(future, null, AttachedWebView.ScriptFailure.stale());
                return;
            }
            if (!(value instanceof String) || value.equals("error")) {
                throw new JSONException("expected a script result");
            }
            finish(future, (String) value, null);
        } catch (JSONException malformed) {
            finish(future, null, new AttachedWebView.ScriptFailure("operation_failed"));
        }
    }

    private AttachedWebView.ScriptFailure error(AttachedWebView.ScriptDocument document, Object error) {
        if (!matches(document) || API.errorType.getDeclaringClass().isInstance(error)
                && Integer.valueOf(API.frameDestroyed).equals(API.call(API.errorType, error))) {
            return AttachedWebView.ScriptFailure.stale();
        }
        return new AttachedWebView.ScriptFailure("operation_failed");
    }

    private void finish(CompletableFuture<String> future, String value, AttachedWebView.ScriptFailure error) {
        Runnable timer = pending.remove(future);
        if (timer == null) return;
        main.removeCallbacks(timer);
        if (error == null) future.complete(value);
        else future.completeExceptionally(error);
    }

    private void abandon(AttachedWebView.ScriptFailure error) {
        for (CompletableFuture<String> future : new ArrayList<>(pending.keySet())) finish(future, null, error);
    }

    void invalidate() {
        current = null;
        abandon(AttachedWebView.ScriptFailure.stale());
    }

    @Override public void close() {
        if (closed) return;
        closed = true;
        invalidate();
        WebView selected = view.get();
        if (selected != null) {
            try {
                API.call(API.removeScript, script);
            } finally {
                API.call(API.removeListener, null, selected, world, CHANNEL);
            }
        }
        view.clear();
    }

    /** Keep AndroidX optional for applications using only the older WebView APIs. */
    private static final class Api {
        final Method feature, world, addListener, removeListener, addScript, removeScript, data, evaluate, errorType;
        final Class<?> listener, outcome;
        final int startEvent, frameDestroyed;

        Api() throws ReflectiveOperationException {
            Class<?> compat = Class.forName("androidx.webkit.WebViewCompat");
            Class<?> executionWorld = Class.forName("androidx.webkit.JavaScriptExecutionWorld");
            Class<?> scriptHandler = Class.forName("androidx.webkit.ScriptHandler");
            Class<?> executionError = Class.forName("androidx.webkit.JavaScriptExecutionException");
            listener = Class.forName("androidx.webkit.WebViewCompat$WebMessageListener");
            outcome = Class.forName("androidx.webkit.WebViewOutcomeReceiver");
            feature = Class.forName("androidx.webkit.WebViewFeature").getMethod("isFeatureSupported", String.class);
            world = compat.getMethod("getExecutionWorld", WebView.class, String.class);
            addListener = compat.getMethod("addWebMessageListener", WebView.class, String.class, Set.class,
                executionWorld, listener);
            removeListener = compat.getMethod("removeWebMessageListener", WebView.class, executionWorld, String.class);
            addScript = compat.getMethod("addJavaScriptOnEvent", WebView.class, String.class, int.class,
                Set.class, executionWorld);
            removeScript = scriptHandler.getMethod("remove");
            data = Class.forName("androidx.webkit.WebMessageCompat").getMethod("getData");
            evaluate = Class.forName("androidx.webkit.JavaScriptReplyProxy").getMethod("executeJavaScript",
                String.class, outcome);
            errorType = executionError.getMethod("getErrorType");
            frameDestroyed = executionError.getField("ERROR_FRAME_DESTROYED").getInt(null);
            startEvent = compat.getField("INJECTION_EVENT_DOCUMENT_START").getInt(null);
        }

        static Api load() {
            try {
                return new Api();
            } catch (ReflectiveOperationException | LinkageError absent) {
                return null;
            }
        }

        Object call(Method method, Object receiver, Object... arguments) {
            try {
                return method.invoke(receiver, arguments);
            } catch (InvocationTargetException failure) {
                throw new IllegalStateException("AndroidX isolated WebView operation failed", failure.getCause());
            } catch (ReflectiveOperationException failure) {
                throw new IllegalStateException("AndroidX isolated WebView API unavailable", failure);
            }
        }

        private interface Deliver { void accept(String method, Object[] arguments); }

        Object callback(Class<?> type, Deliver callback) {
            return Proxy.newProxyInstance(type.getClassLoader(), new Class<?>[] {type}, (proxy, method, values) -> {
                switch (method.getName()) {
                    case "hashCode": return System.identityHashCode(proxy);
                    case "equals": return proxy == values[0];
                    case "toString": return type.getName();
                    default: callback.accept(method.getName(), values); return null;
                }
            });
        }
    }
}

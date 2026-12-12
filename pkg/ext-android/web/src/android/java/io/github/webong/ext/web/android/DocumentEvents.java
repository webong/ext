package io.github.webong.ext.web.android;

import android.webkit.WebView;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.util.Collections;
import java.util.Set;

/** Optional AndroidX document-end registration, kept reflective for older consumers. */
final class DocumentEvents {
    private static final String EVALUATOR_BOOTSTRAP = "(() => {\n"
        + " const key = '__extWebViewUserscriptEvaluator';\n"
        + " if (!Object.prototype.hasOwnProperty.call(globalThis, key)) {\n"
        + "  Object.defineProperty(globalThis, key, {value: eval, configurable: false, writable: false});\n"
        + " }\n})();";
    private final Method supported;
    private final Method executionWorld;
    private final Method addJavaScriptOnEvent;
    private final int documentStartEvent;
    private final int documentEndEvent;
    private final String pageWorldName;

    DocumentEvents() {
        Method feature = null, world = null, add = null;
        int start = -1, end = -1;
        String page = null;
        try {
            Class<?> webViewFeature = Class.forName("androidx.webkit.WebViewFeature");
            Class<?> webViewCompat = Class.forName("androidx.webkit.WebViewCompat");
            Class<?> worldType = Class.forName("androidx.webkit.JavaScriptExecutionWorld");
            feature = webViewFeature.getMethod("isFeatureSupported", String.class);
            world = webViewCompat.getMethod("getExecutionWorld", WebView.class, String.class);
            add = webViewCompat.getMethod("addJavaScriptOnEvent", WebView.class, String.class,
                int.class, Set.class, worldType);
            start = webViewCompat.getField("INJECTION_EVENT_DOCUMENT_START").getInt(null);
            end = webViewCompat.getField("INJECTION_EVENT_DOCUMENT_END").getInt(null);
            page = worldType.getField("PAGE_WORLD_NAME").get(null).toString();
        } catch (ReflectiveOperationException | LinkageError absent) {
            feature = null;
            world = null;
            add = null;
            start = -1;
            end = -1;
            page = null;
        }
        supported = feature;
        executionWorld = world;
        addJavaScriptOnEvent = add;
        documentStartEvent = start;
        documentEndEvent = end;
        pageWorldName = page;
    }

    boolean documentEndAvailable() {
        return supported != null && Boolean.TRUE.equals(invoke(supported, null, "JS_INJECTION_IN_FRAME_AND_WORLD"));
    }

    Object addDocumentEnd(WebView view, String source) {
        if (!documentEndAvailable()) throw new IllegalStateException("AndroidX document-end injection is unsupported");
        return add(view, source, documentEndEvent);
    }

    Object addDocumentStart(WebView view, String source) {
        if (!documentEndAvailable()) throw new IllegalStateException("AndroidX event injection is unsupported");
        return add(view, source, documentStartEvent);
    }

    String evaluatorBootstrapSource() { return EVALUATOR_BOOTSTRAP; }

    private Object add(WebView view, String source, int event) {
        Object pageWorld = invoke(executionWorld, null, view, pageWorldName);
        return invoke(addJavaScriptOnEvent, null, view, source, event, Collections.singleton("*"), pageWorld);
    }

    private static Object invoke(Method method, Object receiver, Object... args) {
        try {
            return method.invoke(receiver, args);
        } catch (InvocationTargetException failure) {
            throw new IllegalStateException("AndroidX document-end operation failed", failure.getCause());
        } catch (ReflectiveOperationException failure) {
            throw new IllegalStateException("AndroidX document-end API unavailable", failure);
        }
    }
}

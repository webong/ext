package dev.ext.consumer;

import android.app.Activity;
import android.graphics.Bitmap;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.LinearLayout;
import io.github.webong.ext.web.UserscriptException;
import io.github.webong.ext.web.UserscriptRecord;
import io.github.webong.ext.web.WebViewUserscripts;
import io.github.webong.ext.web.android.AttachedWebView;
import java.io.ByteArrayInputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.Callable;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.FutureTask;
import java.util.concurrent.TimeUnit;

/** Generic app-owned WebView fixture; checks timing, frame scope and unsupported profiles in the AAR. */
public final class WebViewTimingRoundtrip {
    private static final String TARGET = "selected";
    private static final String URL = "https://fixture.example/main";
    private static final int WAIT_SECONDS = 15;

    private WebViewTimingRoundtrip() {}

    public static void check(WebViewTimingActivity activity, boolean requireTiming) throws Exception {
        Fixture fixture = onMain(activity, () -> new Fixture(activity));
        try {
            List<WebViewUserscripts.Profile> profiles = onMain(activity, fixture.attached::userscriptProfiles);
            boolean endMain = profiles.contains(profile("document-end", WebViewUserscripts.Frames.MAIN));
            boolean endAll = profiles.contains(profile("document-end", WebViewUserscripts.Frames.ALL));
            boolean idleMain = profiles.contains(profile("document-idle", WebViewUserscripts.Frames.MAIN));
            boolean idleAll = profiles.contains(profile("document-idle", WebViewUserscripts.Frames.ALL));
            require(endMain == endAll && idleMain == idleAll, "timing profiles differ by frame scope: " + profiles);
            if (requireTiming) {
                require(endMain, "document-end is unsupported by the selected WebView provider");
                require(idleMain, "document-idle is unsupported by the selected WebView provider");
            }

            List<UserscriptRecord> records = new ArrayList<>();
            if (endMain) records.add(record("end-main", "document-end", true,
                "window.extEndMain = true; window.extEndMainReady = document.readyState === 'interactive';"));
            if (endAll) records.add(record("end-all", "document-end", false,
                "window.extEndAll = true; window.extEndAllReady = document.readyState === 'interactive';"));
            if (idleMain) records.add(record("idle-main", "document-idle", true,
                "window.extIdleMain = true; window.extIdleMainAfterLoad = window.loadEventCompleted === true;"));
            if (idleAll) records.add(record("idle-all", "document-idle", false,
                "window.extIdleAll = true; window.extIdleAllAfterLoad = window.loadEventCompleted === true;"));
            onMain(activity, () -> { fixture.attached.replaceProfiledUserscripts(records); return null; });
            if (!endMain) expectUnsupported(activity, fixture, "document-end", "unsupported-end");
            if (!idleMain) expectUnsupported(activity, fixture, "document-idle", "unsupported-idle");

            fixture.load(fixture.selected, "selected");
            fixture.load(fixture.control, "control");
            fixture.awaitIdle(idleMain, idleAll);
            fixture.verifySelected(endMain, endAll, idleMain, idleAll);

            if (!records.isEmpty()) {
                onMain(activity, () -> {
                    fixture.selected.getSettings().setJavaScriptEnabled(false);
                    return null;
                });
                String error;
                try {
                    error = onMain(activity, () -> {
                        try {
                        fixture.attached.replaceProfiledUserscripts(Collections.singletonList(
                            record("rejected", "document-start", true, "window.extRejected = true;")));
                            return "";
                        } catch (UserscriptException expected) {
                            return expected.code();
                        }
                    });
                } finally {
                    onMain(activity, () -> {
                        fixture.selected.getSettings().setJavaScriptEnabled(true);
                        return null;
                    });
                }
                require("unsupported_profile".equals(error), "disabled JavaScript update error: " + error);
                fixture.load(fixture.selected, "selected-after-rejected-update");
                fixture.awaitIdle(idleMain, idleAll);
                fixture.verifySelected(endMain, endAll, idleMain, idleAll);
            }

            fixture.verifyControl();
            onMain(activity, () -> { fixture.attached.replaceProfiledUserscripts(Collections.emptyList()); return null; });
            fixture.load(fixture.selected, "selected-after-removal");
            String removed = fixture.evaluate(fixture.selected,
                "!window.extEndMain && !window.extEndAll && !window.extIdleMain && !window.extIdleAll"
                    + " && !window.frames[0].extEndAll && !window.frames[0].extIdleAll");
            require("true".equals(removed), "removing profiles leaves future selected documents unchanged");
            fixture.verifyControl();
            String provider = onMain(activity, WebViewTimingRoundtrip::providerVersion);
            android.util.Log.i("ExtWebViewTimingFixture", "Document-end/idle timing, frame scope, removal, rejected update and control isolation verified on " + provider);
        } finally {
            onMain(activity, () -> { fixture.close(); return null; });
        }
    }

    private static void expectUnsupported(WebViewTimingActivity activity, Fixture fixture, String timing,
            String id) throws Exception {
        String error = onMain(activity, () -> {
            try {
                fixture.attached.replaceProfiledUserscripts(Collections.singletonList(
                    record(id, timing, true, "window.extUnsupported = true;")));
                return "";
            } catch (UserscriptException expected) {
                return expected.code();
            }
        });
        require("unsupported_profile".equals(error), "unsupported " + timing + " profile error: " + error);
    }

    private static UserscriptRecord record(String id, String timing, boolean mainFrame, String body) {
        UserscriptRecord record = new UserscriptRecord(TARGET, id, id, "", null, null, true,
            "// ==UserScript==\n// @run-at " + timing + (mainFrame ? "\n// @noframes" : "")
                + "\n// @include https://fixture.example/*\n// ==/UserScript==\n" + body);
        return record.withRevision(WebViewUserscripts.revision(record));
    }

    private static WebViewUserscripts.Profile profile(String timing, WebViewUserscripts.Frames frames) {
        return new WebViewUserscripts.Profile(WebViewUserscripts.Timing.valueOf(
            timing.toUpperCase(java.util.Locale.ROOT).replace('-', '_')), frames);
    }

    private static void require(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }

    private static String providerVersion() {
        if (android.os.Build.VERSION.SDK_INT >= 26) {
            android.content.pm.PackageInfo provider = WebView.getCurrentWebViewPackage();
            if (provider != null) return provider.versionName;
        }
        return "unknown WebView provider";
    }

    private static <T> T onMain(Activity activity, Callable<T> action) throws Exception {
        FutureTask<T> task = new FutureTask<>(action);
        activity.runOnUiThread(task);
        return task.get(WAIT_SECONDS, TimeUnit.SECONDS);
    }

    private static final class Fixture {
        final WebViewTimingActivity activity;
        final LinearLayout layout;
        final AttachedWebView attached;
        final WebView selected;
        final WebView control;

        Fixture(WebViewTimingActivity activity) {
            this.activity = activity;
            layout = new LinearLayout(activity);
            layout.setOrientation(LinearLayout.VERTICAL);
            activity.setContentView(layout);
            selected = addView();
            control = addView();
            attached = new AttachedWebView(selected, TARGET);
        }

        private WebView addView() {
            WebView view = new WebView(activity);
            view.getSettings().setJavaScriptEnabled(true);
            layout.addView(view, new LinearLayout.LayoutParams(-1, 0, 1));
            return view;
        }

        void load(WebView view, String label) throws Exception {
            CompletableFuture<Void> done = new CompletableFuture<>();
            WebViewClient client = new WebViewClient() {
                @Override public WebResourceResponse shouldInterceptRequest(WebView source, WebResourceRequest request) {
                    if (!"https://fixture.example/child".equals(request.getUrl().toString())) return null;
                    return html();
                }
                @Override public void onPageStarted(WebView source, String url, Bitmap icon) {
                    if (source == selected) attached.invalidateNavigation();
                }
                @Override public void onPageFinished(WebView source, String url) {
                    if (source == view && url.startsWith(URL)) done.complete(null);
                }
            };
            onMain(activity, () -> {
                view.setWebViewClient(client);
                view.loadDataWithBaseURL(URL, PAGE + "<iframe src='https://fixture.example/child'></iframe>",
                    "text/html", "UTF-8", null);
                return null;
            });
            done.get(WAIT_SECONDS, TimeUnit.SECONDS);
        }

        void awaitIdle(boolean idleMain, boolean idleAll) throws Exception {
            String ready = "(!" + idleMain + " || window.extIdleMain === true) && (!" + idleAll
                + " || (window.extIdleAll === true && window.frames[0].extIdleAll === true))";
            long deadline = System.nanoTime() + TimeUnit.SECONDS.toNanos(WAIT_SECONDS);
            while (!"true".equals(evaluate(selected, ready))) {
                if (System.nanoTime() >= deadline) throw new AssertionError("document-idle script did not run");
                Thread.sleep(25);
            }
        }

        void verifySelected(boolean endMain, boolean endAll, boolean idleMain, boolean idleAll) throws Exception {
            String main = "(window.extEndMain === true) === " + endMain + " && (window.extEndAll === true) === " + endAll
                + " && (window.extIdleMain === true) === " + idleMain + " && (window.extIdleAll === true) === " + idleAll
                + " && (!" + endMain + " || window.extEndMainReady === true)"
                + " && (!" + endAll + " || window.extEndAllReady === true)"
                + " && (!" + idleMain + " || window.extIdleMainAfterLoad === true)"
                + " && (!" + idleAll + " || window.extIdleAllAfterLoad === true)"
                + " && window.pageEvalOverridden !== true && window.pageTimerOverridden !== true"
                + " && window.pageListenerOverridden !== true";
            String mainResult = evaluate(selected, main);
            String mainObserved = evaluate(selected,
                "JSON.stringify({readyState:document.readyState,endMain:window.extEndMain===true,endAll:window.extEndAll===true,"
                    + "endMainReady:window.extEndMainReady,endAllReady:window.extEndAllReady,"
                    + "idleMain:window.extIdleMain===true,idleAll:window.extIdleAll===true,"
                    + "idleMainAfterLoad:window.extIdleMainAfterLoad,idleAllAfterLoad:window.extIdleAllAfterLoad,"
                    + "pageEvalOverridden:window.pageEvalOverridden,pageTimerOverridden:window.pageTimerOverridden,"
                    + "pageListenerOverridden:window.pageListenerOverridden})");
            require("true".equals(mainResult), "selected view timing result failed: " + mainResult
                + " provider=" + providerVersion() + " observed=" + mainObserved);
            String child = "(window.frames[0].extEndMain === true) === false"
                + " && (window.frames[0].extEndAll === true) === " + endAll
                + " && (window.frames[0].extIdleMain === true) === false"
                + " && (window.frames[0].extIdleAll === true) === " + idleAll
                + " && (!" + endAll + " || window.frames[0].extEndAllReady === true)"
                + " && (!" + idleAll + " || window.frames[0].extIdleAllAfterLoad === true)";
            String childResult = evaluate(selected, child);
            String childObserved = evaluate(selected, "JSON.stringify([window.frames.length, window.frames[0] && window.frames[0].extEndMain, "
                + "window.frames[0] && window.frames[0].extEndAll, window.frames[0] && window.frames[0].extIdleMain, "
                + "window.frames[0] && window.frames[0].extIdleAll, window.frames[0] && window.frames[0].extEndAllReady, "
                + "window.frames[0] && window.frames[0].extIdleAllAfterLoad])");
            require("true".equals(childResult), "selected view frame scope failed: " + childObserved);
        }

        void verifyControl() throws Exception {
            require("true".equals(evaluate(control,
                "!window.extEndMain && !window.extEndAll && !window.extIdleMain && !window.extIdleAll")),
                "timed registrations changed the control view");
        }

        private String evaluate(WebView view, String source) throws Exception {
            CompletableFuture<String> result = new CompletableFuture<>();
            onMain(activity, () -> {
                view.evaluateJavascript(source, result::complete);
                return null;
            });
            return result.get(WAIT_SECONDS, TimeUnit.SECONDS);
        }

        private static WebResourceResponse html() {
            return new WebResourceResponse("text/html", "UTF-8",
                new ByteArrayInputStream((PAGE).getBytes(StandardCharsets.UTF_8)));
        }

        void close() {
            attached.close();
            layout.removeAllViews();
            selected.destroy();
            control.destroy();
        }
    }

    private static final String PAGE = "<script>window.loadEventCompleted=false;"
        + "window.addEventListener('load',()=>{window.loadEventCompleted=true;});"
        + "window.extOriginalEval=window.eval;window.eval=()=>{window.pageEvalOverridden=true;};"
        + "window.setTimeout=()=>{window.pageTimerOverridden=true;return 0;};"
        + "EventTarget.prototype.addEventListener=()=>{window.pageListenerOverridden=true;};</script>";
}

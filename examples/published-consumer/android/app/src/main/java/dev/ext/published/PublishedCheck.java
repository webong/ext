package dev.ext.published;

import android.content.Context;
import android.webkit.WebView;
import io.github.webong.ext.web.UserscriptException;
import io.github.webong.ext.web.UserscriptRecord;
import io.github.webong.ext.web.WebViewUserscripts;
import io.github.webong.ext.web.android.AttachedWebView;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;

/** Uses the attached WebView API the way an app would, from the published AAR only. Main thread. */
public final class PublishedCheck {
    private PublishedCheck() {}

    static UserscriptRecord record(String id, String timing, String rules) {
        UserscriptRecord draft = new UserscriptRecord("published", id, id, "",
            Collections.singletonList("https://example.com/*"), null, true,
            "// ==UserScript==\n// @run-at " + timing + "\n// @match https://example.com/*\n" + rules
                + "// ==/UserScript==\nwindow." + id + " = true;\n");
        return new UserscriptRecord(draft.target, draft.id, draft.name, WebViewUserscripts.revision(draft),
            draft.matches, draft.excludeMatches, true, draft.source);
    }

    static void expectDenied(AttachedWebView attachment, UserscriptRecord... records) {
        try {
            attachment.replaceProfiledUserscripts(Arrays.asList(records));
        } catch (UserscriptException expected) {
            if (!expected.code().equals("unsupported_profile")) throw new AssertionError("denied with " + expected.code());
            return;
        }
        throw new AssertionError("unsupported profile accepted");
    }

    /** Returns the profiles the attachment reports; throws when the API does not behave as documented. */
    public static List<String> run(Context context) throws Exception {
        WebView view = new WebView(context);
        view.getSettings().setJavaScriptEnabled(true);
        List<String> profiles = new ArrayList<>();
        try (AttachedWebView attachment = new AttachedWebView(view, "published")) {
            for (WebViewUserscripts.Profile p : attachment.userscriptProfiles()) {
                profiles.add(p.timing.name() + "/" + p.frames.name());
            }
            boolean start = attachment.supportsDocumentStartScripts();
            List<String> expected = start ? Arrays.asList("DOCUMENT_START/MAIN", "DOCUMENT_START/ALL") : Collections.emptyList();
            if (!profiles.equals(expected)) throw new AssertionError("profiles " + profiles);
            if (start) attachment.replaceProfiledUserscripts(Collections.singletonList(record("start", "document-start", "")));
            else expectDenied(attachment, record("start", "document-start", ""));
            expectDenied(attachment, record("end", "document-end", ""));
            expectDenied(attachment, record("idle", "document-idle", ""));
        } finally {
            view.destroy();
        }
        return profiles;
    }
}

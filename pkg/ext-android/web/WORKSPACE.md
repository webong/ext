# Android WebView browser workspace

`pkg/ext-android/web/src/android/java/io/github/webong/ext/web/android` owns Android WebView
behavior. `pkg/ext-android` compiles it into its AAR alongside `pkg/ext-android/web`.
This is the native source set of the web resource module. Adapted from POS/Xallet's
workspace, with Expo, app identity, persistent history and Passport storage removed.

```java
import io.github.webong.ext.web.android.BrowserWorkspace;

// Android UI thread. Keep page alive while its view is displayed.
BrowserWorkspace page = new BrowserWorkspace(activity, "checkout", new BrowserWorkspace.Listener() {
    @Override public void onStateChange(BrowserWorkspace.State state) { /* app UI */ }
    @Override public void onVisit(BrowserWorkspace.State state) { /* optional history */ }
});
WebViewCapabilities capabilities = page.scriptCapabilities();
container.addView(page.view());
if (page.supportsDocumentStartScripts()) page.replaceUserscripts(reviewedRecords);
page.navigate("https://example.com");
// back(), forward(), reload(), stop() are also available.
// When the owner ends the session:
page.close();
```

Navigation needs only the Android SDK (API 24+). Userscripts require the consuming
app to add `androidx.webkit:webkit:1.9.0` or newer and the installed WebView to support
`DOCUMENT_START_SCRIPT`. The workspace resolves these optional APIs reflectively;
the SDK supplies R8 consumer rules. AndroidX is not bundled or required for other
SDK features. Unsupported registration throws; there is no late-injection fallback.
See the official [WebViewCompat API](https://developer.android.com/reference/androidx/webkit/WebViewCompat).

`src/ctx/web` validates reviewed revisions, target identity, duplicate IDs and scope
before registrations change. Only enabled records run. Replay source checks full
URL matches/exclusions in every frame and prevents per-document duplicate execution.
Replacing/removing registrations affects future documents, not the current page;
reload explicitly if desired. An invalid update preserves old registrations.
An empty set removes registrations even without document-start support.

Methods and callbacks run on the UI thread. The workspace owns the clients; do not
replace them. File and content access are disabled. HTTP(S) and `about:blank` are
allowed; other schemes are blocked. Main-frame requests with a user gesture are
offered to `onExternalURL`, never launched automatically. `close()` removes the view
from its parent and destroys it. Temporary view detachment does not close it.

`scriptCapabilities()` reports current-page evaluation independently from optional AndroidX
future-document registration. `State.navigationGeneration` changes when navigation begins, and a
pending current-page injection completes unsuccessfully if the generation changes.

Android WebView's app-level cookie/storage profile is shared: this is not an
incognito or isolated per-workspace profile. App lifecycle, permission prompts,
incoming intents, storage and record retention remain host choices.

## Attach to an existing WebView

`AttachedWebView` uses a caller-owned view on the UI thread. The caller keeps
its existing clients, settings, and navigation. Forward main-frame navigation
starts, including same-URL reloads, to `invalidateNavigation()`. Close the
attachment before destroying the view or when its renderer is gone.
Invalidation rejects pending results. JavaScript already submitted to
WebView can still run.

```java
// supply the CookieManager for the profile the host selected for webView
AttachedWebView attached = new AttachedWebView(webView, "checkout", profileCookies);
if (attached.supportsDocumentStartScripts()) attached.replaceUserscripts(reviewedRecords);
attached.inject(reviewedSource, completed -> { /* synchronous JS result */ });
attached.close();
```

The two-argument constructor disables cookies. Pass the view's profile cookie
manager when the native provider supports profiles, or explicitly pass
`CookieManager.getInstance()` for a view using the app's default store.
Views sharing a cookie manager also share its cookies. [AndroidX WebView profiles](https://developer.android.com/reference/androidx/webkit/WebViewCompat)

The attachment respects the host's JavaScript setting. It uses AndroidX
handles for its document-start scripts and removes its registrations on
close. These operations affect future documents. Navigation and destruction
remain with the host. Current-page source is limited to 1 MiB, with up to 64
concurrent evaluations and a 30-second completion deadline.

See [profiled scripts](../../../src/ctx/web/docs/WORKSPACE_MANAGEMENT.md#profiled-scripts-on-attached-views)
for `userscriptProfiles()` and reviewed v1 registration.

`scripts/web-workspace-android.sh` builds and runs tests on a running device
(`ANDROID_SERIAL` selects it). Set `EXT_ANDROIDX_CLASSPATH` to colon-separated
AndroidX WebKit and runtime dependency AARs (or JARs without minification). AndroidX WebKit 1.16+ with a
capable provider enables document-end; document-idle uses the older document-start hook. It fetches nothing and needs a JDK,
Android SDK and build-tools, with no NDK or plugin engine. The checks exercise
document-start, document-end and document-idle timing where available, frame
scope, page overrides, rejected updates, control-view isolation, removal and closure.

Verified locally on 2026-12-12 with `scripts/web-android.sh` (1,221 checks,
zero failures) and `swift test --package-path pkg/ext-darwin/web` (74 tests,
four skipped, zero failures). The Swift and Android JVM suites both read the
shared userscript-profile fixtures. On an Android 14 (API 34) arm64 emulator
with WebView 161.0.8217.0, `scripts/web-workspace-android.sh --without-androidx`
passed 141 checks. The AndroidX 1.16 workspace runs passed their attached-view
document-end/idle timing, frame-scope, rejected-update and removal checks, then
timed out in the later live-store workspace suite when WebView stopped returning
JavaScript evaluation callbacks (149 and 152 checks passed before that timeout).
The minified app-consumer suite passed all 9 tests against the locally built
`ext-android-0.5.0` AAR with timing support required. This is a local release
candidate, not a published 0.5.0 artifact.

To verify the packaged SDK and its reflection keep rules, pass an AAR and enable
R8. Supply dependency AARs so their own consumer rules are included alongside
the SDK rules, as they would be by Gradle. The script does not resolve or download
dependencies.

```sh
scripts/ext-android-release.sh 0.0.0 # local verification artifact; publishes nothing
EXT_ANDROIDX_CLASSPATH=/path/webkit.aar:/path/core.aar \
  scripts/web-workspace-android.sh \
  --aar dist/ext-android-0.0.0/ext-android-0.0.0.aar --minify
```

`--build-only /path/test.apk` produces the signed test app without touching a
device, useful for build verification. Runtime verification still requires
installing and executing that app. The test APK is for verification only.

Use `--without-androidx` to verify the optional dependency boundary: navigation
still works, document-start support is false, nonempty userscript registration
throws, and clearing registrations succeeds. This mode needs no AndroidX dependencies
and can also run against the packaged AAR with `--minify`.

The Android timing checks are conditional on the installed provider's advertised
features. On providers with AndroidX WebKit 1.16+ document-end support, the
fixture verifies the positive end and idle paths; older providers exercise the
typed unsupported path for document-end while retaining document-idle when the
document-start hook is available.

See [mobile cookie workflows](../../../src/ctx/web/docs/COOKIE_WORKFLOWS.md) for portable import/export and native workspace cookie access.

`WorkspaceManagement` routes validated session/userscript requests into this workspace and a host-owned `UserscriptStore`; see [management and persistence](../../../src/ctx/web/docs/WORKSPACE_MANAGEMENT.md).

Stored scripts can stay synchronized through `activateUserscripts`; the workspace owns
the subscription until close or explicit replacement. See [live reconciliation](../../../src/ctx/web/docs/WORKSPACE_MANAGEMENT.md#live-userscript-reconciliation).

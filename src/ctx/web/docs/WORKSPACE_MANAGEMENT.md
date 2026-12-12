# Workspace management and userscript persistence

Swift `ExtWeb.UserscriptStore` and Java `io.github.webong.ext.web.UserscriptStore`
provide portable persistence. Native `ExtWebKit.WorkspaceManagement` and
`io.github.webong.ext.web.android.WorkspaceManagement` route browser-management
requests into an existing `BrowserWorkspace`. The host supplies the workspace,
profile identifier and private store directory; no browser, profile, filesystem
location or external application is selected by the library.

## Store

Each record uses the Go layout:

```
<directory>/<lowercase SHA-256 of UTF-8 target>/<id>.json
```

The existing userscript revision binds source, target, ID, name and match scope.
Loads validate both that revision and the requested identity. Records survive
reopening the store. Lists are sorted by ID. Save distinguishes install from
replace, and `setEnabled` changes the enabled flag without changing the review
revision. Management updates preserve the stored enabled flag.

Use `load`, `list`, `save`, `setEnabled` and `remove` directly for reviewed records,
or the management operations below. `save` never computes a missing revision.
A shared Go fixture verifies the record format and target-directory hash in all
three languages.

New directories use owner-only access and record files use mode 0600. Writes
sync a temporary file and rename it atomically in the same directory. Corrupt,
oversized (over 8 MiB), misidentified and symlink records fail closed; a rejected
update leaves the existing file intact. Mobile readers also reject `.json`
directories rather than skipping them. Temporary files are ignored by listing.

The directory must be app-private and exclusively owned by the host. Operations
are serialized across store instances **within one process**. This is not a
cross-process database or a sandbox against another process swapping parent
directories; hosts sharing a directory across processes must coordinate writers.
The initial root is canonicalized, allowing platform paths such as `/var` on Apple
systems. No CTX configuration directory is used.

## Native router

Swift (on the main actor):

```swift
let store = UserscriptStore(directory: appChosenDirectory)
let router = WorkspaceManagement(workspace: workspace, store: store, profile: profileID)
let request = BrowserManagement.Request(kind: "userscript", action: "list", input: "{}")
let response = try await router.manage(profile: profileID, request: request)
```

Android (UI thread):

```java
UserscriptStore store = new UserscriptStore(new File(context.getFilesDir(), "userscripts"));
WorkspaceManagement router = new WorkspaceManagement(workspace, store, profileID);
router.manage(profileID, request, (response, error) -> {
    // Injection completes asynchronously; handle its execution error here.
});
```

Android throws validation/store failures before returning; asynchronous injection
errors go to the completion callback. Callbacks use the UI thread. Swift reports
both through `throws`. Closing the workspace rejects new router requests and
completes pending injection requests as failures. The router never closes a
host-owned workspace on completion. The host still owns authorization: these APIs
execute caller-approved source and must not be exposed directly to untrusted pages.

Store operations are synchronous. Keep router stores small; applications doing
bulk import or other large disk operations can use the portable store off the UI
thread, then activate the reviewed records on the UI thread. Serialize workflows
that combine several store calls.

| Operation | Mobile behavior |
| --- | --- |
| `userscript.prepare` | Infer metadata, validate and return a source-free description/revision; no write |
| `userscript.install` / `update` | Persist validated inline source; update preserves enabled state |
| `userscript.list` / `describe` | Return descriptions, never script source |
| `userscript.enable` / `disable` / `uninstall` | Change persistence and notify active bindings |
| `userscript.activate` | Register stored scripts and keep them synchronized until workspace close; optional `id` selects one enabled record |
| `session.targets` / `connect` | Describe/acknowledge the already host-selected workspace |
| `session.navigate` | Issue HTTP(S) navigation; response acknowledges the request, not page-load completion |
| `session.inject` | Evaluate source now in the current main frame, page world; report synchronous evaluation success/failure |
| `session.replay` | Replace future-document registrations with supplied reviewed `records` |

The userscript lifecycle input uses Go's inline fields: `id`, `name`, `source`,
`matches`, `excludeMatches` and optional `revision`. A supplied revision must match
preparation. `sourceFile` is unsupported: the host reads any selected file itself.
`installed` here means the **userscript record** was persisted; it does not mean a
native browser extension was installed.

Session requests can include `target: {"id":"...","protocol":"webview"}`;
userscript requests can include the same object as `sessionTarget`. A supplied ID
must equal the workspace's target and endpoints must be empty. Omission uses the
workspace explicitly selected when constructing the router. The native target
protocol is `webview`; no CDP/BiDi server is created or advertised.

Injection input is `{"source":"...","options":{"runAt":"now","world":"page"}}`.
Omitted timing/world use those defaults. Other timings and worlds are rejected.
JavaScript return values and promises are not part of the response. Android's
native evaluation API exposes no exception callback, so its wrapper evaluates
source and reports a boolean success; environments that forbid this evaluation
fail explicitly. Script error text is not included in the management error.

Replay input is `{"records":[...]}`, using complete `UserscriptRecord` objects so
review revisions can be verified, including target/name bindings. It is a mobile
input schema, not Go's reduced `registrations` schema. Sets are bounded at 512
records and 8 MiB of source. Android activation requires AndroidX WebKit and native
document-start support; absence fails without removing previous registrations.

Activation replaces the complete set of registrations for future documents and starts
live reconciliation. Its response states `lifetime: "workspace"` and
`scope: "future-documents"`. Unsupported extension, bookmarklet and endpoint routes
fail explicitly rather than returning a successful placeholder.

## Live userscript reconciliation

Call `userscript.activate` once through the router, or use the workspace directly:

```swift
workspace.onUserscriptsReconciled = { success in
    // On failure, existing registrations remain in place.
    // On success, a subsequent navigation uses the latest enabled scripts.
}
try workspace.activateUserscripts(store: store) // id: "script" selects one
```

```java
// Implement Listener.onUserscriptsReconciled(boolean success) for completion.
workspace.activateUserscripts(store, ""); // empty ID selects all
```

Successful `save`, `setEnabled`, and `remove` calls notify matching directory/target
bindings, including writes through another store instance or a background thread.
The workspace coalesces queued notifications on its UI thread, reads and validates
the latest complete selection, then updates future-document registrations.
Unchanged selections avoid native re-registration. These notifications carry no
script source. Direct filesystem edits and writes from another process are not
observed; hosts must use the store API, or explicitly activate again after importing
external changes.

Persistence completion does not mean the UI-thread reconciliation has finished.
Wait for `onUserscriptsReconciled` before navigation when the next document must
use that change. A callback acknowledges the latest reconciled selection, not
necessarily one callback per write. It never reloads the current page or undoes
JavaScript already executed.

A selected ID must exist and be enabled at initial activation. Later disable or
removal unregisters it; re-enabling or reinstalling the same ID registers it again.
Other IDs remain excluded. Failed initial activation preserves the prior binding.
If a later read, validation, limit or native-registration check fails, the callback
reports false, previous registrations remain, and the binding retries on the next
store notification. It does not expose underlying errors or script content.

The workspace owns the subscription independently of the router. Successful
`session.replay` or `replaceUserscripts` replaces the registrations and stops
reconciliation; rejected replacements leave it running.
`stopUserscriptReconciliation()` detaches while retaining current registrations.
`isReconcilingUserscripts` (a method in Java) reports whether a binding exists.
Closing the workspace detaches, clears registrations/callbacks and ignores already
queued changes. Android callers must close the workspace when its owner is destroyed.

For other consumers, `UserscriptStore.observe` returns a cancellable observation
(`cancel()` in Swift, `close()` in Java). Callbacks run on the writer's thread,
outside the store lock; cancellation can race a callback already dispatched.
Keep callbacks short and dispatch native work to the appropriate thread. Workspace
reconciliation reads are synchronous on the UI thread, so use small private stores.

## Profiled scripts on attached views

`AttachedWebView.userscriptProfiles` in Swift and `userscriptProfiles()` in
Java report exact timing/frame pairs for the selected view. Profiles use the
page world and provide no privileged GM APIs. Use
`replaceProfiledUserscripts` for the opt-in `ext.webview-userscript/v1`
contract. It checks every record and all enabled profiles before mutating
native registrations. A missing hook returns `unsupported_profile`.

| Native attachment | Supported timing and frames |
| --- | --- |
| WebKit with a controller dedicated to the view | Document start or document end, each in the main frame or all frames |
| Android with JavaScript enabled and AndroidX document-start support | Document start or document idle, each in the main frame or all frames. The idle hook captures each frame's `load` listener at document start and queues the payload in a later task. |
| Android with JavaScript enabled and AndroidX WebKit 1.16+ provider support for `JS_INJECTION_IN_FRAME_AND_WORLD` | Document end in the main frame or all frames. The hook corresponds to `DOMContentLoaded`. |

Android reports each supported timing/frame pair independently. Main-frame
profiles use an early frame guard before the reviewed payload runs. If a provider
does not expose the needed native hook, registration fails with
`unsupported_profile` before Ext changes any existing registrations. AndroidX
remains optional and is loaded reflectively. [WebKit timing](https://developer.apple.com/documentation/webkit/wkuserscriptinjectiontime) · [AndroidX WebViewCompat API](https://developer.android.com/reference/androidx/webkit/WebViewCompat) · [AndroidX WebView features](https://developer.android.com/reference/androidx/webkit/WebViewFeature)

A v1 record uses the existing `UserscriptRecord` fields and a revision from
`WebViewUserscripts.revision`. The digest includes a v1 domain, target,
identity, explicit match lists, and the entire source, including its header.
The header requires one `@run-at`; `@noframes` selects the main frame.
When present, `@inject-into` must be `page` and `@grant` must be `none`.
Changes to scope, timing, or source require a new review revision.

`@match` and `@exclude-match` must agree with the record's matching lists.
`@include` and `@exclude` accept HTTP(S) URL globs with a literal lowercase
host and `*` in the path or query. A match pattern or an include glob can
admit a URL. Any matching exclusion takes priority. Globs compare the
canonical origin, path, and query without the fragment, and scope checking
skips URLs over 8,192 UTF-16 code units. Regular expressions, wildcard
authorities, explicit ports, and fragments in these globs are unsupported.

The host owns review, storage and view selection. The legacy
`UserscriptStore` and `replaceUserscripts` retain the v1alpha1 format. Use the
attachment's explicit v1 registration call with records the host has reviewed
for that profile.

## Checks

- `go test ./...` in `src/ctx/web` verifies the baseline record and directory layout.
- `scripts/web-ios.sh` and `scripts/web-android.sh` exercise persistence, corruption,
  links, revision binding, lifecycle operations and input validation.
- `scripts/web-workspace-ios.sh [--simulator <UDID>]` and
  `scripts/web-workspace-android.sh` exercise native activation, injection failures,
  profile binding, live updates across store instances, selected-ID removal/reinstall,
  failure recovery, stale notification rejection and close behavior. Android is tested with and without AndroidX.

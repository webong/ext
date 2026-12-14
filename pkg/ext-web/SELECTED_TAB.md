# Selected browser documents

The `ext.web.selected/v1` contract gives a reviewed caller a lease on the top
document of an explicitly selected tab. `ext-web/selected` supplies the
extension service and the isolated content receiver. An extension or a local
Ext client can consume the same operations.

## Select and authorize

Run `createSelectedTabPeer` in the extension background. The application owns
the selection UI and the caller review. On explicit user selection, send the
browser's tab ID, the exact HTTP(S) origin, and the approved caller and operation
names to the background. If the extension needs an optional host permission,
call `permissions.request` directly from the selection gesture and require the
browser to grant it before calling `select`. The library checks
`permissions.contains` at selection and on every call. Manifest permission
`webNavigation` provides the live top document and its navigation events.
On-demand installation of the receiver also requires `scripting`.

```js
import { createSelectedTabPeer } from 'ext-web/selected';

const browser = globalThis.browser ?? globalThis.chrome;
const caller = 'native:example';
const peer = createSelectedTabPeer({
  browser,
  receiverFile: 'assets/selected-content.js',
  authorize: (id, operation, target) => approvedFor(id, operation, target),
  networkNamespace: 'selected-documents',
  networkRules: {
    'suppress-sample': { id: 9001, pathname: '/sample.js', resourceTypes: ['script'] },
  },
});

// In the background, after a local selection UI grants this caller access.
const selection = await peer.select({
  tabId: chosenTab.id,
  origin: new URL(chosenTab.url).origin,
  caller,
  methods: ['document.describe', 'script.run', 'network.install', 'network.remove'],
  scripts: ['mark'],
  rules: ['suppress-sample'],
});
```

Bundle the following receiver as a classic isolated-world content script.
The application can also provision the inert receiver through
`createScriptRegistry` from `ext-web/workspace` or through the extension
manifest. A registered receiver may exist in multiple tabs. Its reviewed
actions execute only on a port bound to an approved selection.

```js
import { createSelectedDocument } from 'ext-web/selected';

createSelectedDocument({
  runtime: (globalThis.browser ?? globalThis.chrome).runtime,
  document,
  scripts: {
    mark(_input, { document, signal }) {
      signal.throwIfAborted();
      document.documentElement.dataset.reviewed = 'true';
      return { marked: true };
    },
  },
});
```

Calls travel over a port pinned to the browser document ID where the browser
provides it. The isolated receiver also verifies a fresh document nonce and
checks the extension-supplied sender. Script names resolve to reviewed
callbacks already packaged in the extension. The integrating application
reviews each callback's parameters, effects, output, and response to
cancellation. Callers pass a script name and JSON input.

Top-level navigation, tab close or replacement, `pagehide`, browser
permission removal, timeout, explicit revocation, or peer shutdown ends the
selection. The handle is opaque and tied to the authorized caller. A restored
page needs a fresh selection. The default lease is ten minutes. The
application may shorten it or set it up to thirty minutes using `leaseMs`.
Use `revoke(handle)` for a single selection and `revokeCaller(caller)` when
withdrawing the caller's approval. Both wait for cleanup.

## Operations

| Operation | Input | Result |
| --- | --- | --- |
| `capabilities` | `{}` or `{handle}` | Contract version and available operation names for the given scope |
| `document.describe` | `{handle}` | Exact `origin` and bounded document `title` |
| `script.run` | `{handle, script, input}` | The packaged callback's JSON result |
| `network.install` | `{handle, rule}` | `{rule, installed: true}` |
| `network.remove` | `{handle, rule}` | `{rule, installed: false}` |

A selection returns `{version, handle, tabId, origin, methods}`. The
advertised descriptor identifies the operations built into the extension.
The selection and `capabilities` reply report the subset available for a
particular grant. Calls on expired or revoked handles return `stale`,
unapproved access returns `denied`, and operations unavailable for a grant
return `unsupported`.

Network rules use browser session rules and the `ext-web/workspace` ownership
registry. They require the browser's `declarativeNetRequest` or
`declarativeNetRequestWithHostAccess` permission, the `storage` permission,
and session-rule and regex support. Each entry is an application-reviewed
block rule for an exact path under the selected origin. It binds the scheme,
host, port and path, allows query strings, and targets the selected tab's
configured subresource types. Allocate unique numeric IDs and dedicate a
namespace to this peer in extension-local storage. Rules are retired on
revocation or navigation, and the service removes any owned rules left by an
interrupted background before enabling network operations. The browser
evaluates session rules at tab scope. A subresource request already being
evaluated during navigation or cleanup can see the retiring rule.

## Connect a caller

For another extension, add `selectedExtensionMethods(peer)` to
`createHost`'s methods and configure `admit` for the reviewed extension ID.
Use caller identity `extension:<id>` when selecting its tab. The other
extension invokes `selected.call` with `{version: 'ext.web.selected/v1',
operation, input}` through its existing Ext Web guest.

For a local Ext host, add the `nativeMessaging` manifest permission and
connect the reviewed host from the background.

```js
import { connectSelectedNativePeer } from 'ext-web/selected-native';

const connection = connectSelectedNativePeer({
  runtime: browser.runtime,
  hostName: 'org.example.selected_browser',
  caller,
  methods: ['capabilities', 'document.describe', 'script.run', 'network.install', 'network.remove'],
  peer,
});
```

The browser starts the installed Native Messaging application from a manifest
allowlisting the specific extension. The application publishes the same
contract through the canonical Ext peer and ledger. The Ext client pins the
provider identity and revision and uses a locally provisioned credential for
the reviewed caller. The application strips credentials before passing JSON
to the extension. A native connection closes its caller's selections on
disconnect. Use a separate reviewed connection for each independently
revocable caller. Browser-specific host registration, extension installation
and distribution are adapter-owned.

The [Go bridge and client example](../../examples/plugins/go/selected-browser-peer)
shows how to build the native application and issue calls. The
[browser acceptance example](../../examples/web/selected-browser-peer)
checks the connection in temporary Chrome and Firefox profiles. The browser
protocol references document the host registration formats.
[Chrome Native Messaging](https://developer.chrome.com/docs/extensions/develop/concepts/native-messaging)
and [Firefox Native Messaging](https://developer.mozilla.org/en-US/docs/Mozilla/Add-ons/WebExtensions/Native_messaging)

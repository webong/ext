# App-owned WebView contract

`web.view/v1` is a unary Ext peer capability. The host explicitly registers
each view and supplies its reviewed scripts. The app owns its view lifecycle,
navigation delegate, approved script bodies, and authorization policy.

| Operation | Input | Result |
| --- | --- | --- |
| `view.describe` | `target` | Opaque document `handle`, `scriptIds`, `profiles`, and `futureProfiles` |
| `script.request` | `handle`, `scriptId` | An opaque one-use `grant` after host approval |
| `script.run` | `handle`, `scriptId`, `grant` | A JSON `result` from the registered script |

Run grants are bearer secrets. Each grant applies to one script, registration,
and document. The owner can revoke grants. They expire and become unusable on
navigation, replacement, or unregistering. The caller supplies only the
reviewed script ID. On WKWebView the current-document profile runs in the
main frame's isolated content world and can read or update that frame's DOM.
`futureProfiles` describes the profiles the app may use through its local
SDK. Their configuration stays with the app.

An unknown target returns `not_found`. An obsolete view or document handle
returns `stale_handle`. Denied approvals and unusable grants return `denied`.
Malformed operation envelopes return the Ext protocol's errors. Malformed
operation payloads return `invalid`.

[`wire.json`](wire.json) shows the request and result payloads. The
[macOS reference example](../../../../../examples/web/swift/peer-webview)
exercises them over the same-user socket. The Swift iOS consumer exercises
the same capability using an app-owned transport.

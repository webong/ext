# Selected browser peer acceptance

This example uses two tabs on one loopback origin and a temporary test
extension. Chrome uses its DevTools pipe in a temporary user-data directory.
Firefox uses WebDriver BiDi with a temporary profile. Both profiles and the
test extension are removed when the run ends. The automation driver connects
only to the test browsers.

From the repository root, use Node.js 22 or newer:

```sh
node examples/web/selected-browser-peer/acceptance/run.mjs chrome
node examples/web/selected-browser-peer/acceptance/run.mjs firefox
```

Set `EXT_BROWSER` to an executable path if it differs from the platform's
usual location. Add `--headed` to show the isolated test window. The browser
needs to allow loopback during the run.

Use `--native` to test from an independent Ext host through the browser's
Native Messaging connection. Build the [Go bridge](../../plugins/go/selected-browser-peer)
and export absolute paths to the bridge and the built shared libraries as
`EXT_SELECTED_PEER_BIN`, `EXT_PLEDGE_LIBRARY`, and `EXT_LEDGER_LIBRARY`.
Chrome's manifest is written inside its temporary user-data directory.
For Firefox, also set `EXT_NATIVE_MANIFEST_DIR` to the browser's user-level
Native Messaging manifest directory. The fixture creates and removes a
uniquely named manifest that allows its test extension only. Browser
deployment and registration remain owned by the browser adapters.

The run checks that a reviewed Ext caller can describe the selected document
and invoke a packaged script in it. The other tab on the same origin stays
unchanged. A session rule blocks the selected tab's test request only.
Removing the rule restores that request. Navigation invalidates the old
handle. Explicit revocation ends the local grant, and in native mode the
fixture checks an unapproved credential and revocation on native disconnect.

## Selected video

Install FFmpeg with the VP9 encoder for the generated test video. The same
browser profiles and optional Native Messaging connection are available.

```sh
node examples/web/selected-browser-peer/acceptance/run-video.mjs chrome --native
node examples/web/selected-browser-peer/acceptance/run-video.mjs firefox --native
```

The video run uses a browser-delivered pointer click to enter fullscreen and
the document's Fullscreen API to exit. It checks that a script-generated click
leaves the control armed, that the selected element enters fullscreen, and
that the extension restores playback on exit. It checks the other tab and
tries old video handles after same-ID replacement and top-level navigation.

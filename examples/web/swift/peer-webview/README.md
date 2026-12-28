# App-owned WebView peer on macOS

The fixture uses the Ext Swift package to publish one app-owned `WKWebView`.
It loads a second view with the same markup as a control and keeps both
navigation delegates under app ownership. The only remotely callable script
is the app's reviewed `increment` script. The app receives an approval request
and issues a one-use grant for that script and document.

## Run the macOS acceptance test

On macOS with Xcode, Go, and CMake, run from the Ext checkout.

```sh
scripts/ext-darwin-xcframework.sh --platform macos
scripts/ext-darwin-ledger-xcframework.sh --platform macos
scripts/webview-peer-macos.sh
```

The runner builds the Swift app, an independent Go publisher, and a separate
installed plugin fixture. An Ext Go consumer keeps the installed plugin open
while connecting to the Swift peer through the shared file ledger.

Both hosts use the C peer runtime. The Swift app publishes the WebView
contract and verifies and calls the Go
publisher's `example.embedded/v1` descriptor during the same process lifetime.
The Go consumer selects the exact Swift `web.view/v1` descriptor, requests approval,
and runs `increment`. The fixture reports each view's DOM value so the test
checks the result and control view separately. The test also exercises
denial, replay, same-URL navigation, replacement, unregistering, and detach.
An owner-side command on the fixture's stdin permits one request for the test.
Production apps supply their own approval UI or policy in the Swift closure.

## Integrate the Swift binding

Use `ExtWebWorkspacePeer.AppWebViewHost` to register your view and approved script
bodies by ID, then call `makeService` with your published identity and
authorization policy. On macOS, use `ExtPeer.PeerHost.publish` with the
shared file ledger path. On iOS, supply an authenticated embedding transport
to the same service. Forward main-frame navigation starts and content-process
termination from your existing navigation delegate to `invalidateNavigation`.
Call `unregister` when the view stops being shareable.

See the [embedded host guide](../../../../docs/plugin-interoperability.md#embedded-hosts)
for publication, exact peer selection, and transport requirements.

## macOS verification record

The runner passed on macOS 15.7.8 arm64 with Xcode 16.2 (16C5032a),
Swift 6.0.3, and Go 1.27.1. It built the Swift fixture as
`PeerWebViewFixture` and ran `TestExtAppOwnedWebViewPeer` in the
`tests/crosslang` Go module. The selected view returned `1` after one
approved call and the control stayed at `100`. The test rejected calls
without approval, grant replay, and old handles after navigation,
replacement, and unregistering. Both the local plugin and the Swift app
remained usable after detach, and the independent Go publisher was still
callable after the Swift app withdrew.

## iOS consumer verification

Build the Apple XCFrameworks with their simulator slices, then run the same
contract over an in-process, app-owned test transport on an iOS Simulator.

```sh
scripts/ext-darwin-xcframework.sh --platform ios
scripts/ext-darwin-ledger-xcframework.sh --platform ios
cd pkg/ext-darwin
xcodebuild -scheme Ext-Package -destination 'platform=iOS Simulator,id=<UDID>' \
  -parallel-testing-enabled NO -only-testing:ExtWebWorkspacePeerTests test
```

Both tests passed on an iPhone 16 Pro simulator running iOS 18.3.1. The tests
covered approval, grant expiry and revocation, a same-URL reload, and
document-start/end script timing. Removing the registration left the
app's own scripts and navigation delegate in place.

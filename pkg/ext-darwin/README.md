# Apple SDK

`pkg/ext-darwin` is the Ext SDK for Apple platforms. Its plugin, web, clipboard,
system observation, and network observation libraries are SwiftPM products.

- **Plugin** (`ExtGuest`, `ExtGuestABI`, `ExtHost`, `ExtWasmWebView`, `ExtWasmWamr`, `ExtPackageStore`, `ExtPeer`, `ExtPeerMobile`): author an
  `ext.io.pc/v1` plugin in Swift, and Objective-C through the C headers, on the guest half of the
  shared [C engine](../../lib/pledge/README.md); host a Wasm ABI guest in a web view or in WAMR, or a guest at the other end of a socket the app
  connected, such as one in a virtual machine (`ExtHost`, macOS only);
  keep installed `ext.io/v1` packages in the engine's package store and
  [publish or consume peer capabilities](#embedded-peer-hosts). `ExtPeerMobile` adds mobile
  app-to-app transports (encrypted `#ext=` Universal Link handoff, App Group ledger and compact
  Unix-domain socket server/client, mutual-auth paired loopback sessions, policy-driven peer
  selection, and introductions through a directory app, `PeerDirectory`
  ([`ext.peer.directory/v1`](../../docs/peer-directory.md)); see [mobile peers](../../docs/adr-mobile-peers.md)).
- **Web** (`ExtWeb`, `ExtWebKit`, `ExtWebWorkspacePeer`): the cookie, userscript and bookmarklet rules of [`src/ctx/web`](../../src/ctx/web/docs/OVERVIEW.md),
  in Swift, run against the same fixtures as Go, plus the native `WKWebView` workspace and peer host. The code is `pkg/ext-darwin/web`; this package ships it. See Web rules.
- **System, actions, intelligence and network** (`ExtClipboard`, `ExtSurface`, `ExtHostResources`, `ExtShare`, `ExtPrivilege`, [`ExtTerminal`](act/terminal/README.md), `ExtAudio`, `ExtAudioPeer`, `ExtMediaPeer`, `ExtAppleEventPeer`, `ExtPointerPeer`, `ExtML`, `ExtNetwork`): Apple-native clipboard, display/window/accessibility observation, host resources, share/keyboard extensions, privilege elevation, programs in pseudo-terminals (macOS), audio/media, typed Apple Events and pointer peers, Core ML model support, and local network observation.

`ExtWeb` lives in [`pkg/ext-darwin/web`](web/README.md) and imports nothing of the plugin code or
the engine. An app that uses only `ExtWeb` links no engine code; it still resolves the package, whose manifest
declares the engine's binary target.

The plugin part covers both halves for an app. Authoring a guest binds the engine, which does the
strict JSON parsing, request validation against the descriptor, deadlines and error sanitizing; a Swift
author supplies a descriptor and a handler. Hosting is the second half: a Wasm ABI guest in a
hidden web view (see below), the first route of [the mobile decision](../../docs/adr-mobile-wasm.md),
or in-process on the interpreter of [`lib/pledge/wamr`](../../lib/pledge/wamr/README.md) (the optional
`ExtWasmWamr`, see Hosting a plugin in WAMR). iOS cannot spawn processes, so a host cannot use the
engine's subprocess backend.

## Writing a plugin

```swift
import ExtGuestABI
import ExtGuest
import Foundation

let descriptor = Descriptor(
    identity: Identity(id: "com.example/greeter", revision: "1"),
    contracts: [Contract(name: "example.greeter", version: "v1",
                         operations: [Operation(name: "greet")])])

func handle(_ call: Call) throws -> Data {
    struct Input: Decodable { var name: String }
    let input = try call.decodePayload(Input.self)
    if input.name.isEmpty {
        throw RemoteError(code: "invalid_name", message: "name is required")
    }
    return Data(#"{"greeting":"hello \#(input.name)"}"#.utf8)
}

@_cdecl("ext_pledge_guest_factory")
public func ext_pledge_guest_factory() -> UnsafeMutableRawPointer? {
    exportGuest { try Guest(descriptor: descriptor, handler: handle) }
}
```

Build it as a `.library(type: .dynamic, ...)` product that depends on
`ExtGuest` and `ExtGuestABI`. The library then exports the four
`ext_pledge_guest_*` symbols of [`ext_pledge_guest.h`](../../lib/pledge/include/ext_pledge_guest.h), so any
`pkg/ext-go/cengine/cguest/backend` host can load it. Forgetting `ext_pledge_guest_factory` is a
link error, not a run-time surprise.

Use `ExtGuest` alone, with `Guest.invoke`, to run a guest inside a process
that has its own transport.

- A handler returns one JSON value. `Call.payload` is the request payload exactly
  as sent, so numbers keep their original text; `decodePayload` is a convenience.
- Throw `RemoteError` for a failure callers may see. Any other thrown error is
  private and becomes a generic `operation_failed`.
- **A handler must not trap** (`fatalError`, out-of-range index, forced unwrap):
  nothing can recover a crashed process. Long loops call `Call.checkDeadline()`.

## Web rules

`ExtWeb` is the iOS module of [`src/ctx/web`](../../src/ctx/web/docs/OVERVIEW.md): the cookie, userscript and bookmarklet
rules in Swift, with no dependency on the plugin code or the engine. Its code, its tests and its usage are in
[`pkg/ext-darwin/web`](web/README.md); `Sources/ExtWeb` here is a link to it, so an app that adds this
package gets the `ExtWeb` product beside the plugin ones, and `scripts/ext-darwin-release.sh` stages a real copy.

```swift
import ExtWeb

let site = try parseSite("https://Example.com:8443/a?b=1")
try CookieRules.validate(Cookie(name: "sid", value: token, domain: ".example.com", path: "/", secure: true))
let url = try Bookmarklet.encode("alert(document.title)")
```

```sh
scripts/web-ios.sh            # swift test of pkg/ext-darwin/web; needs Swift, not the engine xcframework
```

## Clipboard

`ExtClipboard` ships the bounded clipboard values and caller-owned Apple native
binding from [`act/clipboard`](act/clipboard). It supports macOS
and iOS, requires an explicit format and byte policy, and performs no remote
routing or approval UI.
The macOS release also publishes the sealed `system.clipboard.macos` Ext
resource guest so an Ext host can authorize and invoke those operations.

`ExtAppleEventPeer` publishes owner-configured typed Apple Event commands to
an exact running macOS application. It reuses `ExtPeer` and `ExtSurface`;
the app owns Automation consent and command approval. See
[the integration guide](APPLE_EVENT_PEER.md) and the
[versioned contract](../../src/ctx/system/service/appleevent/README.md).

`ExtPointerPeer` exposes explicit display-scoped pointer sessions through
`ExtPeer`. The owner grants the display, operations and lease separately
from selected-window input, and closes the host on owner disconnect. Native
sessions live in `ExtSurface`; the macOS release also ships the sealed
`system.pointer.macos` provider. See the
[versioned pointer contract](../../src/ctx/system/capture/pointer/README.md).

## Hosting a guest over a socket

On macOS, `ExtHost` runs the engine's host on a stream socket the app connected, such as a virtual machine's
vsock. The host takes the socket over once it is made, and closing the host ends a waiting call.

```swift
import ExtHost

let host = try SocketHost(socket: descriptor, ownClock: true) { guest in approved(guest) }
try host.start(timeoutMS: 5_000)
let answer = try host.call(contract: "example.greeter", version: "v1", operation: "greet",
                           payload: Data(#"{"name":"Ada"}"#.utf8), timeoutMS: 5_000)
```

The engine authenticates nobody: the closure sees the guest's own descriptor before any call and
decides. `ownClock` is for a guest whose clock is not this machine's.

A guest's event streams (`ext.stream/v2`, [event streams](../../docs/adr-event-streams.md)) are read through
the engine too, which holds the position, checks that no item is missing, waits for the guest's signals and
repeats what was lost:

```swift
let stream = try host.openStream(parameters: Data(#"{"path":"build.log"}"#.utf8))
while true {
    let batch = try stream.read()                 // waits; each item is its seq and its value as JSON
    try store(batch.items)
    if let last = batch.items.last { try stream.acknowledge(last.seq) }
    if batch.state != .running { break }          // done, stopped or failed(code:message:)
}
try stream.close()                                // has the guest forget it
```

`send(_:)` gives the work one JSON value and `stop()` asks it to end; another thread may do so while one reads.
`position()` is what `SocketHost.resumeStream(at:)` takes to read on, in this session or a later one.

## System observation

`ExtSurface` ships the local display and window observation model from
[`src/ctx/system/capture/surface`](act/capture/surface). It also observes read-only native UI
structure and accessibility/screen-recording permission state. macOS reports the
focused accessible application and visible desktop windows; iOS reports only the
calling application's views and windows. Text is opt-in. Neither binding exposes
native handles, captures pixels, sends input, prompts, opens settings, or routes remotely.

### Share and keyboard extensions

`ExtShare` ships the bounded share model from
[`act/share`](act/share) and its iOS bindings:
`ShareExtensionLoader` normalizes `NSExtensionItem` text, links, and file
attachments, and `KeyboardEditor` reads selection and context, inserts and
deletes text, submits the editor action, and advances keyboards. Attachment
storage requires a caller-configured `ShareAttachmentSink`; `AppGroupAttachmentSink`
takes an explicit app-group identifier. The library supplies no extension
registry, capability inbox, event schema, projected action, app launch, or
application identifier.

### Host resources and audio playback

`ExtHostResources` binds the C ledger's bounded host-resource observation (memory, storage, power, container state)
through [its Swift target](Sources/ExtHostResources) and `CExtLedger.xcframework`; `ExtAudio` ships bounded PCM
playback from [`act/capture/audio`](act/capture/audio). Each is its own SwiftPM
product, built from the package that owns it.

## Network observation

`ExtNetwork` ([`net`](net/README.md)) ships the bounded local interface and
assigned-address observation of `ext.system.network/v1`, held to
[its fixtures](../../tests/fixtures/system/network/v1). On macOS, route-table and DNS
resolver observation read the kernel routing MIB and SystemConfiguration
(`SCDynamicStoreCopyMultiple`) directly with bounded parsing and no
subprocesses; DNS is reported as partial because public service state does not
represent the complete supplemental resolver policy. On iOS, route-table and
resolver collection report `unsupported` because public APIs do not expose them
to apps. It performs no lookup, opens no connection, and provides no remote
discovery or routing service.

## Hosting a plugin in a web view

`ExtWasmWebView` runs a Wasm ABI guest ([the ABI](../../docs/wasm-abi.md))
in a hidden `WKWebView`, the phone's own web engine. This is the first route of
[the mobile decision](../../docs/adr-mobile-wasm.md), with `restricted` isolation: no
network, files or process, but the browser's rules and not a capability sandbox.

```swift
let host = WebViewPluginHost(module: guestBytes)   // uses the embedded page shim
try await host.start()
let descriptor = try await host.handshake(deadline: Date().addingTimeInterval(10))
let response = try await host.invoke(requestJSON, timeout: 10)
host.close()
```

- The page API is [`window.ext.host`](../../docs/web-engine.md) of `src/ctx/web/engine/bundle`. The
  host registers a script message handler named `ext` and delivers frames with
  `window.ext.host._deliver`; `ext.io.pc/v1` frames pass through as strings.
- A running WebAssembly call cannot be interrupted. A call that overruns its timeout
  destroys the web view, and the host is then closed.
- It is main-actor code. One host runs one plugin, one call at a time.
- The page shim and the page glue are embedded in the package
  (`GeneratedAssets.swift`), generated by `scripts/plugin-mobile-assets.sh` from
  `src/ctx/web/engine/bundle/shim.js` and `pkg/ext-go/core/wasm/wasm-abi.js`, the same sources the
  Android host embeds. `bridge:` is optional; pass a newer shim to override. The script's
  `--check` fails when a generated copy is stale.

Tested on macOS and in the iOS Simulator, not on a physical device. Set
`EXT_RUST_WASM_GUEST` to the Rust shared example built for `wasm32-wasip1`
(`scripts/plugin-crosslang.sh` builds it); the tests skip without it.

## Hosting a plugin in WAMR (optional)

`ExtWasmWamr` is the in-process fallback for a Wasm ABI guest when a web view is not wanted: a
`WamrPluginHost` runs it on WAMR's interpreter (no JIT or AOT, which iOS forbids) through
the engine's host half. It is built only when `Frameworks/CExtWamr.xcframework` exists, so
the default package stays free of it.

```swift
let host = try WamrPluginHost(module: guestBytes, descriptor: descriptor,
                              verify: { _ in true }, authorize: { _ in true })
try host.start(timeout: 10)
let response = try host.invoke(requestJSON, timeout: 10)
host.close()
```

- The host enforces the request deadline, a linear-memory cap and an optional
  instruction budget; a guest that overruns, traps or exhausts either ends the instance.
- `WamrPluginHost.descriptor(of:)` reads a module's descriptor before it is trusted.
- A Wasm ABI guest may call its host (`ext_pledge.reverse`, [the Wasm ABI](../../docs/wasm-abi.md#calling-the-host)).
  `host.serve(authorize:handle:)`, before `start`, offers it the operations its descriptor
  lists under `reverse`: the hooks get the Request JSON on the thread inside `invoke` or
  `call(contract:version:operation:payload:)`, and `handle` returns `.payload` or
  `.publicError`. Without services the Wasm ABI guest is told `reverse_unavailable`.
- `WamrRegistry` composes Wasm ABI guests: `host.attach(registry, authorize:)` (in place of `serve`)
  makes a host a source whose Wasm ABI guest's reverse calls are served by forward calls to the hosts
  `registry.register(name:version:host:)` names, along the edges `route(from:...)` declares;
  undeclared edges are `reverse_undeclared`, unregistered targets `reverse_unavailable`, and a
  call that would re-enter a host on its call chain `denied`. A host keeps the registries it
  uses alive and leaves them when it is released.
- On macOS, WAMR shares the host engine already linked by `CExtPledge`.
  On iOS, `CExtWamr` supplies the additional host objects it needs.
  `scripts/ext-darwin-wamr-xcframework.sh` fetches WAMR at the pinned commit
  (`scripts/plugin-wamr-source.sh`) and builds the macOS, iOS and Simulator slices, or one
  platform's with `--platform ios|macos`
  (about 0.5 to 0.9 MB each). `CExtPledge.xcframework` declares the `CExtWamr` module and
  header, because two xcframeworks cannot ship the same header or module map. WAMR's
  license is written to `Frameworks/WAMR-LICENSE` and must ship with any binary linking it.
- `scripts/ext-darwin-wamr.sh` builds it and runs the tests on macOS.

## Building and testing

```sh
scripts/ext-darwin-xcframework.sh     # macOS, iOS and iOS Simulator slices (--platform ios|macos: one platform's)
scripts/ext-darwin-ledger-xcframework.sh
swift test --package-path pkg/ext-darwin
scripts/peer-cases-macos.sh --jobs 4  # shared Swift and Go peer cases
xcodebuild test -scheme Ext-Package \
  -destination 'platform=iOS Simulator,name=iPhone 16 Pro'   # in pkg/ext-darwin
scripts/web-ios.sh                    # just ExtWeb (pkg/ext-darwin/web), without the xcframework
```

`scripts/ext-darwin-xcframework.sh` builds the canonical C host, guest and store
on macOS and the guest core and store on iOS. It writes the untracked
`Frameworks/CExtPledge.xcframework` with `yyjson-LICENSE` and `miniz-LICENSE` beside it. `ExtConformanceFixture`
is the shared `ext.conformance/v1` fixture. `scripts/plugin-crosslang.sh` loads
its dynamic library through the Go `cshared` host, with the same suite that checks
Rust and Zig, and requires it on macOS.

## Report progress and call the host

A guest process can report progress while a call runs and call back into its host, over `JSONLine`
(not the C ABI that `ExtGuestABI` exports, not a Wasm ABI guest, and not `Guest.invoke` on its
own: those have no frame channel, so reporting is `unsupported` there and a call has no reverse caller).
An operation that reports is declared with `Operation.reporting(_:)`; the host operations a guest may call
are the descriptor's `reverse` list.

```swift
let descriptor = Descriptor(
    identity: Identity(id: "com.example/signer", revision: "1"),
    contracts: [Contract(name: "example.signer", version: "v1", operations: [.reporting("sign")])],
    reverse: [Contract(name: "host.svc", version: "v1", operations: [Operation(name: "sign")])])

let guest = try Guest(descriptor: descriptor) { call in
    // Events reach the host in order, before the result. `.dropped` is routine: the rate limit the
    // host set dropped it and counts it for the next event that passes.
    _ = try call.progress(.log("starting"))
    _ = try call.progress(.fraction(1, of: 3))
    // The host's refusal or error comes back as a RemoteError with its code (denied, busy,
    // too_large, expired, ...).
    return try call.reverse!.call(ContractRef(name: "host.svc", version: "v1"), "sign", payload: call.payloadMember("payload"))
}
try JSONLine.serveStandardIO(guest)    // or JSONLine.serve(guest, input: fd, output: fd) over your own pipes
```

`Call.progress` throws a `FrameError` whose `code` is `unsupported` (the operation did not declare progress,
the host asked for no events, or there is no frame channel: stop reporting), `invalid` (the event breaks the
rules; nothing is sent) or `closed` (the call is over or the connection ended). `Call.progressLimits` is the
rate the host set, and `ProgressEvent.split` cuts a long line into events that each fit. The event type is
`ProgressEvent` because Foundation already has a `Progress`.

`JSONLine` reads its input on a thread of its own, so a handler may have several reverse calls outstanding
(from several threads) and `Call.sessionReverse` is a caller that background work keeps after the call
returned; `ReverseCaller.call` waits for the answer until the call's deadline (30 seconds for the session's),
or the `timeout` given. A handler can poll `Call.connectionEnded` to stop early. `Call.reverse` and
`Call.sessionReverse` are nil, and `progress` fails with `unsupported`, when the guest is invoked directly.

A frame the host may not send (a second request while a call is in flight, an unknown frame, an answer to a
request that was never made, a malformed answer) ends the session: `JSONLine.serve` throws
`JSONLineError.protocolViolation`, and the call in flight is not answered. When the input ends, the call in
flight is answered and the session ends; a reverse call still waiting fails with `closed`. One request may
follow the hello without waiting for its answer. The engine validates the descriptor and each request;
`Frames` judges the frames the guest writes and reads by the Go contract's rules, which `FramesFixtureTests`
reproduces from the shared fixtures (`lib/pledge/testdata/v1`), and `RouterTests` covers the router on pipes.
`ExtFramesGuest` is the frames conformance guest of
[docs/plugin-guest-frames.md](../../docs/plugin-guest-frames.md); `scripts/plugin-crosslang.sh` runs it
through the Go session and the C engine on macOS. It is a process, so it runs on macOS, not on iOS, which
cannot spawn one: on iOS the transport is whatever pipes the app opens.

## Event streams

`EventStreams` serves `ext.stream/v2` ([event streams](../../docs/adr-event-streams.md)): work that outlives
one call, whose items are numbered and kept until the host acknowledges them, and that takes input and a stop
from the host.

```swift
let streams = try EventStreams { call, parameters in       // a RemoteError reaches the host
    let child = try start(parameters)
    return { stream in                                     // on a thread of its own
        stream.onStop { child.terminate() }
        for line in child.lines { try stream.write(line) } // waits while the host is behind
    }
}
let guest = try Guest(descriptor: Descriptor(
    identity: identity, contracts: [EventStreams.contract, other], reverse: [EventStreams.signal])
) { call in
    if streams.serves(call) { return try streams.handle(call) }
    ...
}
```

`stream.input()` waits for the next value the host sends; `write` and `input` take a `timeout`. An
`EventStream` may be used from several threads. The stream ends when the work returns: `done`, `stopped` if the
host asked, or `failed`. A `RemoteError` reaches the host as it is; of any other error it sees only that the
work failed. `EventStreamError.closed` and `.stopped`, which `write` and `input` throw, are no failure.
`close(timeout:)` closes the streams and waits for their work, as releasing the last reference does.

The rules are the engine's. Over `JSONLine` the guest signals the host when a stream has something, through
`EventStreams.signal`; on a transport with no frames the host waits in the guest instead. The guest side works
on iOS and macOS; reading a guest's streams needs the engine's host, which only macOS has.

## Data endpoints

`Endpoint.check(_:)` and `Endpoint.validate(_:policy:)` run the engine's rules for the
loopback endpoint a host hands a plugin (see `lib/pledge/services.md`): a plugin checks
what it receives before dialing, a host validates what it grants. A refusal is an
`EndpointError` (`invalid`, `denied` or `expired`) and never carries the endpoint, which
is a credential.

## Package store

`ExtPackageStore` binds the engine's package store (`ext_store_*` and `ext_layered_*` in
[`ext_pledge_host.h`](../../lib/pledge/include/ext_pledge_host.h)), the one the Go, Rust, Node and Zig bindings use:
install, upgrade, replace, remove and load reviewed `ext.io/v1` packages under a root the app
supplies. A package is its `plugin.json` and the artifacts it lists, in a directory named by the package
id with `/` written `%2f`. The store copies and re-verifies content; it never runs it or grants authority,
and it has no default location.

```swift
import ExtPackageStore

let store = try PackageStore(root: packagesDirectory.path)   // need not exist yet
try store.withWriter(home: extHome) { store in
    let manifest = try store.install(downloaded.path)             // plugin.json, byte for byte
    do {
        try store.upgrade(newer.path)                             // same id and contracts, a new revision
    } catch PackageStoreError.mismatch {
        // the id or the contracts changed; replace(_:) takes any contracts
    }
    let ids = try store.ids()                                     // ["com.example/greeter"]
    let verified = try store.load("com.example/greeter")          // reads and verifies, returns plugin.json
}

// Read several roots as one, highest first. It never writes.
let view = try LayeredPackageStore(roots: [userRoot.path, systemRoot.path])
let served = try view.load("com.example/greeter")             // ServedPackage(manifest:, layer:)
```

- A missing root is an empty store, and asking never creates it; the first install makes it, owner-only.
  `install` never replaces an installed id (`exists`), `upgrade` keeps the previous installation through any
  failure, and the one option is `preserveExecutable:` (keep the execute bit of a file artifact;
  entrypoints and files in trees always keep it).
- A failure is a `PackageStoreError` and never text: `invalid` (not a package, id or directory, an artifact
  over a limit, a root set the view refuses), `mismatch` (a digest that differs, a directory that is not what
  its name says, an upgrade that changes the id or contracts), `denied` (a package the caller has not
  reviewed), `unsupported` (a package that does not serve the contract or has no entrypoint that fits),
  `notFound`, `exists`, `missing` (a source, manifest or artifact that is not there), `io`, and `engine(_:)`
  for any other status.
  `PackageStoreError(status:)` names the `status` of a `verify` entry.
- `list()`, `verify()` and `listUnverified()` are the whole-root reports and return the engine's JSON as
  `Data`, as `load` returns `plugin.json`, because `manifest` is an embedded `plugin.json` that the caller
  decodes with its own types: `list` is `[{id, directory, layer, manifest}]`, `verify` is
  `[{id, directory, layer, status}]` (it does not stop at a bad entry), and `listUnverified` is
  `{"packages": [...], "problems": [...]}`, read from manifests alone, so **unverified**: do not launch or
  trust it as it stands. `layer` is 0 for a store and the position of the root in a view.
- `resolveEntrypoint(id:contract:version:protocol:reviewedDigest:os:arch:)` is the discovery of what a
  reviewed package runs. It reads and verifies the whole package, requires that it serves the exact contract
  name and version, compares its directory digest with `reviewedDigest` (lowercase hex, as recorded at review;
  an empty or changed one is `denied`, so an installed package is never trusted for being installed) and
  returns the `ResolvedEntrypoint` (`name`, `artifact`, `path` under the store, `digest`) of the best `argv`
  entrypoint that lists the protocol. `os` and `arch` are Go's `GOOS` and `GOARCH` names; nil is the platform
  the engine was built for. Nothing is run.
- In a view an id is served from the first root that holds it, a shadowed copy in a lower root is never
  read, and a damaged winner fails closed instead of falling back to the copy below. A repeated, empty or
  missing set of roots, or the same root spelled two ways, is `invalid`.
- `PackageStoreLimits` (zero takes the default: 4 GiB per artifact, 250000 files and 16 GiB per tree, and
  512 MiB per archive) bound what `install`, `upgrade`, `replace` and `installArchive` copy. One store serializes its own calls; several processes
  mutating one root coordinate through `withWriter(home:)` or `PackageWriter`.
- Archive install: see below.
- The store verifies bytes, never who published them (trust is separate, `ext_trust_*`), and the app must
  keep the root out of reach of other writers. The store spawns nothing and
  ships in every slice of `CExtPledge`. The tests run
  on macOS and in the iOS Simulator, not on a physical device. What an app may run from a package is
  still the policy below.

Use a writer scope across the complete read/check/update operation:

```swift
try store.withWriter(home: extHome) { locked in
    try locked.install(source)
    // Update associated approvals under the same lock.
}
```

`PackageWriter(home:)` supports operations spanning multiple stores; call `close()`
explicitly to observe release errors. Deinitialization releases as a fallback.
Pass `EXT_HOME`, not its package-store directory. Contention throws `.exists`
immediately. Closing twice is harmless; a replaced lock throws `.mismatch` and
is preserved. Abrupt termination leaves the lock; stale locks are never removed
by age. The callback scope releases on thrown errors.

### Install from an archive

`installArchive(_:sha256:id:preserveExecutable:)` installs the package in a zip, a gzip-compressed tar or a
plain tar (told apart by content), or upgrades the installed package of the same id to it. The archive must
have the pinned SHA-256, checked before anything is extracted; with `id:` it must hold that package. Only
directories and regular files are extracted, under the store's limits (`maxArchiveBytes` bounds the file),
and the result is verified against its manifest like any install. A successful install leaves a receipt,
`receipt(_:)` (`ArchiveReceipt`: `id`, `revision`, `artifactSHA256`); when the receipt names the same
digest and the installed revision and the package still verifies, the archive is not opened again. A link,
an escaping, absolute, case-duplicate or Windows-unsafe path, a zip64 archive and an archive over a limit are
`invalid`; another digest or package is `mismatch`; zstd, xz and bzip2 are `unsupported`.

`ArchiveDownloader` fetches the archive over HTTPS with `URLSession`, under the rules every binding follows
([`download-cases.json`](../../lib/pledge/testdata/v1/download-cases.json)): `https` with a host and without
user information or a fragment at every hop, at most five redirects, `Authorization`, `Cookie` and `Referer`
removed on redirect (and no cookies of the session's own), the body bounded whatever `Content-Length` says,
and a new owner-only file that a failed download removes. Failures are `ArchiveDownloadError`: `invalid`
for a refusal by the rules, `status`, `transport`, `io` and `store`.

```swift
let writer = try PackageWriter(home: extHome)
defer { try? writer.close() }                           // also release if the async call throws
let downloader = ArchiveDownloader()                     // system trust; serverTrust: for a private CA
try await downloader.install(URL(string: "https://example.com/greeter-1.2.0.tar.gz")!,
                             sha256: pinnedDigest, id: "com.example/greeter", into: store)
let receipt = try store.receipt("com.example/greeter")  // revision and artifactSHA256
try writer.close()
```

```sh
swift test --package-path pkg/ext-darwin --filter ExtPackageStoreTests
```

`ArchiveCasesTests` runs every case of `lib/pledge/testdata/v1/archive-cases.json`, and `DownloadCasesTests`
every case of `download-cases.json` against a local Network.framework TLS server, whose test identity is
imported in memory (macOS 15 or iOS 18; the test skips before).

## Platform and policy limits

Apple's App Store rule 2.5.2 and Google Play policy forbid downloading executable
code, so a native plugin must ship inside the signed app bundle. Third-party
plugins that arrive after release need an interpreter, such as the WASM backend.

## Distribution

Two packages are released from these sources, one per platform, each with its own GitHub release
and its own distribution branch:

| Package | Platforms | Release tag | Branch | Tag on the branch |
| --- | --- | --- | --- | --- |
| `ext-ios` | iOS 13, iOS Simulator | `ext-ios-vX.Y.Z` | `dist/ext-ios` | `X.Y.Z` |
| `ext-macos` | macOS 12 | `ext-macos-vX.Y.Z` | `dist/ext-macos` | `ext-macos-X.Y.Z` |

The tags are dash forms, not Go module tags (see [module versioning](../../docs/module-versioning.md)).
Both are made by [`.github/workflows/release.yml`](../../.github/workflows/release.yml) (packages `ext-ios`
and `ext-macos`), which stages a release with `scripts/ext-darwin-release.sh --platform ios|macos --with-wamr`,
tests the platform it ships (ext-ios in an iOS Simulator; ext-macos with the web checks and the Swift
tests on the macOS host), and only then publishes. Each release carries:

- `CExtPledge.xcframework.zip`, the guest core and package store on all platforms
  plus the host engine on macOS. It compiles in the engine's vendored yyjson parser and miniz
  inflate decoder (both MIT); their licenses are staged as `yyjson-LICENSE` and `miniz-LICENSE` beside the
  archive and the package carries them in `LICENSES/`;
- `CExtWamr.xcframework.zip` and `WAMR-LICENSE`, the optional WAMR host, with the same slices. WAMR is
  Apache-2.0 with the LLVM exception; its license must ship with any binary that links it, and the package
  carries it in `LICENSES/`;
- `ext-ios-X.Y.Z-package.tar.gz` or `ext-macos-X.Y.Z-package.tar.gz`, the staged Swift package: a release
  manifest that declares only its platform (`.iOS(.v13)` or `.macOS(.v12)`) and whose binary targets point at
  that release's two archives by URL and checksum, the Swift sources, the README and the licenses;
- `checksums.txt` (SHA-256) and a build-provenance attestation for every file.

ext-macos also carries the `ExtFramesGuest` executable, a JSON-line guest a host starts as a process; iOS
cannot spawn processes, so ext-ios leaves it out. The other products are in both.

Verify a download with `shasum -a 256 -c checksums.txt` and
`gh attestation verify <file> --repo webong/ext`.

**SwiftPM needs a repository root.** It resolves a package from the root of a tagged commit, and only
from tags that parse as semver, which this monorepo's root and its `ext-ios-vX.Y.Z` tags are not. So the
manifest in this directory is for development against the local xcframework (it declares macOS and iOS),
and a consumer resolves a staged package from a `dist/` branch of this repository. The workflow's last job
puts the package there once the release exists (the manifest's binary targets are the release's assets), as
one commit on top of the previous release, and tags it. It pushes with the workflow's own token, so nothing
has to be configured. The branches are written only by that job and are never merged into `main`; see
[distribution branches](../../docs/module-versioning.md#distribution-branches). A release made before
`dist/ext-ios` existed (`ext-ios-v0.1.0`) has no `X.Y.Z` tag: an app takes its package from
`ext-ios-0.1.0-package.tar.gz`, or from the next release.

An iOS app resolves ext-ios by version:

```swift
.package(url: "https://github.com/webong/ext", from: "0.2.0")
// and depends on the products it uses: ExtWeb, ExtGuest, ExtGuestABI, ExtPackageStore, ExtWasmWebView, ExtWasmWamr
```

**A macOS app pins ext-macos by branch or revision, not by version.** Git tags are repository-wide and
the bare `X.Y.Z` tags already belong to `dist/ext-ios`, so `dist/ext-macos` is tagged `ext-macos-X.Y.Z`,
which SwiftPM cannot read as a version. `from:`, `exact:` and version ranges do not work for ext-macos.
Pin the commit that the `ext-macos-X.Y.Z` tag names, which `Package.resolved` keeps fixed:

```swift
.package(url: "https://github.com/webong/ext", revision: "<the commit of ext-macos-X.Y.Z>")
// or follow the newest release:
.package(url: "https://github.com/webong/ext", branch: "dist/ext-macos")
```

`git ls-remote https://github.com/webong/ext refs/tags/ext-macos-X.Y.Z` prints that commit. A package
that depends on a branch or revision cannot itself be depended on by version from another package; that is a
SwiftPM rule.

**One app, one of the two.** Both packages export the same module names (`ExtWeb`, `ExtSurface`,
`ExtGuest`, ...), and SwiftPM refuses two packages that define the same module, so an app cannot depend
on both. A multiplatform app (iOS and macOS targets in one project) picks one of them for the targets it
covers, or depends on this directory, the development package, from source: it declares both platforms but
needs the xcframeworks built locally (`scripts/ext-darwin-xcframework.sh`).

The archives are not byte-reproducible, so their checksums change with every run: the manifest and
the archives always come from the same run. `scripts/ext-darwin-release.sh --platform ios|macos [--with-wamr] <version>`
stages the same pieces locally under `dist/ext-<platform>-<version>/` and checks that the staged package
builds against the archives (`swift build` for macOS, `xcodebuild` for iOS and the Simulator); it publishes
nothing. It leaves that platform's xcframeworks in `Frameworks/`; run `scripts/ext-darwin-xcframework.sh`
without `--platform` to get every slice back. Without `--with-wamr` the package carries neither the
`ExtWasmWamr` product nor its sources.

## Objective-C

The Swift SDK is usable from Objective-C through `EXT*` classes, so an Objective-C
plugin needs no Swift code of its own:

- `EXTGuest` authors a plugin: `initWithIdentifier:revision:contractName:contractVersion:operations:error:handler:`
  takes a block that returns the payload JSON, or returns `nil` and sets its error.
  `+[EXTGuest remoteErrorWithCode:message:retryAfterMilliseconds:]` makes a public error;
  any other error is private. `EXTCall` is what the block receives.
- `EXTPluginExport` is the C ABI hook. Define `ext_pledge_guest_factory` as
  `return [EXTPluginExport retainedPointerFor:MakeGuest()];` and the plugin exports the
  four `ext_pledge_guest_*` symbols.
- `EXTWebViewPluginHost` hosts a Wasm ABI guest in a web view, with completion blocks.

`scripts/ext-darwin-objc.sh` compiles and runs an Objective-C program
(`Tests/ObjC/main.m`) that uses all three and calls the C ABI directly; it passes on
macOS. It is not run in the iOS Simulator.

## Related

- [Evaluator adapters](../../docs/evaluator-adapters.md) are adapters that run programs
  (`jvm`, `wasm`, `evm`, `php`). They are a different thing from this SDK, which binds the
  shared plugin engine, `lib/pledge`; the page explains the two senses of
  "engine".
- [The web engine](../../docs/web-engine.md) runs web content in a browser the host
  chooses, including the iOS Simulator and Android devices. It does not author plugins.
- A WASM interpreter reachable from the C engine exists as the optional WAMR host
  (`lib/pledge/wamr`, `ExtWasmWamr` here), built for and run on the iOS Simulator; it has not
  run on a physical device. `pkg/ext-go/wasm/runtime`, which uses Go and wazero, is the separate Go route; its contract stays in `pkg/ext-go/core/wasm`.
- [`src/ctx/web`](../../src/ctx/web/docs/OVERVIEW.md) is the Go home of the rules `ExtWeb` ports.

## Browser workspace

The `ExtWebKit` product exposes the native browser workspace owned by
[`pkg/ext-darwin/web`](web/WORKSPACE.md). It uses `ExtWeb` for reviewed
userscript validation and document-start replay, with navigation/state callbacks
and caller-selected WebKit storage. It has no dependency on the plugin engine.
Its source link is materialized by the existing release staging step.

## Embedded peer hosts

On macOS, create `ExtPeer.PeerHost(ledgerPath:)` with the absolute path
of the shared file ledger. The C engine owns discovery, same-user socket
authentication, leases, handshake verification and exchange deadlines.
Swift forwards directory events to the packaged C ledger. Apps need no
separate shared library or background process.

Publish a `PeerService` with its descriptor, authorization closure and handler.
Keep the returned `PeerPublication` alive while serving. A consumer passes the
exact identity, contract, allowed operations and reviewed descriptor to
`connect`. Close a consumer session to detach, or call `withdraw()` on a
publication to release its lease. Cancellation of one call leaves other calls
and the publication live. Async handlers should honor task cancellation and
`Call.checkDeadline()` across suspension points.

Hosts that manage their own event loop can use `LivePeer` directly. Its
`start`, `status`, `events`, `answer`, `stop` and `close` methods expose the
[native peer interface](../../docs/live-peer-native-interface.md). The
[shared cases](../../lib/pledge/testdata/v1/peer-cases.md) exercise this API
in both roles.

`ExtWebWorkspacePeer.AppWebViewHost` exposes the reviewed script IDs for a specific
view the app registers. The app keeps its `WKWebView` and delegate, supplies the
approval policy, and forwards navigation and renderer invalidation. The peer
uses one-use, document-bound grants. For iOS 14 and later, connect
`PeerService.descriptorJSON()` and `invoke(_:)` to an app-authenticated transport.

See the [peer guide](../../docs/plugin-interoperability.md#embedded-hosts) and
the [macOS fixture](../../examples/web/swift/peer-webview).

# Mobile peers: two apps

Two apps, on each platform, that talk to each other over Ext's [mobile peer transports](../../docs/adr-mobile-peers.md),
built against the SDK the way an application builds against it.

## Android

`android/` holds two apps signed by one developer, and one app of another vendor, signed with a key
of its own:

- **`provider`** (`dev.ext.peers.provider`) serves `example.echo/v1` from `EchoPeerService`, an
  exported bound service built on `ExtBinderPeerService`. It admits callers signed with its own
  certificate, and Android tells it who the caller is: `PeerCaller` is derived from the caller's uid,
  never from what the caller sends. It also serves apps of other vendors through the user's service
  (`Wake`): opening it registers its key and push token there, and when a push wakes it
  (`WakeReceiver`, where an app with Firebase has `FirebaseMessagingService`) it answers the sealed
  requests waiting in its inbox (`HandoffPeer.Responder.handleSealedRequest`, with a replay cache in
  a file, since each wake may be a new process).
- **`caller`** (`dev.ext.peers.caller`) does what any caller does, in `EchoCaller`:
  1. It discovers the services that answer `io.ext.action.PEER_V1`. Its manifest declares that
     action in `<queries>`, which is what makes them visible.
  2. It pins each one to a certificate it trusts and connects.
  3. It records a `MobilePeerBinding` from the descriptor and what Android verified.
  4. It lets `mobile.peer.select` choose.
  5. It calls the provider.
- **`visitor`** (`dev.other.visitor`) is another vendor's app, which the provider's certificate
  check would turn away. It knows the provider only through the user's service, in `Visitor`:
  1. it gets the provider's key from the service;
  2. it seals a request to that key and leaves it in the provider's inbox, and the service wakes
     the provider with a push;
  3. it waits up to 25 seconds for the sealed answer to reach its own inbox, then opens it.
- **`relay`** is the service's SDK, as each vendor's app would embed it (`RelayClient`), and the
  identity key an app keeps (`AppKey`). The service itself is
  [`relay-service/relay.py`](relay-service/relay.py), played on the Mac; with `--adb` it plays a
  high-priority FCM message, exempting the app from Doze for ten seconds and sending a broadcast to
  its package.

The caller's instrumented tests (`EchoCallerTest`) check, across the two packages:

- one provider is found, chosen and answers an echo;
- a 300 KiB payload is refused as one Binder transaction (`invalid`) and carried over a socketpair
  session instead;
- a 300 KiB answer to a 100 KiB question is refused by the provider with `too_large`, which the
  caller gets as that code, not as `denied`, and is carried over a session instead;
- a pin to a different certificate is refused before binding (`denied`);
- after the system kills the provider's process, the next call starts it again. That is what makes
  Binder the transport for a provider that may not be running
  ([who must be running](../../docs/mobile-peer-lifetime.md)).

The visitor's (`VisitorTest`) check that it gets the provider's echo through the service, with the
provider:

1. in the background;
2. with its process gone (`am kill`): the push starts it again;
3. in Doze, after the push lets it past for a few seconds;
4. force-stopped: no push reaches it, and the request waits at the service until the user opens the
   provider, which answers it.

The script then checks that the service carried only sealed envelopes. See
[waking a provider with a push](../../docs/mobile-peer-lifetime.md#waking-a-provider-with-a-push)
for what this needs with FCM, and how the emulator differs.

Run them on an emulator or a connected device:

```sh
scripts/mobile-peers-android.sh            # builds the AAR first
scripts/mobile-peers-android.sh --aar dist/ext-android-<version>/ext-android-<version>.aar
```

It needs what `scripts/ext-android-consumer.sh` needs (Android SDK and NDK, JDK 17, Gradle 8), and
Python 3 for the service. It starts the first AVD when no device is attached, runs the service on
`127.0.0.1:47661` (the emulator reaches it at `10.0.2.2`, a device through `adb reverse`), makes the
visitor's signing key for the run, and uninstalls the apps when it is done.
On CI it is the `runtime/android (peers-emulator)` job: a pull request labelled `platform:android`
that changes the example, the SDK's peer or guest code, or the engine's peer services runs it, and so
does a push to `main` that changes them.

The two apps trust each other because one developer signs both. A caller of another developer's
app pins the certificate from a binding it recorded first-hand, or one a directory introduced
([`ext.peer.directory/v1`](../../docs/peer-directory.md)), never from discovery. A provider
serving other developers answers an unknown caller with `Decision.requireApproval` and a
`PendingIntent` to its own approval screen.

## iOS

`ios/` holds two apps of one team that share the App Group `group.dev.ext.peers`, and one app of
another vendor that shares nothing with them, described for
[XcodeGen](https://github.com/yonaskolb/XcodeGen) in `project.yml`:

- **`Provider`** (`dev.ext.peers.provider`) serves `example.echo/v1` over an `AppGroupSocketServer`
  and records its `ios_app_group` binding in the App Group's `AppGroupLedger`. When it leaves the
  screen it asks for background time. When that runs out, it stops listening and reports it,
  rather than leave a socket that accepts nothing. It also registers its key and push token with
  the user's service, and when a push wakes it, it answers the sealed requests waiting in its
  inbox there through the same service (`HandoffResponder.handleSealedRequest`, with a replay
  cache in a file, since each wake may be a new process).
- **`Caller`** (`dev.ext.peers.caller`), of the same team, acts each time it comes to the front:
  1. it reads the ledger and lets `mobile.peer.select` choose a binding;
  2. it finds the provider's socket from the binding (`AppGroupSocketClient.sockets(in:)`);
  3. it checks the descriptor against the binding's digest;
  4. it calls, with a bound on how long it waits.
- **`Visitor`** (`dev.other.visitor`) is another vendor's app. It has no App Group, and it knows
  the provider only through the user's service (`Relay/RelayClient.swift`). Each time it comes to
  the front:
  1. it gets the provider's key from the service;
  2. it seals a request to that key and leaves it in the provider's inbox, and the service wakes
     the provider with a push;
  3. it waits up to 25 seconds for the sealed answer to reach its own inbox, then opens it.
- **[`relay-service/relay.py`](relay-service/relay.py)** is that service, played on the Mac:
  inboxes, public keys, and `xcrun simctl push` in place of APNs. The Android example runs the same
  service.

`scripts/mobile-peers-ios.sh` runs them on the iOS Simulator and checks the lifetime rules
([who must be running](../../docs/mobile-peer-lifetime.md)):

1. **The call is answered.** With the caller just brought to the front and the provider in its
   background time, the caller gets the provider's echo back.
2. **Then it isn't.** iOS ends the provider's background time in one of two ways, and the caller
   must find it unreachable after either:
   - after about 30 seconds iOS calls the expiration handler, and the provider stops listening;
   - iOS ends the process without calling it, which happens after a fresh boot. Its socket file
     stays behind and refuses connections.
3. **The binding is still in the ledger.** It records where the provider serves when it runs, not
   that it is running.
4. **Another vendor's app gets an answer from the sleeping provider.** The visitor leaves its
   sealed request at the service, the service pushes the provider, and the woken provider
   answers. The visitor opens the answer a few seconds later. This runs once with the provider
   suspended and once with its process ended. The script then checks that the service carried
   only sealed envelopes. See [waking a provider with a push](../../docs/mobile-peer-lifetime.md#waking-a-provider-with-a-push)
   for what this needs on a device, and how the Simulator differs.

```sh
brew install xcodegen
scripts/ext-darwin-xcframework.sh && scripts/ext-darwin-ledger-xcframework.sh
scripts/mobile-peers-ios.sh
```

To open them in Xcode, run `xcodegen` in `ios/` and open `MobilePeers.xcodeproj`, which is not
checked in.
The script also runs the service (`python3`, on `127.0.0.1:47661`) for as long as it runs; to try
the visitor by hand, start `relay-service/relay.py --port 47661 --simulator <udid>` first.

The Simulator needs no signing team, because an ad hoc signature carries the App Group and push
(`aps-environment`) entitlements. A device needs a team whose membership includes App Groups; free personal teams
don't. The Simulator's App Group container lies under the Mac's home directory, and its path is
too long for a Unix socket, so there the sockets go to a short directory under `/tmp`
(`EchoPeer.socketBase`). The ledger stays in the container. The real container path is the one
thing only a device checks.

## Handoff by link

[`handoff/`](handoff/README.md) has a provider and a caller on each platform that call each other
through Universal Links and App Links on a domain of your own (`EXT_HANDOFF_DOMAIN`), with the
request and the answer sealed in the links. It runs without a domain too: on the Android emulator by
approving the apps by hand, which skips verification, and on the iOS Simulator with the Mac standing
in for the domain. `handoff/association.py` writes the two files the domain serves.

## Not here yet

- **A paired session between two apps.**
- **A run on a real iPhone.** It needs a paid team, for the App Group and the push entitlement,
  and a real push needs a service that holds the provider's team's APNs key.
- **A real FCM push.** It needs a Firebase project for the provider, its `google-services.json`, and
  a service that holds the project's credentials; the provider's `WakeReceiver` becomes a
  `FirebaseMessagingService`.

`ExtPeerMobileTests` (`pkg/ext-darwin`) and `scripts/mobile-peer-interop.sh` exercise those
transports inside one process and between Swift and Java.

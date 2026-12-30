# Mobile peer lifetime: who must be running

Status: guidance for callers and providers of the [mobile peer transports](adr-mobile-peers.md).
It records what each operating system allows. Ext changes none of it.

On a desktop, a provider can be a process that stays up and serves on demand. A phone allows that
only on its own terms. The question that picks a transport is therefore not only "who serves the
contract" but also "what has to be running when the caller asks, and what wakes it if it isn't".

## The rules the systems set

**iOS.**
- An app is suspended a few seconds after it leaves the screen. `beginBackgroundTask` adds a short
  allowance to finish work in hand (on the order of half a minute), not to serve new work.
- A suspended app runs no code, so it accepts no connections. The system may also reclaim the
  resources of its listening sockets, so the listener may be dead when the app resumes (Apple's
  TN2277, *Networking and Multitasking*).
- Background modes (audio, location, VoIP through PushKit and CallKit, Bluetooth accessories) keep
  an app running only while it does that job. App Review allows them only for their intended
  purpose (App Store Review Guidelines 2.5.4).
- `BGTaskScheduler` runs work when the system chooses, not when a peer asks.
- Only the foreground app runs freely. On an iPad, two apps side by side can both be active.
- App extensions run while their host uses them, then they end.

**Android.**
- A process with nothing in the foreground is cached, and the system kills cached processes when it
  needs memory.
- An app that binds to an exported service starts that service's process if it isn't running. A
  foreground caller's binding also keeps the provider at the caller's importance while the binding
  lasts.
- Android 8's limits on starting background services apply to `startService`, not to `bindService`.
- A foreground service keeps a process alive with a visible notification. From Android 14 it must
  declare a type that matches what it does, and Google Play reviews the declaration. From Android
  12, an app in the background may not start one except in listed cases.
- An app the user force-stopped stays stopped until the user launches it again. Other apps cannot
  wake it through its broadcasts or alarms.

## Transport by transport

| Transport | Provider must be | What wakes it | When it fails |
| --- | --- | --- | --- |
| `wasm_local` | Nothing. The guest runs in the caller's own process | Nothing to wake | Never for lifetime reasons |
| `android_binder` | Installed | The caller's `bindService` starts the process; the binding keeps it up | Force-stopped app; a provider that denies the caller |
| `ios_app_group` | Running: an app in the foreground, or one of the same team's extensions that is alive | Nothing. iOS has no on-demand start between processes | The provider is suspended, so the socket refuses or the listener is gone |
| `universal_link` | Installed, with its domain's association verified | Opening the link brings the provider to the foreground, and the answer comes back the same way | The user declines the switch; no verified association; payload over 32 KiB |
| `paired_session` | Running and listening on loopback | Nothing. Pairing happens while both are up | On iPhone, the provider is suspended as soon as it leaves the screen; on Android, the provider was killed |

What this means for a caller:

- **Android.** Binder is the transport to use when the provider may be asleep, because Android
  starts it. `examples/mobile-peers/android` shows this: its caller kills the provider's process
  and calls it again.
- **iOS, provider asleep.** A Universal Link is the only way to reach another vendor's app that
  isn't running while the caller waits for the answer. The price is a visible switch to the
  provider and back, and `mobile.peer.select` reports it (`allowForegroundSwitch`). A push can
  wake it for work that can be answered later ([waking a provider with a push](#waking-a-provider-with-a-push)).
- **iOS, same team.** `ios_app_group` reaches an extension or companion app of your own while it
  runs. The App Group's shared files (`AppGroupLedger`) work whether or not the other side is
  running, so a provider can leave results there for a caller that comes later.
  `examples/mobile-peers/ios` shows both sides of this:
  - the caller reaches the provider while the provider is in its background time;
  - once that time ends, the caller finds it unreachable, but the binding is still in the ledger.

  On the Simulator iOS ended the time in one of two ways: after about 30 seconds through the
  expiration handler, or, after a fresh boot, by ending the process without calling the handler.
  A caller handles both: a socket that refuses, and one that is gone.
- **`paired_session`.** On iPhone it serves a provider that has a legitimate reason to keep running
  (see below), or an iPad with two apps on screen. On Android it serves any provider that keeps
  itself alive, such as one with a foreground service.

## Waking a provider with a push

The idea: the user wants app A to talk to app B, and B isn't running. They are apps of different
vendors, as most pairs of apps are, so they share no App Group and nothing else on the device.
What they have in common is a service the user signed up to and both apps know. Then:

1. When the user sets B up, B registers its public key and its push token with the service.
2. A gets B's key, seals its request to that key, and leaves it in B's inbox at the service.
3. The service sends B a push, through APNs on iOS or FCM on Android.
4. B wakes, takes its inbox, answers each request, and leaves each answer, sealed to its caller's
   key, in the caller's inbox. Then it goes back to sleep.
5. A collects the answer, at once if it is still in front, or the next time it runs.

This works, and it is how messaging apps deliver in the background. But it gets B to do the work
later, not while A waits on a call. The answer comes seconds or minutes after A asked, or not at
all.

**What a push gives on iOS.**
- A silent push (`content-available: 1` with no alert, sent as `apns-push-type: background` at
  priority 5) launches or resumes the app in the background for about 30 seconds, in
  `application(_:didReceiveRemoteNotification:fetchCompletionHandler:)`. The app must declare the
  `remote-notification` background mode and hold the push entitlement (`aps-environment`).
- iOS rations silent pushes. It may delay them, merge several into one, or drop them, and Apple
  advises against relying on more than two or three an hour.
- They don't reach an app the user swiped away in the app switcher, until the user opens it
  again. Low Power Mode and Background App Refresh turned off hold them back as well.
- A notification the user sees can carry `content-available` too, so it both shows and wakes.
- Two other kinds of push don't fit:
  - A Notification Service Extension runs for each visible notification, to change what it shows.
    Hiding the notification needs an entitlement Apple grants rarely.
  - A VoIP push (PushKit) must report a CallKit call at once. Otherwise iOS ends the app and soon
    stops delivering its VoIP pushes, and App Review rejects other uses.

**What a push gives on Android.**
- A high-priority FCM data message reaches the app promptly, even in Doze, for a short piece of
  work in `onMessageReceived`. From there the app can schedule longer work.
- FCM may lower the priority of high-priority messages that never lead to a notification the
  user sees.
- A force-stopped app receives nothing.
- On one device the push is often not needed, because `bindService` starts a provider that
  exports a peer service. It is for a provider reached from another device, or one that exports
  none.

**What the service sees.** The request and the answer are Ext handoff envelopes: the ones a
Universal Link handoff carries, sealed with P-256 ECDH, HKDF-SHA256 and AES-256-GCM to the
recipient's key and signed by the sender's. Inside is the `ext.io.pc/v1` request a socket call
would carry, and B runs it through the same service, checked against B's descriptor by the
engine's validators. So the service learns who wrote to whom, when, and how much, but can neither
read nor change what they said.

**What the service is trusted with.**
- **The keys it hands out.** A gets B's key from the service, so a dishonest service could hand
  out its own and read what A sends. A caller that must not trust the service with keys pins B's
  key first-hand, or takes it from a directory (`ext.peer.directory/v1`).
- **Delivery.** It may drop or delay a message. A notices only when no answer comes.
- **Who may write to an inbox.** The service decides who may write to an inbox. B decides
  whom it answers, by the caller's key, which signed the request.

**The bound.** The engine lets a handoff envelope live at most five minutes
(`handoff.outer.validate`), and the SDKs seal one for at most 290 seconds, leaving a margin for
the two devices' clocks. So B must be woken and answer within 290 seconds of A's request, and A
must collect the answer within 290 seconds of B's answering. A request that waits longer is
refused as `expired`. A mailbox that should hold
requests for hours needs an envelope with a longer life, and a replay record that lasts as long.
That would be a change to the engine, made when a consumer needs it.

**What belongs to Ext.** Ext names no push service and no server: the service, and how an app
reaches it, belong to the consumer, like any remote client or routing service. What is Ext's is
the sealed call: the envelopes, their validation, and running the request through the provider's
service. Both SDKs carry it beside the link handoff:

- **The caller** seals a request with `HandoffClient.makeSealedRequest` (Swift) or
  `HandoffPeer.Client.makeSealedRequest` (Java), and opens the answer with `receiveSealedResponse`.
- **The provider** answers with `HandoffResponder.handleSealedRequest` (Swift) or
  `HandoffPeer.Responder.handleSealedRequest` (Java). It gets back the sealed answer and the address
  the caller gave for it.
- **Envelopes as JSON bytes.** Both sides take and return each envelope as the JSON bytes of a handoff
  envelope, for the service to carry as it likes.

**What outlives the process.** iOS ends a suspended app when it likes, and a woken provider is a new
process as often as not. So the state a sealed call needs can be kept in files instead of memory:

- **The caller's requests.** `pendingFileURL` (Swift) or `pendingFile` (Java) keeps the requests still
  waiting for an answer, so a caller started again can open an answer to a request an earlier process
  made. `pending()` lists them.
- **Each side's replay record.** `NonceReplayCache(fileURL:)` (Swift) or `NonceReplayCache(File)`
  (Java) keeps the envelopes each side has seen until they expire, so a request delivered twice is
  answered once, even by two processes.
- **How the files behave.**
  - Each file is changed under a lock every process takes, and replaced atomically.
  - On iOS, a file can be read once the user has unlocked the device after it starts, so a wake on a
    locked device can use it.
  - A file that can't be read refuses every envelope rather than forget one.
- **When a request counts as seen.** The provider records a request as seen before running it. So a
  provider ended while it runs a request doesn't run it again: a call runs at most once.
- **What a forged answer can't do.** A request is taken off the list only when an answer to it opens.
  So an envelope from the service that merely names a request leaves it waiting for the real answer.

**On the Simulator.** `examples/mobile-peers/ios` builds this. `Visitor` (`dev.other.visitor`)
is another vendor's app, with no App Group, and it reaches the echo provider only through the
service. The service is `examples/mobile-peers/relay-service/relay.py`, which
`scripts/mobile-peers-ios.sh` runs on the Mac. Simulator apps reach the Mac's loopback interface, and the relay plays APNs with
`xcrun simctl push`. The script checks the round trip twice, with the provider suspended and
with its process ended. It also checks that the relay's log holds only sealed envelopes, never
the request's text.

What the Simulator showed (Xcode with the iOS 27.3 Simulator):

- **No team needed to register.** The provider registers for pushes and gets a device token as
  long as its ad hoc signature carries `aps-environment`. A real APNs push to that token would
  need a team's APNs key, so the relay doesn't send one.
- **No silent push.** `simctl push` refuses a payload with nothing to show ("Notification has no
  user visible content"). It accepts an alert with `content-available`, once the app may show
  notifications. Provisional authorization is enough, and iOS grants it without asking the user.
- **The wake arrives as a background fetch.** The Simulator turns `content-available` into a
  background fetch launch (`event_type = background_fetch`). So the app also needs the `fetch`
  background mode, and the call comes to `application(_:performFetchWithCompletionHandler:)`, not
  `didReceiveRemoteNotification`. The provider sends both to the same inbox handler.
- **It wakes a suspended provider and one whose process has ended** (`simctl terminate`), and
  the answer comes back within a few seconds. A device holds pushes back from an app the user
  swiped away, and rations them, and the Simulator models neither.

A device run needs:
- a paid team for each vendor, for the push entitlement;
- a service that sends pushes through APNs with the provider's team's key;
- that service on HTTPS.

**On the emulator.** `examples/mobile-peers/android` builds the same thing. `visitor`
(`dev.other.visitor`) is another vendor's app, signed with a key of its own, and reaches the echo
provider only through the same service, which `scripts/mobile-peers-android.sh` runs on the Mac. The
emulator reaches the Mac's loopback interface at `10.0.2.2`. The relay plays a high-priority FCM
data message through adb:
- `cmd deviceidle tempwhitelist` lets the app use the network for ten seconds, which is the Doze
  exemption such a message carries;
- a broadcast to the app's package (`am broadcast -p`) stands in for
  `FirebaseMessagingService.onMessageReceived`. The provider's `WakeReceiver` answers the inbox from
  it, off the main thread, within the broadcast's time limit (`goAsync`).

The script checks the round trip four times, and that the relay saw only sealed envelopes.

What the emulator showed (API 34):

- **The provider in the background, and with its process gone.** It answers within a second or two.
  When `am kill` has ended the process, the broadcast starts a new one, which answers from the
  replay record and key in its files.
- **Doze cuts the provider off the service.** Android's network policy reports the provider's uid as
  blocked by Doze (`dumpsys netpolicy`: `effective=DOZE`). With the allowance, the woken provider
  answers. Without it, the provider is still woken, but its connection to the service fails
  (`failed to connect to /10.0.2.2`), so the request waits unanswered. That is why the push must be
  high-priority: FCM holds a normal-priority message back until Doze lets the app out.
- **An AOSP emulator image has Doze turned off.** Its `config_enableAutoPowerModes` is false, so
  `dumpsys deviceidle force-idle` refuses until `dumpsys deviceidle enable deep`; the Google APIs
  images, like phones, have it on. The test turns it on for its run where it is off.
- **The test process isn't a stand-in for an app in Doze.** Android ranks an instrumented process
  with a foreground service, which Doze doesn't cut off. So the visitor, which runs as one, reaches
  the service in Doze, as a caller on another device would.
- **A force-stopped provider gets nothing.** The broadcast isn't delivered to a force-stopped
  package, as FCM's message isn't. The request waits at the service until the user opens the
  provider, which registers again and answers it.

The emulator doesn't model how FCM rations high-priority messages that show the user nothing, nor
App Standby buckets. A device run needs:
- a Firebase project for the provider, with its `google-services.json` in the app;
- a service that sends through FCM with that project's credentials;
- that service on HTTPS.

## VPN and screen-share extensions

Two kinds of iOS extension run for a long time in a process of their own: a Network Extension
(packet tunnel, app proxy, content filter, DNS proxy) and a ReplayKit broadcast upload extension.
Both are tempting ways to keep a server alive. Ext does not use either for that, and a provider
should not:

- **They do a different job.**
  - A packet tunnel carries the device's traffic. Only one VPN can be active, so it displaces the
    user's own VPN. App Review accepts VPN apps only from organisations, and only for VPN service
    (guideline 5.4).
  - A broadcast extension runs only while the user is visibly recording the screen, which the
    user starts from the system picker. The status bar shows the recording the whole time.

  Using either to keep a server up misuses the API, and App Review rejects it (guideline 2.5.4).
- **Their budgets are small.** Each runs under a memory limit of the order of tens of megabytes,
  and the system ends it when it exceeds the limit. A busy addon host doesn't fit.
- **They end when the user ends the session.** The user turns off the VPN or stops the broadcast,
  and the server goes with it. Nothing restarts it on a peer's behalf.

Where one of these extensions belongs to the product anyway (a real VPN, content filter or
screen-sharing app), it is a legitimate provider for its own team. Its containing app or sibling
extensions reach it over `ios_app_group` while it runs, as `ExtPeerMobile`'s `AppGroupSocketServer`
allows. That is the extension doing its own job and serving Ext contracts as well, not a way to
keep a server alive.

The Android equivalents follow the same rule:
- `VpnService` needs the user's consent, shows a key icon, and is limited on Google Play to apps
  whose core function is a VPN.
- `MediaProjection` asks for consent for each session and needs a foreground service of type
  `mediaProjection` (Android 14).

Neither is a way to keep an Ext provider alive. Binder already starts a provider on demand. A
provider that must stay up for a session it is serving (a large transfer, a live stream) runs a
foreground service of the type that matches that work, for as long as the work lasts.

## What a provider should do

- On Android, serve from an exported bound service (`ExtBinderPeerService`). Don't keep a process
  or a foreground service up just to wait for callers.
- On iOS, expect to be found by Universal Link when you're not running, and over App Group or a
  paired session only while you are. Leave results that must outlive you in the App Group, and
  tear down sockets when you're suspended. `AppGroupSocketServer` refuses to listen at a path its
  system cannot bind, so build listening sockets again on resume.
- Declare only background modes and foreground service types you need for your own job. A peer
  call is not a reason to stay alive.
- If callers may leave you work while you sleep, answer it when a push or a background fetch wakes
  you. Finish well inside the time the wake allows, and tell iOS when you are done. A request
  whose envelope has expired is refused.
- Report the truth in your binding. A transport's kind already tells the caller whether you can be
  woken. Don't publish an `ios_app_group` or `paired_session` binding as if it were always
  reachable.

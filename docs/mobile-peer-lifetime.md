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
  isn't running. The price is a visible switch to the provider and back, and `mobile.peer.select`
  reports it (`allowForegroundSwitch`).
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
- Report the truth in your binding. A transport's kind already tells the caller whether you can be
  woken. Don't publish an `ios_app_group` or `paired_session` binding as if it were always
  reachable.

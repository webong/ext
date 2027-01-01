# ADR: Desktops of one's own (`ext.system.surface.desktop/v1`)

Status: accepted, partly implemented. Proposed on 2026-12-28; decision 10 was taken that day and
decisions 8, 9, 11 and 12 on 2026-12-29. [Phases](#phases) says what exists. The Linux
provider creates real desktops, and so does the macOS VM provider with a Linux guest. The file keeps its first name, `adr-agent-desktop.md`, so links to it
hold. The contract was first named `ext.system.desktop/v1`, and took its place in the
`ext.system.surface` family on 2026-12-30, before any `ext` release carried it.

## Context

Ext extends systems a caller doesn't own, whether that caller is a person or a program. A
desktop is one such system, and several kinds of caller need one apart from the user's own:

- a person who wants to run an app they don't trust, or keep it away from everything else,
  in a desktop they can watch, drive and throw away;
- a person using assistive tools or remote help, who sees and drives a screen through
  software;
- a program, such as an agent that uses graphical apps, a UI test, or automation.

The contract doesn't know which kind of caller it serves. They differ in who approves a desktop
and how it is shown, and both belong to the host.

Ext already has the per-window half of this.
[`ext.system.surface.session/v1`](../src/ctx/system/capture/surface/session.md) attaches to one
window the caller selected, captures it as a bounded PNG, sends input addressed to that capture
and reads its Accessibility tree. Its handles stay tied to the original window, so a focus
change or a move can never redirect them. The `surface` fixtures in
`tests/fixtures/system/surface/v1` hold every binding to those rules.

Everything there assumes a desktop that already exists: the user's own. That leaves six gaps:

1. **There is no desktop of one's own.** `discover` takes the PID of a process that is
   already running, so every caller works on the user's real session, next to the user's own
   windows.
2. **A session holds one window.** A desktop has many, including the dialogs and popups an
   app opens on its own.
3. **Input delivery depends on the platform.** The Darwin guest reports
   `keyboard: unsupported` and refuses `pointer-move`, because AppKit can't guarantee a posted
   event reaches the approved window. Wayland sends virtual input to whichever surface has
   focus. On the user's desktop that caution is right; on a desktop with nothing else on it,
   there is no other window to misroute to.
4. **Linux targets no windows.** Plain Wayland gives an arbitrary client no way to target a
   window ([the system shell guide](system-shell.md)), and `DesktopDriver` has no fixtures.
5. **The sandbox has no display.** The policy classes of
   [the sandboxing ADR](adr-sandboxing.md) (filesystem, network, process, devices, resources,
   environment) say nothing about screens or input. No grant can say "this guest may see and
   drive this desktop and no other".
6. **Capture is one frame per call.** A program has no "what changed" signal to wait on, and a
   person watching has no frames as they change.

What each OS allows:

| OS | The window server | A desktop of one's own |
| --- | --- | --- |
| Linux | Any compositor (X11 or Wayland) can be replaced | A headless or nested compositor: a real, separate desktop |
| Windows | DWM can't be replaced | `CreateDesktop` gives a separate input desktop, but capture of a desktop that isn't the input desktop is limited; another logon session or a VM is sturdier |
| macOS | WindowServer can't be replaced | A dedicated user's Screen Sharing session gives a separate session without a VM, but its protocol is private and its setup needs consent in System Settings or MDM. `CGVirtualDisplay` (private) only adds a monitor to the user's own session. The public, isolated route is a VM through Virtualization.framework |
| iOS | SpringBoard can't be replaced, and no app can read or drive another | None. An app has only its own windows, shown on the user's screen |
| Android | SystemUI can't be replaced; reading and driving other apps needs an AccessibilityService | A private `VirtualDisplay` holds the app's own activities off the user's screen. VMs (the Android Virtualization Framework) are a system API |

## Decision

**A desktop is a resource that a provider creates for one caller, separate from the user's
session. `ext.system.surface.desktop/v1` creates, observes and destroys it. The existing session
contract keeps working on its windows unchanged, and the existing media contract shows it to a
viewer. CTO grants it like any other policy class. No part of this assumes whether the caller is
a person or a program.**

### 1. The contract: `ext.system.surface.desktop/v1`

| Operation | Request fields | Success fields |
| --- | --- | --- |
| `create` | `width`, `height`, `scale`, `timeout_ms` | `desktop`, `displays`, `boundary`, `features` |
| `describe` | `desktop` | `displays`, `features`, `state` |
| `launch` | `desktop`, `argv`, `environment` (names only), `timeout_ms` | `pid`, `process_start_id` |
| `windows` | `desktop`, `limit` | `windows`, the window records of the `surface` snapshot plus a `window` handle each |
| `wait` | `desktop`, `after`, `events`, `limit`, `timeout_ms` | `events` and a cursor |
| `destroy` | `desktop` | `{}` |
| `attach` | none | `desktop`, `displays`, `features` |
| `detach` | `desktop` | `{}` |

- `attach` and `detach` are for the desktop a person is already using (decision 13). `create` and
  `destroy` don't fit it, because the caller made nothing and must end nothing.
- `desktop` is an opaque lowercase UUID, like the session contract's handles.
- `features` uses the session contract's `capture`, `pointer`, `keyboard` and `accessibility`
  fields with `available`, `denied` or `unsupported`, and describes the desktop. A provider
  that owns the desktop delivers input to a window itself, so a feature that is `unsupported`
  on the user's desktop may be `available` here.
- `wait` returns window events (`window-opened`, `window-closed`, `window-moved`,
  `window-focused`) and `damage`: the regions that changed since the cursor, in
  desktop-global points. A program waits on it instead of capturing again and again. A
  person's viewer uses it to know when a frame is worth fetching (section 2).
- `destroy` ends every process launched in the desktop with a confirmed stop, then the
  desktop itself. Handles to it, and every session on its windows, become `stale`.
- Every request has bounds (size, scale, limits and timeouts, each with a default and a
  ceiling), and errors use the engine's vocabulary (`invalid`, `stale`, `limit`, `denied`,
  `unsupported`, `timeout`, `unavailable`, `canceled`), following rules 3 and 4 of
  [the architecture ADR](adr-architecture.md).

The name puts it in one family with the contracts about what is on a screen, and each stays a
contract of its own, because a host trusts and routes per contract and their providers differ:

| Contract | About |
| --- | --- |
| `ext.system.surface/v1` | Observing the displays and windows there are, and one-shot capture and input |
| `ext.system.surface.session/v1` | One window, held for as long as the caller works in it |
| `ext.system.surface.desktop/v1` | A desktop made for the caller, or the user's own while a caller is attached to it |

### 2. Windows and viewing go through existing contracts

A provider of `ext.system.surface.desktop/v1` also serves two contracts that already exist, and only for
the desktops it created:

- **`ext.system.surface.session/v1` for its windows.** A caller passes a PID from `launch` to
  `discover`, or a `window` handle from `windows` to `bind`, and then uses `capture`, `input`,
  `ax-*` and `close` exactly as on the user's desktop. The session wire doesn't change, so
  `tests/fixtures/system/surface/v1` stays at v1.
- **`ext.system.media/v1` for the whole desktop.** Each desktop is a capture endpoint whose
  id is the desktop's handle, whose kind is `video` and whose format is `jpeg` ([mobile media sessions](mobile-media-sessions.md)).
  A viewer opens it and reads the latest complete frame, as an app reads ReplayKit or
  MediaProjection capture today. The media wire bounds a frame to 262,144 bytes, so the
  provider scales the desktop down to fit. Its other bounds were set for mobile capture, and
  whether they suit a person watching a desktop is an open question.

That fills gap 6 for both kinds of caller without a new frame stream.

### 3. Isolation is part of the contract

A desktop's provider guarantees, and the fixtures and live tests check:

- capture of a desktop reads only that desktop, and input reaches only its windows. A provider
  delivers input only through a route scoped to the desktop, never one the desktop shares with
  the user's session: macOS's HID event tap is shared by every session, and Wayland's virtual
  input goes to whatever has focus on the compositor it is sent to;
- a process launched in it can reach that desktop's display and no other. On Linux it gets no
  access to the user's Wayland or X11 sockets;
- clipboard, D-Bus session and accessibility bus are per desktop, and audio is a named device
  that the grant must list.

These guarantees protect whichever session wasn't granted, whoever the caller is: the user's
session from what runs in the desktop, and the desktop from the user's other software.

`create` reports the `boundary` it was made in (section 1 of the sandboxing ADR).

On Linux these guarantees need more than CTO's `confined` driver gives today, because the
desktop's display, session bus and accessibility bus are all Unix sockets:

- With `network: none` the driver's seccomp filter refuses `socket()` for every domain, so a
  launched app can't connect to any of the desktop's sockets by name. Wayland alone survives
  this: the provider makes the connection with `socketpair` and hands the app its end through
  `WAYLAND_SOCKET`. D-Bus, AT-SPI and X11 have no such route, so accessibility would be
  `unsupported` and X11 apps wouldn't start.
- With Unix sockets allowed, Landlock doesn't mediate `connect()` to a named socket, so an app
  could reach the user's Wayland, X11 and D-Bus sockets. X11 also listens on an abstract
  socket, which no filesystem rule covers. Landlock ABI 6 (Linux 6.12) can scope abstract
  sockets. The matching scope for pathname sockets is a patch series that hasn't been merged
  (it would be ABI 8).

So a Linux provider runs each desktop's processes in a private mount namespace, whose runtime
directory and X11 socket directory hold only that desktop's sockets, and in their own network
namespace, which scopes abstract sockets per desktop. Seccomp then allows `AF_UNIX`. This is
still the `confined` boundary, since it is OS policy on the host kernel, and CTO's Linux driver
creates these namespaces for a grant of `own`. Some distributions limit unprivileged user
namespaces (Ubuntu since 23.10, through AppArmor), so the provider reports `unavailable` where it
can't create them, and never falls back to sharing the user's sockets.

### 4. CTO grants a desktop

The sandbox policy gains a `desktop` class with three modes, granted as `network` is (a
requested mode is granted when the policy has the same one):

| Mode | Meaning |
| --- | --- |
| `none` | No display; the default |
| `own` | A desktop created for this run, with the isolation of section 3 |
| `user` | The user's own session |

A grant with `user` is never `sandboxed`, as an `open` network never is. That doesn't make
`user` the lesser mode: an assistive tool needs the user's own session, and so does an agent
helping with what the user already has open. It only means `user` is a decision for the host,
never one the sandbox makes. A runner reports whether it can enforce `desktop.own` and
`desktop.user` like every other class, and fails closed when it can't. A grant of `none` needs
no desktop class for now: no runner proves today that code it confines can't reach a display,
and whether `none` becomes a class every runner must enforce is an open question. This amends section 2 of
[the sandboxing ADR](adr-sandboxing.md); its cases are in `lib/pledge/testdata/v1/sandbox-cases.json`.

### 5. Where each piece lives

| Piece | Home |
| --- | --- |
| Fixtures | `tests/fixtures/system/surface/v1/desktop.json`, plus a desktop endpoint case in `tests/fixtures/system/media/v1` |
| The contracts' rules, and what every provider with a machine per desktop does alike (limit, handles, which desktop a window belongs to, joined lists, deadlines) | `lib/pledge`, in C (`ext_pledge_surface_*`, [surface.md](../lib/pledge/surface.md); decided on 2026-12-30). The Linux guest checks its requests with it, and the macOS and Windows providers manage their desktops with it |
| Go contract (records, validation, fixtures) | `src/ctx/system/device/desktop`, beside `device/image`; ctx owns the system contracts |
| The `desktop` policy class | The sandbox rules of `lib/pledge` |
| Linux provider over a third-party compositor | Adapters in `xallet/tip`: [`window_sway`](https://github.com/xallet/tip/issues/2), [`window_hyprland`](https://github.com/xallet/tip/issues/3), [`window_gnome`](https://github.com/xallet/tip/issues/4) and [`window_kwin`](https://github.com/xallet/tip/issues/5), each serving the session contract first. GNOME's D-Bus won't list windows to an ordinary program, so `window_gnome` ships a GNOME Shell extension; KWin shows windows only to its own scripts, so `window_kwin` ships a KWin script |
| Ext's own Linux compositor and the guest that serves its contracts | `pkg/ext-linux/act/desktop`, in C |
| VM providers on the OS's own hypervisor | Ext's, as platform mechanisms: Virtualization.framework in `pkg/ext-darwin` (macOS and Linux guests) and Hyper-V's Host Compute Service in `pkg/ext-windows` (Windows and Linux guests), each with a guest beside it that serves `ext.system.surface.desktop/v1` (decision 10) |
| VM providers on third-party hypervisors | Adapters: QEMU, UTM or Parallels, and on Linux a VM monitor such as Firecracker or Cloud Hypervisor over KVM. Any other installed package that serves the contract is a provider too. The surface session guest inside the VM is Ext's or an adapter's |

Ext's compositor is a native mechanism of its own, not a selectable external product, so it is
not an adapter. A desktop on any OS is a sandbox boundary, so CTO decides who gets one.

### 6. Ext's Linux compositor

It is headless and single-purpose, not a desktop shell:
- no hardware display output, no physical input devices, no panels or animations;
- one Wayland socket per desktop, in a directory only the user can enter. A client that does not
  descend from the compositor is refused, so having the path is not enough;
- keyboard and pointer events delivered by the compositor to the bound window's surface, so
  there is no focus race and no `uinput` privilege;
- per-surface capture from the client's buffer, so a covered window still captures;
- `damage` events straight from the compositor.

Headless means it drives no physical screen. A person still sees the desktop through the media
endpoint of section 2.

### 7. VMs on macOS and Windows

A VM is the public, isolated route on both, and Ext provides it on the hypervisor the OS ships
(decision 10): Virtualization.framework on macOS and Hyper-V on Windows. Both run Linux guests
too, so a Linux desktop with the `kernel` boundary is available on all three. The provider
boots the VM, and a surface session guest inside it (`window_darwin` on macOS,
`system.surface.windows` on Windows, the compositor's guest on Linux) serves its windows.
`create` then reports the `kernel` boundary.

An adapter over a third-party hypervisor, or any other package that serves the contract, can
provide a VM desktop instead. The fixtures hold all of them to the same rules, so a caller
doesn't need to know which one it got.

## Isolation by OS and layer

Public APIs unless a row says *private*. ✓ meets section 3, ◐ meets it with a condition, ✗ can't
meet it. The two private macOS rows were tested on macOS 27.2.1 (arm64); *not tested* marks what
those spikes didn't check.

| Route | Desktop | Input reaches only its windows | Capture reads only it | Clipboard, buses | Boundary |
| --- | --- | --- | --- | --- | --- |
| Linux, Ext's headless compositor | ✓ one socket per desktop | ✓ the compositor delivers to the bound surface | ✓ from client buffers, covered windows too | ◐ the Wayland clipboard is per compositor; session and accessibility buses need namespaces (section 3) | `confined` |
| Linux, headless Sway or another wlroots compositor | ✓ | ◐ virtual keyboard and pointer go to the focused surface, though only the desktop's own windows can have focus | ◐ `ext-image-copy-capture-v1` with the foreign-toplevel source (wlroots 0.20 or later: 0.19 has no foreign-toplevel source) | ◐ as above | `confined` |
| Linux, compositor in a VM | ✓ needs no virtual display, since the compositor is headless, so any microVM will do | ✓ | ✓ | ✓ | `kernel` |
| Windows, `CreateDesktop` | ◐ a separate desktop object in the same window station | ✗ only the input desktop takes `SendInput`, and posted messages aren't real input | ✗ no Desktop Duplication off the input desktop; `PrintWindow` per window, unreliable for GPU content | ✗ the clipboard belongs to the window station, so it is the user's | none: same token |
| Windows, another logon session | ✓ its own `WinSta0` and DWM | ✓ | ✓ Windows.Graphics.Capture | ✓ unless RDP redirects it | `process` |
| Windows Sandbox | ✓ | ✓ | ✓ | ◐ clipboard redirection is on by default and must be disabled in the `.wsb` file | `kernel` |
| Windows, Hyper-V VM | ✓ | ✓ except UAC's secure desktop, by design | ✓ | ◐ only without an enhanced (RDP) session | `kernel` |
| macOS, the user's session (Spaces) | ✗ Spaces are all the user's own session | ✗ | ✗ Screen Recording sees every window | ✗ | none |
| macOS, `CGVirtualDisplay` (*private*) | ✗ an extra monitor in the user's session, placed beside the built-in display | ✗ the user's cursor and windows can reach it | ✗ ScreenCaptureKit captures it, with the user's menu bar, frontmost app and wallpaper | ✗ the user's | none |
| macOS, a dedicated user's Screen Sharing session (*private* protocol) | ◐ its own `loginwindow`, display and window list, not visible from the user's session, and it outlives the viewer's disconnect; one WindowServer process serves both | ◐ through the session event tap only; the HID event tap reaches the console user's focused app when no viewer is attached | ✓ ScreenCaptureKit in the session lists only its apps | not tested, likely per session | `process`: another user's authority on a shared WindowServer |
| macOS, a VM through Virtualization.framework | ✓ | ✓ the guest session belongs to the desktop | ✓ ScreenCaptureKit per window | ✓ | `kernel` |
| Linux VM on a Mac | ✓ as for a Linux VM | ✓ | ✓ | ✓ with no SPICE agent port | `kernel` |

What that leaves on each OS:

- **Linux** is the only OS with an isolated desktop that needs no VM, and only once the
  confinement of section 3 exists. A VM gives the same desktop with the `kernel` boundary.
- **Windows** has no isolated desktop below a VM on client editions. Another logon session
  works, but client editions allow one interactive session at a time, and running several
  needs Windows Server with Remote Desktop Services licences. Windows Sandbox is a VM that is
  scriptable since Windows 11 24H2 (`wsb`), but it runs one instance at a time and only on Pro,
  Enterprise and Education. Hyper-V is the general route, and Home has none.
- **macOS** has three tiers, and only the VM is public and isolated:
  1. `CGVirtualDisplay` (private SPI) works unsigned, needs no entitlement or prompt, and
     disappears within half a second of its owner being killed. It adds a monitor to the
     user's session, with the same focus, pasteboard and menu bar, so it is never a desktop of
     one's own. At most it aids capture.
  2. A Screen Sharing virtual session for a dedicated user is a real separate GUI session
     without a VM: the account has its own `loginwindow` and display, and is listed as a second
     console login (`onConsole=0`). The user's session sees neither its display nor its windows.
     It still runs on the one WindowServer, like fast user switching, so it is separation by
     session rather than a process boundary. Setting it up needs:
     - a dedicated account, with Setup Assistant skipped when it is provisioned;
     - Accessibility (posting events) for the app that sends input, in the dedicated account's
       own TCC, granted before it runs. A person granted it in that session's System Settings,
       which also asked for the account's password. A bare binary started from outside the
       session never prompted; wrapped in a signed `.app` and started with `open` inside the
       session, it could be listed. Whether MDM can grant it in advance is not tested;
     - consent for screen access from the System Settings switch or MDM. A daemon started with
       `launchctl` has no screen access until the user switches Screen Sharing off and on
       again in System Settings, and `launchctl disable system/com.apple.screensharing` stops
       that switch from turning it back on, with no visible error;
     - a client for Apple's undocumented RFB extensions: authentication type 33 (RSA and SRP)
       and the session-select message. Screen Sharing.app won't connect to its own Mac, so the
       provider would own that client.

     Its lifecycle fits `create` and `destroy`, not a connection:
     - **Creating it needs a viewer connection; keeping it doesn't.** After the viewer quit, the
       session kept its `loginwindow` and display for the 90 seconds observed, and
       `screensharingd` exited within 30 seconds without ending it. A capture taken inside the
       session with no viewer attached showed the display still updating.
     - **A reconnect resumes the same session**, but goes through the session-select step
       again, so the provider's client answers that message on every connection.
     - **Disconnecting never ends it.** `destroy` has to, as root: `launchctl bootout
       user/<uid>` ended it here, and one `distnoted` that respawned for the account had to be
       killed as well.

     Input from inside the session was tested through three routes. Without the Accessibility
     grant, every route drops events silently.
     - **`kCGSessionEventTap` stays in the session**, with a viewer attached or not. Clicks land
       by screen position and Unicode text arrives intact, so it is the route for input across
       the desktop.
     - **`CGEventPostToPid` reaches one app.** Keys arrive, but a click by screen position
       doesn't land on the window, so clicks have to be addressed relative to the window. That
       fits the session contract's input to one bound window.
     - **`kCGHIDEventTap` escapes.** The HID event system is shared by every session. With a
       viewer attached, the target got the click but every key as `a` (HID ignores the Unicode
       text), and the console session's last-input times reset. With no viewer attached, the
       console user's cursor jumped and the console user's focused app received the typed
       text, while the target got nothing. A provider never uses it (section 3).

     This refines the Darwin guest's caution on the user's desktop: in a session of its own,
     with a session-scoped route, keyboard and pointer input reach the intended app.

     Not tested: reading the Accessibility tree in the session, clipboard separation, choosing
     its resolution (it came up at the console's size), whether it survives sleep or the
     console user logging out, and how many sessions can run at once.
  3. A VM through Virtualization.framework is public and scriptable. The framework refuses a
     third concurrent macOS guest (`VZErrorDomain` code 6), as the licence requires. Linux
     guests don't count toward that limit. Inside the guest the provider still needs Screen
     Recording and Accessibility in TCC. MDM can pre-approve Accessibility but not Screen
     Recording, so the base image is granted once and each desktop clones it.
- **Mobile:** neither iOS nor Android lets a store app create an isolated desktop for other
  apps. The routes that would do it, the Android Virtualization Framework and Android's
  `VirtualDeviceManager`, are system APIs. What a store app has is shown in the mobile table
  below.
- On macOS and Windows the in-VM surface guest owns its whole session, so it can report
  `keyboard` and `pointer-move` as `available` even though it refuses them on the user's
  desktop. The provider has to tell the guest which situation it is in. The guest must not
  guess.

### Mobile

Rows marked *not tested* have had no spike yet. The existing mobile code is the surface
libraries in `pkg/ext-darwin/act/capture/surface` and `pkg/ext-android/act/capture/surface`
(each observes only its own app), ReplayKit and MediaProjection capture through
`ext.system.media/v1` ([mobile media sessions](mobile-media-sessions.md)), and the web
workspaces in `pkg/ext-darwin/web` and `pkg/ext-android/web`.

| Route | Desktop | Input reaches only its windows | Capture reads only it | Clipboard | Boundary |
| --- | --- | --- | --- | --- | --- |
| iOS, the app's own windows | ◐ its own scenes and windows, but on the user's screen | ◐ only through the app's own controls and accessibility actions; iOS has no public API to synthesize touches | ✓ ReplayKit in-app capture and view snapshots record only the app | ◐ a named pasteboard instead of the general one | `in-process` |
| iOS, other apps | ✗ | ✗ no public API reads or drives another app; XCUITest can, but only from a UI test runner | ◐ a ReplayKit broadcast records the whole screen, needs consent each time and shows an indicator; capture only | ✗ | none |
| Android, a private `VirtualDisplay` | ✓ a display only its owner sees; no MediaProjection consent for its own content | ✓ for the app's own views (`dispatchTouchEvent`); injecting into other apps needs `INJECT_EVENTS`, a signature permission | ✓ frames from the display's `ImageReader` | ◐ the clipboard is system-wide; since Android 10 a background app can't read it | `in-process`. Another app's activity can be launched there only if it allows embedding (not tested) |
| Android, an AccessibilityService | ✗ the user's own screen | ✗ `dispatchGesture` reaches whatever is shown | ✗ `takeScreenshot` (Android 11+) reads the whole display | ✗ | none: the `user` mode |
| Android Virtualization Framework | ✓ a VM with its own kernel | ✓ | ✓ | ✓ | `kernel`, but through a system API that store apps can't call |

What that leaves:

- **The app's own UI.** Android can put it on a private display, separate from the user's
  screen. iOS can't hide it. On both, a caller can reach only what the app itself contains.
- **Other apps.** Only Android's AccessibilityService reaches them, and only in the `user`
  mode. That is what it was made for: people who drive their phone through switch access,
  voice control or a screen reader use it to reach every app, on their own screen. Google
  Play's Accessibility API policy requires a declaration and prominent disclosure. Since
  Android 13, a sideloaded app can't enable the service until the user allows restricted
  settings. The Android surface library says it doesn't synthesize cross-application input,
  so serving this would reverse a rule.
- **Web tasks.** These already have a surface of the caller's own: each web workspace is a
  WebView the app owns, separate from the user's browser.
- **A real desktop.** On mobile it is a Linux or VM desktop on another machine, called over
  Ext. That needs a cross-device transport. The paired session of
  [mobile peers](adr-mobile-peers.md) binds loopback only.

## Decisions

8. **wlroots.** *Decided on 2026-12-29: take it, pinned to one 0.20.x release.*
   - Ext's compositor builds on wlroots with only the headless backend and the pixman renderer.
     The version and SHA-256 are pinned beside the compositor's build, with the licence, and the
     source stays unmodified. The first pin is 0.20.3.
   - 0.20 is the newest release line, and Ubuntu 26.04's libraries are new enough to build it.
     The compositor reads its clients' buffers itself, so it needs no capture protocol from wlroots.
   - wlroots breaks its API between 0.x releases. A headless compositor with no shell uses little
     of it, so an upgrade is a contained change made on purpose, never a floating version.
   - It is a dependency of `pkg/ext-linux/act/desktop` alone. The engine's libraries in `lib/`
     don't link it.
   - Rejected: writing directly on libwayland-server, because Ext would then own xdg-shell,
     buffers and the seat.
9. **XWayland.** *Decided on 2026-12-29: support it, started lazily per desktop, and only inside
   the desktop's own namespaces.*
   - X11 has no isolation between clients, which doesn't matter when all of them belong to one
     desktop. Its sockets are the risk, because they are found by name and through an abstract
     socket.
   - So the compositor and its X server run inside the desktop's mount and network namespaces, not
     only the launched apps. Otherwise the abstract socket would be in the user's network
     namespace.
   - Where namespaces or the XWayland program are missing, the provider starts no X server and
     sets no `DISPLAY`. Wayland apps still run where the desktop can be created, and an X11 app
     fails to start. It never falls back to the user's X server. The contract doesn't change.
   - XWayland is not bundled: it is found on the host, and wlroots starts it.
10. **Who serves a VM desktop.** *Decided on 2026-12-28: Ext ships VM providers on the
    hypervisor each OS includes, and third-party hypervisors are adapters.*
    - Virtualization.framework (macOS) and Hyper-V's Host Compute Service (Windows) are public
      OS APIs, so their providers are platform mechanisms, in `pkg/ext-darwin` and
      `pkg/ext-windows`, each with a guest beside it that serves `ext.system.surface.desktop/v1`. The
      macOS provider needs the `com.apple.security.virtualization` entitlement, so it is a
      signed helper. The Windows provider needs Hyper-V, which Home editions lack, and
      membership in Hyper-V Administrators.
    - QEMU, UTM, Parallels, and VM monitors over KVM on Linux are selectable external products,
      so their providers are adapters.
    - Ext still writes no VM monitor and runs no containers. It amends the sandboxing ADR's
      2026-11-04 decision only to drive the hypervisor an OS ships.
    - Ext stays agnostic of other runners: a host routes the contract to whichever installed,
      trusted package serves it, and the fixtures hold every provider to the same rules.

    Every VM provider, Ext's or not, boots the VM, so it serves `create`, `describe` and
    `destroy`: it reports `kernel`, and
    `destroy` confirms that the VM stopped. It forwards `launch`, `windows`, `wait`, the session
    calls and the media endpoint over the VM's socket to the surface guest inside it, which Ext's own providers host with the engine's
    socket backend (`lib/pledge`). Ext owns
    two of those guests, the Linux compositor's guest in `pkg/ext-linux` and
    `system.surface.windows` in `pkg/ext-windows`. The third, `window_darwin`, is an adapter in
    `xallet/tip`, so the in-VM mode of section 7 is a change there. The Linux guest needs no
    display device, so any hypervisor can host a Linux desktop, microVMs included. The fixtures
    hold every provider to the same rules, so a caller never needs to know which one it got.
11. **A macOS session provider.** *Decided on 2026-12-29: don't build it now. The VM is the macOS
    route.* Tier 2 above avoids the VM and the limit of two macOS guests, but it depends on an
    undocumented protocol that a macOS update can break, and clipboard separation is untested.
    - Nothing grants `own` on it.
    - If someone builds it, it is an adapter in `xallet/tip` that reports `process`, uses the
      session event tap and never the HID event tap, and declares its root `destroy` as an
      elevated operation under [the privilege ADR](adr-privilege.md).
    - It can meet section 3 only once the untested items pass, the clipboard above all.
12. **Mobile.** *Decided on 2026-12-29:*
    - **iOS** serves no desktop, so `create` returns `unsupported`. The session contract covers the
      app's own windows only.
    - **Android** serves `ext.system.surface.desktop/v1` over a private `VirtualDisplay` for the app's own
      activities and WebViews, reporting `in-process`. `launch` takes components of the same app
      only. This comes first.
    - **AccessibilityService** may serve the session contract as Android's `user` mode. The
      surface library's rule against cross-application input is lifted for this one route, since it
      is the only public one that reaches other apps and assistive tools need it. The limits:
      - It is opt-in. It ships apart from the default AAR, and the app declares the service in its
        own manifest, because Google Play's declaration and disclosure rules apply to every app
        that carries one.
      - The person enables it in Android's settings, the host approves every use, and nothing
        reports it as `sandboxed`.
      - Until it is built, the rule in the surface library's README stands.
    - **Cross-device desktops** are a transport question for the mobile peers ADR, not this one.
13. **The user's own desktop.** *Decided on 2026-12-30: the same contract, with `attach` and `detach`.*
    Working with an app that is already open needs what a desktop of one's own has: its windows, and
    a wait for what happens to them. So it is the same contract, and only the start and the end differ.
    - `attach` names the desktop and answers without a `boundary`, because nothing separates it from
      the user's session. `detach` lets go of the name. Nothing is started, moved or closed by either,
      and `launch` and `destroy` are `unsupported` there.
    - A provider declares only the operations it serves, so a package that attaches doesn't declare
      `create`, and one that creates doesn't declare `attach`. A host sees from the package which of
      the two it is trusting. A grant of `user` (section 4) is what allows an `attach`.
    - The windows that are there at `attach` are not events. The one with the keyboard is the first
      event. A minimized window stays listed, with `on_screen` false, and keeps its handle.
    - A window's record has no title. On macOS, `windows` needs no permission; capture and input need
      theirs. *Since 2027-01-01*, the session contract's `discover` gives titles to a caller that asks
      with `include_titles`, for a person who has to tell two windows of one program apart.
    - The desktop is looked at only while a call waits for it, about ten times a second during a `wait`.
      A window that opens and closes between two calls is never seen. `damage` is `unsupported`.
    - The parts are the ledger's look at the windows (`windows`, for macOS, Windows and X11) and the
      engine's handles, events and wait (`ext_pledge_surface_user_*`). Neither knows the other: the
      platform package joins them.
    - macOS serves it from `system.surface.darwin`, whose `ext.system.surface/v1` takes a window's record
      as its target. Windows serves it from `system.surface.windows`, whose session contract also binds a
      listed window by its handle. X11 serves it from `system.surface.linux`, in the same way as macOS, with
      all six kinds of input. Wayland shows an ordinary program no windows, so there it stays with the
      compositors' adapters.

## Open questions

- A session binds one window permanently, so a caller that moves between many windows opens
  one session per window. A person's viewer has the same problem in another form: it shows
  the whole desktop through the media endpoint, but the session contract addresses input to
  one window's capture. Is a session per window acceptable, or does the desktop contract need
  input in desktop coordinates?
- The media wire's bounds were set for mobile capture: a 262,144-byte frame, sessions of up to
  300,000 ms, and an approval used up when a session ends. Do they suit a person watching a
  desktop for an hour, or does the desktop endpoint need its own bounds?
- `CreateDesktop` on Windows: *answered, no provider.* Its clipboard belongs to the window
  station and is therefore the user's, it takes no `SendInput` while it isn't the input
  desktop, and it runs under the same token. It can't meet section 3
  ([Isolation by OS and layer](#isolation-by-os-and-layer)).
- macOS allows only two additional macOS instances in VMs on one Mac under Apple's licence, so
  it can host at most two desktops at once. `create` reports `limit` for a third. A Linux VM
  doesn't count toward that limit, so it serves callers that only need Linux apps. A session
  provider (decision 11) doesn't count either, but how many such sessions run at once is not
  tested. Developers report that a slot sometimes stays taken after its guest shuts down. A
  live test should check that `destroy` frees it.
- Ubuntu and other distributions that limit unprivileged user namespaces: *answered in part.* CTO's
  driver probes for them and reports `desktop.own` as not enforced, with the reason `permission`.
  Whether the Linux provider's package should also offer an AppArmor profile is still open.
- Should a grant of `desktop: none` need a `desktop.none` class? Landlock with `network: none`
  could report it enforced, since seccomp then refuses every socket, but no driver reports it
  for any other network mode, and Seatbelt doesn't yet deny the window server. Until a runner
  can prove it, a grant without a desktop needs no desktop class (section 4).
- Ext's VM providers start with desktops. Should the same mechanism also be a `kernel` runner
  for CTO, so any guest, not just a desktop, can run in a VM on the OS's own hypervisor?

## What ext does not do

- No viewer, window manager, shell or approval UI. A person's viewer is a consumer of the
  media and session contracts, as an agent is.
- No transport to another machine. That belongs to the transports, not to this contract.
- No policy. The host decides who gets a desktop, which apps run in it and what its caller may
  do there.

## Phases

1. *Done.* The `surface/v1/desktop.json` fixtures with the desktop's media endpoint case, the Go contract in
   `src/ctx/system/device/desktop`, and the `desktop` class with its CTO fixtures.
2. *CTO's half is done; the provider is not started.* CTO's Linux driver enforces `desktop.own`
   with private mount and network namespaces. The provider over headless Sway is an adapter,
   [xallet/tip#2](https://github.com/xallet/tip/issues/2). Phase 3 doesn't wait for it.
3. *A Linux desktop works end to end, for Wayland and X11 programs.* `pkg/ext-linux/act/desktop` is the
   compositor, a C library by decision 8, and its `guest` serves the desktop, session and media
   contracts. The guest makes the namespaces of section 3 itself, with Landlock so that no program
   reaches the user's sockets through another process, and reports `unavailable` where it can't. X11
   programs run through an XWayland of each desktop's own, by decision 9.
   `scripts/linux-desktop.sh` tests both with real programs, in CI too. Still missing, in this order:
   - a session bus and an accessibility bus per desktop, and with them the Accessibility tree. Until
     then a desktop has neither bus, and `accessibility` is `unsupported`;
   - network access as a choice. A desktop has none, because its network namespace is empty.
4. *A Linux desktop in a VM works end to end on a Mac.* `scripts/linux-desktop-vm.sh` builds a kernel
   and disk around phase 3's guest, which serves the VM's socket. `pkg/ext-darwin/act/desktop` boots it
   in about two seconds, and passes on the calls of all three contracts.
   `scripts/linux-desktop-vm-macos.sh` checks that with real programs, on a Mac that can run VMs. CI's
   hosted Macs can't, so there the provider meets only its unit tests. Still missing:
   - a boot on Hyper-V. `pkg/ext-windows/act/desktop` speaks to the same guest, and its tests cover
     that, but no Windows machine has run a VM with it yet;
   - macOS and Windows guests. Their VMs need an image, and a guest in it that serves the same three
     contracts on the VM's socket.
5. Mobile, by decision 12: the Android private-display provider, then the iOS session over the
   app's own windows, then the opt-in AccessibilityService route.

## Consequences

- Any caller, a person or a program, gets a desktop of its own, where input goes only to its
  windows and nothing reaches the user's session. A person watches it through the media
  contract, and a program waits on its changes.
- The session and media contracts and their fixtures stay as they are. Every existing guest
  keeps working.
- CTO's policy gains a class, so every runner reports one more capability and refuses
  `desktop` until it enforces it.
- Ext drives the hypervisor macOS and Windows ship, though it writes no VM monitor and runs no
  containers. Third-party hypervisors stay adapters.
- On Linux, Ext carries a compositor and, by decision 8, wlroots. On Windows a desktop of one's
  own costs a VM. On macOS it costs a VM (decision 11).
- On mobile a caller gets the app's own UI (off-screen on Android), its web workspaces, other
  apps on Android through the opt-in `user` mode, and, once a
  cross-device transport exists, a desktop on another machine. It never gets an isolated
  desktop holding other apps.

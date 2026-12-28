# ADR: Agent desktops (`ext.system.desktop/v1`)

Status: proposed on 2026-12-28. Nothing here is implemented. Decisions 8 to 11 are open and
are the user's to make; the rest is the proposal.

## Context

An agent that uses graphical apps needs to see a screen and drive its pointer and keyboard.
Ext already has the per-window half of that.
[`ext.system.surface.session/v1`](../src/ctx/system/capture/surface/session.md) attaches to one
window the caller selected, captures it as a bounded PNG, sends input addressed to that capture
and reads its Accessibility tree. Its handles stay tied to the original window, so a focus
change or a move can never redirect them. The `surface` fixtures in
`tests/fixtures/system/surface/v1` hold every binding to those rules.

Everything there assumes a desktop that already exists: the user's own. That leaves six gaps
for an agent:

1. **There is no desktop of the agent's own.** `discover` takes the PID of a process that is
   already running, so the agent always works on the user's real session, next to the
   user's own windows.
2. **A session holds one window.** An agent needs every window of its desktop, including the
   dialogs and popups an app opens on its own.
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
6. **Capture is one frame per call.** An agent loop has no "what changed" signal to wait on.

What each OS allows:

| OS | The window server | A desktop of one's own |
| --- | --- | --- |
| Linux | Any compositor (X11 or Wayland) can be replaced | A headless or nested compositor: a real, separate desktop |
| Windows | DWM can't be replaced | `CreateDesktop` gives a separate input desktop, but capture of a desktop that isn't the input desktop is limited; another logon session or a VM is sturdier |
| macOS | WindowServer can't be replaced | A dedicated user's Screen Sharing session gives a separate session without a VM, but its protocol is private and its setup needs consent in System Settings or MDM. `CGVirtualDisplay` (private) only adds a monitor to the user's own session. The public, isolated route is a VM through Virtualization.framework |

## Decision

**A desktop is a resource that a provider creates for one caller, separate from the user's
session. `ext.system.desktop/v1` creates, observes and destroys it. The existing session
contract keeps working on its windows unchanged. CTO grants it like any other policy class.**

### 1. The contract: `ext.system.desktop/v1`

| Operation | Request fields | Success fields |
| --- | --- | --- |
| `create` | `width`, `height`, `scale`, `timeout_ms` | `desktop`, `displays`, `boundary`, `features` |
| `describe` | `desktop` | `displays`, `features`, `state` |
| `launch` | `desktop`, `argv`, `environment` (names only), `timeout_ms` | `pid`, `process_start_id` |
| `windows` | `desktop`, `limit` | `windows`, the window records of the `surface` snapshot plus a `window` handle each |
| `wait` | `desktop`, `after`, `events`, `limit`, `timeout_ms` | `events` and a cursor |
| `destroy` | `desktop` | `{}` |

- `desktop` is an opaque lowercase UUID, like the session contract's handles.
- `features` uses the session contract's `capture`, `pointer`, `keyboard` and `accessibility`
  fields with `available`, `denied` or `unsupported`, and describes the desktop. A provider
  that owns the desktop delivers input to a window itself, so a feature that is `unsupported`
  on the user's desktop may be `available` here.
- `wait` returns window events (`window-opened`, `window-closed`, `window-moved`,
  `window-focused`) and `damage`: the regions that changed since the cursor, in
  desktop-global points. That fills gap 6 without a frame stream.
- `destroy` ends every process launched in the desktop with a confirmed stop, then the
  desktop itself. Handles to it, and every session on its windows, become `stale`.
- Every request has bounds (size, scale, limits and timeouts, each with a default and a
  ceiling), and errors use the engine's vocabulary (`invalid`, `stale`, `limit`, `denied`,
  `unsupported`, `timeout`, `unavailable`, `canceled`), following rules 3 and 4 of
  [the architecture ADR](adr-architecture.md).

### 2. Windows go through the session contract, unchanged

A provider of `ext.system.desktop/v1` also serves `ext.system.surface.session/v1`, and only
for windows of the desktops it created. A caller passes a PID from `launch` to `discover`, or
a `window` handle from `windows` to `bind`, and then uses `capture`, `input`, `ax-*` and
`close` exactly as on the user's desktop. The session wire doesn't change, so
`tests/fixtures/system/surface/v1` stays at v1.

### 3. Isolation is part of the contract

A desktop's provider guarantees, and the fixtures and live tests check:

- capture of a desktop reads only that desktop, and input reaches only its windows;
- a process launched in it can reach that desktop's display and no other. On Linux it gets no
  access to the user's Wayland or X11 sockets;
- clipboard, D-Bus session and accessibility bus are per desktop, and audio is a named device
  that the grant must list.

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
still the `confined` boundary, since it is OS policy on the host kernel, but the driver needs
namespace support it doesn't have yet. Some distributions limit unprivileged user namespaces
(Ubuntu since 23.10, through AppArmor), so the provider reports `unavailable` where it can't
create them, and never falls back to sharing the user's sockets.

### 4. CTO grants a desktop

The sandbox policy gains a `desktop` class with three modes, granted as `network` is (a
requested mode is granted when the policy has the same one):

| Mode | Meaning |
| --- | --- |
| `none` | No display; the default |
| `own` | A desktop created for this run, with the isolation of section 3 |
| `user` | The user's own session |

A grant with `user` is never `sandboxed`, as an `open` network never is. A runner reports
whether it can enforce `desktop` like every other class, and fails closed when it can't. This
amends section 2 of [the sandboxing ADR](adr-sandboxing.md); its cases join
`src/cto/sandbox/testdata`.

### 5. Where each piece lives

| Piece | Home |
| --- | --- |
| Fixtures | `tests/fixtures/system/desktop/v1` |
| Go contract (records, validation, fixtures) | `src/ctx/system/device/desktop`, beside `device/image`; ctx owns the system contracts |
| The `desktop` policy class | `src/cto/sandbox` |
| Linux provider over a third-party compositor (Sway, Hyprland, GNOME) | Adapters in `xallet/tip` |
| Ext's own Linux compositor and the guest that serves both contracts | `pkg/ext-linux/act/desktop`, in C |
| VM providers (macOS, Windows, Linux) | `workload`'s VM drivers, with a surface session guest inside the VM |

Ext's compositor is a native mechanism of its own, not a selectable external product, so it is
not an adapter. A desktop on any OS is a sandbox boundary, so CTO decides who gets one.

### 6. Ext's Linux compositor

It is headless and single-purpose, not a desktop shell:
- no hardware display output, no physical input devices, no panels or animations;
- one Wayland socket per desktop, passed only to the processes `launch` starts;
- keyboard and pointer events delivered by the compositor to the bound window's surface, so
  there is no focus race and no `uinput` privilege;
- per-surface capture from the client's buffer, so a covered window still captures;
- `damage` events straight from the compositor.

### 7. VMs on macOS and Windows

A VM is the public, isolated route on both. The provider boots it through `workload`, and a
surface session guest inside it (`window_darwin` on macOS, `system.surface.windows` on
Windows) serves its windows. `create` then reports the `kernel` boundary.

## Isolation by OS and layer

Public APIs unless a row says *private*. ✓ meets section 3, ◐ meets it with a condition, ✗ can't
meet it. The two private macOS rows were tested on macOS 27.2.1 (arm64); *not tested* marks what
those spikes didn't check.

| Route | Desktop | Input reaches only its windows | Capture reads only it | Clipboard, buses | Boundary |
| --- | --- | --- | --- | --- | --- |
| Linux, Ext's headless compositor | ✓ one socket per desktop | ✓ the compositor delivers to the bound surface | ✓ from client buffers, covered windows too | ◐ the Wayland clipboard is per compositor; session and accessibility buses need namespaces (section 3) | `confined` |
| Linux, headless Sway or another wlroots compositor | ✓ | ◐ virtual keyboard and pointer go to the focused surface, though only the agent's windows can have focus | ◐ `ext-image-copy-capture-v1` with the foreign-toplevel source (Sway 1.11 and wlroots 0.19, by third-party reports) | ◐ as above | `confined` |
| Linux, compositor in a VM | ✓ needs no virtual display, since the compositor is headless, so any microVM will do | ✓ | ✓ | ✓ | `kernel` |
| Windows, `CreateDesktop` | ◐ a separate desktop object in the same window station | ✗ only the input desktop takes `SendInput`, and posted messages aren't real input | ✗ no Desktop Duplication off the input desktop; `PrintWindow` per window, unreliable for GPU content | ✗ the clipboard belongs to the window station, so it is the user's | none: same token |
| Windows, another logon session | ✓ its own `WinSta0` and DWM | ✓ | ✓ Windows.Graphics.Capture | ✓ unless RDP redirects it | `process` |
| Windows Sandbox | ✓ | ✓ | ✓ | ◐ clipboard redirection is on by default and must be disabled in the `.wsb` file | `kernel` |
| Windows, Hyper-V VM | ✓ | ✓ except UAC's secure desktop, by design | ✓ | ◐ only without an enhanced (RDP) session | `kernel` |
| macOS, the user's session (Spaces) | ✗ Spaces are all the user's own session | ✗ | ✗ Screen Recording sees every window | ✗ | none |
| macOS, `CGVirtualDisplay` (*private*) | ✗ an extra monitor in the user's session, placed beside the built-in display | ✗ the user's cursor and windows can reach it | ✗ ScreenCaptureKit captures it, with the user's menu bar, frontmost app and wallpaper | ✗ the user's | none |
| macOS, a dedicated user's Screen Sharing session (*private* protocol) | ◐ its own `loginwindow`, display and window list, not visible from the user's session; one WindowServer process serves both | not tested | ✓ ScreenCaptureKit in the session lists only its apps | not tested, likely per session | `process`: another user's authority on a shared WindowServer |
| macOS, a VM through Virtualization.framework | ✓ | ✓ the guest session belongs to the agent | ✓ ScreenCaptureKit per window | ✓ | `kernel` |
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
     the agent's own. At most it aids capture.
  2. A Screen Sharing virtual session for a dedicated user is a real separate GUI session
     without a VM: the account has its own `loginwindow` and display, and is listed as a second
     console login (`onConsole=0`). The user's session sees neither its display nor its windows.
     It still runs on the one WindowServer, like fast user switching, so it is separation by
     session rather than a process boundary. Setting it up needs:
     - a dedicated account, with Setup Assistant skipped when it is provisioned;
     - consent for screen access from the System Settings switch or MDM, since `launchctl` can
       start the daemon but can't grant that;
     - a client for Apple's undocumented RFB extensions: authentication type 33 (RSA and SRP)
       and the session-select message. Screen Sharing.app won't connect to its own Mac, so the
       provider would own that client.

     Not tested: input in the session, clipboard separation, whether the session outlives the
     viewer's disconnect, choosing its resolution (it came up at the console's size), how many
     sessions can run at once, and Accessibility for the agent's account (Screen Recording
     preflight reported granted).
  3. A VM through Virtualization.framework is public and scriptable. The framework refuses a
     third concurrent macOS guest (`VZErrorDomain` code 6), as the licence requires. Linux
     guests don't count toward that limit. Inside the guest the provider still needs Screen
     Recording and Accessibility in TCC. MDM can pre-approve Accessibility but not Screen
     Recording, so the base image is granted once and each desktop clones it.
- On macOS and Windows the in-VM surface guest owns its whole session, so it can report
  `keyboard` and `pointer-move` as `available` even though it refuses them on the user's
  desktop. The provider has to tell the guest which situation it is in. The guest must not
  guess.

## Decisions for the user

8. **wlroots.** Ext's compositor would build on wlroots, a third-party C library that breaks its
   API between 0.x releases. Ext would pin one version. Taking it on is your decision.

   *Recommendation: take it, pinned, built with only the headless backend and the pixman
   renderer.* A headless compositor with no shell uses a small part of the API, so each upgrade
   is contained. wlroots already has the capture protocols, foreign-toplevel handles and an
   XWayland helper. Phase 2 runs on Sway, which is wlroots, so the two providers behave the
   same. Writing the compositor directly on libwayland-server would avoid the dependency, but
   Ext would then own xdg-shell, buffers and the seat itself.
9. **XWayland.** Many apps are still X11-only. Supporting them means running XWayland inside
   each desktop.

   *Recommendation: support it, started lazily per desktop, and only where the namespaces of
   section 3 exist.* X11 has no isolation between clients, which doesn't matter when every
   client belongs to the same agent. Its sockets are the risk: they are found by name and
   through an abstract socket. Without a network namespace, an agent's X server is reachable
   from the user's session, and the user's from the agent's. Where namespaces are unavailable,
   `create` reports XWayland as `unsupported` rather than exposing it.
10. **Who provides the VM desktop.** `workload` owns VM drivers in the sandboxing ADR. It could
    serve `ext.system.desktop/v1` itself, or ext could provide it on top of workload.

    *Recommendation: workload serves `create`, `describe` and `destroy`, and forwards the
    rest.* The provider reports the boundary, and `destroy` has to confirm that the VM stopped,
    so the one who boots the VM should own both. `launch`, `windows`, `wait` and the session
    calls go over the VM's socket to Ext's guest inside: the Linux compositor's guest,
    `window_darwin` or `system.surface.windows`. Ext keeps the contract, the fixtures and the
    in-guest guests, and adds no host-side provider. Because the Linux guest needs no display
    device, every VM driver workload has, microVMs included, can host a Linux desktop.
11. **A macOS session provider.** Tier 2 above puts a desktop on macOS without a VM, and without
    the limit of two macOS guests, at the cost of a private protocol and one-time consent.

    *Recommendation: don't grant `own` on it yet. If it is built, build it as an adapter in
    `xallet/tip` that reports `process`.* Screen Sharing is a native service with an
    undocumented protocol, which the adapter boundary is for, and a macOS update can break it
    without notice. It can't meet section 3 until the untested items pass, input and clipboard
    above all. Because it never reports `kernel`, a caller that requires `{kernel}` still gets a
    VM. The VM stays the macOS route of section 7.

## Open questions

- An agent that moves between many windows opens one session per window, because a session
  binds one target permanently. Is that acceptable, or does the desktop contract need a
  lighter way to switch?
- `CreateDesktop` on Windows: *answered, no provider.* Its clipboard belongs to the window
  station and is therefore the user's, it takes no `SendInput` while it isn't the input
  desktop, and it runs under the same token. It can't meet section 3
  ([Isolation by OS and layer](#isolation-by-os-and-layer)).
- macOS allows only two additional macOS instances in VMs on one Mac under Apple's licence, so
  it can host at most two agent desktops at once. `create` reports `limit` for a third. A Linux
  VM doesn't count toward that limit, so it serves agents that only need Linux apps. A session
  provider (decision 11) doesn't count either, but how many such sessions run at once is not
  tested. Developers
  report that a slot sometimes stays taken after its guest shuts down. A live test should check
  that `destroy` frees it.
- Ubuntu and other distributions that limit unprivileged user namespaces: does the Linux
  provider ship an AppArmor profile, or does it report `unavailable` there and leave the
  profile to the installer?

## What ext does not do

- No window manager, shell or approval UI.
- No remote desktop streaming to a person.
- No policy. The caller decides who gets a desktop, which apps run in it and what an agent may
  do there.

## Phases

1. This ADR, the `desktop/v1` fixtures, the Go contract in `src/ctx/system/device/desktop`, and
   the `desktop` class with its CTO fixtures.
2. A Linux provider over headless Sway, through
   [xallet/tip#2](https://github.com/xallet/tip/issues/2), which proves the contract quickly
   with Wayland's focus race documented. It can grant `own` only after CTO's Linux driver
   gains the mount and network namespaces of section 3. Until then it reports `process`, which
   is never `sandboxed`.
3. Ext's compositor in `pkg/ext-linux/act/desktop`, once decisions 8 and 9 are made. It
   replaces Sway for confined desktops and runs in CI beside
   `scripts/verify-linux-desktop.sh`.
4. VM providers through `workload` (decision 10).

## Consequences

- Agents get a desktop of their own, where input goes only to its windows and nothing reaches
  the user's session.
- The session contract and its fixtures stay as they are. Every existing guest keeps working.
- CTO's policy gains a class, so every runner reports one more capability and refuses
  `desktop` until it enforces it.
- On Linux, Ext carries a compositor and, by decision 8, wlroots. On Windows an agent desktop
  costs a VM. On macOS it costs a VM unless decision 11 adds the session route, which isolates
  less and depends on a private protocol.

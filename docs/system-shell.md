# Local system shell library

`src/ctx/system` is ext's base layer for extending a machine's graphical and
textual shell. It owns portable contracts and native implementations for local
OS mechanisms. It is not restricted to observation.

The ownership test is:

- If the operation is a reusable local OS mechanism—surface discovery,
  capture, accessibility, atomic input, image/media processing and playback,
  clipboard access, local interface/address/route/resolver observation,
  filesystem or volume mechanics, process lifecycle, permission state, or
  shell discovery—it belongs in `src/ctx/system`.
- If behavior selects a product, provider, browser, or native service, it
  belongs in that product's adapter.
- If behavior grants authority, asks for approval, exposes a remote interface,
  maps semantic commands, routes a session, retains credentials, or applies
  product policy, it belongs to the consumer. Cymonkey is one such consumer.

Calling an OS framework does not make a platform implementation an adapter.
Core Graphics, Accessibility, ScreenCaptureKit, AVFoundation, User32, GDI and
WASAPI implementations of `src/ctx/system` contracts live in their owning
platform packages (`pkg/ext-darwin`, `pkg/ext-android`, `pkg/ext-windows`,
`pkg/ext-linux`) or `lib/ledger` collectors rather than in adapters.
Likewise, application-owned WKWebView, Android WebView and WebView2
implementations live in `pkg/ext-darwin/web`, `pkg/ext-android/web` and
`pkg/ext-windows/web` (implementing the portable `src/ctx/web` contract);
browser-profile discovery and product installation stay in browser adapters.

## Safety shape

Local actions are intentionally narrower than a control product:

- callers pass an explicitly observed target;
- process generations and opaque surface identities are revalidated;
- capture allocation and encoded output are bounded;
- input operations are atomic and require a focused target;
- media playback reports backpressure;
- media framing and capture processing impose byte, pixel, frame and time limits;
- archive restore uses a pinned empty destination and decompression limits;
- private-directory removal revalidates the inspected native identity and refuses links, reparse points, roots, home/temp/system directories, and mounted volume roots; on Windows it also refuses a DACL that grants write access to Everyone, Authenticated Users, Users, Guests, or Anonymous;
- network observation opens no connection, performs no lookup and sends no traffic;
- native bytes are returned directly, without a base64 or network envelope;
- libraries never add allowlists, remote endpoints, approval UI or grants.

Consumers compose these mechanisms with their own trust and session model.
For example, Cymonkey can approve a surface, invoke an installed Ext surface
resource guest, encode the result for its interface, and record an audit event
without maintaining another copy of the native implementation.

## Current platform coverage

| Mechanism | Go/macOS | Go/Windows | Apple SDK | .NET/Windows | Android |
| --- | --- | --- | --- | --- | --- |
| host/process/filesystem observation | via `lib/ledger` (`cengine/ledger`) | via `lib/ledger` (`cengine/ledger`) | platform subset | — | platform subset |
| host resource capacity, container, uptime | via `lib/ledger` (`cengine/ledger`) | via `lib/ledger` (`cengine/ledger`) | macOS sysctl | — | physical + effective capacity |
| surface/accessibility/permission observation | via `lib/ledger` (`cengine/ledger`) | via `lib/ledger` (`cengine/ledger`) | yes | — | app-visible subset |
| window capture and atomic input | contract (`src/ctx/system/capture/surface`); via installed macOS surface guest | contract (`src/ctx/system/capture/surface`); via installed Windows surface guest | macOS, ScreenCaptureKit/Accessibility | yes | — |
| accessibility actions and typed Apple Events | — | — | macOS | — | — |
| screen/system-audio/microphone capture | — | — | macOS and iOS (ReplayKit) | WASAPI audio | MediaProjection |
| PCM playback | — | — | macOS and iOS | WASAPI | yes |
| bounded image crop, annotation and contact sheets | yes | yes | through Go consumers | — | — |
| bounded volume snapshot/restore | yes (`src/ctx/system/device/image`) | yes (`src/ctx/system/device/image`) | through Go consumers | — | — |
| bounded private-directory create/remove | via `lib/ledger` (`cengine/ledger`) | via `lib/ledger` (`cengine/ledger`) | through Go consumers | — | — |
| bounded clipboard contracts and native access | contract | macOS and Windows Ext guests | macOS and iOS | Win32 | yes |
| credential framing/client contract | yes | yes | — | — | — |
| local interface/address/route/resolver observation | via platform packages (`pkg/ext-darwin/net`, `pkg/ext-linux/net`) | via platform package (`pkg/ext-windows/net`) | interfaces and addresses; macOS native routes and partial DNS state (`pkg/ext-darwin/net`) | yes (`pkg/ext-windows/net`) | yes (`pkg/ext-android/net`) |
| share and keyboard-extension normalization | contract | — | iOS | — | yes |
| per-user service definitions and lifecycle | launchd | Task Scheduler | — | — | systemd adapter |
| audio-device observation and bounded PCM streams | contract | — | playback | WASAPI audio | playback |
| PipeWire audio device observation and PCM streams | contract (Linux adapter) | — | — | — | — |
| desktop capture, input, recording via external tools | X11 and Wayland adapters | — | — | — | — |
| whole-desktop capture, input and held-button pointer sessions | contract (`src/ctx/system/capture/{surface,pointer}`); via installed macOS guests | contract (`src/ctx/system/capture/{surface,pointer}`); via installed Windows guests | macOS pointer (`ExtSurface`) | — | — |
| desktop recording on macOS and Windows | `ffmpeg` adapter | `ffmpeg` adapter | — | — | — |
| Wayland bounded recording | explicit wf-recorder adapter | — | — | — | — |

## Per-user services

`src/ctx/system/service/user` renders and publishes per-user launchd property lists,
systemd units, and Task Scheduler XML. Publication stages a complete file and
links it into place, so an existing file is never replaced silently and a
filesystem without hard links fails closed. Registration, unregistration,
start, stop, and status go through a `service.Manager` the consumer selects;
the shared package never picks a backend by name.

launchd and Task Scheduler are the operating system's own mechanism and ship in
`src/ctx/internal/service/launchd` and `src/ctx/internal/service/taskscheduler`. systemd's
`systemctl --user` is a selectable native tool, so its backend lives in
`xallet.app/tip/systemd`. The consumer supplies the service name, executable,
arguments, environment, working directory, restart policy, definition
directory, and an optional readiness callback; the library supplies no product
name, installation layout, port, or health endpoint.

## Linux audio and desktop tools

`src/ctx/system/capture/audio` defines device observation and bounded PCM16 capture and
playback interfaces. `xallet.app/tip/pulseaudio` implements them with `pactl`,
`parec`, and `pacat`; `xallet.app/tip/alsa` implements them with `aplay -L`,
`arecord -L`, `aplay`, and `arecord`. `xallet.app/tip/pipewire` implements them with
`pw-dump`, `pw-record`, and `pw-play`. Neither selects a device or adds routing,
mixing, or transport policy. PipeWire and PulseAudio are separate adapters; no
library selects between them by name.

`src/ctx/system/capture/surface.DesktopDriver` is the portable seam for desktop-scoped operations by
external tools. CTX's selected-window capture and input on macOS and Windows
use installed `system.surface` resource guests backed by the Swift and .NET
libraries in `pkg/ext-darwin/act/capture/surface` and `pkg/ext-windows/act/capture/surface`; the C ledger supplies the
observed window and process identity. The native libraries also provide
pointer sessions to their direct language consumers. Recording needs an
encoder; `xallet.app/tip/ffmpeg` supplies one for macOS and Windows. The tool-based
drivers below cover other desktop sessions. `xallet.app/tip/x11` implements capture, keyboard and pointer input,
and bounded `ffmpeg` recording with `import` and `xdotool`; `xallet.app/tip/wayland`
implements capture, keyboard input, and optional pointer input through an
explicitly configured `ydotool` (`ydotoold`/uinput), and optional bounded
recording through an explicitly configured `wf-recorder`. Wayland window
targeting stays an explicit gap: targeting is denied to arbitrary clients.
Recording uses `--framerate`, explicit codec/muxer mapping, and `--file pipe:1`,
enforces `MaxDuration`/`MaxBytes` while reading, and stops gracefully with
SIGINT followed by a bounded forced kill. Only webm is supported for piped
output; mp4 is explicitly rejected because it requires a seekable output. No
desktop portal or approval flow is used. Window-scoped
capture and input remain in `src/ctx/system` because command-line tools cannot
address its opaque window identities.

## Commands

`ctx` exposes the contracts that are available to a Go program:

```sh
ctx service render --platform linux --name example-agent --executable /usr/local/bin/agent
ctx service status --name com.example.agent --executable /usr/local/bin/agent --dir ~/Library/LaunchAgents
ctx desktop capture --window window:<opaque-id> --out capture.png
ctx desktop input --window window:<opaque-id> --text "hello"
ctx clipboard generation
ctx clipboard read --format CF_UNICODETEXT --json
ctx clipboard write --generation <generation> --format CF_UNICODETEXT --text "hello"
```

`ctx service` renders every platform and runs the lifecycle on macOS and Windows,
where launchd and Task Scheduler are the operating system mechanisms. Linux
lifecycle is intentionally not linked into `ctx`: the `systemctl --user` backend
is `xallet.app/tip/systemd`, and a product may depend on it without ctx core choosing
a native tool. `ctx desktop` observes surfaces and validates process generations via `lib/ledger`
(`cengine/ledger`) and invokes installed `system.surface` resource guests
(`system.surface.darwin` on macOS, `system.surface.windows` on Windows); Linux
desktop tools are the X11 and Wayland adapters. `ctx clipboard` invokes the installed `system.clipboard.macos` or
`system.clipboard.windows` Ext guest, according to the host platform. Apple
and Android apps can also use the native clipboard bindings in their SDKs.

## On-device models

`src/ctn/contract/model` defines portable model manifests, verified artifact installation,
model inspection, and bounded inference through a caller-selected provider.
The iOS CoreML binding ships through `ExtML` in `pkg/ext-darwin`; the Android
NNAPI/TensorFlow Lite binding compiles into the `pkg/ext-android` AAR. The
shared library owns no model download, provider selection, authorization, or
remote protocol.

Missing cells are implementation gaps, not a reason to place the mechanism in
a consumer. New native implementations should preserve the same bounded,
transport-free contract. Credential-store implementations are deliberately not
gaps in this table: Keychain, Credential Manager and Secret Service remain
selectable native-service adapters.

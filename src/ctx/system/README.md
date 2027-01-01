# system

`github.com/webong/ext/src/ctx/system` is the reusable local operating-system layer
for extending graphical and textual shells. It observes hosts, processes,
filesystems, web views, displays, windows, accessibility and permission state;
it also supplies bounded native mechanisms such as surface capture and input,
media capture/playback, volume snapshot/restore, and local network-state
observation.

The boundary is local mechanism, not read-only behavior. Consumers choose the
target and own authorization, approval UI, remote protocols, routing, retention
and product policy.

The `src/ctx/system` package subtree (in module `src/ctx`) has no root package.
Its existing Go packages sit in three groups, which are plain directories. Their
Swift, Java and C# implementations now live in the platform packages under
`pkg/`. The Go import paths stay available during the migration to Ext resource
guests.

## service: what the host provides

| Package | What it is |
| --- | --- |
| `service/action` | Language-neutral `ext.action/v1` installer action contract (`ext.io/v1` envelopes and approved `Plan` records); owns no installer policy or invocation mechanics |
| `service/appleevent` | Portable `system.apple-event/v1` wire records and validation; native dispatch stays in `ExtSurface` (`pkg/ext-darwin/act/capture/surface`) |
| `service/credential` | Portable credential-store adapter framing (`adapterkit`) and the local CTX credential client (`client`); native stores remain product adapters |
| `service/inventory` | Installer adapter `inventory` contract, graph keys, and scan reconciliation rules (`tests/fixtures/system/inventory/v1`) |
| `service/user` | Go manager contract and OS manager integrations. Rendering and safe publication execute in `lib/ledger` through the injected `Definitions` interface |

The Go host inventory, exact path checks, and executable checks moved to
`lib/ledger` and its `pkg/ext-go/cengine/ledger` binding. CTX owns installer
declaration expansion and candidate merging in `src/ctx/internal/program`.
`service/host`, `service/program` and `service/network` have no Go packages
(native network observation lives in each platform package's `net` directory).
`service/process` has no Go package: the C ledger discovers processes, inspects
resources, and supplies birth tokens. CTX desktop actions take window observations
and process birth tokens from the ledger. `capture/surface` retains the portable
snapshot and action contracts, and accepts a caller-supplied birth-token lookup
when it revalidates a target before native capture or input.

## capture: content and events crossing the device edge

| Package | What it is |
| --- | --- |
| `capture/surface` | Portable display and window records, bounds, and the `ext.system.surface/v1` capture/input request contract. The C ledger observes windows; installed macOS and Windows resource guests use native libraries in `pkg/ext-darwin/act/capture/surface` and `pkg/ext-windows/act/capture/surface` to act on them. `DesktopDriver` remains the seam for caller-selected desktop tools |
| `capture/audio` | Bounded, transport-free audio-device observation and caller-selected PCM16 capture/playback interfaces; native implementations select no device |
| `capture/clipboard` | Portable clipboard contract and bounds; the native Swift, Java and C# implementations live in each platform package's `act/clipboard`, with a Windows Ext resource guest under `pkg/ext-windows/act/clipboard/Guest` |
| `capture/pointer` | Portable `system.pointer/v1` display pointer contract, separate from selected-window input; native mechanisms live in the platform SDKs |
| `capture/media` | Bounded PCM16 and RIFF/WAVE framing; picture-image sampling/change detection, crop, annotation and contact sheets; caller-supplied video frame sampling; recording options and stream contract |

Share and keyboard-extension helpers have no Go package; their native
implementations live in `pkg/ext-darwin/act/share` and `pkg/ext-android/act/share`.

## device: volumes and disk images

| Package | What it is |
| --- | --- |
| Private directories | The C ledger owns create, inspect and bounded removal; Go consumers use `pkg/ext-go/cengine/ledger` |
| `device/image` | Bounded snapshot (`Export`), restore and archive digest of a caller-selected directory tree. It is a tar.gz snapshot today; real disk-image tooling (`hdiutil`, VHD) would be a native tool owned by an adapter |

"Device" here means storage devices. Audio devices are `capture/audio`.

## Native code

| Path | What it is |
| --- | --- |
| `pkg/ext-darwin/act/capture/surface` (`ExtSurface`) | Apple surface/accessibility/permission APIs, macOS capture and input, Accessibility actions, typed Apple Events, ScreenCaptureKit and ReplayKit capture |
| `pkg/ext-darwin/Sources/ExtHostResources` | Swift binding to C ledger host-resource observation |
| `pkg/ext-darwin/act/share` (`ExtShare`) | Apple share-extension normalization and keyboard-extension editing helpers |
| `pkg/ext-darwin/act/capture/audio` (`ExtAudio`) | Bounded PCM playback |
| `pkg/ext-darwin/act/clipboard`, `pkg/ext-darwin/net` | `ExtClipboard`, `ExtNetwork` |
| Android implementations beside those libraries | App-visible share-intent and `InputMethodService` helpers, surface/accessibility/permission/resource APIs, MediaProjection capture, bounded PCM playback, clipboard and network observation. Java packages are `io.ext.kit.surface`, `io.ext.resources`, `io.ext.kit.audio`, `io.ext.kit.share`, `io.ext.kit.keyboard`, `io.ext.kit.clipboard`, `io.ext.kit.network` |
| `pkg/ext-windows/act/capture/audio` (`EXT.IO.Windows.Audio`) | Windows WASAPI endpoint discovery, system or microphone capture and bounded PCM playback for .NET consumers (NAudio) |
| `pkg/ext-windows/act/clipboard` (`EXT.IO.Windows.Clipboard`) | Generation-checked Win32 clipboard access for .NET consumers, with no package dependencies |

Android observes app-visible surfaces, accessibility structure and permission
state and exposes caller-consented MediaProjection capture and bounded PCM
playback. Apple provides bounded playback and ReplayKit app capture, while
macOS additionally provides desktop capture, audio and input. Accessibility
text is opt-in and surface operations use opaque observed identities rather
than exposing native handles.

No implementation prompts for permission, opens settings, selects a target,
defines grants, shows approval UI, or provides remote routing. Those decisions
remain with CTX, Cymonkey or another consumer.

`lib/ledger` owns window observation; native surface capture and input live in
the platform libraries and Ext resource guests (`pkg/ext-darwin/act/capture/surface`
and `pkg/ext-windows/act/capture/surface`). Apple clients should prefer
`ExtSurface`'s ScreenCaptureKit implementation on macOS 14 and newer.

Product-specific provider discovery belongs in the owning adapter, outside ext
(see [adapter repositories](../../../docs/adapter-repositories.md)). Calling Core Graphics, ScreenCaptureKit, AVFoundation,
User32, GDI or WASAPI to implement a public system API is a platform
implementation, not a product adapter.

### Streaming Apple capture audio

`ExtSurface.Float32WAVStream` accepts borrowed `CMSampleBuffer` and
`AVAudioPCMBuffer` values directly from capture callbacks. Append each buffer
while it is valid and send the returned bytes to the destination in order. For
example, a `SystemMediaSink` can feed system audio and microphone buffers to
separate streams and write their chunks to reader-owned pipes. Serialize
appending and writing for each stream if callbacks arrive on different queues.

The first chunk includes an IEEE Float32 WAV header with unknown lengths for
streaming readers. Samples are little-endian and interleaved in the input
channel order. Each append is bounded by frame count and output bytes, including
the first header. The first successful append fixes the sample rate and channel
layout. Open a new stream if they change. An unsuccessful append throws
`Float32WAVStreamError` and leaves the stream usable. At capture end or
cancellation, call `close()` and signal EOF on the destination.

This covers PCM conversion and streaming framing when a consumer needs to send
native capture audio to a reader such as FFmpeg. Go's `capture/media.WAV`
frames finite PCM16 data.

## The graph

The graph store, the recorder that writes what these collectors find into it, and the
process supervisor are the ledger: [`lib/ledger`](../../../lib/ledger/README.md) in C and
[`pkg/ext-go/cengine/ledger`](../../../pkg/ext-go/cengine/ledger/README.md) for its Go binding.
The Go ledger uses its own wire records in `cengine/ledger/observation` and does not require `src/ctx/system`. Nothing here depends on the ledger. The path `res/graph` was used briefly
for an earlier standalone form of this library (v0.1.x, deprecated), and then for the Go graph module until it moved
into `pkg/ext-go/engine/ledger` (now `pkg/ext-go/cengine/ledger`).
See the migration table in [module history](../../../docs/module-history.md#migration).

See [host discovery](../../../docs/host-discovery.md) and the
[graph runtime decision record](../../../docs/adr-graph-runtime.md). The broader
ownership and safety boundary is documented in the
[local system shell library](../../../docs/system-shell.md).

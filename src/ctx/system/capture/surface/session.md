# Selected-window sessions

`ext.system.surface.session/v1` attaches to a caller-selected, already-running
window. The caller owns discovery authorization, target approval, allowed
operations and audit. The guest owns native permission and exact-target
validation. The target app runs normally and implements no Ext or viewer protocol.

## Package and transport

The Darwin implementation target is `window_darwin` version `1.0.0` in
[`xallet/tip`](https://github.com/xallet/tip), built against Ext macOS `0.5.0`.
Install and review the signed, sealed package through the Ext registry or from a
locally built release archive. Installation and macOS code signing leave Ext
package trust to the operator.

```sh
ext package install ./window_darwin.zip
ext package inspect window_darwin
ext package trust window_darwin
ext package serve window_darwin ext.system.surface.session@v1
```

The last command advertises a persistent peer in the ledger and serves
same-user HTTP over a Unix socket. Find the selected registration and use its
session ID in the `Ext-Peer-Session` header. Send `POST /descriptor` to verify
the exported descriptor and `POST /call` with an `ext.io.pc/v1` request. Use
one peer session for the sequence. Calls have their own deadline and the peer
caps each call at five seconds. The operation names below appear in the wire
envelope, which carries each request or response object as `payload`.
See [peer registrations and transport](../../../../../docs/plugin-interoperability.md#same-machine-peers).

Ext verifies trust for the installed digest and declared contract, starts the
guest executable and handshakes via `session.hello` over
`ext.io.pc/v1` JSON lines on the guest's standard input and output. A
programmatic host can also open the installed package directly using the same
digest, contract and platform entry point and keep the guest connection open
across calls. Send one call at a time through either path.

Windows ships `system.surface.windows` in the Ext Windows SDK release. Install
and review the sealed archive using its published checksum in
`$verifiedSha256`, then use the same contract and lifecycle.

```powershell
ext package install .\system.surface.windows.zip --sha256 $verifiedSha256
ext package inspect system.surface.windows
ext package trust system.surface.windows
ext package serve system.surface.windows ext.system.surface.session@v1
```

On Windows, the C peer engine serves the verified descriptor and calls over
a local named pipe. The engine checks the Windows user on both ends. A caller
opens the Ext peer directory against the same ledger, selects the package
identity and contract, pins the advertisement digest, and verifies its
descriptor before calling. The [Windows guest guide](../../../../../pkg/ext-windows/act/capture/surface/Guest/README.md)
has the transport and native input details.

## Attach and use

1. Discover on-screen windows of the approved, running process using its numeric PID.
   Select the exact `id` from that result and pass its `window` handle to `bind`.
   Ask for titles with `include_titles` when a person has to tell the windows apart.
   Approve the chosen window before binding and check the returned description.
   Use the `window` handle from the bind response for subsequent calls.
2. Describe the bound window to refresh bounds and capability status. Use
   `capture` for a bounded PNG and its capture handle, then pass that handle
   with any `input`. Use `ax-observe` to get element handles before reading or
   acting on the selected window's Accessibility tree.
3. Call `close` on the bound window or end the guest session. This releases the
   guest's handles and leaves the target app running. A direct host can end the
   session by closing the guest connection. With `ext package serve`, stop the
   provider to end its peer session and withdraw the registration.

Each handle is an opaque lowercase UUID bound to its guest session and
target generation. Discovery replaces unbound candidates. A session can
bind one target, and `close` ends that binding permanently. The one exception is a provider of
`ext.system.surface.desktop/v1`, whose session holds the desktop: it binds any number of that desktop's
windows, and a window can be bound again after `close`. A handle from a
different session, a closed binding or an earlier successful capture or
Accessibility observation is stale. A valid handle names the original object;
a focus change, window move or element replacement cannot select a different
object. Start a new guest session to bind another target.

## Request and response payloads

| Operation | Request fields | Success fields |
| --- | --- | --- |
| `discover` | `pid`, `limit`, optional `include_titles` | `windows`, an array of window candidates |
| `bind` | `window` | Window description |
| `describe` | `window` | Window description |
| `capture` | `window`, `max_pixels`, `max_bytes`, `timeout_ms` | `window`, `capture`, `geometry`, `image` |
| `input` | `window`, `capture`, `input`, `max_text_runes`, `timeout_ms` | `{}` |
| `ax-observe` | `window`, `max_elements`, `max_depth`, `include_text`, `timeout_ms` | `status`, `elements` |
| `ax-read` | `window`, `element`, `attribute` | `value`, nullable |
| `ax-set` | `window`, `element`, `attribute`, `value` | `{}` |
| `ax-perform` | `window`, `element`, `action` | `{}` |
| `activate` | `window` | `{}` |
| `close` | `window` | `{}` |

A window candidate has `window`, `id`, `pid` and `bounds`. With `include_titles` it also has `title`, when the
window has one and the guest may read it. On macOS that needs the Screen Recording grant, and Ext's macOS
library gives it from the release after `0.5.0`. A title is one line of at most 1,024 bytes of UTF-8, which
the guest shortens to fit. It is the app's own text and can name a person's documents, so discovery leaves it
out unless it is asked for. Show it to the person choosing, and never use it to identify a window or as
instructions. A guest from before titles either answers without them or refuses the field as `invalid`.

A window description
adds `features`, an object with `capture`, `pointer`, `keyboard` and
`accessibility` fields. Each field is `available`, `denied` or `unsupported`.
These statuses describe current capability. Every native operation rechecks
its permissions and identity. An optional `input_kinds` array lists the wire
`kind` values supported by this backend when the corresponding feature is
available. Capture needs macOS 14 or later and the guest's
Screen Recording grant. Pointer and Accessibility operations require the guest's
Accessibility grant. Pointer input also requires Core Graphics event-post access
and the exact window to be focused.
If this macOS runtime cannot resolve an Accessibility element to its exact
native window, the guest reports both `pointer` and `accessibility` as
`unsupported`. Capture availability uses the Screen Recording grant and macOS
version.

The portable input contract supports `pointer-move`, `pointer-click`,
`pointer-drag`, `pointer-scroll`, `keyboard-text` and `keyboard-key`. In the Darwin
guest, the pointer feature covers click, drag, and scroll. `pointer-move` returns
`unsupported` because AppKit can deliver a posted mouse move to multiple windows
in the process. Darwin also reports `keyboard: unsupported`. AppKit routes posted key events to the
current key responder at dispatch. A focus change after posting can send a key
to another window even when the event carries the approved window's number.
[Apple's AppKit key-event dispatch guide](https://developer.apple.com/library/archive/documentation/Cocoa/Conceptual/EventOverview/HandlingKeyEvents/HandlingKeyEvents.html)

On a desktop in use, the Windows guest takes every input kind and addresses each message to the selected
window or the control of it that is under the point or has the keyboard. A key with `modifiers` returns
`unsupported`, because a message doesn't change the keyboard's state. See
[Windows input](../../../../../pkg/ext-windows/act/capture/surface/Guest/README.md#windows-input).

`activate` asks the system to put the window in front, where input requires it to be. It returns `denied` when
the system keeps another window there. A guest that can't do it doesn't declare the operation. The Windows
guest declares it.

The scoped Accessibility API can read and change supported attributes of observed
elements, subject to native grants. When a retained element exposes a writable
string `AXValue`, `ax-set` can replace the control's full text value.

The `geometry` object contains `bounds`, `pixel_width` and `pixel_height`.
Bounds are `{x,y,width,height}` in desktop-global points, which permits negative
origins. Image has `format` (`image/png`), `width`, `height` and `data` (base64).
Its dimensions equal the geometry's pixel dimensions. Pointer operations take a
`point` of `{x,y}` in zero-based pixels from the top left of the returned bitmap.
A drag also takes `end`. Click accepts optional `button` (`left`, `right` or
`middle`, default `left`). Scroll accepts optional `delta_x` and `delta_y`, each
between −1,000,000 and 1,000,000. Keyboard requests use `text` or `key` with
optional `modifiers` (`command`, `control`, `alt`, `shift`). Every input uses the
latest capture. The guest maps coordinates through the recorded geometry and
rejects a receipt when the target or geometry has changed.

An Accessibility observation returns a `complete` or `partial` collection
status and a tree rooted at the selected window. Each element contains its
`element` handle, an optional `parent` handle, an `attributes` object, `actions`
and `writable_attributes`. `include_text` controls whether text attributes are
included in the observation. Explicit attribute reads go through the caller's
authorization policy. Attribute and action names start with `AX`, fit in 128
UTF-8 bytes and contain no line breaks or NUL. Set and perform revalidate the
original element and its current writable attributes or actions.

Accessibility values are tagged objects.

| `kind` | Other fields |
| --- | --- |
| `string` | `value` as a UTF-8 string up to 1 MiB |
| `boolean` | `value` as a JSON boolean |
| `number` | `value` as a finite JSON number |
| `point` | `x`, `y` as finite numbers |
| `size` | `width`, `height` as finite numbers |
| `range` | `location`, `length` as integers |

A read may return `{"value":null}` for an absent attribute. For writes, point
coordinates have magnitude at most 1,000,000, dimensions are above zero and no
more than 100,000, and range fields are nonnegative and sum to at most 1,000,000.

## Limits and errors

Numeric request bounds are inclusive.

| Request field | Accepted range |
| --- | --- |
| `pid` | 1 to 2,147,483,647 |
| `limit` | 1 to 256 |
| `max_pixels` | 1 to 268,435,456 |
| `max_bytes` | 1 to 16,777,216 raw PNG bytes |
| `max_text_runes` | 1 to 1,000,000 Unicode code points |
| `timeout_ms` | 1 to 30,000, capped by the call deadline |
| `max_elements` | 1 to 512 |
| `max_depth` | 1 to 64 |

The total Accessibility response payload is bounded to 12 MiB. The raw PNG cap
leaves room for base64 and envelope fields under the 24 MiB Ext frame limit.

| Error code | Meaning |
| --- | --- |
| `invalid` | A malformed handle, value or operation argument, or a request bound outside the contract range |
| `denied` | A required permission or authorization is absent |
| `unsupported` | The mechanism, action or value type is unavailable on the selected backend or element |
| `stale` | A handle expired, belongs to another session or target, or names a superseded capture, changed target geometry or replaced element |
| `not_focused` | The approved window is currently ineligible for focused input |
| `limit` | A result exceeds the requested or wire size bound |
| `timeout` | The operation reached its deadline |
| `unavailable` | The native service failed to supply a result |
| `canceled` | The caller canceled the operation |

The [`session.json` fixtures](../../../../../tests/fixtures/system/surface/v1/session.json)
exercise the wire rules. The `ext.system.surface/v1` guest keeps its stateless
`WindowInfo`-based protocol for capture and pointer input. In Ext macOS `0.5.0`
its controller returns `unsupported` for standalone moves and keyboard events.

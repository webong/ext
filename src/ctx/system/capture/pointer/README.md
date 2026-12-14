# Display pointer sessions (`system.pointer/v1`)

A display session requires an explicit owner grant for one display snapshot,
coordinate space, operation set and lease. A selected-window grant cannot open
one. The native implementations are `ExtSystem.SystemDisplayPointer` on macOS
and `Ext.System.Windows.DisplayPointer` on Windows. Apps own selection,
authentication and consent. Neither library prompts for system permissions.

`displays {}` returns `displays`, supported `operations` (`move`, `down`, `up`,
`drag`, `scroll`), `buttons` (`left`, `right`, `middle`), `scrollUnit`,
`maxLeaseMilliseconds` (60000) and `maxScrollDelta` (1000000).
Each display has `id`, `x`, `y`, `width`, `height` and `coordinateSpace`.
The identity and geometry must match the native snapshot when opening and
throughout the session. A topology or permission change stops idle sessions
through a native monitor as well as checks before input.

| Platform | Coordinate space | Scroll unit |
| --- | --- | --- |
| macOS | `display-top-left-points` | `pixel` |
| Windows | `display-top-left-physical-pixels` | `wheel-ticks` (120 native units per tick) |

Points are relative to the approved display's top-left corner. Both axes must
be nonnegative and strictly below its width/height. Display origins may be
negative. Requests cannot change the selected display by supplying new
coordinates. Scroll deltas are integers in [-1000000, 1000000] on each axis.

## Operations

`session.open` takes `display`, a nonempty unique `operations` array, and
`leaseMilliseconds` in [1, 60000]. The owner approves that exact request.
It returns `handle`, `display`, `operations`, `expiresAtMilliseconds` (Unix ms)
and `closed`. `session.describe {handle}` returns the same status, with
`cleanupError` if asynchronous release failed. `session.close {handle}` ends
the session; closing it again is harmless unless cleanup failed.

| Operation | Additional fields after `handle` |
| --- | --- |
| `session.move` | `point: {x, y}` |
| `session.down`, `session.up` | `point`, `button` |
| `session.drag` | `point` (start), `end: {x, y}`, `button` |
| `session.scroll` | `point`, `deltaX`, `deltaY` |

Input operations return `{}`. All fields are required; unknown fields are
rejected. Payloads are bounded to 16384 UTF-8 bytes. An ungranted operation is
`denied`; malformed input is `invalid`; an old handle is `stale`; an ended
session is `closed`; another held-input owner is `busy`. Native failures are
`denied`, `stale` or `io`. Errors contain no input payload.

There is one held-button owner per SDK process. Windows window and display
sessions share that owner. Display sessions also refuse to begin while a
native button is already pressed. This does not reserve the operating
system's pointer against a person or another process.

## Embedding and lifecycle

Swift apps add the `ExtPointerPeer` product from Ext and construct
`DisplayPointerHost(approve:)`. `makeService(identity:authorize:)` returns the
existing C-backed `ExtPluginPeer.PeerService`; discovery, authentication,
descriptor verification and transport remain Ext's peer protocol. The
approval callback receives `DisplayPointerApproval`, including the exact
display and requested operations. Call `revokeAll()` when grants change and
`close()` when its authenticated owner connection disconnects. Both invalidate
pending approvals and release held input. A replacement session gets a fresh
opaque handle. Use a separate host for a new owner connection.

Native Swift clients can use `SystemDisplayPointer.withSession` to tie cleanup
to an owning task, including cancellation while idle. .NET clients use
`DisplayPointer.OpenSession` with a lifetime `CancellationToken`, dispose on
revocation or owner disconnect, and await `Completion` to observe asynchronous
release errors. Swift exposes `cleanupError`; .NET exposes `CleanupError`.
Native sessions accept a duration up to one hour; the Ext contract caps it at
60 seconds. No operation renews a lease implicitly.

Close, cancellation, expiry, revocation and disconnect attempt release of only
the buttons that session pressed, without repositioning the cursor. An OS
refusal is reported as a cleanup error. Killing the process prevents its
cleanup handler from running; native timers require the host to remain alive.

## Installable providers

The platform releases include sealed `system.pointer.macos.zip` and
`system.pointer.windows.zip`. The private guests run through Ext's normal
package store and invocation protocol. Their immutable owner launch setting
`EXT_POINTER_DISPLAY_ID` grants one display ID; leaving it empty denies every
session open. Requests cannot supply or override that setting. Hosts still
authorize each invocation and choose the allowed operations. Stdio EOF closes
the provider and releases its held input.

## Verification

The shared cases in `tests/fixtures/system/pointer/v1/cases.json` cover point,
lease and scroll boundaries. Go, Swift and .NET tests consume them. Fake native
boundaries also test denial, exclusive ownership, idle topology changes,
expiry, cancellation and cleanup failure. The peer-wrapper tests check owner
approval, operation grants, handle replacement, revocation and disconnect.

```sh
go test ./src/ctx/system/capture/pointer
swift test --package-path pkg/ext-darwin/act/capture/surface --filter PointerTests
swift test --package-path pkg/ext-darwin --filter DisplayPointerHostTests
scripts/pointer-provider.sh
dotnet run --project pkg/ext-windows/act/capture/surface/Tests/Ext.System.Windows.Tests.csproj -- --require-pointer-interactive
```

For native macOS acceptance, run in an Accessibility-authorized interactive
session, leaving the fixture in the foreground:

```sh
EXT_SIGN_IDENTITY='<owner development identity>' scripts/surface-click-darwin.sh --display-pointer
```

On December 14, 2026, this command built the fixture and passed actual native
drag/scroll through the C-validated Swift peer service, owner denial, held
release on lease expiry/revocation/disconnect, and rejection after close.
The second window received zero input. One display was attached; a second
display was unavailable. When available the fixture places its control window
on that display. Windows CI requires the interactive native fixture: it
observes actual window messages for drag/up/scroll, checks non-input-desktop
permission denial, cancellation/expiry/close cleanup and the control window.
These fixtures use only Ext and dedicated test windows.

On December 14, 2026, the interactive Windows x64 CI fixture also passed actual
native drag and scroll, non-input-desktop permission denial, stale snapshot
denial, cancellation/expiry/close with a held button, and zero control-window
input. One display was available. The installed Windows provider then passed
`TestPointerProviderThroughExtHost` through the C host, including descriptor
verification, default owner denial, shared lease bounds and unknown-field
rejection. The macOS SDK release dry run built successfully with the new
`ExtPointerPeer` product and sealed pointer provider.

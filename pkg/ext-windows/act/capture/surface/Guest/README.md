# Windows surface resource guest

`system.surface.windows` uses the Windows `WindowSurface` library. The
`ext-windows` release seals it as a single-file Windows x64 Ext package. Version
1.1.0 adds the [selected-window session contract](../../../../../../src/ctx/system/capture/surface/session.md).
The stateless `ext.system.surface/v1` contract remains available for CTX.

## Open a session

Set `$verifiedSha256` to the archive digest from the release checksum file.

```powershell
ext package install .\system.surface.windows.zip --sha256 $verifiedSha256
ext package inspect system.surface.windows
ext package trust system.surface.windows
ext package serve system.surface.windows ext.system.surface.session@v1
```

Run the provider in the interactive Windows session that owns the target. A
local host can also open the reviewed package for `ext.system.surface.session/v1`
with the Ext host package APIs, using one guest connection for the whole
binding. Keep the guest open between discovery, bind, capture and input. The
target app continues to run after `close` or guest shutdown.

A peer opens the C peer directory on the same ledger, chooses the exact
installed identity and contract, and pins the selected advertisement digest.
For example, use `Engine.LivePeerDirectory` and `Engine.LivePeerClient` in
`ExtIO.Host`. Open a client exchange to verify its descriptor, then another
exchange for each call using the same advertisement and Ext session. The C
engine uses an authenticated local named pipe restricted to the current
Windows user. See the [peer API](../../../../../ext-dotnet/ExtIO.Host/README.md).

## Windows input

Discovery takes an explicit PID. Select a candidate from that process and bind
its session handle. The guest checks the HWND, window thread, process creation
time and observed bounds. Changes detected at use time invalidate the binding.
Each capture supplies fresh geometry and supersedes the previous capture handle.

Only `pointer-click` is advertised by this Windows session. The click point
must lie in the selected, foreground top-level window's directly exposed client
area. Each click sends an addressed down/up pair to that HWND independently
of the physical cursor and OS-wide button state. If focus changes during a press,
the guest sends the paired button-up to the original live window. Applications
that ignore button messages, or handle clicks through child HWNDs, require a
different capability. Keyboard, pointer move, drag and scroll, and Accessibility
return `unsupported`. Protected capture and native access refusal return
`denied`, ineligible foreground input returns `not_focused`, and expired
window or capture handles return `stale`.

## Interactive verification

Set `EXT_SURFACE_EXT`, `EXT_SURFACE_PACKAGE`, `EXT_PLUGIN_LIBRARY` and
`EXT_LEDGER_LIBRARY` to absolute paths to the CLI, sealed guest archive and
current native libraries. Run on a Windows desktop from the Ext source tree.

```powershell
dotnet run --project pkg/ext-windows/act/capture/surface/Tests/Ext.System.Windows.Tests.csproj -- --require-package-peer
```

The fixture installs and trusts the archive in a temporary Ext home. It checks
a real peer descriptor and capture, delivery of both button messages to the
selected window while focus changes to the control window, display-affinity
denial, stale references after move and close and across peer sessions, and
survival of both windows after detach.

# Windows surface resource guest

`system.surface.windows` uses the Windows `WindowSurface` library. The
`ext-windows` release seals it as a single-file Windows x64 Ext package. Version
1.1.0 added the [selected-window session contract](../../../../../../src/ctx/system/capture/surface/session.md),
and 1.2.0 the [windows of the desktop in use](#follow-the-desktop-in-use).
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
`EXT.IO.Host`. Open a client exchange to verify its descriptor, then another
exchange for each call using the same advertisement and Ext session. The C
engine uses an authenticated local named pipe restricted to the current
Windows user. See the [peer API](../../../../../ext-dotnet/EXT.IO.Host/README.md).

## Follow the desktop in use

The guest serves `ext.system.surface.desktop/v1` for the desktop it runs on, through
[`UserDesktop`](../UserDesktop.cs): `attach` names it, `windows` lists its windows, `wait` returns what
happens to them, and `detach` lets go. A record holds no title. The guest starts and closes nothing, so it
declares no `create`, `launch` or `destroy`.

A window's record, without its `window` handle, is the `target` of `ext.system.surface/v1`. A caller that
uses one guest connection for both contracts can also `bind` a window by the handle it is listed under. It
can bind any number of them, and again after `close` or after the window has moved. A minimized window can't
be bound until it is back on the screen.

The package carries the engine and the ledger, `ext_pledge_host.dll` and `ext_ledger.dll`, beside its
executable, and only this contract needs them. Name both when publishing:

```powershell
dotnet publish pkg/ext-windows/act/capture/surface/Guest/EXT.IO.Windows.Surface.Guest.csproj -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true -p:ExtPledgeLibrary=C:\path\to\ext_pledge_host.dll -p:ExtLedgerLibrary=C:\path\to\ext_ledger.dll
```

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

Set `EXT_SURFACE_EXT`, `EXT_SURFACE_PACKAGE`, `EXT_PLEDGE_LIBRARY` and
`EXT_LEDGER_LIBRARY` to absolute paths to the CLI, sealed guest archive and
current native libraries. Run on a Windows desktop from the Ext source tree.

```powershell
dotnet run --project pkg/ext-windows/act/capture/surface/Tests/EXT.IO.Windows.Surface.Tests.csproj -- --require-package-peer
```

The fixture installs and trusts the archive in a temporary Ext home. It checks
a real peer descriptor and capture, delivery of both button messages to the
selected window while focus changes to the control window, display-affinity
denial, stale references after move and close and across peer sessions, and
survival of both windows after detach. It also follows a window through the desktop contract.
Without a package, the tests do the same with `UserDesktop` when `EXT_HOST_LIBRARY` and
`EXT_LEDGER_LIBRARY` name the two libraries.

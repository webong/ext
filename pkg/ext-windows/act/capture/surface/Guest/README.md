# Windows surface resource guest

`system.surface.windows` uses the Windows `WindowSurface` library. The
`ext-windows` release seals it as a single-file Windows x64 Ext package. Version
1.1.0 added the [selected-window session contract](../../../../../../src/ctx/system/capture/surface/session.md),
1.2.0 the [windows of the desktop in use](#follow-the-desktop-in-use), and 1.3.0 `activate`, every
[input kind](#windows-input) on that desktop, and window titles in `discover`.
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

Discovery takes an explicit PID, and gives each window's title with `include_titles`. Select a candidate from that process and bind
its session handle. The guest checks the HWND, window thread, process creation
time and observed bounds. Changes detected at use time invalidate the binding.
Each capture supplies fresh geometry and supersedes the previous capture handle.

The session takes all six input kinds. None of them goes through the system's shared input, which Windows
gives to whichever window has the focus when it arrives. The guest posts messages to the selected window, or
to the control of it that is under the point or has the keyboard. If the focus changes, what is left isn't
sent, and a button or key that is down gets its release in the window where it went down.

- The window must be in front, and the point in the client area of a part of it that nothing covers. Otherwise
  the answer is `not_focused`, or `unsupported` on the frame. `activate` asks Windows to bring the window to
  the front. Windows often keeps a background program from doing that, and then the answer is `denied` and the
  person has to choose the window.
- The cursor doesn't move, and the state of the keys and buttons doesn't change. Programs that read those, or
  raw input, don't see this input.
- A key with modifiers is `unsupported`, because programs read Shift, Ctrl and Alt from that state.
- Text is typed as characters. A line break is the Enter key's, and other control characters except tab are
  `invalid`, since controls take them for shortcuts.
- An answer says that the messages are in the window's queue. The window handles them in its own time. One
  that doesn't respond is a `timeout`.
- A control that belongs to another process is `unsupported`.

Accessibility returns `unsupported`. Protected capture and a window that Windows keeps from the guest, such as
an elevated program's, return `denied`. Expired window or capture handles return `stale`.

With `--isolated-desktop`, on a desktop that nobody else uses, everything but a click goes through the
system's input, and keys can have modifiers.

## Interactive verification

Set `EXT_SURFACE_EXT`, `EXT_SURFACE_PACKAGE`, `EXT_PLEDGE_LIBRARY` and
`EXT_LEDGER_LIBRARY` to absolute paths to the CLI, sealed guest archive and
current native libraries. Run on a Windows desktop from the Ext source tree.

```powershell
dotnet run --project pkg/ext-windows/act/capture/surface/Tests/EXT.IO.Windows.Surface.Tests.csproj -- --require-package-peer
```

The fixture installs and trusts the archive in a temporary Ext home. It checks
a real peer descriptor and capture, delivery of both button messages to the
selected window while focus changes to the control window, drag, scroll, text and
keys that reach only the selected window, activation, display-affinity
denial, stale references after move and close and across peer sessions, and
survival of both windows after detach. It also follows a window through the desktop contract.
Without a package, the tests do the same with `UserDesktop` when `EXT_HOST_LIBRARY` and
`EXT_LEDGER_LIBRARY` name the two libraries.

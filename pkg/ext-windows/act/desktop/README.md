# Ext.Desktop.Windows

`Ext.Desktop.Windows` is Ext's Windows VM desktop provider library for `ext.system.surface.desktop/v1`
(`docs/adr-agent-desktop.md`, decision 10). It drives Windows's built-in Hyper-V Host Compute
Service (`computecore.dll`, HCS schema v2) to run isolated Windows and Linux desktop VMs
(`boundary: "kernel"`) and exposes `Guest/` as the `system.desktop.windows` Ext package.

**No VM has been booted with it yet.** Its tests use a fake VM and a scripted guest, and CI starts no
VM on Hyper-V. The same Linux guest and the same protocol work in the
[macOS provider](../../../ext-darwin/act/desktop/README.md).

- `HcsBackend.cs` writes the HCS v2 document and boots a VM from a copy of the disk, over UEFI for
  Windows or straight from a kernel for Linux. Enhanced session mode is off, so the clipboard is not
  shared. The VM ends with the provider's process.
- `DesktopGuest.cs` calls the guest in the VM through Ext's engine ([`ExtIO.Host`](../../../ext-dotnet/ExtIO.Host/README.md)),
  over a Hyper-V socket, which a Linux guest sees as vsock. A desktop whose guest does not answer in time has ended.
- `Desktops.cs` serves `ext.system.surface.desktop/v1`, `ext.system.surface.session/v1` and
  `ext.system.media/v1` with [`lib/surface`](../../../../lib/surface/README.md), which checks each call, keeps
  the limit and knows which VM a handle belongs to.
- `destroy` returns once the VM has stopped. If it does not stop, the handle and its slot stay.

## The C libraries

The package carries the engine, `ext_pledge_host.dll`, and `ext_surface.dll` beside its executable. Without
the first, `create` is `unavailable`; without the second the guest does not start. Name both when publishing:
the engine's DLL from an `ext-pledge` release or a build of `lib/pledge`, and the other from a build of
`lib/surface` with `-DEXT_SURFACE_SHARED=ON`.

```powershell
dotnet publish pkg/ext-windows/act/desktop/Guest/Ext.System.Desktop.Guest.csproj -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true -p:ExtPledgeLibrary=C:\path\to\ext_pledge_host.dll -p:ExtSurfaceLibrary=C:\path\to\ext_surface.dll
```

## Testing

The tests use both libraries, so name them:

```powershell
$env:EXT_HOST_LIBRARY = 'C:\path\to\ext_pledge_host.dll'
$env:EXT_SURFACE_LIBRARY = 'C:\path\to\ext_surface.dll'
dotnet run --project pkg/ext-windows/act/desktop/Tests/Ext.Desktop.Windows.Tests.csproj
```

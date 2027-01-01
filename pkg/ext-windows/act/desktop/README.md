# EXT.IO.Windows.Desktop

`EXT.IO.Windows.Desktop` is Ext's Windows VM desktop provider library for `ext.system.surface.desktop/v1`
(`docs/adr-agent-desktop.md`, decision 10). It drives Windows's built-in Hyper-V Host Compute
Service (`computecore.dll`, HCS schema v2) to run isolated Windows and Linux desktop VMs
(`boundary: "kernel"`) and exposes `Guest/` as the `system.desktop.windows` Ext package.

**No VM has been booted with it yet.** Its tests use a fake VM and a scripted guest, and CI starts no
VM on Hyper-V. The same Linux guest and the same protocol work in the
[macOS provider](../../../ext-darwin/act/desktop/README.md).

- `HcsBackend.cs` writes the HCS v2 document and boots a VM from a copy of the disk, over UEFI for
  Windows or straight from a kernel for Linux. Enhanced session mode is off, so the clipboard is not
  shared. The VM ends with the provider's process.
- `DesktopGuest.cs` calls the guest in the VM through Ext's engine ([`EXT.IO.Host`](../../../ext-dotnet/EXT.IO.Host/README.md)),
  over a Hyper-V socket, which a Linux guest sees as vsock. A desktop whose guest does not answer in time has ended.
- `Desktops.cs` serves `ext.system.surface.desktop/v1`, `ext.system.surface.session/v1` and
  `ext.system.media/v1` with [the engine](../../../../lib/pledge/surface.md), which checks each call, keeps
  the limit and knows which VM a handle belongs to.
- `destroy` returns once the VM has stopped. If it does not stop, the handle and its slot stay.

## The engine

The package carries the engine, `ext_pledge_host.dll`, beside its executable; without it the guest
does not start. Name the DLL of an `ext-pledge` release, or of a build of `lib/pledge`, when publishing:

```powershell
dotnet publish pkg/ext-windows/act/desktop/Guest/EXT.IO.Windows.Desktop.Guest.csproj -c Release -r win-x64 --self-contained true -p:PublishSingleFile=true -p:ExtPledgeLibrary=C:\path\to\ext_pledge_host.dll
```

## Testing

The tests host their scripted guest in the engine too, so name its library:

```powershell
$env:EXT_HOST_LIBRARY = 'C:\path\to\ext_pledge_host.dll'
dotnet run --project pkg/ext-windows/act/desktop/Tests/EXT.IO.Windows.Desktop.Tests.csproj
```

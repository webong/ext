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
- `DesktopLink.cs` speaks `ext.io.pc/v1` to the guest in the VM over a Hyper-V socket, which a Linux
  guest sees as vsock. A desktop whose guest does not answer in time has ended.
- `DesktopManager.cs` answers `create`, `describe` and `destroy`, and passes everything else on: the
  rest of `ext.system.surface.desktop/v1`, `ext.system.surface.session/v1` and `ext.system.media/v1`.
- `destroy` returns once the VM has stopped. If it does not stop, the handle and its slot stay.

## Testing

```powershell
dotnet run --project pkg/ext-windows/act/desktop/Tests/Ext.Desktop.Windows.Tests.csproj
```

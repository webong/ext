# Ext.Desktop.Windows

`Ext.Desktop.Windows` is Ext's Windows VM desktop provider library for `ext.system.desktop/v1`
(`docs/adr-agent-desktop.md`, decision 10). It drives Windows's built-in Hyper-V Host Compute
Service (`vmcompute.dll`, HCS schema v2) to run isolated Windows and Linux desktop VMs
(`boundary: "kernel"`) and exposes `Guest/` as the `system.desktop.windows` Ext package serving
`ext.system.desktop/v1`.

## Highlights

- **Contract fidelity:** `DesktopWire.cs` validates every request, response, limit, and error
  code against `tests/fixtures/system/desktop/v1/cases.json`.
- **Hyper-V HCS backend:** builds HCS v2 compute-system JSON for both Windows (UEFI + SCSI VHDX
  with enhanced session mode disabled so host clipboard redirection never leaks) and Linux
  (`LinuxKernelDirect` + SCSI VHDX) guests, communicating with the in-VM agent over `AF_HYPERV`
  (`HvSocket`) with no shared network required.
- **Lifecycle:** handles are canonical lowercase UUIDs; a VM that ends on its own transitions to
  `state: "ended"` (keeping its handle until `destroy`), and `destroy` shuts down/terminates the
  compute system, cleans up the cloned VHDX, and retires the handle (`stale`).

## Testing

```powershell
dotnet run --project pkg/ext-windows/act/desktop/Tests/Ext.Desktop.Windows.Tests.csproj
```

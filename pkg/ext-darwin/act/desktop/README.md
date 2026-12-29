# ExtDesktop (macOS)

`ExtDesktop` is Ext's macOS VM desktop provider library for `ext.system.desktop/v1`
(`docs/adr-agent-desktop.md`, decision 10). It drives macOS's built-in `Virtualization.framework`
to run isolated macOS and Linux desktop VMs (`boundary: "kernel"`) and exposes `Guest/` as the
`system.desktop.darwin` Ext package serving `ext.system.desktop/v1`.

## Highlights

- **Contract fidelity:** `DesktopWire.swift` validates all request, response, limit, and error-code
  rules against `tests/fixtures/system/desktop/v1/cases.json`.
- **Virtualization.framework backend:** supports both macOS (`VZMacOSBootLoader` +
  `VZMacGraphicsDeviceConfiguration` on Apple Silicon) and Linux (`VZLinuxBootLoader` +
  `VZVirtioGraphicsDeviceConfiguration`) guests, using `VZVirtioSocketDevice` (vsock) for
  host-guest `launch`, `windows`, and `wait` control without requiring shared networking.
- **macOS VM licence limit:** enforces Apple's two-concurrent-macOS-VM limit (reporting `limit`),
  maps `VZError.Code.virtualMachineLimitExceeded` to `limit`, and excludes Linux VMs from that
  quota.
- **Lifecycle:** handles are canonical lowercase UUIDs; a VM that stops on its own transitions to
  `state: "ended"` (keeping its handle until `destroy`), and `destroy` releases the VM slot and
  retires the handle (`stale`).

## Testing

```sh
swift test --package-path pkg/ext-darwin/act/desktop
```

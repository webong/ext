# ExtDesktop (macOS)

`ExtDesktop` is Ext's macOS VM desktop provider library for `ext.system.surface.desktop/v1`
(`docs/adr-agent-desktop.md`, decision 10). It drives macOS's built-in `Virtualization.framework`
to run isolated macOS and Linux desktop VMs (`boundary: "kernel"`) and exposes `Guest/` as the
`system.desktop.darwin` Ext package.

A Linux desktop works end to end, from the image that
[`scripts/linux-desktop-vm.sh`](../../../ext-linux/act/desktop/vm/README.md) builds. A macOS VM boots
from a prepared bundle, but nothing yet serves its desktop from inside, so `create` fails for one.

- `VirtualizationBackend.swift` boots the VM from a copy-on-write clone of the disk. A Linux VM has no
  display or input device, and its disk has no name once it runs, so nothing is left behind however the
  provider ends.
- `DesktopGuest.swift` calls the guest in the VM over vsock through Ext's engine (`ExtHost`), one call at a time. A
  desktop whose guest does not answer in time has ended.
- `Desktops.swift` serves `ext.system.surface.desktop/v1`, `ext.system.surface.session/v1` and
  `ext.system.media/v1` with [`lib/surface`](../../../../lib/surface/README.md), which checks each call, keeps
  the limit and knows which VM a handle belongs to. `Sources/CExtSurface` compiles it from source, with no
  library to build first.
- `destroy` returns once the VM has stopped. If it does not stop, the handle and its slot stay, and
  `destroy` can be called again.
- Apple allows two macOS VMs at a time, and a third is `limit`. Linux VMs don't count.

## Testing

```sh
swift test --package-path pkg/ext-darwin/act/desktop   # a scripted guest and a fake VM
scripts/linux-desktop-vm-macos.sh IMAGE                # boots real VMs; not in CI
```

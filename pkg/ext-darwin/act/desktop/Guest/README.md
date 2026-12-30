# macOS desktop VM resource guest

`ExtDesktopGuest` is a private Ext package executable (`system.desktop.darwin`) that serves
`ext.system.surface.desktop/v1`, `ext.system.surface.session/v1` and `ext.system.media/v1` over
`ext.io.pc/v1` JSON lines using `ExtDesktop` and Apple's `Virtualization.framework`.

## Configuration

The caller selects the base VM image explicitly through environment variables:

- **macOS guest (Apple Silicon):** set `EXT_DESKTOP_MACOS_BUNDLE` to a prepared VM bundle
  directory containing `disk.img`, `aux.img`, and `hardware-model.bin`.
- **Linux guest:** set `EXT_DESKTOP_LINUX_KERNEL` and `EXT_DESKTOP_LINUX_DISK` (optionally
  `EXT_DESKTOP_LINUX_INITRD` and `EXT_DESKTOP_LINUX_CMDLINE`).
  [`scripts/linux-desktop-vm.sh`](../../../../ext-linux/act/desktop/vm/README.md) builds both files.

The executable must be signed with `com.apple.security.virtualization`, or `create` is `denied`:

```sh
codesign --force --sign - --entitlements pkg/ext-darwin/act/desktop/Guest/entitlements.plist ExtDesktopGuest
```

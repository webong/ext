# Windows desktop VM resource guest

`EXT.IO.Windows.Desktop.Guest` is a private Ext package executable (`system.desktop.windows`) that
serves `ext.system.surface.desktop/v1`, `ext.system.surface.session/v1` and `ext.system.media/v1` over
`ext.io.pc/v1` JSON lines using `EXT.IO.Windows.Desktop` and Windows's Hyper-V Host Compute Service (`computecore.dll`).

## Configuration

The caller selects the base VM image explicitly through environment variables:

- **Windows guest:** set `EXT_DESKTOP_WINDOWS_DISK` to a prepared UEFI VHDX path.
- **Linux guest:** set `EXT_DESKTOP_LINUX_KERNEL` and `EXT_DESKTOP_LINUX_DISK` (optionally
  `EXT_DESKTOP_LINUX_CMDLINE`). A distribution's kernel needs `EXT_DESKTOP_LINUX_INITRD` too, for the
  modules of Hyper-V's disk. [`scripts/linux-desktop-vm.sh --hyper-v`](../../../../ext-linux/act/desktop/vm/README.md)
  builds all three files, on a machine of the same architecture.

Running live Hyper-V compute systems requires the Hyper-V feature enabled and appropriate
Hyper-V Administrators or elevated privileges.

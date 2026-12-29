# Windows desktop VM resource guest

`Ext.System.Desktop.Guest` is a private Ext package executable (`system.desktop.windows`) that
serves `ext.system.desktop/v1` over `ext.io.pc/v1` JSON lines using `Ext.Desktop.Windows` and
Windows's Hyper-V Host Compute Service (`vmcompute.dll`).

## Configuration

The caller selects the base VM image explicitly through environment variables:

- **Windows guest:** set `EXT_DESKTOP_WINDOWS_DISK` to a prepared UEFI VHDX path.
- **Linux guest:** set `EXT_DESKTOP_LINUX_KERNEL` and `EXT_DESKTOP_LINUX_DISK` (optionally
  `EXT_DESKTOP_LINUX_INITRD` and `EXT_DESKTOP_LINUX_CMDLINE`).

Running live Hyper-V compute systems requires the Hyper-V feature enabled and appropriate
Hyper-V Administrators or elevated privileges.

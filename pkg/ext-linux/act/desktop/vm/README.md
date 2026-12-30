# A Linux desktop's VM

The image that a VM provider boots to give a caller a Linux desktop with the `kernel` boundary: a
distribution's kernel, and a disk with the [guest](../guest/README.md), XWayland and any programs you
add. The macOS provider is [`pkg/ext-darwin/act/desktop`](../../../../ext-darwin/act/desktop/README.md)
and the Windows one [`pkg/ext-windows/act/desktop`](../../../../ext-windows/act/desktop/README.md).

```sh
scripts/linux-desktop.sh dist arm64                     # the guest, or take it from an ext release
scripts/linux-desktop-vm.sh dist/desktop-linux image foot xterm
scripts/linux-desktop-vm-macos.sh image                 # boots it on a Mac and drives both programs
```

It needs Docker, and builds for the machine's own architecture. The image is for you to build and keep:
Ext ships none.

- `init` is the VM's only init. It runs `desktop-linux serve <port>` as the user `desktop` and turns the
  VM off when that ends, which it does when the provider hangs up.
- `serve` takes one connection on a vsock port, from the VM's host only, and speaks `ext.io.pc/v1` on it.
  A `launch` there may carry `values`, the values of the variables it names, because those are the
  host's to know.
- `initrd` loads the modules of Hyper-V's disk. `--hyper-v` writes the disk as a VHDX.
- The VM has no network, no display device and no input device. The desktop is drawn in the guest.
- A provider boots a copy of the disk, so nothing a program writes outlives its desktop.

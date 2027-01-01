# ext-linux

The Linux platform package: C libraries for the Linux mechanisms ext uses, the
counterpart of [`ext-darwin`](../ext-darwin/README.md),
[`ext-android`](../ext-android/README.md) and
[`ext-windows`](../ext-windows/README.md).

| Directory | Provides |
| --- | --- |
| [`net`](net/README.md) | Local interface, address, route and resolver observation, without opening a remote connection |
| [`act/desktop`](act/desktop/README.md) | A headless Wayland compositor: a desktop of its own, with per-window input and capture, and the guest that serves it |
| [`act/capture/surface`](act/capture/surface/README.md) | Capture and input for one window of the X11 desktop in use, and the guest that serves it with that desktop's windows |
| [`act/terminal`](act/terminal/README.md) | A program in a pseudo-terminal, confined when it is given a grant, and the guest that serves it |

`act/guest` is what the guests written in C share: `ext.io.pc/v1` as JSON lines, and PNG.

The Linux network resource guest in `pkg/ext-linux/net/guest`
compiles `net` for its native read, and its tests run the shared
`tests/fixtures/system/network/v1` cases. Like the other platform packages, these
libraries import no Ext guest or product and choose no policy.

```sh
cmake -S pkg/ext-linux/net -B build/ext-linux-net
cmake --build build/ext-linux-net
ctest --test-dir build/ext-linux-net --output-on-failure
```

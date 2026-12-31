# Linux surface resource guest

`system.surface.linux` serves the X11 desktop it runs on, with two contracts:

| Contract | For |
| --- | --- |
| `ext.system.surface.desktop/v1` | `attach` names the desktop, `windows` lists its windows, `wait` returns what happens to them, and `detach` lets go |
| `ext.system.surface/v1` | [Capture and input](../README.md) for one window |

A window's record, without its `window` handle, is the `target` of `capture` and `input`. A record holds no
title. The guest starts and closes nothing, so it declares no `create`, `launch` or `destroy`.

- It shows the windows whose program says its process ID (`_NET_WM_PID`), as almost all do. Menus and
  other windows the window manager doesn't manage are not listed.
- Without `DISPLAY` it answers `unsupported`. A Wayland session shows an ordinary program no windows. If it
  runs XWayland, `DISPLAY` is set and only the X11 programs in it are seen.
- A PNG is at most 17 MiB, whatever `max_bytes` allows, so that it fits in a frame. A larger one is `limit`.

It joins three parts that don't know each other: the ledger's look at the windows, the engine's handles,
events and wait (`ext_pledge_surface_user_*`), and the library beside it.

The ext release for Linux builds and seals it for x86-64 and arm64. It needs glibc 2.35 or later and the
system's X11 libraries: libX11, libXext, libXtst and libXcomposite.

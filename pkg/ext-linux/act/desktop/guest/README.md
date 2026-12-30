# Linux desktop guest

`system.desktop.linux` serves three contracts over the [compositor](../README.md):

| Contract | For |
| --- | --- |
| `ext.system.surface.desktop/v1` | Creating desktops, starting programs in them, listing windows and waiting for changes |
| `ext.system.surface.session/v1` | Capture and input for one window of a desktop. A caller may bind any number of them |
| `ext.system.media/v1` | A viewer's JPEG frames of a whole desktop, scaled down to fit a sample |

The `ax-*` operations answer `unsupported`: there is no Accessibility tree yet.

## Isolation

Each desktop is a process with its own user, mount, network and IPC namespaces, and its programs run
in them:

- `/run/user/<uid>` and the guest's own `XDG_RUNTIME_DIR` are empty there, and so is `/tmp/.X11-unix`
  until the desktop's own X server puts its socket in it. The user's Wayland, X11, session bus,
  audio and keyring sockets are not found. A host that starts the guest without `XDG_RUNTIME_DIR`
  should know that a runtime directory in an unusual place stays visible;
- the desktop's own Wayland socket is on a filesystem that only the desktop sees;
- a Landlock domain keeps programs from reaching those sockets through `/proc/<pid>/root`, and, on
  Linux 6.12 or later, from signalling the user's other processes;
- programs have no capabilities and can't gain any, so `sudo` and other setuid programs don't work.

Where the system allows none of this, `create` returns `unavailable`. Ubuntu restricts it with
`kernel.apparmor_restrict_unprivileged_userns`, and Docker with its default seccomp profile.

**Programs still have the user's files**, and the system bus. They have **no network**, not even
loopback. Run code you don't trust in [a VM](../vm/README.md),
which this guest serves too.

## Behaviour

- `launch` passes on the guest's own value of each environment variable it names, so the host decides
  which values the guest has. Variables that lead to the user's session are never passed on.
- A guest holds at most 8 desktops, each of at most 67,108,864 pixels.
- `destroy` gives programs up to two seconds, then kills them. When the host closes the session, or
  kills the guest, every desktop ends by itself in the same way after half a second.
- A desktop whose process dies is `ended`, and its programs are stopped.

- X11 programs run where the system has XWayland. Each desktop has its own X server, started by its
  first X11 program. It takes a display number with a lock file in the shared `/tmp`, as every X server
  does, so an X server the user starts later gets the next number.

## Build

It builds from a checkout, with libjpeg and libpng besides the compositor's dependencies.
`scripts/linux-desktop.sh` builds and tests both in a container.

The `ext` release ships it sealed as `system.desktop.linux-<arch>.zip`, from the next release on.
The release's `checksums.txt` has its digest:

```sh
ext package install ./system.desktop.linux-amd64.zip --sha256 <digest>
ext package inspect system.desktop.linux
ext package trust system.desktop.linux
```

The released program needs glibc 2.38 and the distribution's Wayland server (1.24 or later), xkbcommon,
pixman, libdrm and XCB libraries, among them the ewmh, icccm, res and composite ones. It runs
X11 programs where Xwayland, xkbcomp and libEGL are installed. `desktop-linux licenses` prints the
notices of what is linked into it.

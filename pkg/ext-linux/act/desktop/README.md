# Linux desktop

`ext_linux_desktop` is a headless Wayland compositor as a C library: one desktop with its own
windows, pixels and input, and no screen. It is Ext's own Linux provider for the
[desktop ADR](../../../../docs/adr-agent-desktop.md) (section 6). The API is
[`include/ext_desktop.h`](include/ext_desktop.h), and [`guest`](guest/README.md) serves it to Ext.

- **Input reaches the window it names.** Pointer events, text and keys go to that window's surface,
  whatever has focus. Text is any script, through keymaps made for the characters in it.
- **A capture is the window's own content**, whatever covers it. Covered windows keep drawing.
- **Events** say when windows open, close, move and take focus, and which regions were redrawn.
- **Only the desktop's programs connect.** The socket is in a directory of the caller's that only
  this user can enter, and a client that does not descend from the compositor is refused. A caller
  may open no socket at all: each program then gets one connection handed to it.
- **Destroy stops everything the desktop started**, including processes that left their session,
  and reports it if one could not be stopped.

The library is not a sandbox. Programs run as the calling user with that user's files, network and
D-Bus sockets; it only leaves the session's variables out of their environment. Isolation is the
caller's, and the guest adds it.

## X11 programs

With `x11` set in its options, the desktop runs X11 programs through the system's XWayland, which the
first of them starts and which ends when they have been gone for ten seconds. Without XWayland on the
system, programs get no `DISPLAY`. The X server lets in every process that reaches its sockets, in
`/tmp/.X11-unix` and in the network namespace, so a caller sets `x11` only where both are private.

X11 windows are listed, captured and driven like the others, with two differences:

- a menu or tooltip is a window of its own, above the others, that never has the focus. A Wayland
  program's menu is part of its window;
- text with characters that a US keyboard lacks takes 100 ms more for each 47 different ones, because
  an X11 program looks characters up in the keymap of the moment.

An X11 program is drawn at a scale of 1 and enlarged on a desktop with a larger scale.

## Processes

A process holds one desktop at a time and becomes the subreaper of its programs, so a program with
other children gives the desktop a process of its own.

## Dependencies

[wlroots](https://gitlab.freedesktop.org/wlroots/wlroots) 0.20.3, linked statically and unmodified.
[`wlroots/build.sh`](wlroots/build.sh) downloads it by SHA-256 and builds it with the headless
backend and pixman renderer only: no GPU, session or input device code. Its licence is
[`wlroots/LICENSE`](wlroots/LICENSE). The rest comes from the distribution, and Ubuntu 26.04's
Wayland libraries are new enough.

## Build and test

From any machine with Docker, at the repository root:

```sh
scripts/linux-desktop.sh
```

It builds the container in [`Dockerfile`](Dockerfile) (a few minutes the first time) and runs the
tests with AddressSanitizer and UndefinedBehaviorSanitizer. They drive real Wayland programs, among
them the foot terminal, and X11 ones, among them xterm, and check what those programs received and drew.

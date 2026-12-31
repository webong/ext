# Windows of the X11 desktop in use

`ext_linux_surface` captures one window of the X11 desktop a person is using, and sends it input, as a C
library. The API is [`include/ext_x11_surface.h`](include/ext_x11_surface.h), and
[`guest`](guest/README.md) serves it to Ext. A desktop of one's own is
[`act/desktop`](../../desktop/README.md)'s.

A window is named by the record that the ledger's `windows` look gives it. Every call checks, with no
other program able to change the display in between, that the window is still that one, in that place.

## Capture

A capture is the window's own content, without its frame, whatever covers it.

- With a compositor, as most desktops have, the X server already keeps every window whole.
- Without one, a window that is covered or partly beyond the edge is drawn in memory for 150 ms, so that
  its program fills in the missing parts. The person sees at most a flicker.
- A minimized window has no content: `UNAVAILABLE`.
- Windows with a palette instead of colours are `UNSUPPORTED`.

## Input

Input goes through the X server's XTEST extension and moves the person's own pointer.

- **The window must have the focus**, for the pointer too, and nothing may cover the point. Otherwise it is
  `NOT_FOCUSED`. A menu is a window of its own, so a point under it counts as covered.
- **It doesn't mix with the person's.** While a modifier, a button or, for the keyboard, any key is held,
  or a menu or a lock screen has the keyboard, it is `BUSY`. Pointer input waits up to 200 ms for that to
  pass, because a window manager can hold a click back for an instant.
- **Text is any script.** Characters are typed with the keys of the current layout. For one the layout
  lacks, a key that does nothing is given that character for 100 ms, and then nothing again. Caps Lock
  doesn't change what is typed, and is on again afterwards.
- Each character given to a key makes every program read the keymap again. openbox takes a while over it: it
  answered about 3 seconds late after 100 different characters that the layout lacks.
- A key the layout lacks is `UNSUPPORTED`. A window manager still acts on its own shortcuts.
- A scroll counts wheel steps, positive to the right and up, at most 1000.
- A program killed in the middle of a drag can leave the button down.

X11 lets every program of the display do all of this. Who may ask is the host's to decide.

## Test

`scripts/linux-surface.sh` builds it in a container and runs the live test there under AddressSanitizer
and UndefinedBehaviorSanitizer: on an X server with a window manager, with a compositor too, and with
neither.

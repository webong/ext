/* An X11 program for the live test: a window that says what it receives, and does what its input says.
 *
 *   window RRGGBB WIDTH HEIGHT X Y
 *
 * It fills itself with the colour, and with white in its two far corners when it is asked to draw. */
#include <X11/XKBlib.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static Display *display;
static Window root, window;
static GC white;
static int width, height;
static int freezes; /* as a window manager does: the pointer stands still until it has looked at a press */

static Window make(int x, int y, int w, int h, unsigned long colour) {
  Window made = XCreateSimpleWindow(display, root, x, y, (unsigned)w, (unsigned)h, 0, 0, colour);
  long pid = getpid();
  XChangeProperty(display, made, XInternAtom(display, "_NET_WM_PID", False), 6 /* CARDINAL */, 32, PropModeReplace, (unsigned char *)&pid, 1);
  XSizeHints hints = {.flags = USPosition | USSize, .x = x, .y = y, .width = w, .height = h};
  XSetWMNormalHints(display, made, &hints);
  return made;
}

/* Opens and closes windows for a while, so that they go away while others look at them. */
static void churn(int count) {
  for (int i = 0; i < count; i++) {
    Window made[8];
    for (int k = 0; k < 8; k++) XMapWindow(display, made[k] = make(0, 0, 20, 20, 0));
    XFlush(display);
    usleep(500);
    for (int k = 0; k < 8; k++) XDestroyWindow(display, made[k]);
    XFlush(display);
  }
}

static void obey(char *line) {
  int x, y;
  KeyCode shift = XKeysymToKeycode(display, XK_Shift_L);
  if (sscanf(line, "move %d %d", &x, &y) == 2) XMoveWindow(display, window, x, y);
  else if (!strcmp(line, "hide")) XIconifyWindow(display, window, DefaultScreen(display));
  else if (!strcmp(line, "show")) XMapRaised(display, window);
  else if (!strcmp(line, "focus")) XSetInputFocus(display, window, RevertToPointerRoot, CurrentTime), XRaiseWindow(display, window);
  else if (!strcmp(line, "raise")) XRaiseWindow(display, window);
  else if (!strcmp(line, "grab")) XGrabKeyboard(display, window, True, GrabModeAsync, GrabModeAsync, CurrentTime);
  else if (!strcmp(line, "ungrab")) XUngrabKeyboard(display, CurrentTime);
  else if (!strcmp(line, "caps")) XkbLockModifiers(display, XkbUseCoreKbd, LockMask, LockMask);
  else if (!strcmp(line, "caps?")) {
    XkbStateRec state;
    XkbGetState(display, XkbUseCoreKbd, &state);
    printf("caps %d\n", !!(state.locked_mods & LockMask));
    XkbLockModifiers(display, XkbUseCoreKbd, LockMask, 0);
  } else if (!strcmp(line, "hold")) XTestFakeKeyEvent(display, shift, True, CurrentTime);
  else if (!strcmp(line, "let go")) XTestFakeKeyEvent(display, shift, False, CurrentTime);
  else if (!strcmp(line, "left-handed")) XSetPointerMapping(display, (unsigned char[]){3, 2, 1, 4, 5, 6, 7, 8, 9, 10}, 10);
  else if (!strcmp(line, "right-handed")) XSetPointerMapping(display, (unsigned char[]){1, 2, 3, 4, 5, 6, 7, 8, 9, 10}, 10);
  else if (sscanf(line, "churn %d", &x) == 1) churn(x);
  else if (!strcmp(line, "freeze"))
    freezes = 1, XGrabButton(display, AnyButton, AnyModifier, window, True, ButtonPressMask, GrabModeSync, GrabModeAsync, None, None);
  else if (!strcmp(line, "thaw")) freezes = 0, XUngrabButton(display, AnyButton, AnyModifier, window);
  XSync(display, False);
  printf("did %s\n", line);
}

static void say(XEvent *e) {
  static Atom delete;
  if (!delete) delete = XInternAtom(display, "WM_DELETE_WINDOW", False);
  if (e->type == MappingNotify) XRefreshKeyboardMapping(&e->xmapping);
  if (freezes && e->type == ButtonPress) {
    static int again; /* the press comes once more when it is let through */
    if ((again = !again)) {
      usleep(50000);
      XAllowEvents(display, ReplayPointer, e->xbutton.time);
      XFlush(display);
      return;
    }
  }
  if (e->type == Expose) {
    XFillRectangle(display, window, white, 0, 0, 10, 10);
    XFillRectangle(display, window, white, width - 10, height - 10, 10, 10);
  }
  if (e->type == FocusIn || e->type == FocusOut)
    if (e->xfocus.mode == NotifyNormal) printf("focus %d\n", e->type == FocusIn);
  if (e->type == MotionNotify) printf("motion %d %d\n", e->xmotion.x, e->xmotion.y);
  if (e->type == ButtonPress || e->type == ButtonRelease)
    printf("button %u %d %d %d\n", e->xbutton.button, e->type == ButtonPress, e->xbutton.x, e->xbutton.y);
  if (e->type != KeyPress) return;
  char ignored[8];
  KeySym symbol;
  XLookupString(&e->xkey, ignored, sizeof ignored, &symbol, NULL);
  if (IsModifierKey(symbol)) return;
  unsigned long rune = symbol >= 0x20 && symbol <= 0xff ? symbol : (symbol & 0xff000000) == 0x01000000 ? symbol & 0xffffff : 0;
  if (rune && !(e->xkey.state & (ControlMask | Mod1Mask | Mod4Mask))) printf("text %lx\n", rune);
  else printf("key %x %s\n", e->xkey.state & (ShiftMask | ControlMask | Mod1Mask | Mod4Mask), XKeysymToString(symbol));
}

int main(int argc, char **argv) {
  if (argc != 6 || !(display = XOpenDisplay(NULL))) return 2;
  setvbuf(stdout, NULL, _IOLBF, 0);
  root = DefaultRootWindow(display);
  width = atoi(argv[2]), height = atoi(argv[3]);
  window = make(atoi(argv[4]), atoi(argv[5]), width, height, strtoul(argv[1], NULL, 16));
  white = XCreateGC(display, window, GCForeground, &(XGCValues){.foreground = 0xffffff});
  XSelectInput(display, window, ExposureMask | KeyPressMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | FocusChangeMask);
  XMapWindow(display, window);
  struct pollfd on[] = {{.fd = 0, .events = POLLIN}, {.fd = ConnectionNumber(display), .events = POLLIN}};
  for (;;) {
    char line[128];
    while (XPending(display)) {
      XEvent e;
      XNextEvent(display, &e);
      say(&e);
    }
    if (poll(on, 2, -1) < 0) return 1;
    if (!on[0].revents) continue;
    size_t n = 0;
    while (n < sizeof line - 1 && read(0, line + n, 1) == 1 && line[n] != '\n') n++;
    line[n] = 0;
    if (!n) return 0; /* the test ended */
    obey(line);
  }
}

/* An X11 program for the tests: a window of one colour that appends what it receives to a file, in
 * the words tests/client.c uses.
 *
 *   x11 LOG RRGGBB WIDTH HEIGHT [menu|stubborn]
 *
 * menu opens an override-redirect window at the pointer on a click, which a click on it closes. F2
 * moves and resizes the window, and F3 makes it cover the desktop, or stop. */
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE *out;

static void rune(unsigned long c) {
  if (c < 0x80) fprintf(out, "text %c\n", (int)c);
  else if (c < 0x800) fprintf(out, "text %c%c\n", (int)(0xc0 | c >> 6), (int)(0x80 | (c & 63)));
  else if (c < 0x10000) fprintf(out, "text %c%c%c\n", (int)(0xe0 | c >> 12), (int)(0x80 | (c >> 6 & 63)), (int)(0x80 | (c & 63)));
  else fprintf(out, "text %c%c%c%c\n", (int)(0xf0 | c >> 18), (int)(0x80 | (c >> 12 & 63)), (int)(0x80 | (c >> 6 & 63)), (int)(0x80 | (c & 63)));
}

int main(int argc, char **argv) {
  if (argc < 5 || !(out = fopen(argv[1], "a"))) return 2;
  setvbuf(out, NULL, _IOLBF, 0);
  const char *mode = argc > 5 ? argv[5] : "", *name = getenv("DISPLAY");
  fprintf(out, "env DISPLAY=%s\n", name ? name : "(unset)");
  if (!strcmp(mode, "stubborn")) signal(SIGTERM, SIG_IGN);
  Display *display = XOpenDisplay(NULL);
  if (!display) {
    fprintf(out, "refused\n");
    return 1;
  }
  int screen = DefaultScreen(display), width = atoi(argv[3]), height = atoi(argv[4]);
  Window root = RootWindow(display, screen), menu = 0;
  Window window = XCreateSimpleWindow(display, root, 0, 0, (unsigned)width, (unsigned)height, 0, 0, strtoul(argv[2], NULL, 16));
  long events = KeyPressMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | EnterWindowMask | FocusChangeMask | StructureNotifyMask;
  XSelectInput(display, window, events);
  XStoreName(display, window, "X11 test");
  XMapWindow(display, window);
  fprintf(out, "screen %d %d\n", DisplayWidth(display, screen), DisplayHeight(display, screen));
  for (XEvent e;;) {
    XNextEvent(display, &e);
    const char *who = menu && e.xany.window == menu ? "menu " : "";
    if (e.type == MappingNotify) XRefreshKeyboardMapping(&e.xmapping);
    if (e.type == EnterNotify) fprintf(out, "%senter %d %d\n", who, e.xcrossing.x, e.xcrossing.y);
    if (e.type == MotionNotify) fprintf(out, "%smotion %d %d\n", who, e.xmotion.x, e.xmotion.y);
    if (e.type == FocusIn) fprintf(out, "%sfocus\n", who);
    if (e.type == ConfigureNotify) fprintf(out, "%ssize %d %d\n", who, e.xconfigure.width, e.xconfigure.height);
    if (e.type == ButtonPress || e.type == ButtonRelease) fprintf(out, "%sbutton %u %d\n", who, e.xbutton.button, e.type == ButtonPress);
    if (e.type == ButtonPress && !strcmp(mode, "menu") && !menu) {
      XSetWindowAttributes set = {.override_redirect = True, .background_pixel = 0x0000ff, .event_mask = events};
      menu = XCreateWindow(display, root, e.xbutton.x_root, e.xbutton.y_root, 120, 80, 0, CopyFromParent, InputOutput, CopyFromParent,
                           CWOverrideRedirect | CWBackPixel | CWEventMask, &set);
      XMapRaised(display, menu);
    } else if (e.type == ButtonRelease && *who) {
      XDestroyWindow(display, menu);
      menu = 0;
    }
    if (e.type == KeyPress) {
      char ignored[8];
      KeySym symbol;
      XLookupString(&e.xkey, ignored, sizeof ignored, &symbol, NULL);
      if (IsModifierKey(symbol)) continue;
      if (e.xkey.state & (ControlMask | Mod1Mask | Mod4Mask))
        fprintf(out, "key %s%s%s%s\n", e.xkey.state & ControlMask ? "control+" : "", e.xkey.state & Mod1Mask ? "alt+" : "",
                e.xkey.state & Mod4Mask ? "command+" : "", XKeysymToString(symbol));
      else if (symbol >= 0x20 && symbol <= 0xff) rune(symbol);
      else if ((symbol & 0xff000000) == 0x01000000) rune(symbol & 0xffffff);
      else fprintf(out, "key %s\n", XKeysymToString(symbol));
      if (symbol == XK_F2) XMoveResizeWindow(display, window, 300, 200, 150, 90);
      if (symbol == XK_F3) {
        XEvent ask = {.xclient = {.type = ClientMessage, .window = window, .message_type = XInternAtom(display, "_NET_WM_STATE", False), .format = 32}};
        ask.xclient.data.l[0] = 2; /* toggle */
        ask.xclient.data.l[1] = (long)XInternAtom(display, "_NET_WM_STATE_FULLSCREEN", False);
        XSendEvent(display, root, False, SubstructureRedirectMask | SubstructureNotifyMask, &ask);
      }
    }
  }
}

#ifndef EXT_X11_INTERNAL_H
#define EXT_X11_INTERNAL_H
#include "ext_x11_surface.h"

#include <X11/Xlib.h>

struct ext_x11 {
  Display *display;
  Window root;
  bool failed;    /* a request failed since this was last cleared */
  bool composite, xtest;
  struct ext_x11 *next;
};

int64_t x11_now_ms(void);
void x11_sleep(int ms);
/* Finds the window and checks its place. */
ext_x11_status x11_find(ext_x11 *x, const ext_x11_window *window, Window *found, XWindowAttributes *attributes);
/* Whether window is ancestor, or is inside it. */
bool x11_inside(ext_x11 *x, Window window, Window ancestor);
#endif

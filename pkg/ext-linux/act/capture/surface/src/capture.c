#include "internal.h"

#include <X11/Xutil.h>
#include <X11/extensions/Xcomposite.h>
#include <stdio.h>
#include <stdlib.h>

/* What a program needs to draw the parts of its window that nothing had asked it for. */
#define REDRAW_MS 150

static bool composited(ext_x11 *x) {
  char name[32];
  snprintf(name, sizeof name, "_NET_WM_CM_S%d", DefaultScreen(x->display));
  return XGetSelectionOwner(x->display, XInternAtom(x->display, name, False)) != None;
}

/* Whether a part of the window isn't on the screen: beyond its edge, or under another window. */
static bool covered(ext_x11 *x, Window window, const ext_x11_window *at) {
  int screen = DefaultScreen(x->display);
  if (at->x < 0 || at->y < 0 || at->x + at->width > DisplayWidth(x->display, screen) || at->y + at->height > DisplayHeight(x->display, screen)) return true;
  Window root, parent, *children = NULL;
  unsigned int count = 0;
  bool above = false, over = false;
  if (!XQueryTree(x->display, x->root, &root, &parent, &children, &count)) return false;
  for (unsigned int i = 0; i < count && !over; i++) { /* from the bottom to the top */
    XWindowAttributes a;
    if (!above) {
      above = x11_inside(x, window, children[i]);
      continue;
    }
    if (!XGetWindowAttributes(x->display, children[i], &a) || a.map_state != IsViewable || a.class != InputOutput) continue;
    int width = a.width + 2 * a.border_width, height = a.height + 2 * a.border_width;
    over = a.x < at->x + at->width && at->x < a.x + width && a.y < at->y + at->height && at->y < a.y + height;
  }
  if (children) XFree(children);
  return over;
}

struct channel {
  unsigned long mask;
  int shift;
};
static struct channel channel(unsigned long mask) {
  struct channel c = {mask, 0};
  while (c.mask && !(c.mask & 1)) c.mask >>= 1, c.shift++;
  return c;
}
static unsigned value(struct channel c, unsigned long pixel) {
  return c.mask ? (unsigned)((pixel >> c.shift & c.mask) * 255 / c.mask) : 0;
}

static ext_x11_status convert(XImage *source, const XWindowAttributes *a, ext_x11_image *image) {
  const Visual *visual = a->visual;
  if (visual->class != TrueColor && visual->class != DirectColor) return EXT_X11_UNSUPPORTED;
  unsigned long colours = visual->red_mask | visual->green_mask | visual->blue_mask;
  struct channel part[4] = {channel(visual->red_mask), channel(visual->green_mask), channel(visual->blue_mask),
                            channel(a->depth == 32 ? 0xffffffffUL & ~colours : 0)};
  uint8_t *out = malloc((size_t)source->width * (size_t)source->height * 4);
  if (!out) return EXT_X11_LIMIT;
  *image = (ext_x11_image){source->width, source->height, out};
  for (int y = 0; y < source->height; y++)
    for (int x = 0; x < source->width; x++, out += 4) {
      unsigned long pixel = XGetPixel(source, x, y);
      unsigned alpha = part[3].mask ? value(part[3], pixel) : 255;
      for (int i = 0; i < 3; i++) {
        unsigned v = value(part[i], pixel);
        out[i] = (uint8_t)(alpha == 255 ? v : !alpha ? 0 : v >= alpha ? 255 : v * 255 / alpha);
      }
      out[3] = (uint8_t)alpha;
    }
  return EXT_X11_OK;
}

/* Checks the window and reads it, with nothing in between. */
static ext_x11_status read_window(ext_x11 *x, const ext_x11_window *window, XWindowAttributes *a, XImage **source) {
  Window found;
  XGrabServer(x->display);
  ext_x11_status status = x11_find(x, window, &found, a);
  if (!status && a->map_state != IsViewable) status = EXT_X11_UNAVAILABLE;
  if (!status && !(*source = XGetImage(x->display, found, 0, 0, (unsigned)a->width, (unsigned)a->height, AllPlanes, ZPixmap)))
    status = EXT_X11_UNAVAILABLE;
  XUngrabServer(x->display);
  XSync(x->display, False);
  return status;
}

ext_x11_status ext_x11_capture(ext_x11 *x, const ext_x11_window *window, int max_pixels, int64_t within_ms, ext_x11_image *image) {
  int64_t end = x11_now_ms() + within_ms;
  XWindowAttributes a;
  Window found;
  *image = (ext_x11_image){0};
  ext_x11_status status = x11_find(x, window, &found, &a);
  if (status) return status;
  if (a.map_state != IsViewable) return EXT_X11_UNAVAILABLE;
  if ((int64_t)a.width * a.height > max_pixels) return EXT_X11_LIMIT;
  bool redirected = !composited(x) && covered(x, found, window);
  if (redirected) {
    if (!x->composite) return EXT_X11_UNAVAILABLE;
    if (within_ms <= REDRAW_MS) return EXT_X11_TIMEOUT;
    XCompositeRedirectWindow(x->display, found, CompositeRedirectAutomatic);
    XSync(x->display, False);
    x11_sleep(REDRAW_MS);
  }
  XImage *source = NULL;
  status = read_window(x, window, &a, &source);
  if (redirected) {
    XCompositeUnredirectWindow(x->display, found, CompositeRedirectAutomatic);
    XSync(x->display, False);
  }
  if (!status) status = convert(source, &a, image);
  if (source) XDestroyImage(source);
  if (!status && x11_now_ms() >= end) {
    free(image->pixels);
    *image = (ext_x11_image){0};
    status = EXT_X11_TIMEOUT;
  }
  return status;
}

#define _GNU_SOURCE
#include "internal.h"

#include "sha256.h"

#include <X11/Xatom.h>
#include <X11/extensions/XTest.h>
#include <X11/extensions/Xcomposite.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Xlib has one error handler for the whole program, and its own ends it. A window can go away at any
 * time, so while a connection of this library is open its errors are noted and all others passed on. */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct ext_x11 *open_ones;
static int (*others)(Display *, XErrorEvent *);

static int on_error(Display *display, XErrorEvent *event) {
  bool own = false;
  pthread_mutex_lock(&lock);
  for (struct ext_x11 *x = open_ones; x; x = x->next)
    if (x->display == display) own = x->failed = true;
  int (*pass)(Display *, XErrorEvent *) = own ? NULL : others;
  pthread_mutex_unlock(&lock);
  return pass ? pass(display, event) : 0;
}

int64_t x11_now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
void x11_sleep(int ms) { nanosleep(&(struct timespec){ms / 1000, ms % 1000 * 1000000L}, NULL); }

ext_x11_status ext_x11_open(const char *name, ext_x11 **out) {
  int a, b, c, d;
  struct ext_x11 *x = calloc(1, sizeof *x);
  *out = NULL;
  if (!x || !(x->display = XOpenDisplay(name))) {
    free(x);
    return EXT_X11_UNAVAILABLE;
  }
  x->root = DefaultRootWindow(x->display);
  pthread_mutex_lock(&lock);
  if (!open_ones) others = XSetErrorHandler(on_error);
  x->next = open_ones;
  open_ones = x;
  pthread_mutex_unlock(&lock);
  x->composite = XCompositeQueryExtension(x->display, &a, &b) && XCompositeQueryVersion(x->display, &c, &d) && (c || d >= 2);
  x->xtest = XTestQueryExtension(x->display, &a, &b, &c, &d);
  *out = x;
  return EXT_X11_OK;
}

void ext_x11_close(ext_x11 *x) {
  if (!x) return;
  XCloseDisplay(x->display);
  pthread_mutex_lock(&lock);
  for (struct ext_x11 **at = &open_ones; *at; at = &(*at)->next)
    if (*at == x) {
      *at = x->next;
      break;
    }
  if (!open_ones) XSetErrorHandler(others);
  pthread_mutex_unlock(&lock);
  free(x);
}

bool ext_x11_takes_input(const ext_x11 *x) { return x->xtest; }

/* The first longs of a property in 32-bit format. The caller frees them with XFree. */
static unsigned long *property(ext_x11 *x, Window window, const char *name, Atom type, long most, unsigned long *count) {
  Atom actual, atom = XInternAtom(x->display, name, True);
  int format = 0;
  unsigned long left;
  unsigned char *data = NULL;
  *count = 0;
  if (!atom || XGetWindowProperty(x->display, window, atom, 0, most, False, type, &actual, &format, count, &left, &data)) return NULL;
  if (data && format == 32 && *count) return (unsigned long *)data;
  if (data) XFree(data);
  *count = 0;
  return NULL;
}

static void hash_text(ext_hash *hash, const char *text, bool last) {
  ext_hash_update(hash, (const uint8_t *)text, strlen(text) + !last);
}
/* The ID that the ledger gives a window: a digest of these four, with a NUL between them. */
static void window_id(const ext_x11_window *window, Window native, char out[32]) {
  char pid[16], number[24], hex[65];
  uint8_t digest[32];
  ext_hash hash;
  snprintf(pid, sizeof pid, "%d", (int)window->pid);
  snprintf(number, sizeof number, "%lu", native);
  ext_hash_init(&hash);
  hash_text(&hash, "window", false);
  hash_text(&hash, pid, false);
  hash_text(&hash, window->process_start_id, false);
  hash_text(&hash, number, true);
  ext_hash_finish(&hash, digest);
  ext_hash_hex(digest, hex);
  snprintf(out, 32, "window:%.24s", hex);
}

ext_x11_status x11_find(ext_x11 *x, const ext_x11_window *window, Window *found, XWindowAttributes *attributes) {
  unsigned long count, *list = property(x, x->root, "_NET_CLIENT_LIST", XA_WINDOW, 65536, &count);
  if (!list) { /* no window manager that says */
    Window root, parent;
    unsigned int children = 0;
    if (!XQueryTree(x->display, x->root, &root, &parent, &list, &children)) list = NULL;
    count = children;
  }
  *found = None;
  for (unsigned long i = 0; i < count && !*found; i++) {
    char id[32];
    window_id(window, list[i], id);
    if (!strcmp(id, window->id)) *found = list[i];
  }
  if (list) XFree(list);
  if (!*found) return EXT_X11_STALE;

  int left, top;
  Window child;
  unsigned long *pid = property(x, *found, "_NET_WM_PID", XA_CARDINAL, 1, &count);
  bool same = pid && (int32_t)*pid == window->pid;
  if (pid) XFree(pid);
  return same && XGetWindowAttributes(x->display, *found, attributes) &&
                 XTranslateCoordinates(x->display, *found, x->root, 0, 0, &left, &top, &child) && left == window->x &&
                 top == window->y && attributes->width == window->width && attributes->height == window->height
             ? EXT_X11_OK
             : EXT_X11_STALE;
}

bool x11_inside(ext_x11 *x, Window window, Window ancestor) {
  while (window != ancestor) {
    Window root, parent = None, *children = NULL;
    unsigned int count;
    if (window == None || window == PointerRoot || !XQueryTree(x->display, window, &root, &parent, &children, &count)) return false;
    if (children) XFree(children);
    if (parent == root) return false;
    window = parent;
  }
  return true;
}

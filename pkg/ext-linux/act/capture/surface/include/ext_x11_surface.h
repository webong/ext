/* Capture and input for one window of the X11 desktop a person is using.
 *
 * A window is named by the record that lib/ledger's "windows" look gives it, and every call checks that
 * the window is still that one, in that place. The caller checks that the process is too, with a new
 * look: this library knows windows, and not when a process started. Nothing here chooses who may ask. */
#ifndef EXT_X11_SURFACE_H
#define EXT_X11_SURFACE_H
#include <stdbool.h>
#include <stdint.h>

typedef enum {
  EXT_X11_OK,
  EXT_X11_INVALID,
  EXT_X11_STALE,       /* the window is gone, or has moved */
  EXT_X11_LIMIT,
  EXT_X11_UNSUPPORTED, /* the display has no XTEST, or its keyboard no such key */
  EXT_X11_TIMEOUT,
  EXT_X11_UNAVAILABLE,
  EXT_X11_NOT_FOCUSED, /* the window has no keyboard focus, or another one covers the point */
  EXT_X11_BUSY         /* a key or a button is held, or a menu or a lock screen has the keyboard */
} ext_x11_status;

/* A connection to one display. Its calls must not overlap. */
typedef struct ext_x11 ext_x11;
/* name NULL is DISPLAY. UNAVAILABLE when it can't be opened. */
ext_x11_status ext_x11_open(const char *name, ext_x11 **out);
void ext_x11_close(ext_x11 *x);
/* Whether the display takes input from a program. */
bool ext_x11_takes_input(const ext_x11 *x);

typedef struct {
  const char *id, *process_start_id;
  int32_t pid, x, y, width, height;
} ext_x11_window;

typedef struct {
  int width, height;
  uint8_t *pixels; /* RGBA, rows without padding, alpha not premultiplied; the caller frees it */
} ext_x11_image;
/* within_ms bounds the waits, not the time an X server takes to answer. A window that another one
 * covers is drawn in memory for a moment when the desktop has no compositor. */
ext_x11_status ext_x11_capture(ext_x11 *x, const ext_x11_window *window, int max_pixels, int64_t within_ms, ext_x11_image *image);

typedef enum { EXT_X11_MOVE, EXT_X11_CLICK, EXT_X11_DRAG, EXT_X11_SCROLL, EXT_X11_TEXT, EXT_X11_KEY } ext_x11_kind;
typedef enum { EXT_X11_LEFT, EXT_X11_RIGHT, EXT_X11_MIDDLE } ext_x11_button;
enum { EXT_X11_SHIFT = 1, EXT_X11_CONTROL = 2, EXT_X11_ALT = 4, EXT_X11_COMMAND = 8 };
#define EXT_X11_MAX_SCROLL 1000
typedef struct {
  ext_x11_kind kind;
  int32_t x, y, end_x, end_y; /* in the window */
  ext_x11_button button;
  int32_t delta_x, delta_y;   /* wheel steps, positive to the right and up */
  const char *text, *key;     /* UTF-8 */
  unsigned modifiers;
} ext_x11_input;
/* The window must have the focus, for the pointer too. Nothing stays held when it returns. After a
 * failure a part of a text may have been typed. */
ext_x11_status ext_x11_send(ext_x11 *x, const ext_x11_window *window, const ext_x11_input *input, int64_t within_ms);
#endif

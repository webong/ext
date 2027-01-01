#ifndef EXT_DESKTOP_H
#define EXT_DESKTOP_H
/* Ext's headless Linux compositor (docs/adr-agent-desktop.md, section 6): one desktop, with its
 * windows, their pixels and their input. It drives no screen and reads no input device.
 *
 * A process holds one desktop at a time and belongs to it. ext_desktop_create makes the process the
 * subreaper of everything the desktop starts and has it ignore SIGPIPE, and ext_desktop_destroy stops
 * every descendant, so a program that starts processes of its own gives the desktop a process apart.
 *
 * Call every function from one thread. Nothing happens between calls: the caller polls
 * ext_desktop_fd and runs ext_desktop_dispatch. Sizes and positions are in points, and pixels are
 * points times the scale. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The error vocabulary of ext.system.surface.desktop/v1; ext_desktop_code gives the wire's word. */
typedef enum {
  EXT_DESKTOP_OK = 0,
  EXT_DESKTOP_INVALID,
  EXT_DESKTOP_STALE,
  EXT_DESKTOP_LIMIT,
  EXT_DESKTOP_UNSUPPORTED,
  EXT_DESKTOP_TIMEOUT,
  EXT_DESKTOP_UNAVAILABLE,
} ext_desktop_status;
const char *ext_desktop_code(ext_desktop_status status);

#define EXT_DESKTOP_MAX_POINTS 8192
#define EXT_DESKTOP_MAX_SCALE 4
#define EXT_DESKTOP_MAX_WINDOWS 256
#define EXT_DESKTOP_MAX_REGIONS 64
#define EXT_DESKTOP_MAX_TEXT_RUNES 262144

typedef struct ext_desktop ext_desktop;

typedef struct {
  int x, y, width, height;
} ext_desktop_box;

typedef struct {
  int width, height;
  double scale;
  /* An existing directory only this user can enter, which gets the desktop's Wayland socket and is
   * the launched programs' XDG_RUNTIME_DIR. The desktop refuses a client that is not a descendant.
   * NULL opens no socket by name: each program then gets one connection, through WAYLAND_SOCKET,
   * which is all a program that may not create a socket can use. */
  const char *runtime_dir;
  /* Runs X11 programs too, when the system has XWayland; the first one starts it. The X server
   * listens in /tmp/.X11-unix and on an abstract socket and lets in whoever reaches them, so ask for
   * it only in a mount namespace with a private /tmp/.X11-unix and a private network namespace. */
  bool x11;
} ext_desktop_options;

ext_desktop_status ext_desktop_create(const ext_desktop_options *options, ext_desktop **out);

/* Asks every process of the desktop to stop, kills what is left after grace_ms, and returns once
 * none remains. UNAVAILABLE means one could not be stopped. The desktop is gone either way. */
ext_desktop_status ext_desktop_destroy(ext_desktop *desktop, int grace_ms);

/* For a program that runs each desktop in a child process and is a subreaper itself: kills every
 * descendant but the processes in keep and theirs, which is what a child that died left behind.
 * Returns once none remains, or UNAVAILABLE. */
ext_desktop_status ext_desktop_stop_orphans(const pid_t keep[], size_t count);

int ext_desktop_fd(ext_desktop *desktop);
/* Serves clients for up to timeout_ms, or until something happened. */
ext_desktop_status ext_desktop_dispatch(ext_desktop *desktop, int timeout_ms);

/* Starts argv (looked up on the environment's PATH) with exactly this environment, less the
 * variables that lead to another session's display, bus or audio. UNAVAILABLE sets errno when the
 * program can't start. */
ext_desktop_status ext_desktop_launch(ext_desktop *desktop, char *const argv[], char *const env[], pid_t *pid);

/* Field 22 of /proc/<pid>/stat, or an empty string when there is no such process. */
void ext_desktop_process_start_id(pid_t pid, char out[24]);

typedef struct {
  uint64_t id; /* never reused */
  pid_t pid;
  char process_start_id[24]; /* /proc/<pid>/stat field 22 */
  ext_desktop_box bounds;
  bool focused;
} ext_desktop_window;

/* Fills up to capacity windows, topmost first, and returns how many there are. */
size_t ext_desktop_windows(ext_desktop *desktop, ext_desktop_window *windows, size_t capacity);
/* What the program calls the window, in its own bytes, or NULL. Good until the next dispatch. */
const char *ext_desktop_window_title(ext_desktop *desktop, uint64_t window);

typedef enum {
  EXT_DESKTOP_WINDOW_OPENED = 1 << 0,
  EXT_DESKTOP_WINDOW_CLOSED = 1 << 1,
  EXT_DESKTOP_WINDOW_MOVED = 1 << 2, /* moved or resized */
  EXT_DESKTOP_WINDOW_FOCUSED = 1 << 3,
  EXT_DESKTOP_DAMAGE = 1 << 4,
} ext_desktop_event_kind;

typedef struct {
  uint64_t sequence;
  ext_desktop_event_kind kind;
  uint64_t window;        /* window events */
  ext_desktop_box bounds; /* opened and moved */
  int region_count;       /* damage */
  ext_desktop_box regions[EXT_DESKTOP_MAX_REGIONS];
} ext_desktop_event;

/* Copies the events after `after` whose kind is in `kinds`, oldest first, and sets the cursor for
 * the next call. Zero starts at the oldest event held. dropped says some after the cursor are gone. */
size_t ext_desktop_events(ext_desktop *desktop, uint64_t after, unsigned kinds, ext_desktop_event *events,
                          size_t capacity, uint64_t *cursor, bool *dropped);

/* Straight-alpha RGBA, 8 bits a channel, rows packed. Free pixels with free(). */
typedef struct {
  int width, height;
  uint8_t *pixels;
} ext_desktop_image;

/* The window's own content, whatever covers it, with its popups where they overlap its bounds. An
 * X11 program's menus are windows of their own instead: listed, never focused, above the others. */
ext_desktop_status ext_desktop_capture_window(ext_desktop *desktop, uint64_t window, int max_pixels, ext_desktop_image *out);
/* The whole desktop as it was last drawn. */
ext_desktop_status ext_desktop_capture(ext_desktop *desktop, int max_pixels, ext_desktop_image *out);
/* How many times it has been drawn, so a viewer knows whether a new capture would differ. */
uint64_t ext_desktop_frames(ext_desktop *desktop);

/* Input goes to the named window and no other, whichever has focus. Positions are points from the
 * window's top left and must be inside it. A click, a drag, text and a key also raise and focus it. */
typedef enum { EXT_DESKTOP_LEFT, EXT_DESKTOP_RIGHT, EXT_DESKTOP_MIDDLE } ext_desktop_button;
ext_desktop_status ext_desktop_move(ext_desktop *desktop, uint64_t window, double x, double y);
ext_desktop_status ext_desktop_click(ext_desktop *desktop, uint64_t window, double x, double y, ext_desktop_button button);
ext_desktop_status ext_desktop_drag(ext_desktop *desktop, uint64_t window, double x, double y, double end_x, double end_y);
/* Positive deltas scroll right and down, in points. */
ext_desktop_status ext_desktop_scroll(ext_desktop *desktop, uint64_t window, double x, double y, double dx, double dy);
/* UTF-8, any script. Newline and tab press their keys; other control characters are invalid. */
ext_desktop_status ext_desktop_text(ext_desktop *desktop, uint64_t window, const char *text);
enum { EXT_DESKTOP_SHIFT = 1, EXT_DESKTOP_CONTROL = 2, EXT_DESKTOP_ALT = 4, EXT_DESKTOP_COMMAND = 8 };
/* A character, or a name such as enter, escape, left, pageup or f5. COMMAND is the Super key. */
ext_desktop_status ext_desktop_key(ext_desktop *desktop, uint64_t window, const char *key, unsigned modifiers);

#ifdef __cplusplus
}
#endif
#endif

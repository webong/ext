#ifndef EXT_DESKTOP_INTERNAL_H
#define EXT_DESKTOP_INTERNAL_H
#include "ext_desktop.h"

#include <string.h>
#include <wayland-server-core.h>
#include <wlr/interfaces/wlr_keyboard.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <xkbcommon/xkbcommon.h>

/* A client and the process behind it. A connection handed over through WAYLAND_SOCKET carries this
 * process's credentials, so the launched PID is recorded instead of read from the socket. */
struct client {
  struct wl_list link;
  struct wl_client *wl;
  pid_t pid;
  struct wl_listener destroy;
};

struct window {
  struct wl_list link; /* ext_desktop.windows, topmost first, while mapped */
  ext_desktop *desktop;
  uint64_t id;
  pid_t pid;
  bool mapped, placed;
  bool popup;                   /* an X11 menu or tooltip: above the rest, and never focused */
  ext_desktop_box bounds;
  struct wlr_xdg_toplevel *toplevel; /* one of these two */
  struct wlr_xwayland_surface *x11;
  struct wlr_scene_tree *tree;
  struct wl_listener map, unmap, commit, destroy, maximize, fullscreen;
  /* X11 */
  bool covering;           /* maximized or fullscreen */
  ext_desktop_box restore; /* its bounds before that */
  struct wl_listener map_request, associate, dissociate, configure, geometry, focus_in;
};

struct ring {
  ext_desktop_event *events;
  size_t capacity, count, head; /* head is the oldest */
  uint64_t evicted;             /* sequence of the newest event dropped */
};

struct ext_desktop {
  int width, height;
  double scale;
  char *runtime_dir, *socket_path;
  int socket_fd;
  bool happened;

  struct wl_display *display;
  struct wl_event_loop *loop;
  struct wl_event_source *socket_source, *child_source;
  struct wlr_backend *backend;
  struct wlr_renderer *renderer;
  struct wlr_allocator *allocator;
  struct wlr_scene *scene;
  struct wlr_scene_tree *window_layer, *popup_layer;
  struct wlr_xwayland *xwayland; /* NULL without X11 */
  struct wl_event_source *x11_wake;
  struct wlr_scene_output *scene_output;
  struct wlr_output *output;
  struct wlr_buffer *frame; /* the last one drawn */
  uint64_t frames;
  struct wlr_seat *seat;
  struct wlr_keyboard keyboard;
  struct xkb_context *xkb;
  struct xkb_keymap *keymap;

  struct wl_list clients, windows;
  struct window *focused;
  uint64_t next_window, sequence;
  unsigned placed;
  struct ring window_events, damage;

  struct wl_listener output_frame, new_toplevel, new_popup, set_selection, set_primary, request_drag, new_decoration,
      new_x11, x11_ready;
};

/* compositor.c */
struct window *ext_desktop_find(ext_desktop *d, uint64_t id);
void ext_desktop_focus(ext_desktop *d, struct window *w);
void ext_desktop_emit(ext_desktop *d, ext_desktop_event_kind kind, struct window *w);

void ext_desktop_window_opened(struct window *w);
void ext_desktop_window_gone(struct window *w);
void ext_desktop_keep_inside(ext_desktop *d, ext_desktop_box *box);
void ext_desktop_place(ext_desktop *d, const struct window *parent, ext_desktop_box *box);
void ext_desktop_listen(struct wl_signal *signal, struct wl_listener *listener, wl_notify_func_t notify);
struct wlr_surface *ext_desktop_surface(struct window *w);

/* x11.c */
struct wlr_compositor;
void ext_desktop_x11_init(ext_desktop *d, struct wlr_compositor *compositor);
void ext_desktop_x11_finish(ext_desktop *d);
void ext_desktop_x11_wake(ext_desktop *d); /* after anything that makes wlroots talk to the X server */
const char *ext_desktop_x11_display(ext_desktop *d); /* what DISPLAY should be, or NULL */
void ext_desktop_x11_activate(struct window *w, bool active);
void ext_desktop_x11_raise(struct window *w);
void ext_desktop_x11_put_on_top(struct window *w);
void ext_desktop_x11_wait_focus(struct window *w);
void ext_desktop_x11_wait_key(struct window *w, uint32_t code, bool down);
void ext_desktop_x11_wait_pointer(struct window *w, double x, double y);
void ext_desktop_x11_wait_button(struct window *w, ext_desktop_button button, bool down);
struct wlr_surface *ext_desktop_x11_surface(struct window *w);
const char *ext_desktop_x11_title(struct window *w);

/* process.c */
bool ext_desktop_socket_open(ext_desktop *d);
void ext_desktop_socket_close(ext_desktop *d);
int ext_desktop_reap(int signal, void *data);
bool ext_desktop_stop_processes(ext_desktop *d, int grace_ms);
pid_t ext_desktop_client_pid(ext_desktop *d, struct wl_client *client);
int64_t ext_desktop_now_ms(void);

/* input.c */
bool ext_desktop_input_init(ext_desktop *d);
void ext_desktop_input_finish(ext_desktop *d);
#endif

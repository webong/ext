#define _GNU_SOURCE
#include "internal.h"

#include <stdlib.h>
#include <time.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/xwayland.h>
#include <wlr/xwayland/shell.h>

/* X11 programs, through XWayland. wlroots starts the server when the first one connects, and is its
 * window manager. A managed window behaves like a Wayland one. An override-redirect window, which is
 * how X11 draws menus and tooltips, places itself, stays above the others and never takes the focus. */

static struct wlr_xwayland_surface *x11(struct window *w) { return w->x11; }

/* Waiting for a reply, and flushing too, can take in events, and wlroots looks for those only when
 * the connection has something to read. On a quiet desktop nothing would follow, and a window would
 * wait to appear for ever. An answer that nobody waits for makes sure that something does. */
static void wake(xcb_connection_t *connection) {
  xcb_discard_reply(connection, xcb_get_input_focus(connection).sequence);
  xcb_flush(connection);
}

static void wake_now(void *data) {
  ext_desktop *d = data;
  d->x11_wake = NULL;
  xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(d->xwayland);
  if (connection) wake(connection);
}

/* Wakes it at the end of this turn of the event loop, which follows whatever wlroots sends in it. */
void ext_desktop_x11_wake(ext_desktop *d) {
  if (d->xwayland && !d->x11_wake) d->x11_wake = wl_event_loop_add_idle(d->loop, wake_now, d);
}

static bool saw_event(struct wlr_xwayland *xwayland, xcb_generic_event_t *event) {
  (void)event;
  ext_desktop_x11_wake(xwayland->data);
  return false; /* wlroots handles it */
}

static void ready(struct wl_listener *listener, void *data) {
  ext_desktop *d = wl_container_of(listener, d, x11_ready);
  (void)data;
  ext_desktop_x11_wake(d);
}

/* Takes the window's position and size from the X server's view of it. */
static void update(struct window *w) {
  ext_desktop_box now = {x11(w)->x, x11(w)->y, x11(w)->width, x11(w)->height};
  if (!memcmp(&now, &w->bounds, sizeof now)) return;
  w->bounds = now;
  if (w->tree) wlr_scene_node_set_position(&w->tree->node, now.x, now.y);
  if (w->mapped) ext_desktop_emit(w->desktop, EXT_DESKTOP_WINDOW_MOVED, w);
}

static void configure(struct window *w, ext_desktop_box to) {
  wlr_xwayland_surface_configure(x11(w), (int16_t)to.x, (int16_t)to.y, (uint16_t)to.width, (uint16_t)to.height);
  ext_desktop_x11_wake(w->desktop);
  update(w);
}

static bool covers(struct window *w) {
  return x11(w)->fullscreen || (x11(w)->maximized_horz && x11(w)->maximized_vert);
}

/* A window that covers the desktop gets its size; one that stops gets back the one it had. */
static void cover(struct window *w) {
  ext_desktop *d = w->desktop;
  bool now = covers(w);
  wlr_xwayland_surface_set_fullscreen(x11(w), x11(w)->fullscreen);
  wlr_xwayland_surface_set_maximized(x11(w), x11(w)->maximized_horz, x11(w)->maximized_vert);
  if (now == w->covering || !w->placed) return;
  w->covering = now;
  if (now) w->restore = w->bounds;
  configure(w, now ? (ext_desktop_box){0, 0, d->width, d->height} : w->restore);
}

static void place(struct window *w) {
  ext_desktop *d = w->desktop;
  struct window *parent = NULL, *other;
  wl_list_for_each(other, &d->windows, link) if (x11(w)->parent && other->x11 == x11(w)->parent) parent = other;
  update(w);
  ext_desktop_box to = w->bounds;
  ext_desktop_place(d, parent, &to);
  configure(w, to);
  w->placed = true;
  w->covering = false;
  cover(w);
}

static void map_request(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, map_request);
  (void)data;
  if (!x11(w)->override_redirect) place(w);
}

static void map(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, map);
  ext_desktop *d = w->desktop;
  (void)data;
  ext_desktop_x11_wake(d);
  w->pid = x11(w)->pid;
  if (!w->pid) return; /* its program is already gone */
  if (wl_list_length(&d->windows) >= EXT_DESKTOP_MAX_WINDOWS) {
    xcb_kill_client(wlr_xwayland_get_xwm_connection(d->xwayland), x11(w)->window_id);
    return;
  }
  w->popup = x11(w)->override_redirect;
  if (w->popup) update(w);
  else if (!w->placed) place(w);
  w->tree = wlr_scene_tree_create(w->popup ? d->popup_layer : d->window_layer);
  if (!w->tree) return;
  wlr_scene_subsurface_tree_create(w->tree, x11(w)->surface);
  wlr_scene_node_set_position(&w->tree->node, w->bounds.x, w->bounds.y);
  ext_desktop_window_opened(w);
}

static void unmap(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, unmap);
  (void)data;
  ext_desktop_window_gone(w);
  if (w->tree) wlr_scene_node_destroy(&w->tree->node);
  w->tree = NULL;
  w->placed = false;
}

static void associate(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, associate);
  (void)data;
  ext_desktop_x11_wake(w->desktop);
  ext_desktop_listen(&x11(w)->surface->events.map, &w->map, map);
  ext_desktop_listen(&x11(w)->surface->events.unmap, &w->unmap, unmap);
}

static void dissociate(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, dissociate);
  (void)data;
  wl_list_remove(&w->map.link);
  wl_list_remove(&w->unmap.link);
}

static void request_configure(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, configure);
  struct wlr_xwayland_surface_configure_event *event = data;
  ext_desktop *d = w->desktop;
  ext_desktop_box to = {event->x, event->y, event->width, event->height};
  if (w->covering) to = w->bounds; /* which tells the program that nothing changed */
  else if (w->placed) ext_desktop_keep_inside(d, &to);
  configure(w, to);
}

static void geometry(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, geometry);
  (void)data;
  update(w);
}

static void maximize(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, maximize);
  (void)data;
  cover(w);
}

static void fullscreen(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, fullscreen);
  (void)data;
  cover(w);
}

/* A program moved the X focus between its own windows. */
static void focus_in(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, focus_in);
  (void)data;
  if (w->mapped && !w->popup && w->desktop->focused != w) ext_desktop_focus(w->desktop, w);
}

static void destroy(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, destroy);
  (void)data;
  struct wl_listener *all[] = {&w->destroy, &w->map_request, &w->associate, &w->dissociate, &w->configure,
                               &w->geometry, &w->maximize, &w->fullscreen, &w->focus_in};
  for (size_t i = 0; i < sizeof all / sizeof *all; i++) wl_list_remove(&all[i]->link);
  free(w);
}

static void new_surface(struct wl_listener *listener, void *data) {
  ext_desktop *d = wl_container_of(listener, d, new_x11);
  struct wlr_xwayland_surface *surface = data;
  struct window *w = calloc(1, sizeof *w);
  if (!w) return;
  w->desktop = d;
  w->x11 = surface;
  ext_desktop_listen(&surface->events.destroy, &w->destroy, destroy);
  ext_desktop_listen(&surface->events.map_request, &w->map_request, map_request);
  ext_desktop_listen(&surface->events.associate, &w->associate, associate);
  ext_desktop_listen(&surface->events.dissociate, &w->dissociate, dissociate);
  ext_desktop_listen(&surface->events.request_configure, &w->configure, request_configure);
  ext_desktop_listen(&surface->events.set_geometry, &w->geometry, geometry);
  ext_desktop_listen(&surface->events.request_maximize, &w->maximize, maximize);
  ext_desktop_listen(&surface->events.request_fullscreen, &w->fullscreen, fullscreen);
  ext_desktop_listen(&surface->events.focus_in, &w->focus_in, focus_in);
}

/* Only the X server may say which surface is which X11 window. */
static bool filter(const struct wl_client *client, const struct wl_global *global, void *data) {
  ext_desktop *d = data;
  return !d->xwayland || !d->xwayland->shell_v1 || global != d->xwayland->shell_v1->global ||
         (d->xwayland->server && client == d->xwayland->server->client);
}

void ext_desktop_x11_init(ext_desktop *d, struct wlr_compositor *compositor) {
  if (!(d->xwayland = wlr_xwayland_create(d->display, compositor, true))) return;
  wl_display_set_global_filter(d->display, filter, d);
  d->xwayland->data = d;
  d->xwayland->user_event_handler = saw_event;
  ext_desktop_listen(&d->xwayland->events.new_surface, &d->new_x11, new_surface);
  ext_desktop_listen(&d->xwayland->events.ready, &d->x11_ready, ready);
  wlr_xwayland_set_seat(d->xwayland, d->seat);
}

void ext_desktop_x11_finish(ext_desktop *d) {
  struct wlr_xwayland *xwayland = d->xwayland;
  if (!xwayland) return;
  wl_list_remove(&d->new_x11.link);
  wl_list_remove(&d->x11_ready.link);
  wlr_xwayland_destroy(xwayland);
  d->xwayland = NULL;
  if (d->x11_wake) wl_event_source_remove(d->x11_wake);
  d->x11_wake = NULL;
}

const char *ext_desktop_x11_display(ext_desktop *d) {
  return d->xwayland && d->xwayland->display_name[0] ? d->xwayland->display_name : NULL;
}

void ext_desktop_x11_activate(struct window *w, bool active) { wlr_xwayland_surface_activate(x11(w), active); }
void ext_desktop_x11_raise(struct window *w) {
  if (!w->popup) wlr_xwayland_surface_restack(x11(w), NULL, XCB_STACK_MODE_ABOVE);
}

/* Focus and stacking go to the X server on one connection and input on another, so input sent before
 * a change could be handled after it, and reach the wrong window. Each step of an operation therefore
 * waits until the server says it is done. No program can hold that up, but one that grabbed the
 * pointer or gives its focus to an inner window makes the answer differ, so a wait is short. */
#define WAIT_MS 100

static void wait_for(struct window *w, bool (*done)(xcb_connection_t *, struct window *, const int *), const int *want) {
  xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(w->desktop->xwayland);
  wl_display_flush_clients(w->desktop->display);
  if (!connection) return;
  int64_t limit = ext_desktop_now_ms() + WAIT_MS;
  while (!xcb_connection_has_error(connection) && !done(connection, w, want) && ext_desktop_now_ms() < limit)
    nanosleep(&(struct timespec){.tv_nsec = 200000}, NULL);
  wake(connection);
}

static bool focused(xcb_connection_t *connection, struct window *w, const int *want) {
  (void)want;
  xcb_get_input_focus_reply_t *reply = xcb_get_input_focus_reply(connection, xcb_get_input_focus(connection), NULL);
  bool yes = reply && reply->focus == x11(w)->window_id;
  free(reply);
  return yes;
}
void ext_desktop_x11_wait_focus(struct window *w) { wait_for(w, focused, NULL); }

static bool key_is(xcb_connection_t *connection, struct window *w, const int *want) {
  (void)w;
  xcb_query_keymap_reply_t *reply = xcb_query_keymap_reply(connection, xcb_query_keymap(connection), NULL);
  bool yes = reply && (reply->keys[want[0] / 8] >> want[0] % 8 & 1) == want[1];
  free(reply);
  return yes;
}
void ext_desktop_x11_wait_key(struct window *w, uint32_t code, bool down) { wait_for(w, key_is, (int[]){(int)code + 8, down}); }

static xcb_query_pointer_reply_t *pointer(xcb_connection_t *connection, struct window *w) {
  return xcb_query_pointer_reply(connection, xcb_query_pointer(connection, x11(w)->window_id), NULL);
}
static bool pointer_at(xcb_connection_t *connection, struct window *w, const int *want) {
  xcb_query_pointer_reply_t *reply = pointer(connection, w);
  bool yes = reply && reply->win_x == want[0] && reply->win_y == want[1];
  free(reply);
  return yes;
}
static bool button_is(xcb_connection_t *connection, struct window *w, const int *want) {
  xcb_query_pointer_reply_t *reply = pointer(connection, w);
  bool yes = reply && !!(reply->mask & want[0]) == want[1];
  free(reply);
  return yes;
}
void ext_desktop_x11_wait_pointer(struct window *w, double x, double y) { wait_for(w, pointer_at, (int[]){(int)x, (int)y}); }
void ext_desktop_x11_wait_button(struct window *w, ext_desktop_button button, bool down) {
  static const int masks[] = {XCB_BUTTON_MASK_1, XCB_BUTTON_MASK_3, XCB_BUTTON_MASK_2};
  wait_for(w, button_is, (int[]){masks[button], down});
}

/* XWayland gives a pointer event to whichever X11 window its own stacking order has on top there,
 * so the window it is for goes above every other one first. Nobody sees that order: the desktop
 * draws its own. */
void ext_desktop_x11_put_on_top(struct window *w) {
  xcb_connection_t *connection = wlr_xwayland_get_xwm_connection(w->desktop->xwayland);
  if (!connection) return;
  xcb_configure_window(connection, x11(w)->window_id, XCB_CONFIG_WINDOW_STACK_MODE, (uint32_t[]){XCB_STACK_MODE_ABOVE});
  free(xcb_get_input_focus_reply(connection, xcb_get_input_focus(connection), NULL)); /* it has been done */
  wake(connection);
}

struct wlr_surface *ext_desktop_x11_surface(struct window *w) { return x11(w)->surface; }
const char *ext_desktop_x11_title(struct window *w) { return x11(w)->title; }

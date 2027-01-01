#define _GNU_SOURCE
#include "internal.h"

#include <drm_fourcc.h>
#include <math.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <wlr/backend.h>
#include <wlr/backend/headless.h>
#include <wlr/render/allocator.h>
#include <wlr/render/pixman.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor_shape_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/util/log.h>
#include <wlr/util/transform.h>

/* A client that stops reading is disconnected at this backlog. It holds the largest text. */
#define CLIENT_BACKLOG_BYTES (16u * 1024u * 1024u)
#define WINDOW_EVENTS 1024
#define DAMAGE_EVENTS 512

static ext_desktop *live;

const char *ext_desktop_code(ext_desktop_status status) {
  switch (status) {
  case EXT_DESKTOP_OK: return "";
  case EXT_DESKTOP_INVALID: return "invalid";
  case EXT_DESKTOP_STALE: return "stale";
  case EXT_DESKTOP_LIMIT: return "limit";
  case EXT_DESKTOP_UNSUPPORTED: return "unsupported";
  case EXT_DESKTOP_TIMEOUT: return "timeout";
  case EXT_DESKTOP_UNAVAILABLE: break;
  }
  return "unavailable";
}

/* Events. */

static ext_desktop_event *ring_push(ext_desktop *d, struct ring *r) {
  ext_desktop_event *event;
  if (r->count == r->capacity) {
    event = &r->events[r->head];
    r->evicted = event->sequence;
    r->head = (r->head + 1) % r->capacity;
  } else {
    event = &r->events[(r->head + r->count++) % r->capacity];
  }
  memset(event, 0, offsetof(ext_desktop_event, regions));
  event->sequence = ++d->sequence;
  d->happened = true;
  return event;
}

void ext_desktop_emit(ext_desktop *d, ext_desktop_event_kind kind, struct window *w) {
  ext_desktop_event *event = ring_push(d, &d->window_events);
  event->kind = kind;
  event->window = w->id;
  if (kind & (EXT_DESKTOP_WINDOW_OPENED | EXT_DESKTOP_WINDOW_MOVED)) event->bounds = w->bounds;
}

static ext_desktop_box points_box(ext_desktop *d, const pixman_box32_t *b) {
  int x = (int)floor(b->x1 / d->scale), y = (int)floor(b->y1 / d->scale);
  return (ext_desktop_box){x, y, (int)ceil(b->x2 / d->scale) - x, (int)ceil(b->y2 / d->scale) - y};
}

static void emit_damage(ext_desktop *d, const pixman_region32_t *region) {
  int count;
  const pixman_box32_t *boxes = pixman_region32_rectangles((pixman_region32_t *)region, &count);
  if (!count) return;
  if (count > EXT_DESKTOP_MAX_REGIONS) {
    boxes = pixman_region32_extents((pixman_region32_t *)region);
    count = 1;
  }
  ext_desktop_event *event = ring_push(d, &d->damage);
  event->kind = EXT_DESKTOP_DAMAGE;
  event->region_count = count;
  for (int i = 0; i < count; i++) event->regions[i] = points_box(d, &boxes[i]);
}

size_t ext_desktop_events(ext_desktop *d, uint64_t after, unsigned kinds, ext_desktop_event *events, size_t capacity,
                          uint64_t *cursor, bool *dropped) {
  struct ring *rings[2] = {&d->window_events, &d->damage};
  size_t at[2] = {0, 0}, n = 0;
  *dropped = false;
  if (!(kinds & ~(unsigned)EXT_DESKTOP_DAMAGE)) rings[0] = NULL;
  if (!(kinds & EXT_DESKTOP_DAMAGE)) rings[1] = NULL;
  for (int i = 0; i < 2; i++)
    if (rings[i] && after && rings[i]->evicted > after) *dropped = true;
  while (n < capacity) {
    int pick = -1;
    uint64_t best = UINT64_MAX;
    for (int i = 0; i < 2; i++) {
      struct ring *r = rings[i];
      if (!r) continue;
      while (at[i] < r->count) {
        ext_desktop_event *e = &r->events[(r->head + at[i]) % r->capacity];
        if (e->sequence > after && (e->kind & kinds)) break;
        at[i]++;
      }
      if (at[i] == r->count) continue;
      uint64_t sequence = r->events[(r->head + at[i]) % r->capacity].sequence;
      if (sequence < best) best = sequence, pick = i;
    }
    if (pick < 0) break;
    struct ring *r = rings[pick];
    events[n++] = r->events[(r->head + at[pick]++) % r->capacity];
  }
  /* A full page resumes at its last event. A short one saw everything there is. */
  *cursor = n && n == capacity ? events[n - 1].sequence : d->sequence > after ? d->sequence : after;
  return n;
}

/* Windows. */

struct window *ext_desktop_find(ext_desktop *d, uint64_t id) {
  struct window *w;
  wl_list_for_each(w, &d->windows, link) if (w->id == id) return w;
  return NULL;
}

size_t ext_desktop_windows(ext_desktop *d, ext_desktop_window *windows, size_t capacity) {
  size_t n = 0;
  struct window *w;
  wl_list_for_each(w, &d->windows, link) {
    if (n < capacity) {
      windows[n] = (ext_desktop_window){.id = w->id, .pid = w->pid, .bounds = w->bounds, .focused = w == d->focused};
      ext_desktop_process_start_id(w->pid, windows[n].process_start_id);
    }
    n++;
  }
  return n;
}

const char *ext_desktop_window_title(ext_desktop *d, uint64_t window) {
  struct window *w;
  wl_list_for_each(w, &d->windows, link) if (w->id == window) return w->x11 ? ext_desktop_x11_title(w) : w->toplevel->title;
  return NULL;
}

struct wlr_surface *ext_desktop_surface(struct window *w) {
  return w->x11 ? ext_desktop_x11_surface(w) : w->toplevel->base->surface;
}

static void activate(struct window *w, bool active) {
  if (w->x11) ext_desktop_x11_activate(w, active);
  else wlr_xdg_toplevel_set_activated(w->toplevel, active);
}

void ext_desktop_focus(ext_desktop *d, struct window *w) {
  if (w) {
    wl_list_remove(&w->link);
    wl_list_insert(&d->windows, &w->link);
    wlr_scene_node_raise_to_top(&w->tree->node);
    if (w->x11) ext_desktop_x11_raise(w);
    if (w->popup) return;
  }
  if (d->focused != w) {
    if (d->focused) activate(d->focused, false);
    d->focused = w;
    if (w) {
      activate(w, true);
      ext_desktop_emit(d, EXT_DESKTOP_WINDOW_FOCUSED, w);
    }
  }
  if (w) wlr_seat_keyboard_notify_enter(d->seat, ext_desktop_surface(w), NULL, 0, &d->keyboard.modifiers);
  else wlr_seat_keyboard_notify_clear_focus(d->seat);
}

static int clamp(int value, int size, int limit) {
  if (value + size > limit) value = limit - size;
  return value < 0 ? 0 : value;
}

void ext_desktop_keep_inside(ext_desktop *d, ext_desktop_box *box) {
  box->x = clamp(box->x, box->width, d->width);
  box->y = clamp(box->y, box->height, d->height);
}

/* A dialog is centred on its parent. Other windows cascade, and stay on the desktop when they fit. */
void ext_desktop_place(ext_desktop *d, const struct window *parent, ext_desktop_box *box) {
  if (parent) {
    box->x = parent->bounds.x + (parent->bounds.width - box->width) / 2;
    box->y = parent->bounds.y + (parent->bounds.height - box->height) / 2;
  } else {
    box->x = box->y = 32 * (int)(d->placed++ % 8);
  }
  ext_desktop_keep_inside(d, box);
}

/* Reads the window's size, and puts a window that covers the desktop at its corner. */
static bool update_bounds(ext_desktop *d, struct window *w) {
  ext_desktop_box old = w->bounds;
  w->bounds.width = w->toplevel->base->geometry.width;
  w->bounds.height = w->toplevel->base->geometry.height;
  if (!w->placed) {
    struct window *parent = NULL, *other;
    wl_list_for_each(other, &d->windows, link) if (other->toplevel && other->toplevel == w->toplevel->parent) parent = other;
    ext_desktop_place(d, parent, &w->bounds);
    w->placed = true;
  }
  if (w->toplevel->current.maximized || w->toplevel->current.fullscreen) w->bounds.x = w->bounds.y = 0;
  wlr_scene_node_set_position(&w->tree->node, w->bounds.x, w->bounds.y);
  return memcmp(&old, &w->bounds, sizeof old) != 0;
}

void ext_desktop_window_opened(struct window *w) {
  ext_desktop *d = w->desktop;
  w->id = ++d->next_window;
  w->mapped = true;
  wl_list_insert(&d->windows, &w->link);
  wlr_scene_node_set_enabled(&w->tree->node, true);
  ext_desktop_emit(d, EXT_DESKTOP_WINDOW_OPENED, w);
  ext_desktop_focus(d, w);
}

static void window_map(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, map);
  ext_desktop *d = w->desktop;
  (void)data;
  w->placed = false;
  update_bounds(d, w);
  ext_desktop_window_opened(w);
}

void ext_desktop_window_gone(struct window *w) {
  ext_desktop *d = w->desktop;
  if (!w->mapped) return;
  w->mapped = false;
  wl_list_remove(&w->link);
  wlr_scene_node_set_enabled(&w->tree->node, false);
  ext_desktop_emit(d, EXT_DESKTOP_WINDOW_CLOSED, w);
  if (d->focused == w) {
    struct window *next = NULL, *other;
    wl_list_for_each(other, &d->windows, link) if (!next && !other->popup) next = other;
    d->focused = NULL;
    ext_desktop_focus(d, next);
  }
}

static void window_unmap(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, unmap);
  (void)data;
  ext_desktop_window_gone(w);
}

static void window_commit(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, commit);
  ext_desktop *d = w->desktop;
  (void)data;
  if (w->toplevel->base->initial_commit) {
    wlr_xdg_toplevel_set_wm_capabilities(w->toplevel, WLR_XDG_TOPLEVEL_WM_CAPABILITIES_MAXIMIZE | WLR_XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN);
    wlr_xdg_toplevel_set_bounds(w->toplevel, d->width, d->height);
    if (w->toplevel->requested.maximized || w->toplevel->requested.fullscreen) {
      wlr_xdg_toplevel_set_maximized(w->toplevel, w->toplevel->requested.maximized);
      wlr_xdg_toplevel_set_fullscreen(w->toplevel, w->toplevel->requested.fullscreen);
      wlr_xdg_toplevel_set_size(w->toplevel, d->width, d->height);
    } else {
      wlr_xdg_toplevel_set_size(w->toplevel, 0, 0); /* the program chooses */
    }
  } else if (w->mapped && update_bounds(d, w)) {
    ext_desktop_emit(d, EXT_DESKTOP_WINDOW_MOVED, w);
  }
}

/* A window that covers the desktop gets its size; one that stops chooses its own again. */
static void window_cover(struct window *w) {
  ext_desktop *d = w->desktop;
  if (!w->toplevel->base->initialized) return;
  bool cover = w->toplevel->requested.maximized || w->toplevel->requested.fullscreen;
  wlr_xdg_toplevel_set_maximized(w->toplevel, w->toplevel->requested.maximized);
  wlr_xdg_toplevel_set_fullscreen(w->toplevel, w->toplevel->requested.fullscreen);
  wlr_xdg_toplevel_set_size(w->toplevel, cover ? d->width : 0, cover ? d->height : 0);
}

static void window_maximize(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, maximize);
  (void)data;
  window_cover(w);
}

static void window_fullscreen(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, fullscreen);
  (void)data;
  window_cover(w);
}

static void window_destroy(struct wl_listener *listener, void *data) {
  struct window *w = wl_container_of(listener, w, destroy);
  (void)data;
  ext_desktop_window_gone(w);
  wl_list_remove(&w->map.link);
  wl_list_remove(&w->unmap.link);
  wl_list_remove(&w->commit.link);
  wl_list_remove(&w->destroy.link);
  wl_list_remove(&w->maximize.link);
  wl_list_remove(&w->fullscreen.link);
  free(w);
}

void ext_desktop_listen(struct wl_signal *signal, struct wl_listener *listener, wl_notify_func_t notify) {
  listener->notify = notify;
  wl_signal_add(signal, listener);
}

static void new_toplevel(struct wl_listener *listener, void *data) {
  ext_desktop *d = wl_container_of(listener, d, new_toplevel);
  struct wlr_xdg_toplevel *toplevel = data;
  struct window *w = calloc(1, sizeof *w);
  if (!w || wl_list_length(&d->windows) >= EXT_DESKTOP_MAX_WINDOWS) {
    free(w);
    wl_client_post_no_memory(toplevel->base->client->client);
    return;
  }
  w->desktop = d;
  w->toplevel = toplevel;
  w->pid = ext_desktop_client_pid(d, toplevel->base->client->client);
  w->tree = wlr_scene_xdg_surface_create(d->window_layer, toplevel->base);
  if (!w->tree) {
    free(w);
    wl_client_post_no_memory(toplevel->base->client->client);
    return;
  }
  toplevel->base->data = w->tree;
  wlr_scene_node_set_enabled(&w->tree->node, false);
  ext_desktop_listen(&toplevel->base->surface->events.map, &w->map, window_map);
  ext_desktop_listen(&toplevel->base->surface->events.unmap, &w->unmap, window_unmap);
  ext_desktop_listen(&toplevel->base->surface->events.commit, &w->commit, window_commit);
  ext_desktop_listen(&toplevel->events.destroy, &w->destroy, window_destroy);
  ext_desktop_listen(&toplevel->events.request_maximize, &w->maximize, window_maximize);
  ext_desktop_listen(&toplevel->events.request_fullscreen, &w->fullscreen, window_fullscreen);
}

struct popup {
  ext_desktop *desktop;
  struct wlr_xdg_popup *popup;
  struct wl_listener commit, destroy;
};

/* A caller sees and reaches a window through its bounds, so a menu is kept inside them when it can
 * be, and inside the desktop otherwise. */
static void popup_commit(struct wl_listener *listener, void *data) {
  struct popup *p = wl_container_of(listener, p, commit);
  (void)data;
  if (!p->popup->base->initial_commit) return;
  struct wlr_xdg_surface *root = p->popup->base;
  while (root && root->role == WLR_XDG_SURFACE_ROLE_POPUP && root->popup)
    root = root->popup->parent ? wlr_xdg_surface_try_from_wlr_surface(root->popup->parent) : NULL;
  struct window *w = NULL, *other;
  wl_list_for_each(other, &p->desktop->windows, link) if (root && other->toplevel && other->toplevel->base == root) w = other;
  if (!w) {
    wlr_xdg_surface_schedule_configure(p->popup->base);
    return;
  }
  struct wlr_box window = {root->geometry.x, root->geometry.y, w->bounds.width, w->bounds.height};
  wlr_xdg_popup_unconstrain_from_box(p->popup, &window);
  int x, y;
  struct wlr_box *g = &p->popup->scheduled.geometry;
  wlr_xdg_popup_get_toplevel_coords(p->popup, g->x, g->y, &x, &y);
  if (x < window.x || y < window.y || x + g->width > window.x + window.width || y + g->height > window.y + window.height) {
    struct wlr_box desktop = {window.x - w->bounds.x, window.y - w->bounds.y, p->desktop->width, p->desktop->height};
    wlr_xdg_popup_unconstrain_from_box(p->popup, &desktop);
  }
}

static void popup_destroy(struct wl_listener *listener, void *data) {
  struct popup *p = wl_container_of(listener, p, destroy);
  (void)data;
  wl_list_remove(&p->commit.link);
  wl_list_remove(&p->destroy.link);
  free(p);
}

static void new_popup(struct wl_listener *listener, void *data) {
  ext_desktop *d = wl_container_of(listener, d, new_popup);
  struct wlr_xdg_popup *popup = data;
  struct wlr_xdg_surface *parent = popup->parent ? wlr_xdg_surface_try_from_wlr_surface(popup->parent) : NULL;
  struct popup *p = calloc(1, sizeof *p);
  if (!parent || !parent->data || !p) {
    free(p);
    wlr_xdg_popup_destroy(popup);
    return;
  }
  p->desktop = d;
  p->popup = popup;
  popup->base->data = wlr_scene_xdg_surface_create(parent->data, popup->base);
  ext_desktop_listen(&popup->base->surface->events.commit, &p->commit, popup_commit);
  ext_desktop_listen(&popup->events.destroy, &p->destroy, popup_destroy);
}

/* The clipboard and drags stay in this compositor, so they are the desktop's own. */
static void set_selection(struct wl_listener *listener, void *data) {
  ext_desktop *d = wl_container_of(listener, d, set_selection);
  struct wlr_seat_request_set_selection_event *event = data;
  wlr_seat_set_selection(d->seat, event->source, event->serial);
  ext_desktop_x11_wake(d);
}

static void set_primary(struct wl_listener *listener, void *data) {
  ext_desktop *d = wl_container_of(listener, d, set_primary);
  struct wlr_seat_request_set_primary_selection_event *event = data;
  wlr_seat_set_primary_selection(d->seat, event->source, event->serial);
  ext_desktop_x11_wake(d);
}

static void request_drag(struct wl_listener *listener, void *data) {
  ext_desktop *d = wl_container_of(listener, d, request_drag);
  struct wlr_seat_request_start_drag_event *event = data;
  if (wlr_seat_validate_pointer_grab_serial(d->seat, event->origin, event->serial))
    wlr_seat_start_pointer_drag(d->seat, event->drag, event->serial);
  else if (event->drag->source)
    wlr_data_source_destroy(event->drag->source);
}

struct decoration {
  struct wlr_xdg_toplevel_decoration_v1 *decoration;
  struct wl_listener commit, mode, destroy;
};

/* No title bars: a window is its content. */
static void decoration_configure(struct decoration *x) {
  if (x->decoration->toplevel->base->initialized)
    wlr_xdg_toplevel_decoration_v1_set_mode(x->decoration, WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

static void decoration_commit(struct wl_listener *listener, void *data) {
  struct decoration *x = wl_container_of(listener, x, commit);
  (void)data;
  if (x->decoration->toplevel->base->initial_commit) decoration_configure(x);
}

static void decoration_mode(struct wl_listener *listener, void *data) {
  struct decoration *x = wl_container_of(listener, x, mode);
  (void)data;
  decoration_configure(x);
}

static void decoration_destroy(struct wl_listener *listener, void *data) {
  struct decoration *x = wl_container_of(listener, x, destroy);
  (void)data;
  wl_list_remove(&x->commit.link);
  wl_list_remove(&x->mode.link);
  wl_list_remove(&x->destroy.link);
  free(x);
}

static void new_decoration(struct wl_listener *listener, void *data) {
  struct wlr_xdg_toplevel_decoration_v1 *decoration = data;
  struct decoration *x = calloc(1, sizeof *x);
  (void)listener;
  if (!x) return;
  x->decoration = decoration;
  ext_desktop_listen(&decoration->toplevel->base->surface->events.commit, &x->commit, decoration_commit);
  ext_desktop_listen(&decoration->events.request_mode, &x->mode, decoration_mode);
  ext_desktop_listen(&decoration->events.destroy, &x->destroy, decoration_destroy);
  decoration_configure(x);
}

/* Drawing. */

static void output_frame(struct wl_listener *listener, void *data) {
  ext_desktop *d = wl_container_of(listener, d, output_frame);
  (void)data;
  if (wlr_scene_output_needs_frame(d->scene_output)) {
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    if (wlr_scene_output_build_state(d->scene_output, &state, NULL) && wlr_output_commit_state(d->output, &state)) {
      if (state.committed & WLR_OUTPUT_STATE_BUFFER) {
        if (d->frame) wlr_buffer_unlock(d->frame);
        d->frame = wlr_buffer_lock(state.buffer);
        d->frames++;
      }
      if (state.committed & WLR_OUTPUT_STATE_DAMAGE) emit_damage(d, &state.damage);
    }
    wlr_output_state_finish(&state);
  }
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  wlr_scene_output_send_frame_done(d->scene_output, &now);
}

static ext_desktop_status read_buffer(struct wlr_buffer *buffer, ext_desktop_image *out) {
  void *data;
  uint32_t format;
  size_t stride;
  uint8_t *pixels = malloc((size_t)buffer->width * buffer->height * 4);
  if (!pixels) return EXT_DESKTOP_LIMIT;
  if (!wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &format, &stride)) {
    free(pixels);
    return EXT_DESKTOP_UNAVAILABLE;
  }
  bool alpha = format == DRM_FORMAT_ARGB8888;
  if (!alpha && format != DRM_FORMAT_XRGB8888) {
    wlr_buffer_end_data_ptr_access(buffer);
    free(pixels);
    return EXT_DESKTOP_UNAVAILABLE;
  }
  uint8_t *to = pixels;
  for (int y = 0; y < buffer->height; y++) {
    const uint32_t *row = (const uint32_t *)((const uint8_t *)data + y * stride);
    for (int x = 0; x < buffer->width; x++, to += 4) {
      unsigned a = alpha ? row[x] >> 24 : 255, c[3] = {row[x] >> 16 & 255, row[x] >> 8 & 255, row[x] & 255};
      for (int i = 0; i < 3; i++) {
        unsigned v = a == 255 ? c[i] : a ? (c[i] * 255 + a / 2) / a : 0;
        to[i] = v > 255 ? 255 : v;
      }
      to[3] = a;
    }
  }
  wlr_buffer_end_data_ptr_access(buffer);
  *out = (ext_desktop_image){buffer->width, buffer->height, pixels};
  return EXT_DESKTOP_OK;
}

uint64_t ext_desktop_frames(ext_desktop *d) { return d->frames; }

ext_desktop_status ext_desktop_capture(ext_desktop *d, int max_pixels, ext_desktop_image *out) {
  if (max_pixels < 1) return EXT_DESKTOP_INVALID;
  if (!d->frame) return EXT_DESKTOP_UNAVAILABLE;
  if (d->frame->width > max_pixels / d->frame->height) return EXT_DESKTOP_LIMIT;
  return read_buffer(d->frame, out);
}

struct draw {
  ext_desktop *desktop;
  struct wlr_render_pass *pass;
  struct wlr_box geometry;
};

static void draw_surface(struct wlr_surface *surface, int sx, int sy, void *data) {
  struct draw *draw = data;
  struct wlr_texture *texture = wlr_surface_get_texture(surface);
  if (!texture) return;
  double s = draw->desktop->scale;
  int x = sx - draw->geometry.x, y = sy - draw->geometry.y;
  struct wlr_render_texture_options options = {
      .texture = texture,
      .transform = wlr_output_transform_invert(surface->current.transform),
      .dst_box = {.x = (int)lround(x * s), .y = (int)lround(y * s)},
  };
  options.dst_box.width = (int)lround((x + surface->current.width) * s) - options.dst_box.x;
  options.dst_box.height = (int)lround((y + surface->current.height) * s) - options.dst_box.y;
  wlr_surface_get_buffer_source_box(surface, &options.src_box);
  wlr_render_pass_add_texture(draw->pass, &options);
}

ext_desktop_status ext_desktop_capture_window(ext_desktop *d, uint64_t id, int max_pixels, ext_desktop_image *out) {
  struct window *w = ext_desktop_find(d, id);
  if (max_pixels < 1) return EXT_DESKTOP_INVALID;
  if (!w) return EXT_DESKTOP_STALE;
  double wide = round(w->bounds.width * d->scale), high = round(w->bounds.height * d->scale);
  if (wide < 1 || high < 1) return EXT_DESKTOP_UNAVAILABLE;
  if (wide * high > max_pixels) return EXT_DESKTOP_LIMIT;

  uint64_t linear = DRM_FORMAT_MOD_LINEAR;
  struct wlr_drm_format format = {.format = DRM_FORMAT_ARGB8888, .len = 1, .capacity = 1, .modifiers = &linear};
  struct wlr_buffer *buffer = wlr_allocator_create_buffer(d->allocator, (int)wide, (int)high, &format);
  if (!buffer) return EXT_DESKTOP_LIMIT;
  ext_desktop_status status = EXT_DESKTOP_UNAVAILABLE;
  struct draw draw = {.desktop = d};
  if (w->toplevel) draw.geometry = w->toplevel->base->geometry;
  draw.pass = wlr_renderer_begin_buffer_pass(d->renderer, buffer, NULL);
  if (draw.pass) {
    wlr_render_pass_add_rect(draw.pass, &(struct wlr_render_rect_options){
                                            .box = {0, 0, (int)wide, (int)high}, .blend_mode = WLR_RENDER_BLEND_MODE_NONE});
    if (w->toplevel) wlr_xdg_surface_for_each_surface(w->toplevel->base, draw_surface, &draw);
    else wlr_surface_for_each_surface(ext_desktop_surface(w), draw_surface, &draw);
    if (wlr_render_pass_submit(draw.pass)) status = read_buffer(buffer, out);
  }
  wlr_buffer_drop(buffer);
  return status;
}

/* Lifecycle. */

int ext_desktop_fd(ext_desktop *d) { return wl_event_loop_get_fd(d->loop); }

ext_desktop_status ext_desktop_dispatch(ext_desktop *d, int timeout_ms) {
  int64_t deadline = ext_desktop_now_ms() + timeout_ms;
  d->happened = false;
  for (;;) {
    wl_display_flush_clients(d->display);
    int64_t left = deadline - ext_desktop_now_ms();
    if (wl_event_loop_dispatch(d->loop, left > 0 ? (int)left : 0) < 0) return EXT_DESKTOP_UNAVAILABLE;
    if (d->happened || ext_desktop_now_ms() >= deadline) break;
  }
  wl_display_flush_clients(d->display);
  return EXT_DESKTOP_OK;
}

static void drop(struct wl_listener *listener) {
  if (listener->notify) wl_list_remove(&listener->link);
}

static void teardown(ext_desktop *d) {
  if (d->socket_source) wl_event_source_remove(d->socket_source);
  ext_desktop_socket_close(d);
  ext_desktop_x11_finish(d);
  if (d->display) wl_display_destroy_clients(d->display);
  if (d->child_source) wl_event_source_remove(d->child_source);
  drop(&d->output_frame);
  drop(&d->new_toplevel);
  drop(&d->new_popup);
  drop(&d->set_selection);
  drop(&d->set_primary);
  drop(&d->request_drag);
  drop(&d->new_decoration);
  if (d->frame) wlr_buffer_unlock(d->frame);
  ext_desktop_input_finish(d);
  if (d->scene) wlr_scene_node_destroy(&d->scene->tree.node);
  if (d->backend) wlr_backend_destroy(d->backend);
  if (d->allocator) wlr_allocator_destroy(d->allocator);
  if (d->renderer) wlr_renderer_destroy(d->renderer);
  if (d->display) wl_display_destroy(d->display);
  free(d->window_events.events);
  free(d->damage.events);
  free(d->runtime_dir);
  free(d);
  live = NULL;
}

ext_desktop_status ext_desktop_destroy(ext_desktop *d, int grace_ms) {
  bool stopped = ext_desktop_stop_processes(d, grace_ms);
  teardown(d);
  return stopped ? EXT_DESKTOP_OK : EXT_DESKTOP_UNAVAILABLE;
}

static bool start(ext_desktop *d, bool x11) {
  if (!(d->display = wl_display_create())) return false;
  d->loop = wl_display_get_event_loop(d->display);
  wl_display_set_default_max_buffer_size(d->display, CLIENT_BACKLOG_BYTES);
  if (!(d->backend = wlr_headless_backend_create(d->loop))) return false;
  if (!(d->renderer = wlr_pixman_renderer_create())) return false;
  if (!wlr_renderer_init_wl_shm(d->renderer, d->display)) return false;
  if (!(d->allocator = wlr_allocator_autocreate(d->backend, d->renderer))) return false;

  struct wlr_compositor *compositor = wlr_compositor_create(d->display, 6, d->renderer);
  if (!compositor || !wlr_subcompositor_create(d->display) ||
      !wlr_data_device_manager_create(d->display) || !wlr_primary_selection_v1_device_manager_create(d->display) ||
      !wlr_viewporter_create(d->display) || !wlr_single_pixel_buffer_manager_v1_create(d->display) ||
      !wlr_fractional_scale_manager_v1_create(d->display, 1) || !wlr_cursor_shape_manager_v1_create(d->display, 1))
    return false;

  /* The scene must treat a covered window as visible: it would otherwise stop getting frame
   * callbacks, stop drawing, and a capture of it would be stale. */
  setenv("WLR_SCENE_DISABLE_VISIBILITY", "1", 1);
  d->scene = wlr_scene_create();
  unsetenv("WLR_SCENE_DISABLE_VISIBILITY");
  struct wlr_output_layout *layout = wlr_output_layout_create(d->display);
  if (!d->scene || !layout || !wlr_xdg_output_manager_v1_create(d->display, layout)) return false;
  const float grey[4] = {0.2f, 0.2f, 0.2f, 1};
  if (!wlr_scene_rect_create(&d->scene->tree, d->width, d->height, grey)) return false;
  if (!(d->window_layer = wlr_scene_tree_create(&d->scene->tree)) || !(d->popup_layer = wlr_scene_tree_create(&d->scene->tree)))
    return false;

  d->output = wlr_headless_add_output(d->backend, (unsigned)lround(d->width * d->scale), (unsigned)lround(d->height * d->scale));
  if (!d->output || !wlr_output_init_render(d->output, d->allocator, d->renderer)) return false;
  wlr_output_lock_attach_render(d->output, true); /* keep our own copy of every frame */
  ext_desktop_listen(&d->output->events.frame, &d->output_frame, output_frame);
  struct wlr_output_layout_output *place = wlr_output_layout_add(layout, d->output, 0, 0);
  struct wlr_scene_output_layout *scene_layout = wlr_scene_attach_output_layout(d->scene, layout);
  d->scene_output = wlr_scene_output_create(d->scene, d->output);
  if (!place || !scene_layout || !d->scene_output) return false;
  wlr_scene_output_layout_add_output(scene_layout, place, d->scene_output);

  struct wlr_xdg_shell *shell = wlr_xdg_shell_create(d->display, 6);
  struct wlr_xdg_decoration_manager_v1 *decorations = wlr_xdg_decoration_manager_v1_create(d->display);
  if (!shell || !decorations || !ext_desktop_input_init(d)) return false;
  ext_desktop_listen(&shell->events.new_toplevel, &d->new_toplevel, new_toplevel);
  ext_desktop_listen(&shell->events.new_popup, &d->new_popup, new_popup);
  ext_desktop_listen(&decorations->events.new_toplevel_decoration, &d->new_decoration, new_decoration);
  ext_desktop_listen(&d->seat->events.request_set_selection, &d->set_selection, set_selection);
  ext_desktop_listen(&d->seat->events.request_set_primary_selection, &d->set_primary, set_primary);
  ext_desktop_listen(&d->seat->events.request_start_drag, &d->request_drag, request_drag);

  if (x11) ext_desktop_x11_init(d, compositor);
  if (d->runtime_dir && !ext_desktop_socket_open(d)) return false;
  if (!(d->child_source = wl_event_loop_add_signal(d->loop, SIGCHLD, ext_desktop_reap, d))) return false;
  if (!wlr_backend_start(d->backend)) return false;
  struct wlr_output_state state;
  wlr_output_state_init(&state);
  wlr_output_state_set_enabled(&state, true);
  wlr_output_state_set_scale(&state, (float)d->scale);
  bool ok = wlr_output_commit_state(d->output, &state);
  wlr_output_state_finish(&state);
  return ok;
}

ext_desktop_status ext_desktop_create(const ext_desktop_options *options, ext_desktop **out) {
  if (options->width < 1 || options->width > EXT_DESKTOP_MAX_POINTS || options->height < 1 ||
      options->height > EXT_DESKTOP_MAX_POINTS || !(options->scale >= 1 && options->scale <= EXT_DESKTOP_MAX_SCALE))
    return EXT_DESKTOP_INVALID;
  if (live) return EXT_DESKTOP_LIMIT;
  ext_desktop *d = calloc(1, sizeof *d);
  if (!d) return EXT_DESKTOP_LIMIT;
  live = d;
  d->width = options->width;
  d->height = options->height;
  d->scale = options->scale;
  d->socket_fd = -1;
  wl_list_init(&d->clients);
  wl_list_init(&d->windows);
  d->window_events.capacity = WINDOW_EVENTS;
  d->damage.capacity = DAMAGE_EVENTS;
  d->window_events.events = calloc(WINDOW_EVENTS, sizeof(ext_desktop_event));
  d->damage.events = calloc(DAMAGE_EVENTS, sizeof(ext_desktop_event));
  if (options->runtime_dir) d->runtime_dir = realpath(options->runtime_dir, NULL);
  wlr_log_init(WLR_ERROR, NULL);
  signal(SIGPIPE, SIG_IGN); /* libxcb writes to an X server that may just have died */
  if (!d->window_events.events || !d->damage.events || (options->runtime_dir && !d->runtime_dir) ||
      prctl(PR_SET_CHILD_SUBREAPER, 1) || !start(d, options->x11)) {
    teardown(d);
    return EXT_DESKTOP_UNAVAILABLE;
  }
  *out = d;
  return EXT_DESKTOP_OK;
}

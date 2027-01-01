/* One desktop: the calls the guest passes on, over the compositor. The guest has checked every
 * request (wire.c), so this reads fields without doing it again. */
#define _GNU_SOURCE
#include "guest.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* A window the caller has bound, and the capture its input refers to. */
struct binding {
  uint64_t window, capture; /* capture is 0 before the first */
  ext_desktop_box bounds;
  int pixel_width, pixel_height;
};

struct state {
  ext_desktop *desktop;
  uint64_t prefix, next; /* next numbers captures and media sessions */
  int width, height;
  double scale;
  struct binding bindings[EXT_DESKTOP_MAX_WINDOWS];
  size_t bound;
  struct {
    uint64_t id; /* 0 when none is open */
    int64_t opened_us, ends_ms, idle_ms;
    uint64_t sequence, frame;
  } media;
};

struct call {
  yyjson_val *request;
  int64_t deadline; /* the host's, less the time the answer takes */
  yyjson_mut_doc *doc;
  yyjson_mut_val *out;
  const char *code;
  char message[160];
};

static int64_t now_us(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}
static int64_t now_ms(void) { return now_us() / 1000; }

__attribute__((format(printf, 3, 4))) static void failed(struct call *c, const char *code, const char *format, ...) {
  va_list args;
  va_start(args, format);
  c->code = code;
  vsnprintf(c->message, sizeof c->message, format, args);
  va_end(args);
}

/* Reports a status of the compositor's. */
static bool good(struct call *c, ext_desktop_status status) {
  static const char *const messages[] = {
      [EXT_DESKTOP_INVALID] = "the request does not fit the window",
      [EXT_DESKTOP_STALE] = "the window is gone",
      [EXT_DESKTOP_LIMIT] = "the result is over the limit",
      [EXT_DESKTOP_UNSUPPORTED] = "the desktop cannot do this",
      [EXT_DESKTOP_TIMEOUT] = "the deadline passed",
      [EXT_DESKTOP_UNAVAILABLE] = "the desktop could not do this",
  };
  if (status != EXT_DESKTOP_OK) failed(c, ext_desktop_code(status), "%s", messages[status]);
  return status == EXT_DESKTOP_OK;
}

static int64_t integer(yyjson_val *object, const char *key) { return yyjson_get_sint(yyjson_obj_get(object, key)); }
static const char *text(yyjson_val *object, const char *key) { return yyjson_get_str(yyjson_obj_get(object, key)); }

static uint64_t handle(struct state *s, yyjson_val *object, const char *key, unsigned want) {
  uint64_t prefix, id;
  unsigned kind;
  return handle_read(text(object, key), &prefix, &kind, &id) && prefix == s->prefix && kind == want ? id : 0;
}

void add_handle(yyjson_mut_doc *doc, yyjson_mut_val *object, const char *key, uint64_t prefix, unsigned kind, uint64_t id) {
  char out[HANDLE_SIZE];
  handle_write(out, prefix, kind, id);
  yyjson_mut_obj_add_strcpy(doc, object, key, out);
}

static yyjson_mut_val *box(yyjson_mut_doc *doc, ext_desktop_box b) {
  yyjson_mut_val *out = yyjson_mut_obj(doc);
  yyjson_mut_obj_add_int(doc, out, "x", b.x);
  yyjson_mut_obj_add_int(doc, out, "y", b.y);
  yyjson_mut_obj_add_int(doc, out, "width", b.width);
  yyjson_mut_obj_add_int(doc, out, "height", b.height);
  return out;
}

void add_displays(yyjson_mut_doc *doc, yyjson_mut_val *object, int width, int height, double scale) {
  yyjson_mut_val *display = yyjson_mut_arr_add_obj(doc, yyjson_mut_obj_add_arr(doc, object, "displays"));
  yyjson_mut_obj_add_str(doc, display, "id", "display:1");
  yyjson_mut_obj_add_val(doc, display, "bounds", box(doc, (ext_desktop_box){0, 0, width, height}));
  yyjson_mut_obj_add_real(doc, display, "scale", scale);
  yyjson_mut_obj_add_bool(doc, display, "primary", true);
}

void add_features(yyjson_mut_doc *doc, yyjson_mut_val *object) {
  static const char *kinds[] = {"pointer-move", "pointer-click", "pointer-drag", "pointer-scroll", "keyboard-text", "keyboard-key"};
  yyjson_mut_val *out = yyjson_mut_obj_add_obj(doc, object, "features");
  yyjson_mut_obj_add_str(doc, out, "capture", "available");
  yyjson_mut_obj_add_str(doc, out, "pointer", "available");
  yyjson_mut_obj_add_str(doc, out, "keyboard", "available");
  yyjson_mut_obj_add_str(doc, out, "accessibility", "unsupported");
  yyjson_mut_obj_add_val(doc, out, "input_kinds", yyjson_mut_arr_with_str(doc, kinds, 6));
}

static void add_window(struct state *s, yyjson_mut_doc *doc, yyjson_mut_val *out, const ext_desktop_window *w) {
  char id[40];
  snprintf(id, sizeof id, "window:%llu", (unsigned long long)w->id);
  add_handle(doc, out, "window", s->prefix, HANDLE_WINDOW, w->id);
  yyjson_mut_obj_add_strcpy(doc, out, "id", id);
  yyjson_mut_obj_add_int(doc, out, "pid", w->pid);
  yyjson_mut_obj_add_val(doc, out, "bounds", box(doc, w->bounds));
}

/* ext.system.surface.desktop/v1. */

static void op_describe(struct state *s, struct call *c) {
  add_displays(c->doc, c->out, s->width, s->height, s->scale);
  add_features(c->doc, c->out);
  yyjson_mut_obj_add_str(c->doc, c->out, "state", "running");
}

static void op_launch(struct state *s, struct call *c) {
  yyjson_val *argv = yyjson_obj_get(c->request, "argv"), *names = yyjson_obj_get(c->request, "environment"), *item;
  yyjson_val *values = yyjson_obj_get(c->request, "values"); /* from the host of this VM, whose environment it is */
  char *args[257] = {0}, *env[257] = {0}, start[24];
  size_t i, n, count = 0;
  pid_t pid;
  yyjson_arr_foreach(argv, i, n, item) args[i] = (char *)yyjson_get_str(item);
  yyjson_arr_foreach(names, i, n, item) {
    const char *name = yyjson_get_str(item), *value = values ? yyjson_get_str(yyjson_obj_get(values, name)) : getenv(name);
    if (value && asprintf(&env[count], "%s=%s", name, value) >= 0) count++;
  }
  ext_desktop_status status = ext_desktop_launch(s->desktop, args, env, &pid);
  int error = errno;
  for (i = 0; i < count; i++) free(env[i]);
  if (status == EXT_DESKTOP_UNAVAILABLE) {
    failed(c, "unavailable", "the program did not start: %s", strerror(error));
    return;
  }
  if (!good(c, status)) return;
  ext_desktop_process_start_id(pid, start);
  yyjson_mut_obj_add_int(c->doc, c->out, "pid", pid);
  yyjson_mut_obj_add_strcpy(c->doc, c->out, "process_start_id", start);
}

static void op_windows(struct state *s, struct call *c) {
  static ext_desktop_window windows[EXT_DESKTOP_MAX_WINDOWS];
  size_t count = ext_desktop_windows(s->desktop, windows, (size_t)integer(c->request, "limit"));
  if (count > (size_t)integer(c->request, "limit")) count = (size_t)integer(c->request, "limit");
  yyjson_mut_val *list = yyjson_mut_obj_add_arr(c->doc, c->out, "windows");
  for (size_t i = 0; i < count; i++) {
    yyjson_mut_val *out = yyjson_mut_arr_add_obj(c->doc, list);
    add_window(s, c->doc, out, &windows[i]);
    yyjson_mut_obj_add_strcpy(c->doc, out, "process_start_id", windows[i].process_start_id);
    yyjson_mut_obj_add_bool(c->doc, out, "on_screen", true);
  }
}

static void op_wait(struct state *s, struct call *c) {
  static ext_desktop_event events[256];
  const char *after = text(c->request, "after");
  unsigned long long from = 0;
  int used = 0;
  if (after && *after && (sscanf(after, "c:%19llu%n", &from, &used) != 1 || after[used])) {
    failed(c, "invalid", "the cursor is not one this desktop gave");
    return;
  }
  unsigned kinds = 0;
  yyjson_val *item;
  size_t i, n, count;
  yyjson_arr_foreach(yyjson_obj_get(c->request, "events"), i, n, item)
    for (int k = 0; k < 5; k++) if (yyjson_equals_str(item, wire_events[k])) kinds |= 1u << k;
  int64_t limit = now_ms() + integer(c->request, "timeout_ms");
  if (limit > c->deadline) limit = c->deadline;
  uint64_t cursor;
  bool dropped;
  for (;;) {
    count = ext_desktop_events(s->desktop, from, kinds, events, (size_t)integer(c->request, "limit"), &cursor, &dropped);
    int64_t left = limit - now_ms();
    if (count || dropped || left <= 0) break;
    if (ext_desktop_dispatch(s->desktop, (int)left) != EXT_DESKTOP_OK) {
      failed(c, "unavailable", "the desktop stopped");
      return;
    }
  }
  yyjson_mut_val *list = yyjson_mut_obj_add_arr(c->doc, c->out, "events");
  for (i = 0; i < count; i++) {
    const ext_desktop_event *e = &events[i];
    yyjson_mut_val *out = yyjson_mut_arr_add_obj(c->doc, list);
    yyjson_mut_obj_add_str(c->doc, out, "kind", wire_events[__builtin_ctz(e->kind)]);
    if (e->kind == EXT_DESKTOP_DAMAGE) {
      yyjson_mut_val *regions = yyjson_mut_obj_add_arr(c->doc, out, "regions");
      for (int r = 0; r < e->region_count; r++) yyjson_mut_arr_append(regions, box(c->doc, e->regions[r]));
      continue;
    }
    add_handle(c->doc, out, "window", s->prefix, HANDLE_WINDOW, e->window);
    if (e->kind & (EXT_DESKTOP_WINDOW_OPENED | EXT_DESKTOP_WINDOW_MOVED)) yyjson_mut_obj_add_val(c->doc, out, "bounds", box(c->doc, e->bounds));
  }
  char next[32];
  snprintf(next, sizeof next, "c:%llu", (unsigned long long)cursor);
  yyjson_mut_obj_add_strcpy(c->doc, c->out, "cursor", next);
  if (dropped) yyjson_mut_obj_add_bool(c->doc, c->out, "dropped", true);
}

/* ext.system.surface.session/v1, for this desktop's windows. */

/* A title as the contract has it: one line of at most 1024 bytes of UTF-8. A program's may be any bytes. */
static void add_title(yyjson_mut_doc *doc, yyjson_mut_val *out, const char *from) {
  char title[1025];
  size_t used = 0;
  const unsigned char *s = (const unsigned char *)(from ? from : "");
  while (*s) {
    size_t n = *s < 0x80 ? 1 : *s >= 0xc2 && *s < 0xe0 ? 2 : *s >= 0xe0 && *s < 0xf0 ? 3 : *s >= 0xf0 && *s < 0xf5 ? 4 : 0, i = 1;
    while (i < n && (s[i] & 0xc0) == 0x80) i++;
    bool good = n && i == n && !(*s == 0xe0 && s[1] < 0xa0) && !(*s == 0xed && s[1] > 0x9f) &&
                !(*s == 0xf0 && s[1] < 0x90) && !(*s == 0xf4 && s[1] > 0x8f);
    bool control = *s < 0x20 || *s == 0x7f || (*s == 0xc2 && s[1] < 0xa0);
    size_t step = good ? n : 1;
    if (!good || control) {
      if (used && used < sizeof title - 1 && title[used - 1] != ' ') title[used++] = ' ';
    } else {
      if (used + n > sizeof title - 1) break;
      if (used || *s != ' ') memcpy(title + used, s, n), used += n;
    }
    s += step;
  }
  while (used && title[used - 1] == ' ') used--;
  if (used) yyjson_mut_obj_add_strncpy(doc, out, "title", title, used);
}

static void op_discover(struct state *s, struct call *c) {
  static ext_desktop_window windows[EXT_DESKTOP_MAX_WINDOWS];
  size_t count = ext_desktop_windows(s->desktop, windows, EXT_DESKTOP_MAX_WINDOWS), given = 0;
  bool titles = yyjson_get_bool(yyjson_obj_get(c->request, "include_titles"));
  yyjson_mut_val *list = yyjson_mut_obj_add_arr(c->doc, c->out, "windows");
  for (size_t i = 0; i < count && given < (size_t)integer(c->request, "limit"); i++) {
    if (windows[i].pid != integer(c->request, "pid")) continue;
    yyjson_mut_val *out = yyjson_mut_arr_add_obj(c->doc, list);
    add_window(s, c->doc, out, &windows[i]);
    if (titles) add_title(c->doc, out, ext_desktop_window_title(s->desktop, windows[i].id));
    given++;
  }
}

static bool find(struct state *s, struct call *c, ext_desktop_window *out) {
  static ext_desktop_window windows[EXT_DESKTOP_MAX_WINDOWS];
  uint64_t id = handle(s, c->request, "window", HANDLE_WINDOW);
  size_t count = ext_desktop_windows(s->desktop, windows, EXT_DESKTOP_MAX_WINDOWS);
  for (size_t i = 0; id && i < count; i++) {
    if (windows[i].id != id) continue;
    *out = windows[i];
    return true;
  }
  /* A window that closed leaves its place to another. */
  for (size_t i = 0; i < s->bound; i++) if (s->bindings[i].window == id) s->bindings[i--] = s->bindings[--s->bound];
  failed(c, "stale", "the window is gone");
  return false;
}

static struct binding *bound(struct state *s, struct call *c, ext_desktop_window *window) {
  if (!find(s, c, window)) return NULL;
  for (size_t i = 0; i < s->bound; i++) if (s->bindings[i].window == window->id) return &s->bindings[i];
  failed(c, "stale", "the window is not bound");
  return NULL;
}

static void op_bind(struct state *s, struct call *c) {
  ext_desktop_window window;
  if (!find(s, c, &window)) return;
  size_t i = 0;
  while (i < s->bound && s->bindings[i].window != window.id) i++;
  if (i == s->bound) {
    /* Closed windows may still hold places. */
    static ext_desktop_window open[EXT_DESKTOP_MAX_WINDOWS];
    size_t count = ext_desktop_windows(s->desktop, open, EXT_DESKTOP_MAX_WINDOWS);
    for (size_t b = 0; b < s->bound; b++) {
      size_t w = 0;
      while (w < count && open[w].id != s->bindings[b].window) w++;
      if (w == count) s->bindings[b--] = s->bindings[--s->bound];
    }
    if (s->bound == EXT_DESKTOP_MAX_WINDOWS) {
      failed(c, "limit", "too many windows are bound");
      return;
    }
    s->bindings[s->bound++] = (struct binding){.window = window.id};
  }
  add_window(s, c->doc, c->out, &window);
  add_features(c->doc, c->out);
}

static void op_describe_window(struct state *s, struct call *c) {
  ext_desktop_window window;
  if (!bound(s, c, &window)) return;
  add_window(s, c->doc, c->out, &window);
  add_features(c->doc, c->out);
}

static void op_capture(struct state *s, struct call *c) {
  ext_desktop_window window;
  ext_desktop_image image;
  struct binding *b = bound(s, c, &window);
  int64_t limit = now_ms() + integer(c->request, "timeout_ms");
  uint8_t *png;
  size_t size;
  if (!b || !good(c, ext_desktop_capture_window(s->desktop, window.id, (int)integer(c->request, "max_pixels"), &image))) return;
  ext_desktop_status status = image_png(&image, (size_t)integer(c->request, "max_bytes"), &png, &size);
  free(image.pixels);
  if (!good(c, status)) return;
  if (now_ms() >= limit) {
    free(png);
    good(c, EXT_DESKTOP_TIMEOUT);
    return;
  }
  *b = (struct binding){window.id, ++s->next, window.bounds, image.width, image.height};
  add_handle(c->doc, c->out, "window", s->prefix, HANDLE_WINDOW, window.id);
  add_handle(c->doc, c->out, "capture", s->prefix, HANDLE_CAPTURE, b->capture);
  yyjson_mut_val *geometry = yyjson_mut_obj_add_obj(c->doc, c->out, "geometry");
  yyjson_mut_obj_add_val(c->doc, geometry, "bounds", box(c->doc, window.bounds));
  yyjson_mut_obj_add_int(c->doc, geometry, "pixel_width", image.width);
  yyjson_mut_obj_add_int(c->doc, geometry, "pixel_height", image.height);
  yyjson_mut_val *out = yyjson_mut_obj_add_obj(c->doc, c->out, "image");
  yyjson_mut_obj_add_str(c->doc, out, "format", "image/png");
  yyjson_mut_obj_add_int(c->doc, out, "width", image.width);
  yyjson_mut_obj_add_int(c->doc, out, "height", image.height);
  add_bytes(c->doc, out, "data", png, size);
  free(png);
}

static void op_input(struct state *s, struct call *c) {
  ext_desktop_window window;
  struct binding *b = bound(s, c, &window);
  yyjson_val *input = yyjson_obj_get(c->request, "input");
  const char *kind = text(input, "kind");
  if (!b) return;
  uint64_t capture = handle(s, c->request, "capture", HANDLE_CAPTURE);
  if (!capture || capture != b->capture || memcmp(&b->bounds, &window.bounds, sizeof b->bounds)) {
    failed(c, "stale", "the capture is not the window's latest, or the window moved since");
    return;
  }
  double at[2][2] = {{0}};
  for (int i = 0; i < 2; i++) {
    yyjson_val *point = yyjson_obj_get(input, i ? "end" : "point");
    at[i][0] = (double)integer(point, "x") * window.bounds.width / b->pixel_width;
    at[i][1] = (double)integer(point, "y") * window.bounds.height / b->pixel_height;
  }
  ext_desktop_status status;
  if (!strcmp(kind, "pointer-move")) status = ext_desktop_move(s->desktop, window.id, at[0][0], at[0][1]);
  else if (!strcmp(kind, "pointer-drag")) status = ext_desktop_drag(s->desktop, window.id, at[0][0], at[0][1], at[1][0], at[1][1]);
  else if (!strcmp(kind, "pointer-scroll"))
    status = ext_desktop_scroll(s->desktop, window.id, at[0][0], at[0][1], (double)integer(input, "delta_x"), (double)integer(input, "delta_y"));
  else if (!strcmp(kind, "pointer-click")) {
    const char *button = text(input, "button");
    status = ext_desktop_click(s->desktop, window.id, at[0][0], at[0][1],
                               !button || *button == 'l' || !*button ? EXT_DESKTOP_LEFT : *button == 'r' ? EXT_DESKTOP_RIGHT : EXT_DESKTOP_MIDDLE);
  } else if (!strcmp(kind, "keyboard-text")) {
    status = ext_desktop_text(s->desktop, window.id, text(input, "text"));
  } else {
    unsigned modifiers = 0;
    yyjson_val *item;
    size_t i, n;
    yyjson_arr_foreach(yyjson_obj_get(input, "modifiers"), i, n, item)
      modifiers |= yyjson_equals_str(item, "shift") ? EXT_DESKTOP_SHIFT : yyjson_equals_str(item, "control") ? EXT_DESKTOP_CONTROL
                 : yyjson_equals_str(item, "alt") ? EXT_DESKTOP_ALT : EXT_DESKTOP_COMMAND;
    /* The contract trims a key and ignores its case. */
    char key[32];
    const char *from = text(input, "key") + strspn(text(input, "key"), " \t\r\n");
    size_t length = strcspn(from, " \t\r\n");
    if (length >= sizeof key || from[length + strspn(from + length, " \t\r\n")]) {
      failed(c, "invalid", "the key is unknown");
      return;
    }
    for (i = 0; i < length; i++) key[i] = from[i] >= 'A' && from[i] <= 'Z' ? (char)(from[i] + 32) : from[i];
    key[length] = 0;
    status = ext_desktop_key(s->desktop, window.id, key, modifiers);
  }
  good(c, status);
}

static void op_close(struct state *s, struct call *c) {
  ext_desktop_window window;
  struct binding *b = bound(s, c, &window);
  if (b) *b = s->bindings[--s->bound];
}

/* ext.system.media/v1: the whole desktop, for a viewer. */

static bool media_live(struct state *s) {
  if (s->media.id && (now_ms() >= s->media.ends_ms || now_ms() >= s->media.idle_ms)) s->media.id = 0;
  return s->media.id;
}

static void op_open(struct state *s, struct call *c) {
  if (!handle(s, c->request, "endpoint", HANDLE_DESKTOP)) {
    failed(c, "stale", "the endpoint is not a desktop");
    return;
  }
  if (media_live(s)) {
    failed(c, "limit", "the desktop already has a viewer");
    return;
  }
  s->media.id = ++s->next;
  s->media.opened_us = now_us();
  s->media.ends_ms = now_ms() + integer(c->request, "durationMs");
  s->media.idle_ms = now_ms() + MEDIA_IDLE_MS;
  s->media.sequence = s->media.frame = 0;
  add_handle(c->doc, c->out, "session", s->prefix, HANDLE_MEDIA, s->media.id);
}

static bool viewing(struct state *s, struct call *c) {
  if (media_live(s) && handle(s, c->request, "session", HANDLE_MEDIA) == s->media.id) return true;
  failed(c, "stale", "the media session ended");
  return false;
}

static void op_read(struct state *s, struct call *c) {
  ext_desktop_image image;
  uint8_t *jpeg;
  size_t size;
  int width, height;
  if (!viewing(s, c)) return;
  s->media.idle_ms = now_ms() + MEDIA_IDLE_MS;
  uint64_t frame = ext_desktop_frames(s->desktop);
  if (frame == s->media.frame) return; /* pending */
  if (!good(c, ext_desktop_capture(s->desktop, MAX_FRAME_PIXELS, &image))) return;
  int64_t taken = now_us();
  ext_desktop_status status = image_jpeg(&image, &jpeg, &size, &width, &height);
  free(image.pixels);
  if (!good(c, status)) return;
  s->media.frame = frame;
  yyjson_mut_val *sample = yyjson_mut_obj_add_obj(c->doc, c->out, "sample");
  yyjson_mut_obj_add_str(c->doc, sample, "kind", "video");
  yyjson_mut_obj_add_str(c->doc, sample, "format", "jpeg");
  yyjson_mut_obj_add_uint(c->doc, sample, "sequence", ++s->media.sequence);
  yyjson_mut_obj_add_uint(c->doc, sample, "timestampUs", (uint64_t)(taken - s->media.opened_us));
  add_bytes(c->doc, sample, "bytes", jpeg, size);
  yyjson_mut_obj_add_int(c->doc, sample, "width", width);
  yyjson_mut_obj_add_int(c->doc, sample, "height", height);
  free(jpeg);
}

static void op_stop(struct state *s, struct call *c) {
  if (viewing(s, c)) s->media.id = 0;
}

static const struct {
  const char *contract, *operation;
  void (*run)(struct state *, struct call *);
} operations[] = {
    {"ext.system.surface.desktop", "describe", op_describe},
    {"ext.system.surface.desktop", "launch", op_launch},
    {"ext.system.surface.desktop", "windows", op_windows},
    {"ext.system.surface.desktop", "wait", op_wait},
    {"ext.system.surface.session", "discover", op_discover},
    {"ext.system.surface.session", "bind", op_bind},
    {"ext.system.surface.session", "describe", op_describe_window},
    {"ext.system.surface.session", "capture", op_capture},
    {"ext.system.surface.session", "input", op_input},
    {"ext.system.surface.session", "close", op_close},
    {"ext.system.media", "open", op_open},
    {"ext.system.media", "read", op_read},
    {"ext.system.media", "stop", op_stop},
};

/* Answers one call. tag is the time left for it. */
static bool answer(struct state *s, int fd, uint32_t tag, const char *data, size_t size) {
  yyjson_doc *doc = yyjson_read(data, size, 0);
  yyjson_val *root = yyjson_doc_get_root(doc);
  const char *contract = text(yyjson_obj_get(root, "contract"), "name"), *operation = text(root, "operation");
  struct call c = {.request = yyjson_obj_get(root, "payload"), .deadline = now_ms() + tag - 50, .doc = yyjson_mut_doc_new(NULL)};
  c.out = yyjson_mut_obj(c.doc);
  yyjson_mut_doc_set_root(c.doc, c.out);
  failed(&c, "unsupported", "the operation is not served");
  for (size_t i = 0; contract && operation && i < sizeof operations / sizeof *operations; i++) {
    if (strcmp(operations[i].contract, contract) || strcmp(operations[i].operation, operation)) continue;
    c.code = NULL;
    operations[i].run(s, &c);
    break;
  }
  size_t length = 0;
  char *body = c.code ? error_json(c.code, c.message) : yyjson_mut_write(c.doc, 0, &length);
  if (c.code && body) length = strlen(body);
  bool ok = body && frame_write(fd, c.code ? REPLY_ERROR : REPLY_PAYLOAD, body, (uint32_t)length);
  free(body);
  yyjson_mut_doc_free(c.doc);
  yyjson_doc_free(doc);
  return ok;
}

static void tell_refusal(int fd, const char *code, const char *message) {
  char *body = error_json(code, message);
  if (body) frame_write(fd, REPLY_ERROR, body, (uint32_t)strlen(body));
  free(body);
}

void desktop_serve(int fd, uint64_t prefix, const char *runtime_dir, int width, int height, double scale) {
  static struct state s;
  const char *problem = isolate(runtime_dir);
  if (problem) {
    tell_refusal(fd, "unavailable", problem);
    return;
  }
  ext_desktop_options options = {width, height, scale, runtime_dir, true};
  ext_desktop_status status = ext_desktop_create(&options, &s.desktop);
  if (status != EXT_DESKTOP_OK) {
    tell_refusal(fd, ext_desktop_code(status), "the compositor could not start");
    return;
  }
  s.prefix = prefix, s.width = width, s.height = height, s.scale = scale;
  bool open = frame_write(fd, REPLY_PAYLOAD, "{}", 2);
  while (open) {
    struct pollfd on[2] = {{.fd = fd, .events = POLLIN}, {.fd = ext_desktop_fd(s.desktop), .events = POLLIN}};
    if (poll(on, 2, -1) < 0 && errno != EINTR) break;
    if (ext_desktop_dispatch(s.desktop, 0) != EXT_DESKTOP_OK) break;
    if (!on[0].revents) continue;
    uint32_t tag, size;
    char *data;
    if (!frame_read(fd, &tag, &data, &size)) break;
    if (!size) { /* destroy, with the time programs get to stop */
      free(data);
      status = ext_desktop_destroy(s.desktop, (int)tag);
      if (status == EXT_DESKTOP_OK) frame_write(fd, REPLY_PAYLOAD, "{}", 2);
      else tell_refusal(fd, "unavailable", "a program of the desktop could not be stopped");
      return;
    }
    open = answer(&s, fd, tag, data, size);
    free(data);
  }
  ext_desktop_destroy(s.desktop, 500);
}

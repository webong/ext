/* The desktop a person is already using. A provider can only say what it looks like now, so this
 * compares two looks and keeps what changed until the caller asks. */
#define _POSIX_C_SOURCE 200809L
#include "platform.h"
#include "surface_rules.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EVENTS 1024 /* kept for a caller that has not asked yet */
#define BROKE "the desktop could not be read"

typedef struct {
  char *id;
  char handle[EXT_PLEDGE_SURFACE_HANDLE_SIZE]; /* "" until it has been on the screen */
  int64_t place[4];
  bool here;                     /* of the last look: also in the one being read */
  enum { SAME, NEW, OTHER } was; /* of the look being read: against the last one */
} window;

typedef enum { OPENED, CLOSED, MOVED, FOCUSED } kind;
static const char *const kind_names[] = {"window-opened", "window-closed", "window-moved", "window-focused"};
static const char *const place_names[] = {"x", "y", "width", "height"};

typedef struct {
  uint64_t sequence;
  kind kind;
  char handle[EXT_PLEDGE_SURFACE_HANDLE_SIZE];
  int64_t place[4];
} event;

struct ext_pledge_surface_user {
  ext_pledge_surface_user_options options;
  pthread_mutex_t looking; /* one look at a time, so they are compared in order; taken before lock */
  pthread_mutex_t lock;    /* everything below */
  char handle[EXT_PLEDGE_SURFACE_HANDLE_SIZE]; /* "" while nothing is attached */
  yyjson_doc *seen;                            /* the last look */
  window *windows;                             /* in the order of the last look */
  size_t count;
  char focused[EXT_PLEDGE_SURFACE_HANDLE_SIZE];
  event events[EVENTS];
  uint64_t sequence; /* of the newest event; the ring holds the last EVENTS of them */
};

static bool new_handle(char out[EXT_PLEDGE_SURFACE_HANDLE_SIZE]) {
  uint8_t b[16];
  if (ext_random_bytes(b, sizeof b)) return false;
  b[6] = (uint8_t)((b[6] & 0x0f) | 0x40);
  b[8] = (uint8_t)((b[8] & 0x3f) | 0x80);
  snprintf(out, EXT_PLEDGE_SURFACE_HANDLE_SIZE, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2],
           b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
  return true;
}

static void note(ext_pledge_surface_user *u, kind what, const char *handle, const int64_t *place) {
  event *e = &u->events[u->sequence++ % EVENTS];
  e->sequence = u->sequence;
  e->kind = what;
  memcpy(e->handle, handle, sizeof e->handle);
  if (place) memcpy(e->place, place, sizeof e->place);
}

static void forget(window *windows, size_t count) {
  for (size_t i = 0; i < count; i++) free(windows[i].id);
  free(windows);
}

/* Compares a look with the last one and takes its place. With first, the windows that are there are
 * the start and not events. The document is freed or kept. */
static bool take(ext_pledge_surface_user *u, yyjson_doc *doc, bool first) {
  yyjson_val *root = yyjson_doc_get_root(doc), *list = yyjson_obj_get(root, "windows"), *item;
  const char *focused = yyjson_get_str(yyjson_obj_get(root, "focused"));
  size_t total = yyjson_arr_size(list), i, n, guess = 0;
  window *now = total <= EXT_PLEDGE_SURFACE_MAX_SEEN ? calloc(total ? total : 1, sizeof *now) : NULL;
  bool good = yyjson_is_arr(list) && now;
  if (!good) total = 0;

  /* Read it all before anything changes, so that a bad look changes nothing. */
  yyjson_arr_foreach(list, i, n, item) {
    if (!good) break;
    const char *id = yyjson_get_str(yyjson_obj_get(item, "id"));
    yyjson_val *place = yyjson_obj_get(item, "bounds");
    if (!id || strncmp(id, "window:", 7) || !ext_surface_bounds(place)) {
      good = false;
      break;
    }
    bool hidden = yyjson_is_false(yyjson_obj_get(item, "on_screen"));
    for (int side = 0; side < 4; side++) now[i].place[side] = yyjson_get_sint(yyjson_obj_get(place, place_names[side]));
    /* The order seldom changes, so the window is most often where the search left off. */
    window *last = NULL;
    for (size_t step = 0; step < u->count && !last; step++) {
      size_t at = (guess + step) % u->count;
      if (strcmp(u->windows[at].id, id)) continue;
      last = &u->windows[at];
      guess = at + 1;
    }
    if (last) {
      good = !last->here; /* else the same window twice */
      last->here = true;
      memcpy(now[i].handle, last->handle, sizeof now[i].handle);
      /* Hiding a window may park it anywhere, so it has not moved until it shows somewhere else. */
      if (hidden) memcpy(now[i].place, last->place, sizeof last->place);
      else if (memcmp(now[i].place, last->place, sizeof last->place)) now[i].was = OTHER;
    }
    if (!*now[i].handle && !hidden) {
      now[i].was = NEW;
      good = good && new_handle(now[i].handle);
    }
    size_t len = strlen(id) + 1;
    now[i].id = malloc(len);
    if (now[i].id) memcpy(now[i].id, id, len);
    good = good && now[i].id;
  }
  if (!good) {
    for (i = 0; i < u->count; i++) u->windows[i].here = false;
    if (now) forget(now, total);
    yyjson_doc_free(doc);
    return false;
  }

  for (i = 0; i < u->count && !first; i++)
    if (!u->windows[i].here && *u->windows[i].handle) note(u, CLOSED, u->windows[i].handle, NULL);
  char front[EXT_PLEDGE_SURFACE_HANDLE_SIZE] = "";
  for (i = 0; i < total; i++) {
    if (!*now[i].handle) continue;
    if (now[i].was != SAME && !first) note(u, now[i].was == NEW ? OPENED : MOVED, now[i].handle, now[i].place);
    if (focused && !strcmp(now[i].id, focused)) memcpy(front, now[i].handle, sizeof front);
  }
  if (*front && strcmp(front, u->focused)) note(u, FOCUSED, front, NULL);
  memcpy(u->focused, front, sizeof front);

  forget(u->windows, u->count);
  yyjson_doc_free(u->seen);
  u->windows = now;
  u->count = total;
  u->seen = doc;
  return true;
}

/* Lets go of the desktop. */
static void clear(ext_pledge_surface_user *u) {
  forget(u->windows, u->count);
  yyjson_doc_free(u->seen);
  u->windows = NULL;
  u->seen = NULL;
  u->count = 0;
  u->sequence = 0;
  u->handle[0] = u->focused[0] = 0;
}

/* Looks at the desktop. handle is the one the call names, or "" to attach. */
static int look(ext_pledge_surface_user *u, const char *handle, int64_t within_ms, ext_pledge_surface_reply *reply) {
  ext_pledge_surface_reply said = {NULL, 0};
  pthread_mutex_lock(&u->looking);
  int code = ext_surface_settled(&said, u->options.observe(u->options.user, within_ms, &said), BROKE);
  yyjson_doc *doc = !code && said.text ? yyjson_read(said.text, said.len, 0) : NULL;
  if (code) {
    ext_surface_fail(reply, code, said.text ? said.text : BROKE);
  } else {
    pthread_mutex_lock(&u->lock);
    bool attach = !*handle && !*u->handle;
    if (*handle && strcmp(u->handle, handle)) {
      yyjson_doc_free(doc);
      code = ext_surface_fail(reply, EXT_PLEDGE_SURFACE_STALE, "the desktop is not attached");
    } else if (!doc || !take(u, doc, attach) || (attach && !new_handle(u->handle))) {
      if (attach) clear(u);
      code = ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, BROKE);
    }
    pthread_mutex_unlock(&u->lock);
  }
  pthread_mutex_unlock(&u->looking);
  free(said.text);
  return code;
}

static void copy_field(yyjson_mut_doc *doc, yyjson_mut_val *out, yyjson_val *from, const char *key) {
  yyjson_val *value = yyjson_obj_get(from, key);
  if (value) yyjson_mut_obj_add_val(doc, out, key, yyjson_val_mut_copy(doc, value));
}

/* The operations that say what the last look showed. The caller holds lock. */
static void tell(ext_pledge_surface_user *u, const char *operation, yyjson_val *p, yyjson_mut_doc *doc, yyjson_mut_val *out) {
  yyjson_val *root = yyjson_doc_get_root(u->seen), *list = yyjson_obj_get(root, "windows"), *item;
  if (strcmp(operation, "windows")) {
    if (!strcmp(operation, "attach")) yyjson_mut_obj_add_strcpy(doc, out, "desktop", u->handle);
    else yyjson_mut_obj_add_str(doc, out, "state", "running");
    copy_field(doc, out, root, "displays");
    copy_field(doc, out, root, "features");
    return;
  }
  size_t limit = (size_t)yyjson_get_sint(yyjson_obj_get(p, "limit")), i, n;
  yyjson_mut_val *windows = yyjson_mut_obj_add_arr(doc, out, "windows");
  for (int hidden = 0; hidden < 2; hidden++) { /* what can be seen first, since the limit cuts the end */
    yyjson_arr_foreach(list, i, n, item) {
      if (!*u->windows[i].handle || yyjson_is_false(yyjson_obj_get(item, "on_screen")) != (hidden == 1)) continue;
      if (yyjson_mut_arr_size(windows) == limit) return;
      yyjson_mut_val *w = yyjson_mut_arr_add_obj(doc, windows);
      yyjson_mut_obj_add_strcpy(doc, w, "window", u->windows[i].handle);
      copy_field(doc, w, item, "id");
      copy_field(doc, w, item, "pid");
      copy_field(doc, w, item, "process_start_id");
      copy_field(doc, w, item, "bounds");
      copy_field(doc, w, item, "on_screen");
    }
  }
}

static bool asked_for(yyjson_val *kinds, const char *name) {
  size_t i, n;
  yyjson_val *item;
  yyjson_arr_foreach(kinds, i, n, item) if (yyjson_equals_str(item, name)) return true;
  return false;
}

/* Writes the events after after and says whether there is anything to answer. The caller holds lock. */
static bool events_after(ext_pledge_surface_user *u, yyjson_val *p, uint64_t after, yyjson_mut_doc *doc, yyjson_mut_val *out) {
  yyjson_val *kinds = yyjson_obj_get(p, "events");
  size_t limit = (size_t)yyjson_get_sint(yyjson_obj_get(p, "limit")), count = 0;
  uint64_t oldest = u->sequence > EVENTS ? u->sequence - EVENTS : 0, cursor = u->sequence;
  bool dropped = after && after < oldest;
  yyjson_mut_val *list = yyjson_mut_obj_add_arr(doc, out, "events");
  for (uint64_t at = after > oldest ? after : oldest; at < u->sequence; at++) {
    const event *e = &u->events[at % EVENTS];
    if (!asked_for(kinds, kind_names[e->kind])) continue;
    yyjson_mut_val *one = yyjson_mut_arr_add_obj(doc, list);
    yyjson_mut_obj_add_str(doc, one, "kind", kind_names[e->kind]);
    yyjson_mut_obj_add_strcpy(doc, one, "window", e->handle);
    if (e->kind == OPENED || e->kind == MOVED) {
      yyjson_mut_val *place = yyjson_mut_obj_add_obj(doc, one, "bounds");
      for (int side = 0; side < 4; side++) yyjson_mut_obj_add_sint(doc, place, place_names[side], e->place[side]);
    }
    if (++count == limit) {
      cursor = e->sequence;
      break;
    }
  }
  char text[32];
  snprintf(text, sizeof text, "c:%llu", (unsigned long long)cursor);
  yyjson_mut_obj_add_strcpy(doc, out, "cursor", text);
  if (dropped) yyjson_mut_obj_add_bool(doc, out, "dropped", true);
  return count || dropped;
}

static yyjson_mut_doc *object(void) {
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  if (doc) yyjson_mut_doc_set_root(doc, yyjson_mut_obj(doc));
  return doc;
}

static int wait_events(ext_pledge_surface_user *u, const char *handle, yyjson_val *p, int64_t within_ms, ext_pledge_surface_reply *reply) {
  const char *text = yyjson_get_str(yyjson_obj_get(p, "after"));
  unsigned long long after = 0;
  int used = 0;
  if (text && *text && (sscanf(text, "c:%19llu%n", &after, &used) != 1 || text[used]))
    return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_INVALID, "the cursor is not one this desktop gave");
  if (asked_for(yyjson_obj_get(p, "events"), "damage"))
    return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNSUPPORTED, "this desktop does not report what was redrawn");
  int64_t asked = yyjson_get_sint(yyjson_obj_get(p, "timeout_ms")), start = ext_surface_now_ms();
  int64_t end = start + (asked < within_ms ? asked : within_ms);
  for (bool again = false;; again = true) {
    int64_t time = again ? end - ext_surface_now_ms() : within_ms;
    int code = look(u, handle, time > 1 ? time : 1, reply);
    /* A later look had only what was left of the wait. */
    bool late = again && code == EXT_PLEDGE_SURFACE_TIMEOUT;
    if (code && !late) return code;
    yyjson_mut_doc *doc = object();
    if (!doc) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, "out of memory");
    pthread_mutex_lock(&u->lock);
    bool attached = !strcmp(u->handle, handle), known = after <= u->sequence;
    bool any = attached && known && events_after(u, p, after, doc, yyjson_mut_doc_get_root(doc));
    pthread_mutex_unlock(&u->lock);
    int64_t left = end - ext_surface_now_ms();
    if (attached && known && (any || late || left < 1)) return ext_surface_answer(reply, doc);
    yyjson_mut_doc_free(doc);
    if (!attached) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_STALE, "the desktop is not attached");
    if (!known) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_INVALID, "the cursor is not one this desktop gave");
    int64_t pause = left < u->options.interval_ms ? left : u->options.interval_ms;
    struct timespec t = {(time_t)(pause / 1000), (long)(pause % 1000) * 1000000};
    nanosleep(&t, NULL);
  }
}

static int serve(ext_pledge_surface_user *u, const char *contract, const char *operation, yyjson_val *p, int64_t within_ms,
                 ext_pledge_surface_reply *reply) {
  const char *handle, *why;
  if (strcmp(contract, DESKTOP_CONTRACT)) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNSUPPORTED, "this serves only the desktop contract");
  int code = ext_surface_request(contract, operation, p, 0, &handle, &why);
  if (code) return ext_surface_fail(reply, code, why);
  if (within_ms < 1) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_TIMEOUT, "the call has no time left");
  if (!strcmp(operation, "create")) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNSUPPORTED, "this provider only has the user's own desktop");
  if (handle) {
    bool end = !strcmp(operation, "detach");
    pthread_mutex_lock(&u->lock);
    bool attached = !strcmp(u->handle, handle);
    if (attached && end) clear(u);
    pthread_mutex_unlock(&u->lock);
    if (!attached) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_STALE, "the desktop is not attached");
    if (end) {
      ext_pledge_surface_reply_write(reply, "{}", 2);
      return EXT_PLEDGE_SURFACE_OK;
    }
  }
  if (!strcmp(operation, "destroy")) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNSUPPORTED, "the user's own desktop can only be detached");
  if (!strcmp(operation, "launch")) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNSUPPORTED, "nothing is started on the user's own desktop");
  if (!strcmp(operation, "wait")) return wait_events(u, handle, p, within_ms, reply);

  if ((code = look(u, handle ? handle : "", within_ms, reply))) return code;
  yyjson_mut_doc *doc = object();
  if (!doc) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, "out of memory");
  pthread_mutex_lock(&u->lock);
  bool attached = handle ? !strcmp(u->handle, handle) : *u->handle != 0;
  if (attached) tell(u, operation, p, doc, yyjson_mut_doc_get_root(doc));
  pthread_mutex_unlock(&u->lock);
  yyjson_doc *said = attached ? yyjson_mut_doc_imut_copy(doc, NULL) : NULL;
  if (!attached) code = ext_surface_fail(reply, EXT_PLEDGE_SURFACE_STALE, "the desktop is not attached");
  else if (ext_surface_response(operation, p, yyjson_doc_get_root(said), &why)) code = ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, BROKE);
  yyjson_doc_free(said);
  if (!code) return ext_surface_answer(reply, doc);
  yyjson_mut_doc_free(doc);
  return code;
}

int ext_pledge_surface_user_create(const ext_pledge_surface_user_options *o, ext_pledge_surface_user **out) {
  if (!out) return EXT_PLEDGE_SURFACE_INVALID;
  *out = NULL;
  if (!o || o->struct_size != sizeof *o || !o->observe || o->interval_ms > EXT_PLEDGE_SURFACE_MAX_TIMEOUT_MS) return EXT_PLEDGE_SURFACE_INVALID;
  ext_pledge_surface_user *u = calloc(1, sizeof *u);
  if (!u) return EXT_PLEDGE_SURFACE_UNAVAILABLE;
  u->options = *o;
  if (!u->options.interval_ms) u->options.interval_ms = 100;
  if (pthread_mutex_init(&u->looking, NULL)) {
    free(u);
    return EXT_PLEDGE_SURFACE_UNAVAILABLE;
  }
  if (pthread_mutex_init(&u->lock, NULL)) {
    pthread_mutex_destroy(&u->looking);
    free(u);
    return EXT_PLEDGE_SURFACE_UNAVAILABLE;
  }
  *out = u;
  return EXT_PLEDGE_SURFACE_OK;
}

int ext_pledge_surface_user_call(ext_pledge_surface_user *u, const char *contract, const char *operation, const char *request, size_t len,
                                 int64_t within_ms, char **text, size_t *text_len) {
  if (text) *text = NULL;
  if (text_len) *text_len = 0;
  if (!u || !contract || !operation || !text || !text_len) return EXT_PLEDGE_SURFACE_INVALID;
  ext_pledge_surface_reply reply = {NULL, 0};
  yyjson_doc *asked = request ? yyjson_read(request, len, 0) : NULL;
  int code = serve(u, contract, operation, yyjson_doc_get_root(asked), within_ms, &reply);
  yyjson_doc_free(asked);
  *text = reply.text;
  *text_len = reply.len;
  return code || reply.text ? code : EXT_PLEDGE_SURFACE_UNAVAILABLE;
}

int ext_pledge_surface_user_window(ext_pledge_surface_user *u, const char *handle, char **id) {
  if (id) *id = NULL;
  if (!u || !id || !ext_pledge_surface_is_handle(handle)) return EXT_PLEDGE_SURFACE_INVALID;
  int code = EXT_PLEDGE_SURFACE_STALE;
  pthread_mutex_lock(&u->lock);
  for (size_t i = 0; i < u->count && code == EXT_PLEDGE_SURFACE_STALE; i++) {
    if (strcmp(u->windows[i].handle, handle)) continue;
    size_t len = strlen(u->windows[i].id) + 1;
    *id = malloc(len);
    if (*id) memcpy(*id, u->windows[i].id, len);
    code = *id ? EXT_PLEDGE_SURFACE_OK : EXT_PLEDGE_SURFACE_UNAVAILABLE;
  }
  pthread_mutex_unlock(&u->lock);
  return code;
}

void ext_pledge_surface_user_destroy(ext_pledge_surface_user *u) {
  if (!u) return;
  clear(u);
  pthread_mutex_destroy(&u->lock);
  pthread_mutex_destroy(&u->looking);
  free(u);
}

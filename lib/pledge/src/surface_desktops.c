/* The desktops of one provider. The guest in a machine is not trusted: its answers are checked, and
 * it can neither take over a handle of another desktop nor make this grow without bound. */
#define _POSIX_C_SOURCE 200809L
#include "sync.h"
#include "surface_rules.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OWNED 4096    /* handles remembered for one desktop, the oldest forgotten first */
#define RESERVE_MS 500 /* what a guest gets less than the caller, so that a late answer still arrives */
#define SILENT "the desktop's machine reported no reason"
#define BROKE "the desktop's guest broke the protocol"

typedef struct desktop {
  struct desktop *next;
  void *machine;
  char handle[EXT_PLEDGE_SURFACE_HANDLE_SIZE]; /* "" for one that create could not hand out or end */
  yyjson_doc *made;                     /* what create answered */
  int uses;                             /* the list's own, and each running call's */
  bool stopping;
  char (*owned)[EXT_PLEDGE_SURFACE_HANDLE_SIZE];
  size_t owned_count, owned_next;
} desktop;

struct ext_pledge_surface_desktops {
  ext_pledge_surface_desktops_options options;
  char *boundary;
  pthread_mutex_t lock; /* everything below, and the fields of each desktop */
  desktop *list;
  uint32_t opening;
};

int64_t ext_surface_now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static char *copy(const char *text, size_t len) {
  char *out = malloc(len + 1);
  if (!out) return NULL;
  if (len) memcpy(out, text, len);
  out[len] = 0;
  return out;
}
void ext_pledge_surface_reply_write(ext_pledge_surface_reply *reply, const char *text, size_t len) {
  if (!reply) return;
  char *next = copy(text, text ? len : 0);
  free(reply->text);
  reply->text = next;
  reply->len = next && text ? len : 0;
}
int ext_surface_fail(ext_pledge_surface_reply *reply, int code, const char *message) {
  ext_pledge_surface_reply_write(reply, message, strlen(message));
  return code;
}
/* A backend's code, with a message when it gave none. */
int ext_surface_settled(ext_pledge_surface_reply *reply, int code, const char *message) {
  if (code < 0 || code > EXT_PLEDGE_SURFACE_NOT_FOCUSED) code = EXT_PLEDGE_SURFACE_UNAVAILABLE;
  if (code && !reply->len) ext_surface_fail(reply, code, message);
  return code;
}
int ext_surface_answer(ext_pledge_surface_reply *reply, yyjson_mut_doc *doc) {
  size_t len = 0;
  char *text = doc ? yyjson_mut_write(doc, 0, &len) : NULL;
  yyjson_mut_doc_free(doc);
  if (!text) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, "out of memory");
  ext_pledge_surface_reply_write(reply, text, len);
  free(text);
  return reply->text ? EXT_PLEDGE_SURFACE_OK : EXT_PLEDGE_SURFACE_UNAVAILABLE;
}

/* The desktops, by handle. */

static void drop(ext_pledge_surface_desktops *all, desktop *d) {
  pthread_mutex_lock(&all->lock);
  bool last = !--d->uses;
  pthread_mutex_unlock(&all->lock);
  if (!last) return;
  if (d->machine) all->options.release(all->options.user, d->machine);
  yyjson_doc_free(d->made);
  free(d->owned);
  free(d);
}
static desktop *find(ext_pledge_surface_desktops *all, const char *handle) {
  desktop *d = all->list;
  while (d && strcmp(d->handle, handle)) d = d->next;
  return d;
}
static desktop *use(ext_pledge_surface_desktops *all, const char *handle) {
  pthread_mutex_lock(&all->lock);
  desktop *d = find(all, handle);
  if (d) d->uses++;
  pthread_mutex_unlock(&all->lock);
  return d;
}
static bool running(ext_pledge_surface_desktops *all, desktop *d) { return all->options.running(all->options.user, d->machine); }

static bool owns(const desktop *d, const char *handle) {
  for (size_t i = 0; i < d->owned_count; i++)
    if (!strcmp(d->owned[i], handle)) return true;
  return false;
}
static desktop *owner(ext_pledge_surface_desktops *all, const char *handle) {
  desktop *d = all->list;
  while (d && !owns(d, handle)) d = d->next;
  return d;
}
/* Notes that handle is d's. False when it is another desktop's, or not a handle. */
static bool own(ext_pledge_surface_desktops *all, desktop *d, const char *handle) {
  if (!ext_pledge_surface_is_handle(handle)) return false;
  pthread_mutex_lock(&all->lock);
  desktop *had = owner(all, handle);
  bool mine = !had || had == d;
  if (!had) {
    if (!d->owned) d->owned = calloc(OWNED, sizeof *d->owned);
    if (d->owned) {
      memcpy(d->owned[d->owned_next], handle, EXT_PLEDGE_SURFACE_HANDLE_SIZE);
      d->owned_next = (d->owned_next + 1) % OWNED;
      if (d->owned_count < OWNED) d->owned_count++;
    } else {
      mine = false;
    }
  }
  pthread_mutex_unlock(&all->lock);
  return mine;
}

/* Has d's guest answer request, which gives it less time than the caller has. *out is the parsed
 * answer, an object, and the caller's to free. */
static int ask(ext_pledge_surface_desktops *all, desktop *d, const char *contract, const char *operation, yyjson_mut_doc *request,
               int64_t within_ms, yyjson_doc **out, ext_pledge_surface_reply *reply) {
  *out = NULL;
  yyjson_mut_val *time = yyjson_mut_obj_get(yyjson_mut_doc_get_root(request), "timeout_ms");
  int64_t left = within_ms > RESERVE_MS ? within_ms - RESERVE_MS : 1;
  if (time && yyjson_mut_get_sint(time) > left) yyjson_mut_set_sint(time, left);
  size_t len = 0;
  char *text = yyjson_mut_write(request, 0, &len);
  if (!text) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, "out of memory");
  ext_pledge_surface_reply_write(reply, NULL, 0);
  int code = ext_surface_settled(reply, all->options.call(all->options.user, d->machine, contract, operation, text, len, within_ms, reply), SILENT);
  free(text);
  if (code) return code;
  *out = reply->text ? yyjson_read(reply->text, reply->len, 0) : NULL;
  if (yyjson_is_obj(yyjson_doc_get_root(*out))) return EXT_PLEDGE_SURFACE_OK;
  yyjson_doc_free(*out);
  *out = NULL;
  return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, BROKE);
}

/* create, describe and destroy */

static void end_failed(ext_pledge_surface_desktops *all, desktop *d) {
  ext_pledge_surface_reply ignored = {NULL, 0};
  int code = all->options.stop(all->options.user, d->machine, &ignored);
  free(ignored.text);
  if (!code) {
    drop(all, d);
    return;
  }
  /* It still runs, so it keeps its place until everything ends. */
  d->handle[0] = 0;
  pthread_mutex_lock(&all->lock);
  d->next = all->list;
  all->list = d;
  pthread_mutex_unlock(&all->lock);
}

static int create(ext_pledge_surface_desktops *all, yyjson_val *p, int64_t within_ms, ext_pledge_surface_reply *reply) {
  int64_t asked = yyjson_get_sint(yyjson_obj_get(p, "timeout_ms"));
  int64_t deadline = ext_surface_now_ms() + (asked < within_ms ? asked : within_ms);
  uint32_t count = 0;
  pthread_mutex_lock(&all->lock);
  for (desktop *each = all->list; each; each = each->next) count++;
  bool room = all->opening < all->options.max_desktops && count < all->options.max_desktops - all->opening;
  if (room) all->opening++;
  pthread_mutex_unlock(&all->lock);
  if (!room) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_LIMIT, "no more desktops can be created");

  desktop *d = calloc(1, sizeof *d);
  int code = d ? EXT_PLEDGE_SURFACE_OK : ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, "out of memory");
  yyjson_mut_doc *request = NULL, *made = NULL;
  yyjson_doc *said = NULL;
  if (!code) {
    ext_pledge_surface_size size = {(int32_t)yyjson_get_sint(yyjson_obj_get(p, "width")), (int32_t)yyjson_get_sint(yyjson_obj_get(p, "height")),
                             yyjson_get_num(yyjson_obj_get(p, "scale"))};
    d->uses = 1;
    code = ext_surface_settled(reply, all->options.open(all->options.user, &size, deadline - ext_surface_now_ms(), &d->machine, reply), SILENT);
    if (code) {
      free(d); /* nothing was opened, so nothing is released */
      d = NULL;
    }
  }
  if (!code) {
    const char *why;
    int64_t left = deadline - ext_surface_now_ms();
    request = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_val_mut_copy(request, p);
    yyjson_mut_doc_set_root(request, root);
    if (left < 1) code = ext_surface_fail(reply, EXT_PLEDGE_SURFACE_TIMEOUT, "the desktop was not ready in time");
    if (!code) code = ask(all, d, DESKTOP_CONTRACT, "create", request, left, &said, reply);
    if (!code) {
      made = yyjson_doc_mut_copy(said, NULL);
      root = yyjson_mut_doc_get_root(made);
      if (all->boundary) {
        yyjson_mut_obj_remove_key(root, "boundary");
        yyjson_mut_obj_add_str(made, root, "boundary", all->boundary);
      }
      d->made = yyjson_mut_doc_imut_copy(made, NULL);
      if (ext_surface_response("create", p, yyjson_doc_get_root(d->made), &why)) code = ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, BROKE);
    }
    if (!code) {
      const char *handle = yyjson_get_str(yyjson_obj_get(yyjson_doc_get_root(d->made), "desktop"));
      pthread_mutex_lock(&all->lock);
      if (find(all, handle)) {
        code = EXT_PLEDGE_SURFACE_UNAVAILABLE;
      } else {
        memcpy(d->handle, handle, EXT_PLEDGE_SURFACE_HANDLE_SIZE);
        d->next = all->list;
        all->list = d;
      }
      pthread_mutex_unlock(&all->lock);
      if (code) ext_surface_fail(reply, code, BROKE);
    }
    if (code) end_failed(all, d);
  }
  pthread_mutex_lock(&all->lock);
  all->opening--;
  pthread_mutex_unlock(&all->lock);
  if (!code) code = ext_surface_answer(reply, made), made = NULL;
  yyjson_mut_doc_free(request);
  yyjson_mut_doc_free(made);
  yyjson_doc_free(said);
  return code;
}

static int describe(ext_pledge_surface_desktops *all, desktop *d, yyjson_mut_doc *request, yyjson_val *p, int64_t within_ms,
                    ext_pledge_surface_reply *reply) {
  yyjson_doc *said = NULL;
  const char *why;
  if (running(all, d) && !ask(all, d, DESKTOP_CONTRACT, "describe", request, within_ms, &said, reply) &&
      ext_surface_response("describe", p, yyjson_doc_get_root(said), &why)) {
    yyjson_doc_free(said);
    said = NULL;
  }
  if (said) {
    yyjson_doc_free(said);
    return EXT_PLEDGE_SURFACE_OK; /* reply holds it */
  }
  /* A desktop that can't be asked has ended, and is as it was made. */
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *root = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, root);
  yyjson_val *made = yyjson_doc_get_root(d->made);
  yyjson_mut_obj_add_val(doc, root, "displays", yyjson_val_mut_copy(doc, yyjson_obj_get(made, "displays")));
  yyjson_mut_obj_add_val(doc, root, "features", yyjson_val_mut_copy(doc, yyjson_obj_get(made, "features")));
  yyjson_mut_obj_add_str(doc, root, "state", "ended");
  return ext_surface_answer(reply, doc);
}

/* A desktop that did not stop keeps its handle and its place, so that destroy can be tried again. */
static int destroy(ext_pledge_surface_desktops *all, desktop *d, ext_pledge_surface_reply *reply) {
  pthread_mutex_lock(&all->lock);
  bool first = !d->stopping;
  d->stopping = true;
  pthread_mutex_unlock(&all->lock);
  if (!first) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, "the desktop is being destroyed");
  ext_pledge_surface_reply_write(reply, NULL, 0);
  int code = ext_surface_settled(reply, all->options.stop(all->options.user, d->machine, reply), SILENT);
  pthread_mutex_lock(&all->lock);
  d->stopping = false;
  desktop **at = &all->list;
  while (*at && *at != d) at = &(*at)->next;
  bool gone = !code && *at;
  if (gone) *at = d->next;
  pthread_mutex_unlock(&all->lock);
  if (gone) drop(all, d);
  return code ? code : (ext_pledge_surface_reply_write(reply, "{}", 2), EXT_PLEDGE_SURFACE_OK);
}

/* The rest is the guest's to answer. */

static void add_values(ext_pledge_surface_desktops *all, yyjson_mut_doc *request, yyjson_val *names) {
  yyjson_mut_val *values = yyjson_mut_obj(request);
  size_t i, n;
  yyjson_val *name;
  yyjson_arr_foreach(names, i, n, name) {
    const char *value = all->options.variable(all->options.user, yyjson_get_str(name));
    if (value) yyjson_mut_obj_add_val(request, values, yyjson_get_str(name), yyjson_mut_strcpy(request, value));
  }
  yyjson_mut_obj_add_val(request, yyjson_mut_doc_get_root(request), "values", values);
}

/* Drops the items of list whose key names what is another desktop's, and notes the others as d's. */
static void keep_own(ext_pledge_surface_desktops *all, desktop *d, yyjson_mut_val *list, const char *key) {
  yyjson_mut_arr_iter each = yyjson_mut_arr_iter_with(list);
  yyjson_mut_val *item;
  while ((item = yyjson_mut_arr_iter_next(&each))) {
    yyjson_mut_val *handle = yyjson_mut_obj_get(item, key);
    if (handle && !own(all, d, yyjson_mut_get_str(handle))) yyjson_mut_arr_iter_remove(&each);
  }
}

static int pass(ext_pledge_surface_desktops *all, desktop *d, const char *contract, const char *operation, yyjson_mut_doc *request,
                yyjson_val *p, int64_t within_ms, ext_pledge_surface_reply *reply) {
  yyjson_doc *said;
  const char *why, *list = NULL;
  if (!running(all, d)) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, "the desktop has ended; destroy releases it");
  bool own_contract = !strcmp(contract, DESKTOP_CONTRACT);
  if (own_contract && !strcmp(operation, "launch") && all->options.variable) add_values(all, request, yyjson_obj_get(p, "environment"));
  int code = ask(all, d, contract, operation, request, within_ms, &said, reply);
  if (code) return code;
  yyjson_val *root = yyjson_doc_get_root(said);
  if (own_contract && ext_surface_response(operation, p, root, &why)) code = ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, BROKE);
  if (!code && own_contract) list = !strcmp(operation, "windows") ? "windows" : !strcmp(operation, "wait") ? "events" : NULL;
  if (list) {
    yyjson_mut_doc *kept = yyjson_doc_mut_copy(said, NULL);
    keep_own(all, d, yyjson_mut_obj_get(yyjson_mut_doc_get_root(kept), list), "window");
    code = ext_surface_answer(reply, kept);
  }
  if (!code && !own_contract && !strcmp(operation, "open") && !own(all, d, yyjson_get_str(yyjson_obj_get(root, "session"))))
    code = ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, BROKE);
  yyjson_doc_free(said);
  return code;
}

/* Asks every running desktop and joins their lists. Each machine numbers its processes itself, so
 * more than one may have the PID that discover names. */
static int gather(ext_pledge_surface_desktops *all, const char *contract, const char *operation, yyjson_mut_doc *request, yyjson_val *p,
                  int64_t within_ms, ext_pledge_surface_reply *reply) {
  bool windows = !strcmp(operation, "discover");
  const char *list = windows ? "windows" : "endpoints";
  size_t limit = windows ? (size_t)yyjson_get_sint(yyjson_obj_get(p, "limit")) : SIZE_MAX, count = 0, i, n;
  int64_t deadline = ext_surface_now_ms() + within_ms;
  int code = EXT_PLEDGE_SURFACE_OK;
  pthread_mutex_lock(&all->lock);
  for (desktop *d = all->list; d; d = d->next) count++;
  desktop **some = calloc(count ? count : 1, sizeof *some);
  count = 0;
  for (desktop *d = all->list; some && d; d = d->next) {
    if (!*d->handle) continue;
    d->uses++;
    some[count++] = d;
  }
  pthread_mutex_unlock(&all->lock);
  if (!some) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, "out of memory");

  yyjson_mut_doc *joined = NULL;
  for (i = 0; i < count && !code; i++) {
    yyjson_doc *said;
    if (!running(all, some[i])) continue;
    int64_t left = deadline - ext_surface_now_ms();
    if (left < 1) {
      code = ext_surface_fail(reply, EXT_PLEDGE_SURFACE_TIMEOUT, "the desktops did not all answer in time");
      break;
    }
    code = ask(all, some[i], contract, operation, request, left, &said, reply);
    if (code && !running(all, some[i])) { /* it ended meanwhile */
      code = EXT_PLEDGE_SURFACE_OK;
      continue;
    }
    if (code) break;
    yyjson_mut_doc *kept = yyjson_doc_mut_copy(said, NULL);
    yyjson_doc_free(said);
    yyjson_mut_val *items = yyjson_mut_obj_get(yyjson_mut_doc_get_root(kept), list), *item;
    if (!yyjson_mut_is_arr(items)) {
      code = ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, BROKE);
    } else if (windows) {
      keep_own(all, some[i], items, "window");
    } else { /* a desktop is its own only endpoint */
      yyjson_mut_arr_iter each = yyjson_mut_arr_iter_with(items);
      while ((item = yyjson_mut_arr_iter_next(&each)))
        if (!yyjson_mut_equals_str(yyjson_mut_obj_get(item, "id"), some[i]->handle)) yyjson_mut_arr_iter_remove(&each);
    }
    if (!code && !joined) {
      joined = kept;
      continue;
    }
    if (!code) {
      size_t j, m;
      yyjson_mut_val *into = yyjson_mut_obj_get(yyjson_mut_doc_get_root(joined), list);
      yyjson_mut_arr_foreach(items, j, m, item) yyjson_mut_arr_append(into, yyjson_mut_val_mut_copy(joined, item));
    }
    yyjson_mut_doc_free(kept);
  }
  for (i = 0; i < count; i++) drop(all, some[i]);
  free(some);
  if (code) {
    yyjson_mut_doc_free(joined);
    return code;
  }
  if (!joined) {
    if (!windows) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, "there is no desktop");
    ext_pledge_surface_reply_write(reply, "{\"windows\":[]}", 14);
    return EXT_PLEDGE_SURFACE_OK;
  }
  yyjson_mut_val *items = yyjson_mut_obj_get(yyjson_mut_doc_get_root(joined), list);
  for (n = yyjson_mut_arr_size(items); n > limit; n--) yyjson_mut_arr_remove_last(items);
  return ext_surface_answer(reply, joined);
}

static int serve(ext_pledge_surface_desktops *all, const char *contract, const char *operation, yyjson_doc *asked, int64_t within_ms,
                 ext_pledge_surface_reply *reply) {
  yyjson_val *p = yyjson_doc_get_root(asked);
  const char *handle, *why;
  int code = ext_surface_request(contract, operation, p, 0, &handle, &why);
  if (code) return ext_surface_fail(reply, code, why);
  if (within_ms < 1) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_TIMEOUT, "the call has no time left");
  if (!strcmp(operation, "attach") || !strcmp(operation, "detach"))
    return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNSUPPORTED, "this provider only has desktops that it created");
  if (!strcmp(operation, "create")) return create(all, p, within_ms, reply);

  yyjson_mut_doc *request = yyjson_doc_mut_copy(asked, NULL);
  if (!request) return ext_surface_fail(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, "out of memory");
  if (!handle) {
    code = gather(all, contract, operation, request, p, within_ms, reply);
    yyjson_mut_doc_free(request);
    return code;
  }
  desktop *d = NULL;
  if (!strcmp(contract, DESKTOP_CONTRACT) || !strcmp(operation, "open")) {
    d = use(all, handle);
  } else {
    pthread_mutex_lock(&all->lock);
    d = owner(all, handle);
    if (d) d->uses++;
    pthread_mutex_unlock(&all->lock);
  }
  if (!d) {
    code = ext_surface_fail(reply, EXT_PLEDGE_SURFACE_STALE, "the handle names nothing that is open");
  } else {
    bool own_contract = !strcmp(contract, DESKTOP_CONTRACT);
    if (own_contract && !strcmp(operation, "describe")) code = describe(all, d, request, p, within_ms, reply);
    else if (own_contract && !strcmp(operation, "destroy")) code = destroy(all, d, reply);
    else code = pass(all, d, contract, operation, request, p, within_ms, reply);
    drop(all, d);
  }
  yyjson_mut_doc_free(request);
  return code;
}

int ext_pledge_surface_desktops_create(const ext_pledge_surface_desktops_options *o, ext_pledge_surface_desktops **out) {
  if (!out) return EXT_PLEDGE_SURFACE_INVALID;
  *out = NULL;
  if (!o || o->struct_size != sizeof *o || !o->max_desktops || !o->open || !o->call || !o->running || !o->stop || !o->release)
    return EXT_PLEDGE_SURFACE_INVALID;
  ext_pledge_surface_desktops *all = calloc(1, sizeof *all);
  if (!all) return EXT_PLEDGE_SURFACE_UNAVAILABLE;
  all->options = *o;
  if ((o->boundary && !(all->boundary = copy(o->boundary, strlen(o->boundary)))) || pthread_mutex_init(&all->lock, NULL)) {
    free(all->boundary);
    free(all);
    return EXT_PLEDGE_SURFACE_UNAVAILABLE;
  }
  *out = all;
  return EXT_PLEDGE_SURFACE_OK;
}

int ext_pledge_surface_desktops_call(ext_pledge_surface_desktops *all, const char *contract, const char *operation, const char *request,
                              size_t len, int64_t within_ms, char **text, size_t *text_len) {
  if (text) *text = NULL;
  if (text_len) *text_len = 0;
  if (!all || !contract || !operation || !text || !text_len) return EXT_PLEDGE_SURFACE_INVALID;
  ext_pledge_surface_reply reply = {NULL, 0};
  yyjson_doc *asked = request ? yyjson_read(request, len, 0) : NULL;
  int code = serve(all, contract, operation, asked, within_ms, &reply);
  yyjson_doc_free(asked);
  *text = reply.text;
  *text_len = reply.len;
  return code || reply.text ? code : EXT_PLEDGE_SURFACE_UNAVAILABLE;
}

void ext_pledge_surface_desktops_destroy(ext_pledge_surface_desktops *all) {
  if (!all) return;
  while (all->list) {
    desktop *d = all->list;
    ext_pledge_surface_reply ignored = {NULL, 0};
    all->list = d->next;
    (void)all->options.stop(all->options.user, d->machine, &ignored);
    free(ignored.text);
    drop(all, d);
  }
  pthread_mutex_destroy(&all->lock);
  free(all->boundary);
  free(all);
}

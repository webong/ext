/* The library interface: the plugin engine's objects behind four functions, opened from JSON,
 * called by operation name with JSON in and out, closed by handle, as every library of lib/ is. A binding
 * in any language binds these and nothing else; the typed API stays for C callers. Handle 0 is the
 * library itself: the pure services of ext_pledge_services_call and the digests and trust records.
 * Handles are never reused; an object is freed once it is closed and no call holds it.
 *
 * Every object handle also runs any of its operations asynchronously, the same way for every kind
 * of object: "submit" {op, input} queues the operation on the engine's worker pool and returns its
 * id at once; "results" takes the finished ones, {id, op, status, code, result?}; "cancel" {id}
 * signals the cancellation an operation honours (a host's start, call, invoke and drain do, and a
 * stream's start, read and send); and
 * "notify_fd" is one descriptor (an event HANDLE on Windows) that is readable while the object has
 * events to take or results to collect, or is closing. A binding on an event loop watches that one
 * descriptor and never blocks a thread; a binding without one calls operations directly, which is
 * the same operation run on the caller's thread. A submitted operation holds its object, so closing
 * the handle frees the object once the operations in flight return. */
#include "ext_pledge_host.h"
#include "interface_host.h"
#include "interface_graph.h"
#include "interface_guest.h"
#include "interface_scope.h"
#include "interface_peer.h"
#include "interface_stream.h"
#include "interface_store.h"
#include "package_run.h"
#include "package_seal.h"
#include "confine.h"
#include "progress.h"
#include "runtime.h"
#include "fs.h"
#include "sync.h"
#include "wire.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { K_STORE = 1, K_LAYERED, K_HOST, K_WRITER, K_GRAPH, K_SCOPE, K_PEER, K_GUEST, K_STREAM };

typedef struct async_state async_state;

typedef struct entry {
  uint64_t id;
  int kind;
  void *ptr;
  int inflight, closing;
  async_state *async; /* created by the first submit, results or notify_fd */
} entry;

static void async_free(async_state *a);

static pthread_mutex_t table_lock = PTHREAD_MUTEX_INITIALIZER;
static entry **table;
static size_t table_len, table_cap;
static uint64_t next_id = 1;

static void destroy(entry *e) {
  if (e->kind == K_STORE)
    ext_pledge_store_close(e->ptr);
  else if (e->kind == K_LAYERED)
    ext_pledge_layered_close(e->ptr);
  else if (e->kind == K_WRITER)
    ext_pledge_store_writer_free(e->ptr);
  else if (e->kind == K_SCOPE)
    ext_interface_scope_free(e->ptr);
  else if (e->kind == K_GRAPH)
    ext_interface_graph_free(e->ptr);
  else if (e->kind == K_PEER)
    ext_interface_peer_free(e->ptr);
  else if (e->kind == K_GUEST)
    ext_interface_guest_free(e->ptr);
  else if (e->kind == K_STREAM)
    ext_interface_stream_free(e->ptr);
  else
    ext_interface_host_free(e->ptr);
  /* Last: releasing the runtime may end the worker pool this runs on. */
  async_free(e->async);
  free(e);
}

static ext_pledge_status add(int kind, void *ptr, uint64_t *handle) {
  entry *e = calloc(1, sizeof *e);
  if (!e)
    return EXT_PLEDGE_NOMEM;
  e->kind = kind, e->ptr = ptr;
  pthread_mutex_lock(&table_lock);
  if (table_len == table_cap) {
    size_t cap = table_cap ? table_cap * 2 : 16;
    entry **grown = realloc(table, cap * sizeof *grown);
    if (!grown) {
      pthread_mutex_unlock(&table_lock);
      free(e);
      return EXT_PLEDGE_NOMEM;
    }
    table = grown, table_cap = cap;
  }
  e->id = next_id++;
  table[table_len++] = e;
  pthread_mutex_unlock(&table_lock);
  *handle = e->id;
  return EXT_PLEDGE_OK;
}

static entry *acquire(uint64_t handle) {
  entry *found = NULL;
  pthread_mutex_lock(&table_lock);
  for (size_t i = 0; i < table_len; i++)
    if (table[i]->id == handle) {
      if (!table[i]->closing) {
        found = table[i];
        found->inflight++;
      }
      break;
    }
  pthread_mutex_unlock(&table_lock);
  return found;
}

static void remove_locked(entry *e) {
  for (size_t i = 0; i < table_len; i++)
    if (table[i] == e) {
      table[i] = table[--table_len];
      break;
    }
}

static void release(entry *e) {
  int free_it = 0;
  pthread_mutex_lock(&table_lock);
  if (--e->inflight == 0 && e->closing) {
    remove_locked(e);
    free_it = 1;
  }
  pthread_mutex_unlock(&table_lock);
  if (free_it)
    destroy(e);
}

/* ---- asynchronous operations, for every object ---- */

enum { ASYNC_MAX = 1024 }; /* operations in flight and results not yet taken, per object */

typedef struct async_job {
  struct async_job *next;
  entry *e;
  uint64_t id;
  char *op;
  yyjson_doc *doc;
  ext_pledge_cancel *cancel;
} async_job;

typedef struct async_result {
  struct async_result *next;
  char *json;
  size_t len;
} async_result;

struct async_state {
  pthread_mutex_t m;
  pthread_cond_t c;
  ext_notifier own;
  int has_own;
  ext_notifier *notify; /* the object's own event notifier, or own */
  ext_runtime *runtime;
  async_job *jobs;
  async_result *head, *tail;
  size_t active, queued;
  uint64_t next_id;
  int closing;
};

/* The notifier of the object's event queue, which results share (with their own reason bit) so a
 * binding watches one descriptor per object. */
static ext_notifier *events_notifier(entry *e) {
  switch (e->kind) {
  case K_HOST:
    return ext_interface_host_notifier(e->ptr);
  case K_GRAPH:
    return ext_interface_host_notifier(ext_interface_graph_events(e->ptr));
  case K_SCOPE:
    return ext_interface_host_notifier(ext_interface_scope_events(e->ptr));
  case K_PEER:
    return ext_interface_host_notifier(ext_interface_peer_events(e->ptr));
  case K_GUEST:
    return ext_interface_host_notifier(ext_interface_guest_events(e->ptr));
  default:
    return NULL;
  }
}

static void async_free(async_state *a) {
  if (!a)
    return;
  for (async_result *r = a->head, *next; r; r = next) {
    next = r->next;
    free(r->json);
    free(r);
  }
  if (a->has_own)
    ext_notifier_destroy(&a->own);
  pthread_cond_destroy(&a->c);
  pthread_mutex_destroy(&a->m);
  ext_runtime *rt = a->runtime;
  free(a);
  ext_runtime_release(rt);
}

/* The object's asynchronous state, made the first time it is needed. */
static ext_pledge_status async_of(entry *e, async_state **out) {
  pthread_mutex_lock(&table_lock);
  async_state *a = e->async;
  pthread_mutex_unlock(&table_lock);
  if (a) {
    *out = a;
    return EXT_PLEDGE_OK;
  }
  a = calloc(1, sizeof *a);
  if (!a)
    return EXT_PLEDGE_NOMEM;
  pthread_mutex_init(&a->m, NULL);
  pthread_cond_init(&a->c, NULL);
  a->notify = events_notifier(e);
  ext_pledge_status s = EXT_PLEDGE_OK;
  if (!a->notify) {
    s = ext_notifier_init(&a->own);
    a->has_own = !s;
    a->notify = &a->own;
  }
  if (!s)
    s = ext_runtime_acquire(&a->runtime);
  if (s) {
    async_free(a);
    return s;
  }
  pthread_mutex_lock(&table_lock);
  if (e->async) {
    async_state *other = e->async;
    pthread_mutex_unlock(&table_lock);
    async_free(a);
    *out = other;
    return EXT_PLEDGE_OK;
  }
  e->async = a;
  pthread_mutex_unlock(&table_lock);
  *out = a;
  return EXT_PLEDGE_OK;
}

/* Wakes whoever waits on the object's results once its handle is closed. */
static void async_close(entry *e) {
  pthread_mutex_lock(&table_lock);
  async_state *a = e->async;
  pthread_mutex_unlock(&table_lock);
  if (!a)
    return;
  pthread_mutex_lock(&a->m);
  a->closing = 1;
  for (async_job *j = a->jobs; j; j = j->next)
    ext_pledge_cancel_signal(j->cancel);
  ext_notifier_set(a->notify, EXT_NOTIFY_RESULTS, 1);
  pthread_cond_broadcast(&a->c);
  pthread_mutex_unlock(&a->m);
}

static ext_pledge_status call_object(entry *e, const char *op, yyjson_val *in,
                                     const ext_pledge_cancel *cancel, char **out,
                                     size_t *out_len);

static void async_job_free(async_job *j) {
  ext_pledge_cancel_destroy(j->cancel);
  yyjson_doc_free(j->doc);
  free(j->op);
  free(j);
}

static void async_run(void *arg) {
  async_job *j = arg;
  entry *e = j->e;
  async_state *a = e->async;
  char *result = NULL;
  size_t result_len = 0;
  ext_pledge_status s =
      call_object(e, j->op, yyjson_doc_get_root(j->doc), j->cancel, &result, &result_len);
  const char *code = ext_pledge_code_name(s);
  async_result *r = malloc(sizeof *r);
  if (r) {
    size_t cap = (s ? 0 : result_len) + strlen(j->op) + strlen(code ? code : "") + 96;
    r->json = malloc(cap);
    int w = !r->json ? -1
            : s      ? snprintf(r->json, cap, "{\"id\":%llu,\"op\":\"%s\",\"status\":%d,\"code\":\"%s\"}",
                                (unsigned long long)j->id, j->op, (int)s, code ? code : "unknown")
                     : snprintf(r->json, cap, "{\"id\":%llu,\"op\":\"%s\",\"status\":0,\"code\":\"ok\",\"result\":%.*s}",
                                (unsigned long long)j->id, j->op, result_len ? (int)result_len : 4,
                                result_len ? result : "null");
    if (w < 0) {
      free(r->json);
      free(r);
      r = NULL;
    } else {
      r->len = (size_t)w;
      r->next = NULL;
    }
  }
  free(result);
  pthread_mutex_lock(&a->m);
  for (async_job **p = &a->jobs; *p; p = &(*p)->next)
    if (*p == j) {
      *p = j->next;
      break;
    }
  a->active--;
  if (r) {
    if (a->tail)
      a->tail->next = r;
    else
      a->head = r;
    a->tail = r;
    a->queued++;
    ext_notifier_set(a->notify, EXT_NOTIFY_RESULTS, 1);
  }
  pthread_cond_broadcast(&a->c);
  pthread_mutex_unlock(&a->m);
  async_job_free(j);
  release(e); /* may free the object, on this worker */
}

static int async_op(const char *op) {
  return !strcmp(op, "submit") || !strcmp(op, "results") || !strcmp(op, "cancel") ||
         !strcmp(op, "notify_fd");
}

static ext_pledge_status literal_out(const char *s, char **out, size_t *out_len) {
  size_t n = strlen(s);
  *out = malloc(n + 1);
  if (!*out)
    return EXT_PLEDGE_NOMEM;
  memcpy(*out, s, n + 1);
  *out_len = n;
  return EXT_PLEDGE_OK;
}

static int async_uint(yyjson_val *o, const char *key, uint64_t *out);

static ext_pledge_status async_submit(entry *e, yyjson_val *in, char **out, size_t *out_len) {
  const char *op = yyjson_get_str(yyjson_obj_get(in, "op"));
  yyjson_val *input = yyjson_obj_get(in, "input");
  if (!op || !*op || async_op(op) || (input && !yyjson_is_obj(input)))
    return EXT_PLEDGE_INVALID;
  async_state *a;
  ext_pledge_status s = async_of(e, &a);
  if (s)
    return s;
  async_job *j = calloc(1, sizeof *j);
  if (!j)
    return EXT_PLEDGE_NOMEM;
  j->e = e;
  j->op = strdup(op);
  if (input) {
    size_t n = 0;
    char *raw = yyjson_val_write(input, 0, &n);
    j->doc = raw ? ext_parse((const uint8_t *)raw, n) : NULL;
    free(raw);
  } else {
    j->doc = ext_parse((const uint8_t *)"{}", 2);
  }
  if (!j->op || !j->doc || ext_pledge_cancel_create(&j->cancel)) {
    async_job_free(j);
    return EXT_PLEDGE_NOMEM;
  }
  pthread_mutex_lock(&a->m);
  if (a->closing) {
    pthread_mutex_unlock(&a->m);
    async_job_free(j);
    return EXT_PLEDGE_CLOSED;
  }
  if (a->active + a->queued >= ASYNC_MAX) {
    pthread_mutex_unlock(&a->m);
    async_job_free(j);
    return EXT_PLEDGE_CAPACITY;
  }
  j->id = ++a->next_id;
  j->next = a->jobs;
  a->jobs = j;
  a->active++;
  pthread_mutex_unlock(&a->m);
  /* The job holds the object until it returns, as a direct call does. */
  pthread_mutex_lock(&table_lock);
  e->inflight++;
  pthread_mutex_unlock(&table_lock);
  uint64_t id = j->id;
  s = ext_worker_pool_submit(ext_runtime_workers(a->runtime), async_run, j);
  if (s) {
    pthread_mutex_lock(&a->m);
    for (async_job **p = &a->jobs; *p; p = &(*p)->next)
      if (*p == j) {
        *p = j->next;
        break;
      }
    a->active--;
    pthread_cond_broadcast(&a->c);
    pthread_mutex_unlock(&a->m);
    async_job_free(j);
    release(e);
    return s;
  }
  char json[48];
  snprintf(json, sizeof json, "{\"id\":%llu}", (unsigned long long)id);
  return literal_out(json, out, out_len);
}

static void async_wait(async_state *a, int64_t ms) {
  struct timespec t;
#ifdef __APPLE__
  t.tv_sec = (time_t)(ms / 1000);
  t.tv_nsec = (long)(ms % 1000) * 1000000;
  pthread_cond_timedwait_relative_np(&a->c, &a->m, &t);
#else
  clock_gettime(CLOCK_REALTIME, &t);
  int64_t ns = (int64_t)t.tv_nsec + (ms % 1000) * 1000000;
  t.tv_sec += (time_t)(ms / 1000 + ns / 1000000000);
  t.tv_nsec = (long)(ns % 1000000000);
  pthread_cond_timedwait(&a->c, &a->m, &t);
#endif
}

static ext_pledge_status async_results(entry *e, yyjson_val *in, char **out, size_t *out_len) {
  uint64_t timeout = 0, max = 64;
  if ((yyjson_obj_get(in, "timeout_ms") && !async_uint(in, "timeout_ms", &timeout)) ||
      (yyjson_obj_get(in, "max") && !async_uint(in, "max", &max)) || !max ||
      timeout > UINT32_MAX)
    return EXT_PLEDGE_INVALID;
  async_state *a;
  ext_pledge_status s = async_of(e, &a);
  if (s)
    return s;
  int64_t deadline = ext_mono_ns() / 1000000 + (int64_t)timeout;
  pthread_mutex_lock(&a->m);
  while (!a->head && !a->closing) {
    int64_t left = deadline - ext_mono_ns() / 1000000;
    if (left <= 0)
      break;
    async_wait(a, left);
  }
  if (!a->head && a->closing) {
    pthread_mutex_unlock(&a->m);
    return EXT_PLEDGE_CLOSED;
  }
  size_t n = 3, taken = 0;
  for (async_result *r = a->head; r && taken < max; r = r->next, taken++)
    n += r->len + 1;
  char *json = malloc(n);
  if (!json) {
    pthread_mutex_unlock(&a->m);
    return EXT_PLEDGE_NOMEM;
  }
  size_t at = 0;
  json[at++] = '[';
  for (size_t i = 0; i < taken; i++) {
    async_result *r = a->head;
    if (i)
      json[at++] = ',';
    memcpy(json + at, r->json, r->len);
    at += r->len;
    a->head = r->next;
    if (!a->head)
      a->tail = NULL;
    a->queued--;
    free(r->json);
    free(r);
  }
  json[at++] = ']';
  json[at] = 0;
  if (!a->head && !a->closing)
    ext_notifier_set(a->notify, EXT_NOTIFY_RESULTS, 0);
  pthread_mutex_unlock(&a->m);
  *out = json, *out_len = at;
  return EXT_PLEDGE_OK;
}

static ext_pledge_status async_cancel(entry *e, yyjson_val *in, char **out, size_t *out_len) {
  uint64_t id = 0;
  if (!async_uint(in, "id", &id) || !id)
    return EXT_PLEDGE_INVALID;
  async_state *a;
  ext_pledge_status s = async_of(e, &a);
  if (s)
    return s;
  int found = 0;
  pthread_mutex_lock(&a->m);
  for (async_job *j = a->jobs; j; j = j->next)
    if (j->id == id) {
      ext_pledge_cancel_signal(j->cancel);
      found = 1;
      break;
    }
  pthread_mutex_unlock(&a->m);
  return found ? literal_out("null", out, out_len) : EXT_PLEDGE_NOT_FOUND;
}

static ext_pledge_status async_notify_fd(entry *e, char **out, size_t *out_len) {
  async_state *a;
  ext_pledge_status s = async_of(e, &a);
  if (s)
    return s;
  ext_reactor_fd fd = ext_notifier_fd(a->notify);
  if (fd == EXT_REACTOR_INVALID_FD)
    return EXT_PLEDGE_IO;
  char json[32];
  snprintf(json, sizeof json, "%lld", (long long)fd);
  return literal_out(json, out, out_len);
}

/* ---- JSON helpers ---- */

static const char *str(yyjson_val *o, const char *key) {
  return yyjson_get_str(yyjson_obj_get(o, key));
}

static int flag(yyjson_val *o, const char *key) {
  return yyjson_get_bool(yyjson_obj_get(o, key));
}

/* The engine reads numbers as raw text (to keep their digits), so integers are read from it. */
static int raw_uint(yyjson_val *v, uint64_t *out) {
  if (!yyjson_is_raw(v))
    return 0;
  const char *p = yyjson_get_raw(v);
  size_t n = yyjson_get_len(v);
  uint64_t x = 0;
  if (!p || !n)
    return 0;
  for (size_t i = 0; i < n; i++) {
    if (p[i] < '0' || p[i] > '9' || x > (UINT64_MAX - (uint64_t)(p[i] - '0')) / 10)
      return 0;
    x = x * 10 + (uint64_t)(p[i] - '0');
  }
  *out = x;
  return 1;
}

static int async_uint(yyjson_val *o, const char *key, uint64_t *out) {
  return raw_uint(yyjson_obj_get(o, key), out);
}

static ext_pledge_status uint_of(yyjson_val *o, const char *key, uint64_t *out) {
  yyjson_val *v = yyjson_obj_get(o, key);
  if (!v)
    return EXT_PLEDGE_OK;
  return raw_uint(v, out) ? EXT_PLEDGE_OK : EXT_PLEDGE_INVALID;
}

ext_pledge_status ext_interface_host_borrow(yyjson_val *value, ext_interface_host **out, void **token) {
  uint64_t handle = 0;
  if (!raw_uint(value, &handle) || !handle) return EXT_PLEDGE_INVALID;
  entry *e = acquire(handle);
  if (!e) return EXT_PLEDGE_NOT_FOUND;
  if (e->kind != K_HOST) { release(e); return EXT_PLEDGE_INVALID; }
  *out = e->ptr;
  *token = e;
  return EXT_PLEDGE_OK;
}

void ext_interface_host_release(void *token) { release(token); }
ext_pledge_status ext_interface_host_route_events(uint64_t handle, ext_interface_host *sink,
                                                  yyjson_val *consumer, yyjson_val *routes) {
  entry *e = acquire(handle);
  if (!e) return EXT_PLEDGE_NOT_FOUND;
  ext_pledge_status s = e->kind == K_HOST ? EXT_PLEDGE_OK : EXT_PLEDGE_INVALID;
  if (!s) ext_interface_host_event_sink(e->ptr, sink, consumer, routes);
  release(e); return s;
}


static ext_pledge_status take(ext_pledge_buffer *b, char **out, size_t *out_len) {
  char *copy = malloc(b->len + 1);
  if (!copy) {
    ext_pledge_buffer_free(b);
    return EXT_PLEDGE_NOMEM;
  }
  if (b->len)
    memcpy(copy, b->data, b->len);
  copy[b->len] = 0;
  *out = copy, *out_len = b->len;
  ext_pledge_buffer_free(b);
  return EXT_PLEDGE_OK;
}

static ext_pledge_status text(const char *s, char **out, size_t *out_len) {
  ext_pledge_buffer b = {0};
  size_t n = strlen(s);
  if (!(b.data = malloc(n + 1)))
    return EXT_PLEDGE_NOMEM;
  memcpy(b.data, s, n);
  b.len = n;
  return take(&b, out, out_len);
}

static ext_pledge_status null_out(char **out, size_t *out_len) { return text("null", out, out_len); }

/* buffered runs a call that fills an ext_pledge_buffer and hands its JSON out. */
#define BUFFERED(call)                                                                             \
  do {                                                                                             \
    ext_pledge_buffer b_ = {0};                                                                    \
    ext_pledge_status s_ = (call);                                                                 \
    if (s_) {                                                                                      \
      ext_pledge_buffer_free(&b_);                                                                 \
      return s_;                                                                                   \
    }                                                                                              \
    return take(&b_, out, out_len);                                                                \
  } while (0)

static void hex_of(const uint8_t d[32], char out[65]) {
  static const char digits[] = "0123456789abcdef";
  for (int i = 0; i < 32; i++)
    out[2 * i] = digits[d[i] >> 4], out[2 * i + 1] = digits[d[i] & 15];
  out[64] = 0;
}

static int digest_of(const char *hex, uint8_t out[32]) {
  if (!hex || strlen(hex) != 64)
    return 0;
  for (int i = 0; i < 32; i++) {
    unsigned v = 0;
    for (int j = 0; j < 2; j++) {
      char c = hex[2 * i + j];
      v <<= 4;
      if (c >= '0' && c <= '9')
        v |= (unsigned)(c - '0');
      else if (c >= 'a' && c <= 'f')
        v |= (unsigned)(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F')
        v |= (unsigned)(c - 'A' + 10);
      else
        return 0;
    }
    out[i] = (uint8_t)v;
  }
  return 1;
}

static ext_pledge_status digest_out(ext_pledge_status s, const uint8_t d[32], char **out,
                                    size_t *out_len) {
  if (s)
    return s;
  char hex[65], json[68];
  hex_of(d, hex);
  snprintf(json, sizeof json, "\"%s\"", hex);
  return text(json, out, out_len);
}

ext_pledge_status ext_interface_store_layout(yyjson_val *input, ext_pledge_store_layout *layout) {
  *layout = (ext_pledge_store_layout){0};
  yyjson_val *config = yyjson_obj_get(input, "layout");
  if (!config)
    return EXT_PLEDGE_OK;
  if (!EXT_FIELDS(config, "manifest_path", "fallback_path"))
    return EXT_PLEDGE_INVALID;
  yyjson_val *primary = yyjson_obj_get(config, "manifest_path");
  yyjson_val *fallback = yyjson_obj_get(config, "fallback_path");
  layout->manifest_path = yyjson_get_str(primary);
  layout->fallback_path = yyjson_get_str(fallback);
  if (!layout->manifest_path || strlen(layout->manifest_path) != yyjson_get_len(primary) ||
      !ext_portable_path(layout->manifest_path, yyjson_get_len(primary)) ||
      (fallback && (!layout->fallback_path || strlen(layout->fallback_path) != yyjson_get_len(fallback) ||
        !ext_portable_path(layout->fallback_path, yyjson_get_len(fallback)) ||
        ext_path_fold_equal(layout->manifest_path, layout->fallback_path))))
    return EXT_PLEDGE_INVALID;
  return EXT_PLEDGE_OK;
}

static ext_pledge_status limits_of(yyjson_val *config, ext_pledge_store_limits *l) {
  memset(l, 0, sizeof *l);
  yyjson_val *v = yyjson_obj_get(config, "limits");
  if (!v)
    return EXT_PLEDGE_OK;
  if (!yyjson_is_obj(v))
    return EXT_PLEDGE_INVALID;
  uint64_t files = 0;
  ext_pledge_status s = uint_of(v, "max_artifact_bytes", &l->max_artifact_bytes);
  if (!s)
    s = uint_of(v, "max_tree_bytes", &l->max_tree_bytes);
  if (!s)
    s = uint_of(v, "max_tree_files", &files);
  if (s || files > UINT32_MAX)
    return EXT_PLEDGE_INVALID;
  l->max_tree_files = (uint32_t)files;
  return EXT_PLEDGE_OK;
}

/* ---- opening ---- */

uint32_t ext_pledge_abi_version(void) { return EXT_PLEDGE_ABI_VERSION; }

ext_pledge_status ext_pledge_host_open_stream(ext_pledge_host *host, const char *config, size_t len, uint64_t *handle) {
  if (!handle)
    return EXT_PLEDGE_INVALID;
  *handle = 0;
  yyjson_doc *doc = host && config ? ext_parse((const uint8_t *)config, len) : NULL;
  ext_interface_stream *stream = NULL;
  ext_pledge_status s = yyjson_is_obj(yyjson_doc_get_root(doc))
                            ? ext_interface_stream_open(yyjson_doc_get_root(doc), host, &stream)
                            : EXT_PLEDGE_INVALID;
  if (!s && (s = add(K_STREAM, stream, handle)))
    ext_interface_stream_free(stream);
  yyjson_doc_free(doc);
  return s;
}

ext_pledge_status ext_pledge_open(const char *config, size_t len, uint64_t *handle) {
  if (!handle)
    return EXT_PLEDGE_INVALID;
  *handle = 0;
  yyjson_doc *doc = ext_parse((const uint8_t *)(config ? config : "{}"), config ? len : 2);
  if (!doc)
    return EXT_PLEDGE_INVALID;
  yyjson_val *c = yyjson_doc_get_root(doc);
  const char *object = str(c, "object");
  ext_pledge_status s = EXT_PLEDGE_INVALID;
  ext_pledge_store_limits limits;
  if (object && !strcmp(object, "guest")) {
    ext_interface_guest *guest = NULL;
    if (!(s = ext_interface_guest_open(c, &guest)) && (s = add(K_GUEST, guest, handle)))
      ext_interface_guest_free(guest);
  } else if (object && !strcmp(object, "stream")) {
    ext_interface_stream *stream = NULL;
    if (!(s = ext_interface_stream_open(c, NULL, &stream)) && (s = add(K_STREAM, stream, handle)))
      ext_interface_stream_free(stream);
  } else if (object && !strcmp(object, "peer")) {
    ext_interface_peer *peer = NULL;
    if (!(s = ext_interface_peer_open(c, &peer)) && (s = add(K_PEER, peer, handle))) ext_interface_peer_free(peer);
  } else if (object && !strcmp(object, "command_scope")) {
    ext_interface_scope *scope = NULL;
    if (!(s = ext_interface_scope_open(c, &scope)) && (s = add(K_SCOPE, scope, handle))) ext_interface_scope_free(scope);
  } else if (object && !strcmp(object, "execution_graph")) {
    ext_interface_graph *graph = NULL;
    if (!(s = ext_interface_graph_open(c, &graph)) && (s = add(K_GRAPH, graph, handle)))
      ext_interface_graph_free(graph);
  } else if (object && (!strcmp(object, "host") || !strcmp(object,"registry"))) {
    ext_interface_host *host = NULL;
    if (!(s = ext_interface_host_open(c, &host)) && (s = add(K_HOST, host, handle))) {
      ext_interface_host_shutdown(host);
      ext_interface_host_free(host);
    }
  } else if (object && !strcmp(object, "package_writer")) {
    const char *root = str(c, "root");
    /* Filesystem APIs consume C strings: never lock a truncated JSON path. */
    if (root && strlen(root) != yyjson_get_len(yyjson_obj_get(c, "root")))
      root = NULL;
    ext_pledge_store_writer *writer = NULL;
    if (root && !(s = ext_pledge_store_writer_acquire(root, &writer)) &&
        (s = add(K_WRITER, writer, handle)))
      ext_pledge_store_writer_free(writer);
  } else if (object && !strcmp(object, "store")) {
    const char *root = str(c, "root");
    ext_pledge_store_layout layout;
    ext_pledge_store *store = NULL;
    if (root && !(s = limits_of(c, &limits)) && !(s = ext_interface_store_layout(c, &layout)) &&
        !(s = ext_pledge_store_open_with_layout(root, &limits, layout.manifest_path ? &layout : NULL, &store)) &&
        (s = add(K_STORE, store, handle)))
      ext_pledge_store_close(store);
  } else if (object && !strcmp(object, "layered")) {
    yyjson_val *roots = yyjson_obj_get(c, "roots");
    size_t n = yyjson_arr_size(roots);
    const char **list = n ? calloc(n, sizeof *list) : NULL;
    if (n && !list) {
      s = EXT_PLEDGE_NOMEM;
    } else if (n && !(s = limits_of(c, &limits))) {
      for (size_t i = 0; i < n && !s; i++)
        if (!(list[i] = yyjson_get_str(yyjson_arr_get(roots, i))))
          s = EXT_PLEDGE_INVALID;
      ext_pledge_layered *layered = NULL;
      ext_pledge_store_layout layout;
      if (!s && !(s = ext_interface_store_layout(c, &layout)) &&
          !(s = ext_pledge_layered_open_with_layout(list, n, &limits, layout.manifest_path ? &layout : NULL, &layered)) &&
          (s = add(K_LAYERED, layered, handle)))
        ext_pledge_layered_close(layered);
    }
    free(list);
  }
  yyjson_doc_free(doc);
  return s;
}

ext_pledge_status ext_pledge_close(uint64_t handle) {
  entry *e = NULL;
  ext_pledge_status s = EXT_PLEDGE_NOT_FOUND;
  int free_it = 0;
  pthread_mutex_lock(&table_lock);
  for (size_t i = 0; i < table_len; i++)
    if (table[i]->id == handle && !table[i]->closing) {
      e = table[i];
      e->closing = 1;
      e->inflight++; /* held while a host shuts down, outside the table lock */
      s = EXT_PLEDGE_OK;
      break;
    }
  pthread_mutex_unlock(&table_lock);
  if (!e)
    return s;
  async_close(e);
  if (e->kind == K_HOST)
    ext_interface_host_shutdown(e->ptr);
  else if (e->kind == K_SCOPE)
    ext_interface_scope_shutdown(e->ptr);
  else if (e->kind == K_GRAPH)
    ext_interface_graph_shutdown(e->ptr);
  else if (e->kind == K_PEER)
    ext_interface_peer_shutdown(e->ptr);
  else if (e->kind == K_GUEST)
    ext_interface_guest_shutdown(e->ptr);
  else if (e->kind == K_STREAM)
    ext_interface_stream_shutdown(e->ptr);
  else if (e->kind == K_WRITER)
    s = ext_pledge_store_writer_release(e->ptr);
  pthread_mutex_lock(&table_lock);
  if (--e->inflight == 0) {
    remove_locked(e);
    free_it = 1;
  }
  pthread_mutex_unlock(&table_lock);
  if (free_it)
    destroy(e);
  return s;
}

void ext_pledge_free(void *p) { free(p); }

/* The interface's code names are identifiers in the one vocabulary every library of lib/ names its
 * codes from (not_found is the same word everywhere), so a binding can go by name. */
const char *ext_pledge_code_name(int32_t code) {
  static const char *const names[] = {"ok",       "invalid",   "denied",   "mismatch", "unsupported",
                                      "closed",   "timeout",   "io",       "out_of_memory", "draining",
                                      "not_found", "ambiguous", "canceled", "updating", "capacity",
                                      "sequence", "protocol",  "expired",  "exists",   "missing"};
  return code >= 0 && (size_t)code < sizeof names / sizeof names[0] ? names[code] : "unknown";
}

/* ---- calling ---- */

/* interface.json, compiled in by CMakeLists.txt. */
extern const char ext_interface_description[];
extern const size_t ext_interface_description_len;

static ext_pledge_status call_library(const char *op, yyjson_val *in, const char *input, size_t len,
                                      char **out, size_t *out_len) {
  uint8_t d[32];
  if (!strcmp(op, "describe")) {
    if (!(*out = malloc(ext_interface_description_len + 1)))
      return EXT_PLEDGE_NOMEM;
    memcpy(*out, ext_interface_description, ext_interface_description_len + 1);
    *out_len = ext_interface_description_len;
    return EXT_PLEDGE_OK;
  }
  if (!strcmp(op, "directory_digest")) {
    const char *root = str(in, "root");
    return root ? digest_out(ext_pledge_directory_digest(root, d), d, out, out_len) : EXT_PLEDGE_INVALID;
  }
  if (!strcmp(op, "artifact_digest")) {
    const char *root = str(in, "root"), *path = str(in, "path");
    if (!root || !path)
      return EXT_PLEDGE_INVALID;
    return digest_out(ext_pledge_artifact_digest(root, path, flag(in, "tree"), d), d, out, out_len);
  }
  if (!strcmp(op, "store_digest")) {
    const char *root = str(in, "root"), *id = str(in, "id");
    ext_pledge_store_layout layout;
    ext_pledge_status s = ext_interface_store_layout(in, &layout);
    if (s || !root || !id)
      return EXT_PLEDGE_INVALID;
    return digest_out(ext_pledge_store_digest_with_layout(root, id, layout.manifest_path ? &layout : NULL, d), d, out, out_len);
  }
  if (!strcmp(op, "package_verify")) {
    const char *root = str(in, "root");
    yyjson_val *manifest = yyjson_obj_get(in, "manifest");
    if (!root || !manifest)
      return EXT_PLEDGE_INVALID;
    size_t n = 0;
    char *m = yyjson_val_write(manifest, 0, &n);
    if (!m)
      return EXT_PLEDGE_NOMEM;
    ext_pledge_status s = ext_pledge_package_verify((const uint8_t *)m, n, root);
    free(m);
    return s ? s : null_out(out, out_len);
  }
  if (!strcmp(op, "trust_state") || !strcmp(op, "trust_record") || !strcmp(op, "trust_revoke")) {
    const char *path = str(in, "path"), *scope = str(in, "scope"), *id = str(in, "id");
    if (!path || !scope || !id)
      return EXT_PLEDGE_INVALID;
    if (!strcmp(op, "trust_revoke")) {
      ext_pledge_status s = ext_pledge_trust_revoke(path, scope, id);
      return s ? s : null_out(out, out_len);
    }
    if (!digest_of(str(in, "digest"), d))
      return EXT_PLEDGE_INVALID;
    if (!strcmp(op, "trust_record")) {
      ext_pledge_status s = ext_pledge_trust_record(path, scope, id, d);
      return s ? s : null_out(out, out_len);
    }
    ext_pledge_trust_state state;
    ext_pledge_status s = ext_pledge_trust_state_of(path, scope, id, d, &state);
    if (s)
      return s;
    return text(state == EXT_PLEDGE_TRUST_TRUSTED ? "\"trusted\""
                : state == EXT_PLEDGE_TRUST_CHANGED ? "\"changed\""
                                                    : "\"untrusted\"",
                out, out_len);
  }
  if (!strcmp(op, "grant_state") || !strcmp(op, "grant_record") ||
      !strcmp(op, "grant_revoke") || !strcmp(op, "grant_list")) {
    const char *path = str(in, "path");
    if (!path)
      return EXT_PLEDGE_INVALID;
    if (!strcmp(op, "grant_list")) {
      const char *id = str(in, "id");
      BUFFERED(ext_pledge_grant_list(path, id, &b_));
    }
    const char *id = str(in, "id");
    if (!id)
      return EXT_PLEDGE_INVALID;
    if (!strcmp(op, "grant_revoke")) {
      const char *operation = str(in, "operation");
      ext_pledge_status s = ext_pledge_grant_revoke(path, id, operation);
      return s ? s : null_out(out, out_len);
    }
    const char *operation = str(in, "operation");
    if (!operation || !digest_of(str(in, "digest"), d))
      return EXT_PLEDGE_INVALID;
    if (!strcmp(op, "grant_record")) {
      ext_pledge_status s = ext_pledge_grant_record(path, id, operation, d);
      return s ? s : null_out(out, out_len);
    }
    ext_pledge_grant_state state;
    ext_pledge_status s = ext_pledge_grant_state_of(path, id, operation, d, &state);
    if (s)
      return s;
    return text(state == EXT_PLEDGE_GRANT_GRANTED ? "\"granted\""
                : state == EXT_PLEDGE_GRANT_CHANGED ? "\"changed\""
                                                    : "\"absent\"",
                out, out_len);
  }
  if (!strcmp(op, "package_run"))
    return ext_interface_package_run(in, out, out_len);
  if (!strcmp(op, "adapter_invocation"))
    return ext_interface_adapter_invocation(in, out, out_len);
  if (!strcmp(op, "package_template"))
    return ext_interface_package_template(in, out, out_len);
  if (!strcmp(op, "package_seal"))
    return ext_interface_package_seal(in, out, out_len);
  if (!strcmp(op, "sandbox_drivers"))
    BUFFERED(ext_sandbox_drivers(&b_));
  if (!strcmp(op, "sandbox_prepare"))
    BUFFERED(ext_sandbox_prepare(in, &b_));
  if (!strcmp(op, "code_name")) {
    uint64_t code = 0;
    if (!raw_uint(yyjson_obj_get(in, "code"), &code) || code > INT32_MAX)
      return EXT_PLEDGE_INVALID;
    char json[64];
    snprintf(json, sizeof json, "\"%s\"", ext_pledge_code_name((int32_t)code));
    return text(json, out, out_len);
  }
  /* Everything else is one of the pure services, with the same input. */
  BUFFERED(ext_pledge_services_call(op, (const uint8_t *)input, len, &b_));
}

static ext_pledge_status install(ext_pledge_store *s, const char *op, yyjson_val *in, char **out,
                                 size_t *out_len) {
  uint32_t flags = flag(in, "preserve_executable") ? EXT_PLEDGE_STORE_PRESERVE_EXECUTABLE : 0;
  if (!strcmp(op, "install_archive")) {
    const char *archive = str(in, "archive"), *sha = str(in, "sha256");
    uint64_t max = 0;
    if (!archive || !sha || uint_of(in, "max_archive_bytes", &max))
      return EXT_PLEDGE_INVALID;
    BUFFERED(ext_pledge_store_install_archive(s, archive, sha, str(in, "id"), flags, max, &b_));
  }
  const char *source = str(in, "source");
  if (!source)
    return EXT_PLEDGE_INVALID;
  if (!strcmp(op, "install"))
    BUFFERED(ext_pledge_store_install(s, source, flags, &b_));
  if (!strcmp(op, "upgrade"))
    BUFFERED(ext_pledge_store_upgrade(s, source, flags, &b_));
  BUFFERED(ext_pledge_store_replace(s, source, flags, &b_));
}

static ext_pledge_status call_store(ext_pledge_store *s, const char *op, yyjson_val *in, char **out,
                                    size_t *out_len) {
  const char *id = str(in, "id");
  if (!strcmp(op, "install") || !strcmp(op, "upgrade") || !strcmp(op, "replace") ||
      !strcmp(op, "install_archive"))
    return install(s, op, in, out, out_len);
  if (!strcmp(op, "snapshot")) {
    const char *source = str(in, "source"), *digest = str(in, "reviewed_digest");
    if (!source || !id || !digest) return EXT_PLEDGE_INVALID;
    BUFFERED(ext_pledge_store_snapshot(s, source, id, digest, &b_));
  }
  if (!strcmp(op, "ids"))
    BUFFERED(ext_pledge_store_ids(s, &b_));
  if (!strcmp(op, "list"))
    BUFFERED(ext_pledge_store_list(s, &b_));
  if (!strcmp(op, "verify"))
    BUFFERED(ext_pledge_store_verify(s, &b_));
  if (!strcmp(op, "list_unverified"))
    BUFFERED(ext_pledge_store_list_unverified(s, &b_));
  if (!strcmp(op, "resolve_entrypoint")) {
    const char *contract = str(in, "contract"), *version = str(in, "version"),
               *protocol = str(in, "protocol"), *digest = str(in, "reviewed_digest");
    if (!id || !contract || !version || !protocol)
      return EXT_PLEDGE_INVALID;
    BUFFERED(ext_pledge_store_resolve_entrypoint(s, id, contract, version, protocol, digest ? digest : "",
                                                 str(in, "os"), str(in, "arch"), &b_));
  }
  if (!id)
    return strcmp(op, "remove") && strcmp(op, "load") && strcmp(op, "receipt") ? EXT_PLEDGE_UNSUPPORTED
                                                                                 : EXT_PLEDGE_INVALID;
  if (!strcmp(op, "remove")) {
    ext_pledge_status st = ext_pledge_store_remove(s, id);
    return st ? st : null_out(out, out_len);
  }
  if (!strcmp(op, "load"))
    BUFFERED(ext_pledge_store_load(s, id, &b_));
  if (!strcmp(op, "receipt"))
    BUFFERED(ext_pledge_store_receipt(s, id, &b_));
  return EXT_PLEDGE_UNSUPPORTED;
}

static ext_pledge_status call_layered(ext_pledge_layered *l, const char *op, yyjson_val *in, char **out,
                                      size_t *out_len) {
  if (!strcmp(op, "list"))
    BUFFERED(ext_pledge_layered_list(l, &b_));
  if (!strcmp(op, "verify"))
    BUFFERED(ext_pledge_layered_verify(l, &b_));
  if (!strcmp(op, "list_unverified"))
    BUFFERED(ext_pledge_layered_list_unverified(l, &b_));
  if (!strcmp(op, "load")) {
    const char *id = str(in, "id");
    if (!id)
      return EXT_PLEDGE_INVALID;
    ext_pledge_buffer b = {0};
    size_t layer = 0;
    ext_pledge_status s = ext_pledge_layered_load(l, id, &b, &layer);
    if (s) {
      ext_pledge_buffer_free(&b);
      return s;
    }
    size_t n = b.len + 48;
    char *json = malloc(n);
    if (!json) {
      ext_pledge_buffer_free(&b);
      return EXT_PLEDGE_NOMEM;
    }
    int w = snprintf(json, n, "{\"layer\":%zu,\"manifest\":%.*s}", layer, (int)b.len, (const char *)b.data);
    ext_pledge_buffer_free(&b);
    *out = json, *out_len = (size_t)w;
    return EXT_PLEDGE_OK;
  }
  return EXT_PLEDGE_UNSUPPORTED;
}

static ext_pledge_status call_object(entry *e, const char *op, yyjson_val *in,
                                     const ext_pledge_cancel *cancel, char **out,
                                     size_t *out_len) {
  return e->kind == K_STORE     ? call_store(e->ptr, op, in, out, out_len)
         : e->kind == K_LAYERED ? call_layered(e->ptr, op, in, out, out_len)
         : e->kind == K_SCOPE   ? ext_interface_scope_call(e->ptr, op, in, out, out_len)
         : e->kind == K_GRAPH   ? ext_interface_graph_call(e->ptr, op, in, out, out_len)
         : e->kind == K_PEER    ? ext_interface_peer_call(e->ptr, op, in, out, out_len)
         : e->kind == K_GUEST   ? ext_interface_guest_call(e->ptr, op, in, cancel, out, out_len)
         : e->kind == K_STREAM  ? ext_interface_stream_call(e->ptr, op, in, cancel, out, out_len)
         : e->kind == K_WRITER  ? EXT_PLEDGE_UNSUPPORTED
                                : ext_interface_host_call_cancel(e->ptr, op, in, cancel, out, out_len);
}

ext_pledge_status ext_pledge_call(uint64_t handle, const char *op, const char *input, size_t len,
                                  char **out, size_t *out_len) {
  if (!op || !out || !out_len)
    return EXT_PLEDGE_INVALID;
  *out = NULL, *out_len = 0;
  if (!input || !len)
    input = "{}", len = 2;
  yyjson_doc *doc = ext_parse((const uint8_t *)input, len);
  if (!doc)
    return EXT_PLEDGE_INVALID;
  yyjson_val *in = yyjson_doc_get_root(doc);
  ext_pledge_status s;
  /* package.resolve is described as an array of manifests. All object-bound
   * operations still require object input. */
  if (!yyjson_is_obj(in) &&
      !(handle == 0 && !strcmp(op, "package.resolve") && yyjson_is_arr(in))) {
    s = EXT_PLEDGE_INVALID;
  } else if (handle == 0) {
    s = call_library(op, in, input, len, out, out_len);
  } else {
    entry *e = acquire(handle);
    if (!e) {
      s = EXT_PLEDGE_NOT_FOUND;
    } else {
      s = !strcmp(op, "submit")      ? async_submit(e, in, out, out_len)
          : !strcmp(op, "results")   ? async_results(e, in, out, out_len)
          : !strcmp(op, "cancel")    ? async_cancel(e, in, out, out_len)
          : !strcmp(op, "notify_fd") ? async_notify_fd(e, out, out_len)
                                     : call_object(e, op, in, NULL, out, out_len);
      release(e);
    }
  }
  yyjson_doc_free(doc);
  if (s && *out) {
    free(*out);
    *out = NULL, *out_len = 0;
  }
  return s;
}

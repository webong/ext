/* Host sessions behind the library interface. A host is opened from JSON, and every callback the
 * typed API takes (the verify and authorize policies, the observer, progress, and the reverse-call
 * hooks) is the interface's own: it turns the callback into an event in the host's queue. The
 * binding takes events with the "events" operation and answers those that ask with "answer", from
 * another thread than the one waiting in "start" or "call", so a binding needs no way to be called
 * from C (purego has none it can rely on). An event that asks and is not answered in time is a
 * denial; observer events never wait, and are dropped (and counted) when the queue is full; a call's
 * progress waits for room, at most the event timeout, before it is dropped. Every queued event
 * carries seq, counting from 1, and "sequence" is the seq of the last one queued, so a binding that
 * has handled every event up to it has seen all a finished call caused. */
#include "interface_host.h"
#include "host_command.h"
#include "progress.h"
#include "registry.h"
#include "runtime.h"
#include "sync.h"
#include "wire.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct event {
  struct event *next;
  char *json; /* {"seq","ticket","kind","data"} */
  size_t len;
} event;

typedef struct waiter {
  struct waiter *next;
  uint64_t ticket;
  int done, allow, is_error;
  char *payload; /* the answer's payload or error, JSON */
  size_t payload_len;
} waiter;

typedef struct async_job {
  struct async_job *next;
  struct ext_interface_host *host;
  uint64_t id;
  char op[16];
  yyjson_doc *doc;
  ext_pledge_cancel *cancel;
} async_job;

typedef struct async_result {
  struct async_result *next;
  char *json;
  size_t len;
} async_result;

typedef struct registry_target {struct registry_target *next; char *name, *version; void *token;} registry_target;
struct ext_interface_host {
  ext_pledge_host *host;
  int registry_only;
  void *registry_parent;
  registry_target *registered;
  ext_interface_host *event_sink;
  yyjson_val *graph_consumer, *graph_routes;
  ext_pledge_registry *registry;
  void **targets;
  size_t target_count;
  pthread_mutex_t m;
  pthread_cond_t c;
  ext_notifier notify;
  int has_notify;
  ext_runtime *runtime;
  event *head, *tail;
  size_t queued, dropped;
  waiter *waiters;
  async_job *jobs;
  async_result *results_head, *results_tail;
  size_t active_jobs, queued_results;
  uint64_t next_job_id;
  uint64_t next_ticket, seq; /* seq: the last event queued */
  int verify_event, authorize_event, closing;
  uint32_t event_timeout_ms;
};

static void update_notify_locked(ext_interface_host *h) {
  if (!h->has_notify)
    return;
  if (h->head || h->dropped || h->results_head || h->closing)
    ext_notifier_signal(&h->notify);
  else
    ext_notifier_clear(&h->notify);
}

enum { MAX_QUEUE = 1024 };

static int64_t mono_ms(void) { return ext_mono_ns() / 1000000; }

/* wait waits on the host's condition for at most ms; the caller rechecks its own deadline. */
static void wait_for(ext_interface_host *h, int64_t ms) {
  if (ms <= 0)
    return;
  struct timespec t;
#ifdef __APPLE__
  t.tv_sec = (time_t)(ms / 1000);
  t.tv_nsec = (long)(ms % 1000) * 1000000;
  pthread_cond_timedwait_relative_np(&h->c, &h->m, &t);
#else
  clock_gettime(CLOCK_REALTIME, &t);
  int64_t ns = (int64_t)t.tv_nsec + (ms % 1000) * 1000000;
  t.tv_sec += (time_t)(ms / 1000 + ns / 1000000000);
  t.tv_nsec = (long)(ns % 1000000000);
  pthread_cond_timedwait(&h->c, &h->m, &t);
#endif
}

/* push queues an event; ticket 0 is one that asks nothing and may be dropped. tag, when not NULL,
 * names the call the event belongs to (checked by tag_ok). Called locked. */
static int push(ext_interface_host *h, uint64_t ticket, const char *kind, const char *tag, const uint8_t *data,
                size_t len) {
  if (h->queued >= MAX_QUEUE) {
    h->dropped++;
    update_notify_locked(h);
    return 0;
  }
  size_t n = len + strlen(kind) + (tag ? strlen(tag) + 10 : 0) + 64;
  event *e = malloc(sizeof *e);
  char *json = malloc(n);
  if (!e || !json) {
    free(e);
    free(json);
    h->dropped++;
    update_notify_locked(h);
    return 0;
  }
  int w = snprintf(json, n, "{\"seq\":%llu,\"ticket\":%llu,\"kind\":\"%s\"%s%s%s,\"data\":%.*s}",
                   (unsigned long long)(h->seq + 1), (unsigned long long)ticket, kind, tag ? ",\"tag\":\"" : "",
                   tag ? tag : "", tag ? "\"" : "", len ? (int)len : 4, len ? (const char *)data : "null");
  h->seq++;
  e->json = json, e->len = (size_t)w, e->next = NULL;
  if (h->tail)
    h->tail->next = e;
  else
    h->head = e;
  h->tail = e;
  h->queued++;
  update_notify_locked(h);
  pthread_cond_broadcast(&h->c);
  return 1;
}

static void notify_tagged(ext_interface_host *h, const char *kind, const char *tag, const uint8_t *data,
                          size_t len) {
  pthread_mutex_lock(&h->m);
  if (!h->closing)
    push(h, 0, kind, tag, data, len);
  pthread_mutex_unlock(&h->m);
}

/* A call's tag is at most 64 of [A-Za-z0-9._:-], so it goes into an event as it is. */
static int tag_ok(const char *t) {
  size_t n = strlen(t);
  if (!n || n > 64)
    return 0;
  for (size_t i = 0; i < n; i++)
    if (!((t[i] >= 'a' && t[i] <= 'z') || (t[i] >= 'A' && t[i] <= 'Z') || (t[i] >= '0' && t[i] <= '9') ||
          t[i] == '.' || t[i] == '_' || t[i] == ':' || t[i] == '-'))
      return 0;
  return 1;
}

/* ask queues an event and waits for its answer, at most timeout_ms (0: the host's event timeout).
 * It returns 1 when answered, with the waiter filled in; 0 when not answered in time or closing. */
static int ask_cancel(ext_interface_host *h, const char *kind, const uint8_t *data, size_t len, uint32_t timeout_ms,
               const ext_pledge_cancel *cancel, const char *tag, waiter *out) {
  int64_t limit = h->event_timeout_ms;
  if (timeout_ms && timeout_ms < limit)
    limit = timeout_ms;
  int64_t deadline = mono_ms() + limit;
  memset(out, 0, sizeof *out);
  pthread_mutex_lock(&h->m);
  if (h->closing) {
    pthread_mutex_unlock(&h->m);
    return 0;
  }
  out->ticket = ++h->next_ticket;
  if (!push(h, out->ticket, kind, tag, data, len)) {
    pthread_mutex_unlock(&h->m);
    return 0;
  }
  out->next = h->waiters;
  h->waiters = out;
  while (!out->done && !h->closing && !ext_pledge_cancel_is_signaled(cancel)) {
    int64_t left = deadline - mono_ms();
    if (left <= 0)
      break;
    wait_for(h, left > 50 ? 50 : left);
  }
  for (waiter **p = &h->waiters; *p; p = &(*p)->next)
    if (*p == out) {
      *p = out->next;
      break;
    }
  int answered = out->done;
  pthread_mutex_unlock(&h->m);
  return answered;
}

static int ask(ext_interface_host *h, const char *kind, const uint8_t *data, size_t len, uint32_t timeout_ms, waiter *out) {
  return ask_cancel(h, kind, data, len, timeout_ms, NULL, NULL, out);
}

/* External transports execute in the binding. The C host owns the protocol,
 * admission and lifecycle; no foreign callback pointer crosses the ABI. */
static ext_pledge_status event_exchange(ext_interface_host *h, const char *kind, const uint8_t *data, size_t len,
                                        const ext_pledge_call_options *options, ext_pledge_emit emit, void *context) {
  waiter w;
  char *wrapped=NULL; size_t wrapped_len=0;
  if(h->event_sink) {
    yyjson_doc *payload=ext_parse(data,len);
    yyjson_mut_doc *d=yyjson_mut_doc_new(NULL);
    yyjson_mut_val *v=d?yyjson_mut_obj(d):NULL;
    if(v && payload && yyjson_mut_obj_add_val(d,v,"identity",yyjson_val_mut_copy(d,h->graph_consumer)) &&
       yyjson_mut_obj_add_val(d,v,"request",yyjson_val_mut_copy(d,yyjson_doc_get_root(payload)))) {
      yyjson_mut_doc_set_root(d,v);wrapped=yyjson_mut_write(d,0,&wrapped_len);
    }
    yyjson_doc_free(payload);yyjson_mut_doc_free(d);
    if(!wrapped)return EXT_PLEDGE_NOMEM;
  }
  int answered = ask_cancel(h->event_sink?h->event_sink:h, kind, wrapped?(uint8_t *)wrapped:data,
    wrapped?wrapped_len:len, options->timeout_ms, options->cancel, h->event_sink?NULL:options->value, &w);
  free(wrapped);
  ext_pledge_status rc;
  if (ext_pledge_cancel_is_signaled(options->cancel)) rc = EXT_PLEDGE_CANCELED;
  else if (!answered) rc = EXT_PLEDGE_TIMEOUT;
  else if (w.is_error || !w.payload) {
    rc = EXT_PLEDGE_IO;
    yyjson_doc *doc = w.payload ? yyjson_read(w.payload,w.payload_len,0) : NULL;
    const char *code = doc ? yyjson_get_str(yyjson_obj_get(yyjson_doc_get_root(doc),"code")) : NULL;
    if (code && !strcmp(code,"timeout")) rc=EXT_PLEDGE_TIMEOUT;
    else if (code && !strcmp(code,"canceled")) rc=EXT_PLEDGE_CANCELED;
    else if (code && !strcmp(code,"unsupported")) rc=EXT_PLEDGE_UNSUPPORTED;
    if(doc)yyjson_doc_free(doc);
  }
  else rc = emit(context, (const uint8_t *)w.payload, w.payload_len);
  free(w.payload);
  return rc;
}
static ext_pledge_status event_connect(void *user, const ext_pledge_call_options *options, ext_pledge_emit emit, void *context) {
  return event_exchange(user, "backend_connect", (const uint8_t *)"null", 4, options, emit, context);
}
static ext_pledge_status event_invoke(void *user, const uint8_t *request, size_t len,
                                     const ext_pledge_call_options *options, ext_pledge_emit emit, void *context) {
  return event_exchange(user, "backend_invoke", request, len, options, emit, context);
}
static void event_close(void *user) {
  ext_interface_host *h = user;
  pthread_mutex_lock(&h->m);
  push(h, 0, "backend_close", NULL, NULL, 0);
  pthread_mutex_unlock(&h->m);
}
static void event_release(void *user) { (void)user; }

/* ---- the callbacks the engine calls ---- */

ext_pledge_status ext_interface_events_request(ext_interface_host *h, const char *kind,
  const uint8_t *data, size_t len, uint32_t timeout_ms, char **out, size_t *out_len) {
  waiter w;
  int answered = ask(h, kind, data, len, timeout_ms, &w);
  if (!answered || w.is_error || !w.payload) {
    free(w.payload);
    return answered ? EXT_PLEDGE_DENIED : EXT_PLEDGE_CANCELED;
  }
  *out = w.payload; *out_len = w.payload_len;
  return EXT_PLEDGE_OK;
}

static int32_t policy(ext_interface_host *h, int as_event, const char *kind, const uint8_t *json, size_t len) {
  if (!as_event)
    return 0;
  waiter w;
  int answered = ask(h, kind, json, len, 0, &w);
  free(w.payload);
  return answered && w.allow ? 0 : 1;
}
static int32_t verify_cb(void *user, const uint8_t *json, size_t len) {
  ext_interface_host *h = user;
  return policy(h, h->verify_event, "verify", json, len);
}
static int32_t authorize_cb(void *user, const uint8_t *json, size_t len) {
  ext_interface_host *h = user;
  return policy(h, h->authorize_event, "authorize", json, len);
}
static int32_t authorize_context_cb(void *user, const ext_pledge_call_options *o, const uint8_t *json, size_t len) {
  ext_interface_host *h = user;
  if (!h->authorize_event) return 0;
  waiter w;
  int answered = ask_cancel(h, "authorize", json, len, o->timeout_ms, o->cancel, o->value, &w);
  free(w.payload);
  return answered && w.allow ? 0 : 1;
}
static void observe_cb(void *user, const ext_pledge_call_options *o, const uint8_t *json, size_t len) {
  notify_tagged(user, "observe", o ? o->value : NULL, json, len);
}
/* The progress of one call, with the call's tag. */
typedef struct {
  ext_interface_host *h;
  const char *tag;
} call_progress;
/* A call's progress waits, at most the host's event timeout, for room in a full queue instead of
 * being dropped at once: the guest's progress is already held to the call's limits, and a burst
 * within them (a command's output) must reach the binding whole. The wait holds up only the call
 * whose progress it is; past it, the event is dropped and counted as before. */
static void progress_cb(void *user, const uint8_t *json, size_t len) {
  call_progress *c = user;
  ext_interface_host *h = c->h->event_sink ? c->h->event_sink : c->h;
  int64_t deadline = mono_ms() + h->event_timeout_ms;
  pthread_mutex_lock(&h->m);
  while (h->queued >= MAX_QUEUE && !h->closing) {
    int64_t left = deadline - mono_ms();
    if (left <= 0)
      break;
    wait_for(h, left > 50 ? 50 : left);
  }
  if (!h->closing)
    push(h, 0, "progress", c->tag, json, len);
  pthread_mutex_unlock(&h->m);
}
static int32_t reverse_authorize_cb(void *user, const ext_pledge_call_options *o, const uint8_t *json, size_t len) {
  ext_interface_host *h = user;
  char *envelope = NULL;
  size_t size = len;
  if (h->event_sink) {
    yyjson_doc *request = ext_parse(json, len);
    yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
    yyjson_val *r = request ? yyjson_doc_get_root(request) : NULL, *provider = NULL, *route;
    size_t i, n;
    yyjson_arr_foreach(h->graph_routes, i, n, route)
      if (ext_same_ref(yyjson_obj_get(route, "contract"), yyjson_obj_get(r, "contract")) &&
          ext_same(yyjson_obj_get(route, "operation"), yyjson_obj_get(r, "operation")))
        provider = yyjson_obj_get(route, "provider");
    yyjson_mut_val *v = d ? yyjson_mut_obj(d) : NULL;
    if (v && r && provider && yyjson_mut_obj_add_val(d, v, "consumer", yyjson_val_mut_copy(d, h->graph_consumer)) &&
        yyjson_mut_obj_add_val(d, v, "provider", yyjson_val_mut_copy(d, provider)) &&
        yyjson_mut_obj_add_val(d, v, "request", yyjson_val_mut_copy(d, r))) {
      yyjson_mut_doc_set_root(d, v);
      envelope = yyjson_mut_write(d, 0, &size);
    }
    yyjson_mut_doc_free(d); yyjson_doc_free(request);
    if (!envelope) return 1;
    json = (const uint8_t *)envelope;
  }
  waiter w;
  int answered = ask_cancel(h->event_sink ? h->event_sink : h, "reverse_authorize", json, size, o ? o->timeout_ms : 0, o ? o->cancel : NULL, !h->event_sink && o ? o->value : NULL, &w);
  free(envelope); free(w.payload);
  return answered && w.allow ? 0 : 1;
}
static ext_pledge_status reverse_cb(void *user, const ext_pledge_call_options *o, const uint8_t *request,
                                    size_t len, ext_pledge_reverse_emit emit, void *sink) {
  waiter w;
  if (!ask_cancel(user, "reverse", request, len, o ? o->timeout_ms : 0, o ? o->cancel : NULL, o ? o->value : NULL, &w)) {
    free(w.payload);
    return EXT_PLEDGE_TIMEOUT;
  }
  ext_pledge_status s =
      emit(sink, w.is_error ? EXT_PLEDGE_HOST_REVERSE_PUBLIC_ERROR : EXT_PLEDGE_HOST_REVERSE_PAYLOAD,
           (const uint8_t *)w.payload, w.payload_len);
  free(w.payload);
  return s;
}

/* ---- opening ---- */

static char *written(yyjson_val *v, size_t *n) { return v ? yyjson_val_write(v, 0, n) : NULL; }

static int strings_of(yyjson_val *array, const char ***out, size_t *count) {
  *out = NULL, *count = 0;
  if (!array)
    return 1;
  if (!yyjson_is_arr(array))
    return 0;
  size_t n = yyjson_arr_size(array);
  if (!n)
    return 1;
  const char **list = calloc(n, sizeof *list);
  if (!list)
    return 0;
  for (size_t i = 0; i < n; i++)
    if (!(list[i] = yyjson_get_str(yyjson_arr_get(array, i)))) {
      free(list);
      return 0;
    }
  *out = list, *count = n;
  return 1;
}

static int mode_of(yyjson_val *config, const char *key, int *as_event) {
  const char *m = yyjson_get_str(yyjson_obj_get(config, key));
  if (!m)
    return 0;
  if (!strcmp(m, "allow"))
    *as_event = 0;
  else if (!strcmp(m, "event"))
    *as_event = 1;
  else
    return 0;
  return 1;
}

static int uint32_of(yyjson_val *o, const char *key, uint32_t *out) {
  yyjson_val *v = yyjson_obj_get(o, key);
  if (!v)
    return 1;
  const char *p = yyjson_get_raw(v);
  size_t n = yyjson_get_len(v);
  uint64_t x = 0;
  if (!yyjson_is_raw(v) || !p || !n)
    return 0;
  for (size_t i = 0; i < n; i++) {
    if (p[i] < '0' || p[i] > '9' || x > 0xffffffffu)
      return 0;
    x = x * 10 + (uint64_t)(p[i] - '0');
  }
  if (x > 0xffffffffu)
    return 0;
  *out = (uint32_t)x;
  return 1;
}

/* A source owns its registry and pins target hosts until after its own native
 * host is destroyed. Edges only reference already-open hosts, so these lifetime
 * references cannot form a cycle. Closing a target still makes it unavailable. */
static void free_routes(ext_interface_host *h) {
  if (h->registry) ext_pledge_registry_destroy(h->registry);
  for (size_t i = 0; i < h->target_count; i++) ext_interface_host_release(h->targets[i]);
  free(h->targets);
  if (h->registry_parent) ext_interface_host_release(h->registry_parent);
}

static ext_pledge_status bind_routes(ext_interface_host *h, yyjson_val *config,
                                     ext_pledge_host_services *services) {
  yyjson_val *routes = yyjson_obj_get(config, "routes");
  if (!yyjson_is_arr(routes) || !yyjson_arr_size(routes) || yyjson_arr_size(routes) > 256)
    return EXT_PLEDGE_INVALID;
  ext_pledge_status s = ext_pledge_registry_create(&h->registry);
  if (s) return s;
  h->targets = calloc(yyjson_arr_size(routes), sizeof *h->targets);
  if (!h->targets) return EXT_PLEDGE_NOMEM;
  size_t i, n;
  yyjson_val *route;
  yyjson_arr_foreach(routes, i, n, route) {
    yyjson_val *ref = yyjson_obj_get(route, "contract"), *op = yyjson_obj_get(route, "operation");
    if (!EXT_FIELDS(route, "contract", "operation", "target") ||
        !EXT_FIELDS(ref, "name", "version") || !ext_ref(ref) || !ext_text(op, 0, 0))
      return EXT_PLEDGE_INVALID;
    if (!ext_lookup_in(yyjson_obj_get(yyjson_obj_get(config, "descriptor"), "reverse"), ref, op))
      return EXT_PLEDGE_UNSUPPORTED;
    ext_interface_host *target = NULL;
    if ((s = ext_interface_host_borrow(yyjson_obj_get(route, "target"), &target, &h->targets[h->target_count]))) return s;
    h->target_count++;
    const char *name = yyjson_get_str(yyjson_obj_get(ref, "name")),
               *version = yyjson_get_str(yyjson_obj_get(ref, "version")), *operation = yyjson_get_str(op);
    if (ext_pledge_host_get_state(target->host) != EXT_PLEDGE_HOST_READY) return EXT_PLEDGE_UNSUPPORTED;
    if ((s = ext_registry_register_operation(h->registry, name, version, operation, target->host))) return s;
    ext_pledge_registry_edge edge = {sizeof edge, name, version, operation, name, version, operation};
    if ((s = ext_pledge_registry_route(h->registry, &edge))) return s;
  }
  services->handle = NULL;
  return ext_pledge_registry_attach(h->registry, h->host, services);
}

ext_interface_host *ext_interface_events_new(void) {
  ext_interface_host *h = calloc(1, sizeof *h);
  if (!h) return NULL;
  h->event_timeout_ms = 30000;
  pthread_mutex_init(&h->m, NULL);
  pthread_cond_init(&h->c, NULL);
  if (ext_notifier_init(&h->notify) == EXT_PLEDGE_OK)
    h->has_notify = 1;
  return h;
}
void ext_interface_host_event_sink(ext_interface_host *h, ext_interface_host *sink,
                                  yyjson_val *consumer, yyjson_val *routes) {
  h->event_sink = sink; h->graph_consumer = consumer; h->graph_routes = routes;
}

ext_pledge_status ext_interface_host_open(yyjson_val *config, ext_interface_host **out) {
  *out = NULL;
  ext_interface_host *h = ext_interface_events_new();
  if (!h) return EXT_PLEDGE_NOMEM;
  ext_pledge_status s = EXT_PLEDGE_INVALID;
  char *descriptor = NULL;
  size_t descriptor_len = 0;
  const char **arguments = NULL, **environment = NULL;
  size_t argument_count = 0, environment_count = 0;
  const char *object = yyjson_get_str(yyjson_obj_get(config,"object"));
  if (object && !strcmp(object,"registry")) {
    h->registry_only = 1;
    s = ext_pledge_registry_create(&h->registry);
    if (s) goto fail;
    *out = h; return EXT_PLEDGE_OK;
  }
  yyjson_val *backend = yyjson_obj_get(config, "backend");
  const char *kind = yyjson_get_str(yyjson_obj_get(backend, "kind"));
  if (!mode_of(config, "verify", &h->verify_event) || !mode_of(config, "authorize", &h->authorize_event) ||
      !uint32_of(config, "event_timeout_ms", &h->event_timeout_ms) || !kind ||
      !(descriptor = written(yyjson_obj_get(config, "descriptor"), &descriptor_len)))
    goto fail;
  if (!h->event_timeout_ms)
    h->event_timeout_ms = 30000;
  yyjson_val *requirements = yyjson_obj_get(config, "requirements");
  if (requirements) {
    size_t rn = 0;
    char *r = written(requirements, &rn);
    char *check = r ? malloc(descriptor_len + rn + 48) : NULL;
    if (!check) {
      free(r);
      s = EXT_PLEDGE_NOMEM;
      goto fail;
    }
    int w = snprintf(check, descriptor_len + rn + 48, "{\"descriptor\":%.*s,\"requirements\":%.*s}",
                     (int)descriptor_len, descriptor, (int)rn, r);
    ext_pledge_buffer b = {0};
    s = ext_pledge_services_call("descriptor.requirements", (const uint8_t *)check, (size_t)w, &b);
    ext_pledge_buffer_free(&b);
    free(check);
    free(r);
    if (s)
      goto fail;
    s = EXT_PLEDGE_INVALID;
  }
  ext_pledge_host_options options = {EXT_PLEDGE_HOST_ABI_VERSION, sizeof options, (const uint8_t *)descriptor,
                                     descriptor_len, verify_cb, authorize_cb, h};
  if (!strcmp(kind, "process") || !strcmp(kind, "command")) {
    ext_pledge_jsonline_process_launch launch = {sizeof launch, yyjson_get_str(yyjson_obj_get(backend, "executable")),
                                                 NULL, 0, NULL, 0,
                                                 yyjson_get_str(yyjson_obj_get(backend, "working_directory")), 0};
    if (!launch.executable || !strings_of(yyjson_obj_get(backend, "arguments"), &arguments, &argument_count) ||
        !strings_of(yyjson_obj_get(backend, "environment"), &environment, &environment_count) ||
        !uint32_of(backend, "stderr_bytes", &launch.stderr_bytes))
      goto fail;
    launch.arguments = arguments, launch.argument_count = argument_count;
    launch.environment = environment, launch.environment_count = environment_count;
    ext_pledge_backend_options b = {sizeof b, EXT_PLEDGE_BACKEND_JSONLINE_PROCESS_LAUNCH, &launch, sizeof launch};
    s = ext_pledge_host_create(&options, &b, &h->host);
    if (!s && !strcmp(kind, "command")) {
      yyjson_val *std = yyjson_obj_get(backend, "standard"),
                 *extra = yyjson_obj_get(backend, "extra_fds");
      intptr_t handles[3];
      int fds[62];
      size_t count = yyjson_arr_size(extra);
      if (!yyjson_is_arr(std) || yyjson_arr_size(std) != 3 ||
          (extra && !yyjson_is_arr(extra)) || count > 62) {
        s = EXT_PLEDGE_INVALID;
        goto fail;
      }
      for (size_t i = 0; i < 3; i++) {
        int64_t n;
        if (!ext_int64(yyjson_arr_get(std, i), &n) || n < 0 ||
            (uint64_t)n > INTPTR_MAX) {
          s = EXT_PLEDGE_INVALID;
          goto fail;
        }
        handles[i] = (intptr_t)n;
      }
      for (size_t i = 0; i < count; i++) {
        int64_t n;
        if (!ext_int64(yyjson_arr_get(extra, i), &n) || n < 3 || n > 64) {
          s = EXT_PLEDGE_INVALID;
          goto fail;
        }
        fds[i] = (int)n;
      }
      s = ext_host_command_config(h->host, handles, fds, count);
    }
  } else if (!strcmp(kind, "events")) {
    ext_pledge_backend_extension_context ext = {sizeof ext, EXT_PLEDGE_BACKEND_CONCURRENT | EXT_PLEDGE_BACKEND_FRAMES,
      h, event_connect, event_invoke, event_close, event_release};
    ext_pledge_backend_options b = {sizeof b, EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT, &ext, sizeof ext};
    s = ext_pledge_host_create(&options, &b, &h->host);
  } else if (!strcmp(kind, "shared_library")) {
    ext_pledge_shared_library_options lo = {sizeof lo, yyjson_get_str(yyjson_obj_get(backend, "path"))};
    ext_pledge_backend_extension_context ext;
    if (!lo.path)
      goto fail;
    if ((s = ext_pledge_shared_library_backend_create(&lo, &ext)))
      goto fail;
    ext_pledge_backend_options b = {sizeof b, EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT, &ext, sizeof ext};
    if ((s = ext_pledge_host_create(&options, &b, &h->host)))
      ext.release(ext.user);
  } else {
    goto fail;
  }
  if (s)
    goto fail;
  {
    ext_pledge_host_hooks hooks = {sizeof hooks, h, NULL, authorize_context_cb,
      yyjson_get_bool(yyjson_obj_get(config, "observe")) ? observe_cb : NULL};
    if ((s = ext_pledge_host_set_hooks(h->host, &hooks)))
      goto fail;
  }
  yyjson_val *services = yyjson_obj_get(config, "services");
  if (services || yyjson_obj_get(config, "routes") || yyjson_obj_get(config,"registry")) {
    ext_pledge_host_services sv = {sizeof sv, h, reverse_authorize_cb, reverse_cb, 0, 0, 0, NULL};
    if ((services && !yyjson_is_obj(services)) || !uint32_of(services, "timeout_ms", &sv.timeout_ms) ||
        !uint32_of(services, "max_payload_bytes", &sv.max_payload_bytes) ||
        !uint32_of(services, "max_in_flight", &sv.max_in_flight)) {
      s = EXT_PLEDGE_INVALID;
      goto fail;
    }
    if (yyjson_obj_get(config,"registry")) {
      ext_interface_host *owner = NULL;
      s = ext_interface_host_borrow(yyjson_obj_get(config,"registry"),&owner,&h->registry_parent);
      if (!s && !owner->registry_only) s=EXT_PLEDGE_INVALID;
      if (!s) {sv.handle=NULL;s=ext_pledge_registry_attach(owner->registry,h->host,&sv);}
    } else {
    s = yyjson_obj_get(config, "routes") ? bind_routes(h, config, &sv) : ext_pledge_host_set_services(h->host, &sv);
    }
    if (s)
      goto fail;
  }
  free(descriptor);
  free(arguments);
  free(environment);
  *out = h;
  return EXT_PLEDGE_OK;
fail:
  free(descriptor);
  free(arguments);
  free(environment);
  ext_interface_host_free(h);
  return s;
}

void ext_interface_host_shutdown(ext_interface_host *h) {
  pthread_mutex_lock(&h->m);
  h->closing = 1;
  for (async_job *j = h->jobs; j; j = j->next)
    ext_pledge_cancel_signal(j->cancel);
  update_notify_locked(h);
  pthread_cond_broadcast(&h->c);
  pthread_mutex_unlock(&h->m);
  if (h->registry_only) {
    pthread_mutex_lock(&h->m);
    registry_target *entry = h->registered; h->registered = NULL;
    while (entry) {
      registry_target *next = entry->next;
      ext_pledge_registry_unregister(h->registry,entry->name,entry->version);
      ext_interface_host_release(entry->token);
      free(entry->name);free(entry->version);free(entry);entry=next;
    }
    pthread_mutex_unlock(&h->m);
  }
  if (h->host) ext_pledge_host_close(h->host);
}

void ext_interface_host_free(ext_interface_host *h) {
  ext_interface_host_shutdown(h);
  pthread_mutex_lock(&h->m);
  while (h->active_jobs > 0)
    pthread_cond_wait(&h->c, &h->m);
  pthread_mutex_unlock(&h->m);
  if (h->host) ext_pledge_host_destroy(h->host);
  free_routes(h);
  for (event *e = h->head, *next; e; e = next) {
    next = e->next;
    free(e->json);
    free(e);
  }
  for (async_result *r = h->results_head, *next; r; r = next) {
    next = r->next;
    free(r->json);
    free(r);
  }
  if (h->runtime)
    ext_runtime_release(h->runtime);
  if (h->has_notify)
    ext_notifier_destroy(&h->notify);
  pthread_cond_destroy(&h->c);
  pthread_mutex_destroy(&h->m);
  free(h);
}

/* ---- calling ---- */

static ext_pledge_status hand_out(ext_pledge_buffer *b, char **out, size_t *out_len) {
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

static ext_pledge_status literal(const char *s, char **out, size_t *out_len) {
  size_t n = strlen(s);
  if (!(*out = malloc(n + 1)))
    return EXT_PLEDGE_NOMEM;
  memcpy(*out, s, n + 1);
  *out_len = n;
  return EXT_PLEDGE_OK;
}

static ext_pledge_status take_events(ext_interface_host *h, yyjson_val *in, char **out, size_t *out_len) {
  uint32_t timeout = 0, max = 64;
  if (!uint32_of(in, "timeout_ms", &timeout) || !uint32_of(in, "max", &max) || !max)
    return EXT_PLEDGE_INVALID;
  int64_t deadline = mono_ms() + timeout;
  pthread_mutex_lock(&h->m);
  while (!h->head && !h->dropped && !h->closing) {
    int64_t left = deadline - mono_ms();
    if (left <= 0)
      break;
    wait_for(h, left);
  }
  if (!h->head && !h->dropped && h->closing) {
    pthread_mutex_unlock(&h->m);
    return EXT_PLEDGE_CLOSED;
  }
  size_t n = 2, taken = 0;
  for (event *e = h->head; e && taken < max; e = e->next, taken++)
    n += e->len + 1;
  n += 64;
  char *json = malloc(n);
  if (!json) {
    pthread_mutex_unlock(&h->m);
    return EXT_PLEDGE_NOMEM;
  }
  size_t at = 0;
  json[at++] = '[';
  if (h->dropped) {
    at += (size_t)snprintf(json + at, n - at, "{\"seq\":0,\"ticket\":0,\"kind\":\"dropped\",\"data\":%zu}", h->dropped);
    h->dropped = 0;
  }
  for (size_t i = 0; i < taken; i++) {
    event *e = h->head;
    if (at > 1)
      json[at++] = ',';
    memcpy(json + at, e->json, e->len);
    at += e->len;
    h->head = e->next;
    if (!h->head)
      h->tail = NULL;
    h->queued--;
    free(e->json);
    free(e);
  }
  json[at++] = ']';
  json[at] = 0;
  update_notify_locked(h);
  if (taken)
    pthread_cond_broadcast(&h->c); /* room in the queue for progress waiting on it */
  pthread_mutex_unlock(&h->m);
  *out = json, *out_len = at;
  return EXT_PLEDGE_OK;
}

static ext_pledge_status answer(ext_interface_host *h, yyjson_val *in, char **out, size_t *out_len) {
  yyjson_val *ticket = yyjson_obj_get(in, "ticket"), *allow = yyjson_obj_get(in, "allow"),
             *payload = yyjson_obj_get(in, "payload"), *error = yyjson_obj_get(in, "error");
  uint64_t id = 0;
  const char *p = yyjson_get_raw(ticket);
  size_t n = yyjson_get_len(ticket);
  if (!yyjson_is_raw(ticket) || !p || !n)
    return EXT_PLEDGE_INVALID;
  for (size_t i = 0; i < n; i++) {
    if (p[i] < '0' || p[i] > '9')
      return EXT_PLEDGE_INVALID;
    id = id * 10 + (uint64_t)(p[i] - '0');
  }
  if (!!allow + !!payload + !!error != 1 || (allow && !yyjson_is_bool(allow)))
    return EXT_PLEDGE_INVALID;
  size_t len = 0;
  char *text = payload ? written(payload, &len) : error ? written(error, &len) : NULL;
  if ((payload || error) && !text)
    return EXT_PLEDGE_NOMEM;
  pthread_mutex_lock(&h->m);
  waiter *w = h->waiters;
  while (w && w->ticket != id)
    w = w->next;
  if (!w || w->done) {
    pthread_mutex_unlock(&h->m);
    free(text);
    return EXT_PLEDGE_NOT_FOUND;
  }
  w->done = 1;
  w->allow = allow ? yyjson_get_bool(allow) : 0;
  w->is_error = error != NULL;
  w->payload = text, w->payload_len = len;
  pthread_cond_broadcast(&h->c);
  pthread_mutex_unlock(&h->m);
  return literal("null", out, out_len);
}

static int parse_uint64(yyjson_val *v, uint64_t *out) {
  const char *p = yyjson_get_raw(v);
  size_t n = yyjson_get_len(v);
  if (!yyjson_is_raw(v) || !p || !n)
    return 0;
  uint64_t x = 0;
  for (size_t i = 0; i < n; i++) {
    if (p[i] < '0' || p[i] > '9' || x > (UINT64_MAX - (uint64_t)(p[i] - '0')) / 10)
      return 0;
    x = x * 10 + (uint64_t)(p[i] - '0');
  }
  *out = x;
  return 1;
}

static ext_pledge_status run_host_op(ext_interface_host *h, const char *op, yyjson_val *in,
                                     const ext_pledge_cancel *cancel, char **out, size_t *out_len) {
  if (!h->host)
    return EXT_PLEDGE_UNSUPPORTED;
  uint32_t timeout = 30000;
  if (!uint32_of(in, "timeout_ms", &timeout))
    return EXT_PLEDGE_INVALID;
  if (!timeout)
    timeout = 1;
  const char *call_tag = yyjson_get_str(yyjson_obj_get(in, "tag"));
  if (call_tag && !tag_ok(call_tag))
    return EXT_PLEDGE_INVALID;
  ext_pledge_call_options o = {sizeof o, timeout, cancel, (void *)call_tag};
  if (!strcmp(op, "start") || !strcmp(op, "drain")) {
    ext_pledge_status s = op[0] == 's' ? ext_pledge_host_start_with_options(h->host, &o)
                                       : ext_pledge_host_drain_with_options(h->host, &o);
    return s ? s : literal("null", out, out_len);
  }
  if (!strcmp(op, "invoke") || !strcmp(op, "call")) {
    size_t n = 0;
    char *body = written(yyjson_obj_get(in, op[0] == 'i' ? "request" : "call"), &n);
    if (!body)
      return EXT_PLEDGE_INVALID;
    ext_pledge_buffer b = {0};
    ext_pledge_status s;
    yyjson_val *progress = yyjson_obj_get(in, "progress");
    if (op[0] == 'i') {
      s = ext_pledge_host_invoke_with_options(h->host, (const uint8_t *)body, n, &o, &b);
    } else if (progress) {
      yyjson_val *tag = yyjson_obj_get(in, "tag");
      call_progress cp = {h, yyjson_get_str(tag)};
      ext_pledge_progress_options po = {sizeof po, progress_cb, &cp, 0, 0};
      if ((tag && (!cp.tag || !tag_ok(cp.tag))) || !uint32_of(progress, "events_per_second", &po.events_per_second) ||
          !uint32_of(progress, "bytes_per_second", &po.bytes_per_second))
        s = EXT_PLEDGE_INVALID;
      else
        s = ext_pledge_host_call_progress(h->host, (const uint8_t *)body, n, &o, &po, &b);
    } else {
      s = ext_pledge_host_call(h->host, (const uint8_t *)body, n, &o, &b);
    }
    free(body);
    if (s) {
      ext_pledge_buffer_free(&b);
      return s;
    }
    return hand_out(&b, out, out_len);
  }
  return EXT_PLEDGE_UNSUPPORTED;
}

static void async_job_worker(void *arg) {
  async_job *job = arg;
  ext_interface_host *h = job->host;
  char *result_json = NULL;
  size_t result_len = 0;
  ext_pledge_status s =
      run_host_op(h, job->op, yyjson_doc_get_root(job->doc), job->cancel, &result_json, &result_len);
  const char *code = ext_pledge_code_name(s);
  if (!code)
    code = "unknown";

  async_result *res = malloc(sizeof *res);
  if (res) {
    size_t cap = (s == EXT_PLEDGE_OK ? result_len : 0) + strlen(code) + 96;
    res->json = malloc(cap);
    if (res->json) {
      int w;
      if (s == EXT_PLEDGE_OK) {
        w = snprintf(res->json, cap, "{\"id\":%llu,\"status\":0,\"code\":\"ok\",\"result\":%.*s}",
                     (unsigned long long)job->id, result_len ? (int)result_len : 4,
                     result_len ? result_json : "null");
      } else {
        w = snprintf(res->json, cap, "{\"id\":%llu,\"status\":%d,\"code\":\"%s\"}",
                     (unsigned long long)job->id, (int)s, code);
      }
      res->len = (size_t)w;
      res->next = NULL;
    } else {
      free(res);
      res = NULL;
    }
  }
  free(result_json);

  pthread_mutex_lock(&h->m);
  for (async_job **p = &h->jobs; *p; p = &(*p)->next) {
    if (*p == job) {
      *p = job->next;
      break;
    }
  }
  if (res) {
    if (h->results_tail)
      h->results_tail->next = res;
    else
      h->results_head = res;
    h->results_tail = res;
    h->queued_results++;
  }
  h->active_jobs--;
  update_notify_locked(h);
  pthread_cond_broadcast(&h->c);
  pthread_mutex_unlock(&h->m);

  ext_pledge_cancel_destroy(job->cancel);
  yyjson_doc_free(job->doc);
  free(job);
}

static ext_pledge_status submit_async(ext_interface_host *h, yyjson_val *in, char **out, size_t *out_len) {
  if (!h->host)
    return EXT_PLEDGE_UNSUPPORTED;
  const char *op = yyjson_get_str(yyjson_obj_get(in, "op"));
  if (!op || (strcmp(op, "start") && strcmp(op, "call") && strcmp(op, "invoke") && strcmp(op, "drain")))
    return EXT_PLEDGE_INVALID;
  yyjson_val *input = yyjson_obj_get(in, "input");
  if (input && !yyjson_is_obj(input))
    return EXT_PLEDGE_INVALID;
  size_t raw_len = 0;
  char *raw = input ? written(input, &raw_len) : strdup("{}");
  if (!raw)
    return EXT_PLEDGE_NOMEM;
  if (!input)
    raw_len = 2;
  yyjson_doc *doc = ext_parse((const uint8_t *)raw, raw_len);
  free(raw);
  if (!doc || !yyjson_is_obj(yyjson_doc_get_root(doc))) {
    yyjson_doc_free(doc);
    return EXT_PLEDGE_INVALID;
  }

  async_job *job = calloc(1, sizeof *job);
  if (!job || ext_pledge_cancel_create(&job->cancel) != EXT_PLEDGE_OK) {
    if (job) {
      ext_pledge_cancel_destroy(job->cancel);
      free(job);
    }
    yyjson_doc_free(doc);
    return EXT_PLEDGE_NOMEM;
  }
  job->host = h;
  job->doc = doc;
  snprintf(job->op, sizeof job->op, "%s", op);

  pthread_mutex_lock(&h->m);
  if (h->closing) {
    pthread_mutex_unlock(&h->m);
    ext_pledge_cancel_destroy(job->cancel);
    yyjson_doc_free(job->doc);
    free(job);
    return EXT_PLEDGE_CLOSED;
  }
  if (h->active_jobs >= MAX_QUEUE) {
    pthread_mutex_unlock(&h->m);
    ext_pledge_cancel_destroy(job->cancel);
    yyjson_doc_free(job->doc);
    free(job);
    return EXT_PLEDGE_CAPACITY;
  }
  if (!h->runtime) {
    ext_pledge_status rs = ext_runtime_acquire(&h->runtime);
    if (rs != EXT_PLEDGE_OK) {
      pthread_mutex_unlock(&h->m);
      ext_pledge_cancel_destroy(job->cancel);
      yyjson_doc_free(job->doc);
      free(job);
      return rs;
    }
  }
  uint64_t id = ++h->next_job_id;
  job->id = id;
  job->next = h->jobs;
  h->jobs = job;
  h->active_jobs++;
  ext_runtime *rt = h->runtime;
  pthread_mutex_unlock(&h->m);

  ext_pledge_status s = ext_worker_pool_submit(ext_runtime_workers(rt), async_job_worker, job);
  if (s != EXT_PLEDGE_OK) {
    pthread_mutex_lock(&h->m);
    for (async_job **p = &h->jobs; *p; p = &(*p)->next) {
      if (*p == job) {
        *p = job->next;
        break;
      }
    }
    h->active_jobs--;
    pthread_cond_broadcast(&h->c);
    pthread_mutex_unlock(&h->m);
    ext_pledge_cancel_destroy(job->cancel);
    yyjson_doc_free(job->doc);
    free(job);
    return s;
  }

  char json[48];
  snprintf(json, sizeof json, "{\"id\":%llu}", (unsigned long long)id);
  return literal(json, out, out_len);
}

static ext_pledge_status cancel_async(ext_interface_host *h, yyjson_val *in, char **out, size_t *out_len) {
  uint64_t id = 0;
  if (!parse_uint64(yyjson_obj_get(in, "id"), &id) || !id)
    return EXT_PLEDGE_INVALID;
  pthread_mutex_lock(&h->m);
  int found = 0;
  for (async_job *j = h->jobs; j; j = j->next) {
    if (j->id == id) {
      ext_pledge_cancel_signal(j->cancel);
      pthread_cond_broadcast(&h->c);
      found = 1;
      break;
    }
  }
  pthread_mutex_unlock(&h->m);
  return found ? literal("null", out, out_len) : EXT_PLEDGE_NOT_FOUND;
}

static ext_pledge_status take_results(ext_interface_host *h, yyjson_val *in, char **out, size_t *out_len) {
  uint32_t timeout = 0, max = 64;
  if (!uint32_of(in, "timeout_ms", &timeout) || !uint32_of(in, "max", &max) || !max)
    return EXT_PLEDGE_INVALID;
  int64_t deadline = mono_ms() + timeout;
  pthread_mutex_lock(&h->m);
  while (!h->results_head && !h->closing) {
    int64_t left = deadline - mono_ms();
    if (left <= 0)
      break;
    wait_for(h, left);
  }
  if (!h->results_head && h->closing) {
    pthread_mutex_unlock(&h->m);
    return EXT_PLEDGE_CLOSED;
  }
  size_t n = 3, taken = 0;
  for (async_result *r = h->results_head; r && taken < max; r = r->next, taken++)
    n += r->len + 1;
  char *json = malloc(n);
  if (!json) {
    pthread_mutex_unlock(&h->m);
    return EXT_PLEDGE_NOMEM;
  }
  size_t at = 0;
  json[at++] = '[';
  for (size_t i = 0; i < taken; i++) {
    async_result *r = h->results_head;
    if (at > 1)
      json[at++] = ',';
    memcpy(json + at, r->json, r->len);
    at += r->len;
    h->results_head = r->next;
    if (!h->results_head)
      h->results_tail = NULL;
    h->queued_results--;
    free(r->json);
    free(r);
  }
  json[at++] = ']';
  json[at] = 0;
  update_notify_locked(h);
  pthread_mutex_unlock(&h->m);
  *out = json, *out_len = at;
  return EXT_PLEDGE_OK;
}

ext_pledge_status ext_interface_host_call(ext_interface_host *h, const char *op, yyjson_val *in, char **out,
                                          size_t *out_len) {
  if (h->registry_only) {
    const char *name=yyjson_get_str(yyjson_obj_get(in,"name")), *version=yyjson_get_str(yyjson_obj_get(in,"version"));
    if (!name || !version) return EXT_PLEDGE_INVALID;
    pthread_mutex_lock(&h->m);
    ext_pledge_status result=EXT_PLEDGE_UNSUPPORTED;
    if (!strcmp(op,"register")) {
      ext_interface_host *target=NULL; void *token=NULL;
      result=ext_interface_host_borrow(yyjson_obj_get(in,"target"),&target,&token);
      if (!result && (!target->host || target->registry_only)) result=EXT_PLEDGE_INVALID;
      registry_target *entry=NULL;
      if (!result) {entry=calloc(1,sizeof *entry);if (!entry)result=EXT_PLEDGE_NOMEM;}
      if (!result) {entry->name=strdup(name);entry->version=strdup(version);if(!entry->name||!entry->version)result=EXT_PLEDGE_NOMEM;}
      if (!result) result=ext_pledge_registry_register(h->registry,name,version,target->host);
      if (!result) {entry->token=token;entry->next=h->registered;h->registered=entry;}
      else {if(token)ext_interface_host_release(token);if(entry){free(entry->name);free(entry->version);free(entry);}}
    } else if (!strcmp(op,"unregister")) {
      result=ext_pledge_registry_unregister(h->registry,name,version);
      if (!result) for(registry_target **p=&h->registered;*p;p=&(*p)->next) {
        registry_target *entry=*p;
        if(!strcmp(entry->name,name)&&!strcmp(entry->version,version)) {
          *p=entry->next;ext_interface_host_release(entry->token);free(entry->name);free(entry->version);free(entry);break;
        }
      }
    } else if (!strcmp(op,"route")) {
      ext_pledge_registry_edge edge={sizeof edge,name,version,yyjson_get_str(yyjson_obj_get(in,"operation")),
        yyjson_get_str(yyjson_obj_get(in,"target_name")),yyjson_get_str(yyjson_obj_get(in,"target_version")),yyjson_get_str(yyjson_obj_get(in,"target_operation"))};
      result=ext_pledge_registry_route(h->registry,&edge);
    }
    pthread_mutex_unlock(&h->m);
    return result ? result : literal("null",out,out_len);
  }
  if (!strcmp(op, "events"))
    return take_events(h, in, out, out_len);
  if (!strcmp(op, "answer"))
    return answer(h, in, out, out_len);
  if (!strcmp(op, "sequence")) {
    char json[32];
    pthread_mutex_lock(&h->m);
    snprintf(json, sizeof json, "%llu", (unsigned long long)h->seq);
    pthread_mutex_unlock(&h->m);
    return literal(json, out, out_len);
  }
  if (!strcmp(op, "notify_fd")) {
    if (!h->has_notify)
      return EXT_PLEDGE_IO;
    char json[32];
    snprintf(json, sizeof json, "%lld", (long long)ext_notifier_fd(&h->notify));
    return literal(json, out, out_len);
  }
  if (!strcmp(op, "submit"))
    return submit_async(h, in, out, out_len);
  if (!strcmp(op, "results"))
    return take_results(h, in, out, out_len);
  if (!strcmp(op, "cancel"))
    return cancel_async(h, in, out, out_len);
  if (!strcmp(op, "start") || !strcmp(op, "drain") || !strcmp(op, "invoke") || !strcmp(op, "call"))
    return run_host_op(h, op, in, NULL, out, out_len);
  uint32_t timeout = 30000;
  if (!uint32_of(in, "timeout_ms", &timeout))
    return EXT_PLEDGE_INVALID;
  if (!timeout)
    timeout = 1;
  const char *call_tag = yyjson_get_str(yyjson_obj_get(in, "tag"));
  if (call_tag && !tag_ok(call_tag)) return EXT_PLEDGE_INVALID;
  ext_pledge_call_options o = {sizeof o, timeout, NULL, (void *)call_tag};
  if (!strcmp(op, "state")) {
    static const char *names[] = {"\"created\"", "\"ready\"", "\"draining\"", "\"closed\"", "\"failed\""};
    ext_pledge_host_state st = ext_pledge_host_get_state(h->host);
    return literal((size_t)st < 5 ? names[st] : "\"unknown\"", out, out_len);
  }
  if (!strcmp(op, "process_exit")) {
    int code = -1;
    ext_pledge_status s = ext_host_command_exit(h->host, &code);
    if (s)
      return s;
    char value[32];
    int n = snprintf(value, sizeof value, "%d", code);
    *out = strdup(value);
    *out_len = (size_t)n;
    return *out ? EXT_PLEDGE_OK : EXT_PLEDGE_NOMEM;
  }
  if (!strcmp(op, "process_id")) {
    uint64_t pid = 0;
    ext_pledge_status s = ext_pledge_host_process_id(h->host, &pid);
    if (s) return s;
    char json[32]; snprintf(json, sizeof json, "%llu", (unsigned long long)pid);
    return literal(json, out, out_len);
  }
  if (!strcmp(op, "stderr")) {
    uint8_t buffer[65536];
    size_t n = 0;
    ext_pledge_status s = ext_pledge_host_process_stderr(h->host, buffer, sizeof buffer, &n);
    if (s)
      return s;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc)
      return EXT_PLEDGE_NOMEM;
    yyjson_mut_doc_set_root(doc, yyjson_mut_strncpy(doc, (const char *)buffer, n));
    size_t len = 0;
    char *json = yyjson_mut_write(doc, 0, &len);
    yyjson_mut_doc_free(doc);
    if (!json)
      return EXT_PLEDGE_NOMEM;
    *out = json, *out_len = len;
    return EXT_PLEDGE_OK;
  }
  if (!strcmp(op, "backend_progress") || !strcmp(op, "backend_reverse")) {
    size_t len = 0;
    char *frame = written(yyjson_obj_get(in, "frame"), &len);
    if (!frame) return EXT_PLEDGE_INVALID;
    ext_pledge_status s;
    ext_pledge_buffer b = {0};
    if (!strcmp(op, "backend_progress")) {
      int delivered = 0;
      s = ext_pledge_host_backend_progress(h->host, (const uint8_t *)frame, len, &delivered);
      free(frame);
      return s ? s : literal(delivered ? "true" : "false", out, out_len);
    }
    ext_pledge_reverse_ticket *ticket = NULL;
    s = ext_pledge_host_backend_reverse_admit(h->host, (const uint8_t *)frame, len, &ticket, &b);
    free(frame);
    if (!s && ticket) s = ext_pledge_host_backend_reverse_run(h->host, ticket, o.cancel, &b);
    if (s) { ext_pledge_buffer_free(&b); return s; }
    return hand_out(&b, out, out_len);
  }
  return EXT_PLEDGE_UNSUPPORTED;
}

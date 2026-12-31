/* ext.stream/v2, the addon's side: docs/adr-event-streams.md. The set keeps
 * every item until the host acknowledges it, so nothing is lost to a slow host
 * or a lost answer. One lock covers the set; callbacks run outside it, and a
 * stream with a use held is not freed. */
#define _POSIX_C_SOURCE 200809L
#include "ext_pledge_stream.h"
#include "platform.h"
#include "sync.h"
#include "wire.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct value_node value_node;
struct value_node {
  value_node *next;
  size_t len;
  char json[]; /* compact, not terminated */
};
typedef struct {
  value_node *head, *tail;
  size_t count, bytes;
} value_list;

typedef enum { RUNNING, DONE, STOPPED, FAILED } stream_state;
static const char *const state_names[] = {"running", "done", "stopped", "failed"};

struct ext_pledge_event_stream {
  ext_pledge_event_stream *next;
  ext_pledge_event_streams *set;
  char id[49];
  uint8_t scope[256];
  size_t scope_len;
  void *work;
  unsigned users;
  value_list items;     /* what the host has not acknowledged */
  int64_t first, last;  /* the sequence of items.head, and of the newest item ever written */
  value_list inputs;
  int64_t input;        /* the number of the newest input taken from the host */
  stream_state state;
  char *error;          /* {"code":..,"message":..} of a failed stream */
  int live;             /* the host can name it */
  int opened;           /* the work was started, so it is released */
  int stopping, closed;
  int finished;         /* a writer will not use it again */
  int reading;          /* the read callback runs */
  int hungry;           /* the host read to the end: the next item is worth a signal */
};
struct ext_pledge_event_streams {
  pthread_mutex_t mu;
  pthread_cond_t changed;
  ext_pledge_event_stream_options options;
  char lifetime[8];
  ext_pledge_event_stream *streams;
  size_t occupied;
  int closed;
};

static int64_t now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
/* When a wait that starts now ends; forever is never. */
static int64_t until(uint32_t wait_ms) {
  return wait_ms == EXT_PLEDGE_EVENT_WAIT_FOREVER ? INT64_MAX : now() + wait_ms;
}
/* Wait for a change, at most 10 ms: a cancellation signals no condition. */
static void wait_slice(ext_pledge_event_streams *s) {
  struct timespec t;
  clock_gettime(CLOCK_REALTIME, &t);
  t.tv_nsec += 10000000;
  if (t.tv_nsec >= 1000000000) {
    t.tv_sec++;
    t.tv_nsec -= 1000000000;
  }
  pthread_cond_timedwait(&s->changed, &s->mu, &t);
}

static value_node *node_of(yyjson_val *value) {
  size_t len = 0;
  char *json = yyjson_val_write(value, 0, &len);
  if (!json)
    return NULL;
  value_node *n = malloc(sizeof(*n) + len);
  if (n) {
    n->next = NULL;
    n->len = len;
    memcpy(n->json, json, len);
  }
  free(json);
  return n;
}
/* Whether a read's answer can carry the value: it sits inside four of the 64 levels a frame may have
 * (payload, items, item, value). */
#define VALUE_LEVELS 60
static int carried(yyjson_val *v, unsigned depth) {
  if (depth > VALUE_LEVELS)
    return 0;
  size_t i, n;
  yyjson_val *key, *child;
  if (yyjson_is_obj(v)) {
    yyjson_obj_foreach(v, i, n, key, child) if (!carried(child, depth + 1)) return 0;
  } else if (yyjson_is_arr(v)) {
    yyjson_arr_foreach(v, i, n, child) if (!carried(child, depth + 1)) return 0;
  }
  return 1;
}
static void list_add(value_list *l, value_node *n) {
  if (l->tail)
    l->tail->next = n;
  else
    l->head = n;
  l->tail = n;
  l->count++;
  l->bytes += n->len;
}
static value_node *list_take(value_list *l) {
  value_node *n = l->head;
  l->head = n->next;
  if (!l->head)
    l->tail = NULL;
  l->count--;
  l->bytes -= n->len;
  return n;
}
static void list_clear(value_list *l) {
  while (l->head)
    free(list_take(l));
}
/* Whether n more bytes fit; the first value always does, as one is bounded alone. */
static int list_fits(const value_list *l, size_t n, uint32_t count, size_t bytes) {
  return !l->count || (l->count < count && n <= bytes && l->bytes <= bytes - n);
}

/* Give up a use, under the lock. The last use of a closed stream whose work
 * has ended frees it; the lock is let go around release. */
static void drop(ext_pledge_event_stream *e) {
  ext_pledge_event_streams *s = e->set;
  if (--e->users || !e->closed || !e->finished)
    return;
  e->users = 1; /* stays linked, so destroy sees it, until release returns */
  if (s->options.release && e->opened) {
    pthread_mutex_unlock(&s->mu);
    s->options.release(s->options.user, e->work);
    pthread_mutex_lock(&s->mu);
  }
  ext_pledge_event_stream **p = &s->streams;
  while (*p != e)
    p = &(*p)->next;
  *p = e->next;
  list_clear(&e->items);
  list_clear(&e->inputs);
  free(e->error);
  free(e);
  pthread_cond_broadcast(&s->changed);
}
/* Ask the work to end, once, under the lock and with a use held. */
static void ask_stop(ext_pledge_event_stream *e) {
  ext_pledge_event_streams *s = e->set;
  if (e->stopping)
    return;
  e->stopping = 1;
  pthread_cond_broadcast(&s->changed);
  if (!s->options.stop || e->state != RUNNING)
    return;
  pthread_mutex_unlock(&s->mu);
  s->options.stop(s->options.user, e->work);
  pthread_mutex_lock(&s->mu);
}
/* Forget a stream for the host, under the lock and with a use held. */
static void retire(ext_pledge_event_stream *e) {
  if (e->closed)
    return;
  if (e->live) {
    e->live = 0;
    e->set->occupied--;
  }
  e->closed = 1;
  if (e->set->options.read)
    e->finished = 1; /* a reader has no thread that still holds it */
  ask_stop(e);
  pthread_cond_broadcast(&e->set->changed);
}

ext_pledge_status ext_pledge_event_streams_create(const ext_pledge_event_stream_options *o,
                                                  ext_pledge_event_streams **out) {
  if (!out)
    return EXT_PLEDGE_INVALID;
  *out = NULL;
  if (!o || o->struct_size != sizeof(*o) || !o->capacity || o->capacity > 1024 || !o->open ||
      (o->max_bytes && o->max_bytes < EXT_PLEDGE_EVENT_MAX_BATCH_BYTES))
    return EXT_PLEDGE_INVALID;
  const char *lifetime = o->lifetime ? o->lifetime : "session";
  if (strcmp(lifetime, "session") && strcmp(lifetime, "process") && strcmp(lifetime, "durable"))
    return EXT_PLEDGE_INVALID;
  ext_pledge_event_streams *s = calloc(1, sizeof(*s));
  if (!s)
    return EXT_PLEDGE_NOMEM;
  s->options = *o;
  memcpy(s->lifetime, lifetime, strlen(lifetime) + 1);
  if (!s->options.max_items)
    s->options.max_items = 1024;
  if (!s->options.max_inputs)
    s->options.max_inputs = 64;
  if (!s->options.max_bytes)
    s->options.max_bytes = 4 * 1024 * 1024;
  if (pthread_mutex_init(&s->mu, NULL)) {
    free(s);
    return EXT_PLEDGE_IO;
  }
  if (pthread_cond_init(&s->changed, NULL)) {
    pthread_mutex_destroy(&s->mu);
    free(s);
    return EXT_PLEDGE_IO;
  }
  *out = s;
  return EXT_PLEDGE_OK;
}

static ext_pledge_status random_id(char out[49]) {
  uint8_t bytes[24];
  ext_pledge_status status = ext_random_bytes(bytes, sizeof(bytes));
  for (size_t i = 0; !status && i < sizeof(bytes); i++) {
    out[2 * i] = "0123456789abcdef"[bytes[i] >> 4];
    out[2 * i + 1] = "0123456789abcdef"[bytes[i] & 15];
  }
  out[48] = 0;
  return status;
}
static ext_pledge_status answer(ext_pledge_buffer *out, const char *json) {
  size_t len = strlen(json);
  out->data = malloc(len + 1);
  if (!out->data)
    return EXT_PLEDGE_NOMEM;
  memcpy(out->data, json, len + 1);
  out->len = len;
  return EXT_PLEDGE_OK;
}

typedef struct {
  ext_pledge_event_streams *set;
  const uint8_t *scope;
  size_t scope_len;
  yyjson_val *payload;
  const ext_pledge_call_options *options;
  int64_t deadline;
  ext_pledge_buffer *out;
} stream_call;

static ext_pledge_status interrupted(const stream_call *c) {
  return ext_pledge_cancel_is_signaled(c->options->cancel) ? EXT_PLEDGE_CANCELED
         : now() >= c->deadline                            ? EXT_PLEDGE_TIMEOUT
                                                           : EXT_PLEDGE_OK;
}
/* A number of the request; one left out is zero. */
static int number(yyjson_val *payload, const char *name, int64_t most, int64_t *out) {
  yyjson_val *v = yyjson_obj_get(payload, name);
  *out = 0;
  return !v || (ext_int64(v, out) && *out >= 0 && *out <= most);
}
/* The stream the request names, with a use held, under the lock. */
static ext_pledge_status find(const stream_call *c, ext_pledge_event_stream **out) {
  yyjson_val *id = yyjson_obj_get(c->payload, "id");
  if (!yyjson_is_str(id) || !yyjson_get_len(id) || yyjson_get_len(id) > 64)
    return EXT_PLEDGE_INVALID;
  if (c->set->closed)
    return EXT_PLEDGE_CLOSED;
  for (ext_pledge_event_stream *e = c->set->streams; e; e = e->next)
    if (e->live && yyjson_equals_str(id, e->id)) {
      if (e->scope_len != c->scope_len || memcmp(e->scope, c->scope, c->scope_len))
        return EXT_PLEDGE_DENIED;
      e->users++;
      *out = e;
      return EXT_PLEDGE_OK;
    }
  return EXT_PLEDGE_NOT_FOUND;
}

static ext_pledge_status call_open(const stream_call *c) {
  ext_pledge_event_streams *s = c->set;
  yyjson_val *parameters = yyjson_obj_get(c->payload, "parameters");
  if (!EXT_FIELDS(c->payload, "parameters") || !parameters)
    return EXT_PLEDGE_INVALID;
  value_node *text = node_of(parameters);
  ext_pledge_event_stream *e = calloc(1, sizeof(*e));
  ext_pledge_status status = text && e ? random_id(e->id) : EXT_PLEDGE_NOMEM;
  if (status) {
    free(text);
    free(e);
    return status;
  }
  e->set = s;
  e->first = 1;
  e->users = 1;
  e->scope_len = c->scope_len;
  memcpy(e->scope, c->scope, c->scope_len);
  pthread_mutex_lock(&s->mu);
  if (s->closed)
    status = EXT_PLEDGE_CLOSED;
  else if (s->occupied >= s->options.capacity)
    status = EXT_PLEDGE_CAPACITY;
  if (status) {
    pthread_mutex_unlock(&s->mu);
    free(text);
    free(e);
    return status;
  }
  s->occupied++;
  e->next = s->streams;
  s->streams = e;
  pthread_mutex_unlock(&s->mu);

  status = s->options.open(s->options.user, c->options, (const uint8_t *)text->json, text->len, e,
                           &e->work);
  free(text);
  if (status) {
    /* Nothing was started: no stop, no release. */
    pthread_mutex_lock(&s->mu);
    s->occupied--;
    e->closed = e->finished = 1;
    drop(e);
    pthread_mutex_unlock(&s->mu);
    return status;
  }
  char json[128];
  snprintf(json, sizeof(json), "{\"id\":\"%s\",\"lifetime\":\"%s\"}", e->id, s->lifetime);
  status = interrupted(c);
  if (!status)
    status = answer(c->out, json);
  pthread_mutex_lock(&s->mu);
  e->opened = e->live = 1; /* counted from here on by retire */
  if (!status && s->closed) {
    status = EXT_PLEDGE_CLOSED;
    ext_pledge_buffer_free(c->out);
  }
  if (status)
    retire(e);
  drop(e);
  pthread_mutex_unlock(&s->mu);
  return status;
}

/* The items after a position, within the batch's bounds, and the state when
 * they reach the end. Under the lock. */
static ext_pledge_status batch(ext_pledge_event_stream *e, int64_t after, int64_t limit,
                               ext_pledge_buffer *out) {
  value_node *from = e->items.head;
  for (int64_t seq = e->first; seq <= after; seq++)
    from = from->next;
  size_t count = 0, bytes = 0;
  for (value_node *n = from; n && (int64_t)count < limit; n = n->next) {
    if (count && bytes + n->len > EXT_PLEDGE_EVENT_MAX_BATCH_BYTES)
      break;
    bytes += n->len;
    count++;
  }
  int end = after + (int64_t)count == e->last;
  stream_state state = end ? e->state : RUNNING;
  size_t error = state == FAILED ? strlen(e->error) : 0;
  size_t size = bytes + count * 48 + error + 64;
  char *json = malloc(size);
  if (!json)
    return EXT_PLEDGE_NOMEM;
  size_t at = (size_t)snprintf(json, size, "{\"items\":[");
  for (size_t i = 0; i < count; i++, from = from->next) {
    at += (size_t)snprintf(json + at, size - at, "%s{\"seq\":%lld,\"value\":", i ? "," : "",
                           (long long)(after + 1 + (int64_t)i));
    memcpy(json + at, from->json, from->len);
    at += from->len;
    json[at++] = '}';
  }
  at += (size_t)snprintf(json + at, size - at, "],\"state\":\"%s\"%s%s}", state_names[state],
                         error ? ",\"error\":" : "", error ? e->error : "");
  out->data = (uint8_t *)json;
  out->len = at;
  if (end && e->state == RUNNING)
    e->hungry = 1;
  return EXT_PLEDGE_OK;
}

static ext_pledge_status set_error(ext_pledge_event_stream *e, const char *code, const char *message) {
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *root = yyjson_mut_obj(doc);
  ext_pledge_status status = EXT_PLEDGE_NOMEM;
  yyjson_mut_doc_set_root(doc, root);
  if (root && yyjson_mut_obj_add_str(doc, root, "code", code) &&
      yyjson_mut_obj_add_str(doc, root, "message", message)) {
    yyjson_write_err failure;
    e->error = yyjson_mut_write_opts(doc, 0, NULL, NULL, &failure);
    yyjson_doc *check = e->error ? ext_parse((const uint8_t *)e->error, strlen(e->error)) : NULL;
    if (check && ext_error_valid(yyjson_doc_get_root(check)))
      status = EXT_PLEDGE_OK;
    else if (e->error) {
      status = EXT_PLEDGE_INVALID;
      free(e->error);
      e->error = NULL;
    }
    else if (failure.code == YYJSON_WRITE_ERROR_INVALID_STRING)
      status = EXT_PLEDGE_INVALID;
    yyjson_doc_free(check);
  }
  yyjson_mut_doc_free(doc);
  return status;
}

/* Let a reader produce, with a use held, under the lock. */
static ext_pledge_status produce(ext_pledge_event_stream *e, int64_t limit, int64_t wait_ms) {
  ext_pledge_event_streams *s = e->set;
  int64_t room = (int64_t)s->options.max_items - (int64_t)e->items.count;
  if (room <= 0 || e->items.bytes >= s->options.max_bytes)
    return EXT_PLEDGE_OK; /* the host has to acknowledge first */
  e->reading = 1;
  pthread_mutex_unlock(&s->mu);
  ext_pledge_status status =
      s->options.read(s->options.user, e->work, e, (uint32_t)(limit < room ? limit : room),
                      (uint32_t)(wait_ms > 0 ? wait_ms : 0));
  pthread_mutex_lock(&s->mu);
  e->reading = 0;
  pthread_cond_broadcast(&s->changed);
  if (status && status != EXT_PLEDGE_NOMEM && e->state == RUNNING) {
    status = set_error(e, "failed", ext_pledge_host_status_string(status));
    if (!status)
      e->state = FAILED;
  }
  return status == EXT_PLEDGE_NOMEM ? status : EXT_PLEDGE_OK;
}

static ext_pledge_status call_read(const stream_call *c) {
  ext_pledge_event_streams *s = c->set;
  int64_t after, ack, limit, wait_ms;
  if (!EXT_FIELDS(c->payload, "id", "after", "ack", "limit", "wait_ms") ||
      !number(c->payload, "after", INT64_MAX - 1, &after) ||
      !number(c->payload, "ack", after, &ack) ||
      !number(c->payload, "limit", EXT_PLEDGE_EVENT_MAX_BATCH, &limit) || !limit ||
      !number(c->payload, "wait_ms", EXT_PLEDGE_EVENT_MAX_WAIT_MS, &wait_ms))
    return EXT_PLEDGE_INVALID;
  int64_t end = now() + wait_ms;
  if (end > c->deadline)
    end = c->deadline;
  pthread_mutex_lock(&s->mu);
  ext_pledge_event_stream *e = NULL;
  ext_pledge_status status = find(c, &e);
  if (status) {
    pthread_mutex_unlock(&s->mu);
    return status;
  }
  if (after > e->last)
    status = EXT_PLEDGE_INVALID;
  else if (after < e->first - 1)
    status = EXT_PLEDGE_SEQUENCE;
  if (!status && ack >= e->first) {
    for (; e->first <= ack; e->first++)
      free(list_take(&e->items));
    pthread_cond_broadcast(&s->changed); /* a writer may be waiting for the room */
  }
  int asked = 0;
  while (!status && e->last <= after && e->state == RUNNING) {
    if (e->closed) {
      status = EXT_PLEDGE_NOT_FOUND;
      break;
    }
    if ((status = interrupted(c)))
      break;
    int64_t left = end - now();
    if (s->options.read && !e->reading && !asked) {
      asked = 1;
      status = produce(e, limit, left);
      continue;
    }
    if (left <= 0 || (s->options.read && asked))
      break;
    wait_slice(s);
  }
  /* A read that waited may find its position acknowledged by another. */
  if (!status && after < e->first - 1)
    status = EXT_PLEDGE_SEQUENCE;
  if (!status)
    status = batch(e, after, limit, c->out);
  drop(e);
  pthread_mutex_unlock(&s->mu);
  return status;
}

static ext_pledge_status call_send(const stream_call *c) {
  ext_pledge_event_streams *s = c->set;
  yyjson_val *value = yyjson_obj_get(c->payload, "value");
  int64_t input;
  if (!EXT_FIELDS(c->payload, "id", "input", "value") || !value ||
      !number(c->payload, "input", INT64_MAX - 1, &input) || !input || !carried(value, 0))
    return EXT_PLEDGE_INVALID;
  value_node *n = node_of(value);
  if (!n)
    return EXT_PLEDGE_NOMEM;
  ext_pledge_status status =
      n->len > EXT_PLEDGE_EVENT_MAX_BATCH_BYTES ? EXT_PLEDGE_INVALID : EXT_PLEDGE_OK;
  if (!status)
    status = answer(c->out, "{}");
  pthread_mutex_lock(&s->mu);
  ext_pledge_event_stream *e = NULL;
  if (!status)
    status = find(c, &e);
  if (!status && input > e->input) {
    if (input != e->input + 1)
      status = EXT_PLEDGE_INVALID;
    else if (e->state != RUNNING)
      status = EXT_PLEDGE_SEQUENCE;
    else if (!list_fits(&e->inputs, n->len, s->options.max_inputs, s->options.max_bytes))
      status = EXT_PLEDGE_CAPACITY;
    else {
      list_add(&e->inputs, n);
      n = NULL;
      e->input = input;
      pthread_cond_broadcast(&s->changed);
    }
  }
  if (e)
    drop(e);
  pthread_mutex_unlock(&s->mu);
  free(n);
  return status;
}

static ext_pledge_status call_end(const stream_call *c, int close) {
  if (!EXT_FIELDS(c->payload, "id"))
    return EXT_PLEDGE_INVALID;
  ext_pledge_status status = answer(c->out, "{}");
  if (status)
    return status;
  pthread_mutex_lock(&c->set->mu);
  ext_pledge_event_stream *e = NULL;
  status = find(c, &e);
  if (!status) {
    if (close)
      retire(e);
    else
      ask_stop(e);
    drop(e);
  } else if (close && status == EXT_PLEDGE_NOT_FOUND)
    status = EXT_PLEDGE_OK; /* closing twice is not an error */
  pthread_mutex_unlock(&c->set->mu);
  return status;
}

ext_pledge_status ext_pledge_event_streams_call(ext_pledge_event_streams *s, const uint8_t *scope,
                                                size_t scope_len, const char *operation,
                                                const uint8_t *payload, size_t len,
                                                const ext_pledge_call_options *o,
                                                ext_pledge_buffer *out) {
  if (!out)
    return EXT_PLEDGE_INVALID;
  *out = (ext_pledge_buffer){0};
  if (!s || !operation || !o || o->struct_size != sizeof(*o) || !o->timeout_ms)
    return EXT_PLEDGE_INVALID;
  if (!scope || !scope_len || scope_len > 256)
    return EXT_PLEDGE_DENIED;
  stream_call c = {s, scope, scope_len, NULL, o, now() + o->timeout_ms, out};
  ext_pledge_status status = interrupted(&c);
  if (status)
    return status;
  yyjson_doc *doc = ext_parse(payload, len);
  c.payload = yyjson_doc_get_root(doc);
  if (!yyjson_is_obj(c.payload))
    status = EXT_PLEDGE_INVALID;
  else if (!strcmp(operation, "open"))
    status = call_open(&c);
  else if (!strcmp(operation, "read"))
    status = call_read(&c);
  else if (!strcmp(operation, "send"))
    status = call_send(&c);
  else if (!strcmp(operation, "stop"))
    status = call_end(&c, 0);
  else if (!strcmp(operation, "close"))
    status = call_end(&c, 1);
  else
    status = EXT_PLEDGE_UNSUPPORTED;
  yyjson_doc_free(doc);
  if (status)
    ext_pledge_buffer_free(out);
  return status;
}
const char *ext_pledge_event_stream_error(ext_pledge_status status) {
  switch (status) {
  case EXT_PLEDGE_INVALID:
    return "invalid";
  case EXT_PLEDGE_DENIED:
    return "denied";
  case EXT_PLEDGE_NOT_FOUND:
    return "not_found";
  case EXT_PLEDGE_SEQUENCE:
    return "stale";
  case EXT_PLEDGE_CAPACITY:
    return "busy";
  default:
    return NULL;
  }
}
ext_pledge_status ext_pledge_event_streams_close(ext_pledge_event_streams *s) {
  if (!s)
    return EXT_PLEDGE_INVALID;
  pthread_mutex_lock(&s->mu);
  s->closed = 1;
  pthread_cond_broadcast(&s->changed);
  for (;;) {
    ext_pledge_event_stream *e = s->streams;
    while (e && !e->live) /* closed already, or open closes it itself */
      e = e->next;
    if (!e)
      break;
    e->users++;
    retire(e);
    drop(e);
  }
  pthread_mutex_unlock(&s->mu);
  return EXT_PLEDGE_OK;
}
ext_pledge_status ext_pledge_event_streams_destroy(ext_pledge_event_streams *s) {
  if (!s)
    return EXT_PLEDGE_INVALID;
  pthread_mutex_lock(&s->mu);
  int busy = !s->closed || s->streams;
  pthread_mutex_unlock(&s->mu);
  if (busy)
    return EXT_PLEDGE_DRAINING;
  pthread_cond_destroy(&s->changed);
  pthread_mutex_destroy(&s->mu);
  free(s);
  return EXT_PLEDGE_OK;
}

const char *ext_pledge_event_stream_id(const ext_pledge_event_stream *e) { return e ? e->id : NULL; }
/* Tell the application that a stream read to its end has something again, under
 * the lock and with a use held. */
static void signal_ready(ext_pledge_event_stream *e) {
  ext_pledge_event_streams *s = e->set;
  pthread_cond_broadcast(&s->changed);
  if (!e->hungry || e->closed)
    return;
  e->hungry = 0;
  /* What a reader produces goes out with the read that asked for it. */
  if (!s->options.ready || e->reading)
    return;
  pthread_mutex_unlock(&s->mu);
  s->options.ready(s->options.user, e->id);
  pthread_mutex_lock(&s->mu);
}
ext_pledge_status ext_pledge_event_stream_write(ext_pledge_event_stream *e, const uint8_t *value,
                                                size_t len, uint32_t wait_ms) {
  if (!e)
    return EXT_PLEDGE_INVALID;
  yyjson_doc *doc = ext_parse(value, len);
  if (!doc || !carried(yyjson_doc_get_root(doc), 0)) {
    yyjson_doc_free(doc);
    return EXT_PLEDGE_INVALID;
  }
  value_node *n = node_of(yyjson_doc_get_root(doc));
  yyjson_doc_free(doc);
  if (!n)
    return EXT_PLEDGE_NOMEM;
  if (n->len > EXT_PLEDGE_EVENT_MAX_BATCH_BYTES) {
    free(n);
    return EXT_PLEDGE_INVALID;
  }
  ext_pledge_event_streams *s = e->set;
  int64_t end = until(s->options.read ? 0 : wait_ms);
  ext_pledge_status status = EXT_PLEDGE_OK;
  pthread_mutex_lock(&s->mu);
  e->users++;
  for (;;) {
    if (e->closed || e->state != RUNNING)
      status = EXT_PLEDGE_CLOSED;
    else if (!list_fits(&e->items, n->len, s->options.max_items, s->options.max_bytes)) {
      if (now() < end) {
        wait_slice(s);
        continue;
      }
      status = EXT_PLEDGE_CAPACITY;
    }
    break;
  }
  if (!status) {
    list_add(&e->items, n);
    n = NULL;
    e->last++;
    signal_ready(e);
  }
  drop(e);
  pthread_mutex_unlock(&s->mu);
  free(n);
  return status;
}
ext_pledge_status ext_pledge_event_stream_input(ext_pledge_event_stream *e, uint32_t wait_ms,
                                                ext_pledge_buffer *out) {
  if (!e || !out)
    return EXT_PLEDGE_INVALID;
  *out = (ext_pledge_buffer){0};
  ext_pledge_event_streams *s = e->set;
  int64_t end = until(wait_ms);
  ext_pledge_status status = EXT_PLEDGE_OK;
  value_node *n = NULL;
  pthread_mutex_lock(&s->mu);
  e->users++;
  for (;;) {
    if (e->closed)
      status = EXT_PLEDGE_CLOSED;
    else if (e->inputs.count)
      n = list_take(&e->inputs);
    else if (e->stopping)
      status = EXT_PLEDGE_CANCELED;
    else if (now() < end) {
      wait_slice(s);
      continue;
    } else
      status = EXT_PLEDGE_TIMEOUT;
    break;
  }
  drop(e);
  pthread_mutex_unlock(&s->mu);
  if (n) {
    out->data = malloc(n->len + 1);
    if (out->data) {
      memcpy(out->data, n->json, n->len);
      out->data[n->len] = 0;
      out->len = n->len;
    } else
      status = EXT_PLEDGE_NOMEM;
    free(n);
  }
  return status;
}
int ext_pledge_event_stream_stopping(const ext_pledge_event_stream *e) {
  if (!e)
    return 0;
  pthread_mutex_lock(&e->set->mu);
  int stopping = e->stopping;
  pthread_mutex_unlock(&e->set->mu);
  return stopping;
}
ext_pledge_status ext_pledge_event_stream_finish(ext_pledge_event_stream *e, const char *code,
                                                 const char *message) {
  if (!message)
    message = "";
  if (!e || (code && (!*code || strlen(code) > 64 || strlen(message) > 4096)))
    return EXT_PLEDGE_INVALID;
  ext_pledge_event_streams *s = e->set;
  ext_pledge_status status = EXT_PLEDGE_OK;
  pthread_mutex_lock(&s->mu);
  e->users++;
  if (e->state != RUNNING)
    status = EXT_PLEDGE_CLOSED;
  else if (code)
    status = set_error(e, code, message);
  if (!status) {
    e->state = code ? FAILED : e->stopping ? STOPPED : DONE;
    signal_ready(e);
    e->finished = 1;
  }
  drop(e);
  pthread_mutex_unlock(&s->mu);
  return status;
}

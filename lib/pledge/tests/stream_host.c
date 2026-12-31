/* The described stream object, the host's side of ext.stream/v2, over the engine's own addon side.
 * The guest runs in this process behind the "events" backend: a thread answers each call one at a
 * time, as a process guest does, so a case can lose an answer, break the contract, keep a signal
 * back, or carry the same streams over to a new session. */
#define _POSIX_C_SOURCE 200809L
#include "ext_pledge_stream.h"
#include "progress.h"
#include "sync.h"
#include "wire.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define CHECK(ok, ...)                                                         \
  do {                                                                         \
    if (!(ok)) {                                                               \
      fprintf(stderr, __VA_ARGS__);                                            \
      fprintf(stderr, " (%s:%d)\n", __FILE__, __LINE__);                       \
      exit(1);                                                                 \
    }                                                                          \
  } while (0)
#define OPS "\"operations\":[{\"name\":\"open\"},{\"name\":\"read\"},{\"name\":\"send\"},{\"name\":\"stop\"},{\"name\":\"close\"}]"
#define DESCRIPTOR(reverse)                                                    \
  "{\"apiVersion\":\"ext.io.pc/v1\",\"identity\":{\"id\":\"stream/guest\",\"revision\":\"r1\"}," \
  "\"contracts\":[{\"name\":\"ext.stream\",\"version\":\"v2\"," OPS "}]" reverse "}"
#define SIGNALS ",\"reverse\":[{\"name\":\"ext.stream.signal\",\"version\":\"v2\",\"operations\":[{\"name\":\"ready\"}]}]"

static int64_t ms(void) { return ext_mono_ns() / 1000000; }
static void pause_ms(long n) {
  struct timespec t = {n / 1000, (n % 1000) * 1000000};
  nanosleep(&t, NULL);
}
static char *call(uint64_t h, const char *op, const char *in, ext_pledge_status want) {
  char *out = NULL;
  size_t n = 0;
  ext_pledge_status s = ext_pledge_call(h, op, in, in ? strlen(in) : 0, &out, &n);
  CHECK(s == want, "%s %s: %s, not %s", op, in ? in : "", ext_pledge_code_name(s), ext_pledge_code_name(want));
  return out;
}
static void expect(uint64_t h, const char *op, const char *in, const char *want) {
  char *out = call(h, op, in, EXT_PLEDGE_OK);
  CHECK(!strcmp(out, want), "%s %s: %s, not %s", op, in ? in : "", out, want);
  ext_pledge_free(out);
}
static void refuse(uint64_t h, const char *op, const char *in, ext_pledge_status want) {
  CHECK(!call(h, op, in, want), "%s: output with a failure", op);
}
static uint64_t opened(const char *config, ext_pledge_status want) {
  uint64_t h = 0;
  ext_pledge_status s = ext_pledge_open(config, strlen(config), &h);
  CHECK(s == want, "open %s: %s, not %s", config, ext_pledge_code_name(s), ext_pledge_code_name(want));
  return h;
}

/* The addon: its streams live as long as this, over any number of sessions. */
enum { ANSWER, LOSE, FAIL, FAKE, REFUSE };
typedef struct {
  ext_pledge_event_streams *set;
  ext_pledge_event_stream *stream; /* the last one opened */
  atomic_ullong host;              /* the session signals go to */
  atomic_int mute, signals, longest_wait, calls;
  atomic_int hasty; /* a read never waits here */
  atomic_int next;  /* what becomes of the next call, after the addon took it */
  const char *fake; /* the payload of a FAKE one, the error of a REFUSE */
} addon;
static ext_pledge_status start_work(void *user, const ext_pledge_call_options *o, const uint8_t *p, size_t n,
                                    ext_pledge_event_stream *e, void **work) {
  (void)o, (void)p, (void)n, (void)work;
  ((addon *)user)->stream = e;
  return EXT_PLEDGE_OK;
}
static void signal_ready(void *user, const char *id) {
  addon *a = user;
  char frame[512];
  int n = atomic_fetch_add(&a->signals, 1);
  if (atomic_load(&a->mute))
    return;
  snprintf(frame, sizeof frame,
           "{\"frame\":{\"frame\":\"reverse_request\",\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"s%d\",\"contract\":"
           "{\"name\":\"ext.stream.signal\",\"version\":\"v2\"},\"operation\":\"ready\",\"deadline\":"
           "\"2099-01-01T00:00:00Z\",\"payload\":{\"id\":\"%s\"}}}",
           n, id);
  char *out = NULL;
  size_t len;
  ext_pledge_status s = ext_pledge_call(atomic_load(&a->host), "backend_reverse", frame, strlen(frame), &out, &len);
  CHECK(s != EXT_PLEDGE_OK || !strstr(out, "\"error\""), "ready was refused: %s", out);
  ext_pledge_free(out);
}
static addon *addon_new(void) {
  addon *a = calloc(1, sizeof *a);
  ext_pledge_event_stream_options o = {0};
  o.struct_size = sizeof o;
  o.capacity = 4;
  o.max_items = 100;
  o.max_inputs = 2;
  o.lifetime = "process";
  o.user = a;
  o.open = start_work;
  o.ready = signal_ready;
  CHECK(a && !ext_pledge_event_streams_create(&o, &a->set), "create the addon's streams");
  return a;
}
static void addon_free(addon *a) {
  CHECK(!ext_pledge_event_streams_close(a->set) && !ext_pledge_event_streams_destroy(a->set), "a stream is left");
  free(a);
}
static void put(addon *a, const char *json) {
  CHECK(!ext_pledge_event_stream_write(a->stream, (const uint8_t *)json, strlen(json), 0), "write %s", json);
}

/* One session with it. */
typedef struct {
  addon *a;
  uint64_t host;
  const char *descriptor;
  pthread_t thread;
  int others; /* events that are not the backend's */
} session;
static void *serve(void *arg) {
  session *s = arg;
  for (;;) {
    char *events = NULL;
    size_t n;
    static const char next[] = "{\"timeout_ms\":1000,\"max\":1}";
    if (ext_pledge_call(s->host, "events", next, sizeof next - 1, &events, &n))
      return NULL;
    yyjson_doc *doc = ext_parse((const uint8_t *)events, n);
    yyjson_val *event = yyjson_arr_get_first(yyjson_doc_get_root(doc)), *data = yyjson_obj_get(event, "data");
    const char *kind = yyjson_get_str(yyjson_obj_get(event, "kind"));
    size_t size = 1 << 21;
    char *answer = malloc(size);
    int len = 0;
    long long ticket = 0;
    int64_t t;
    if (event && ext_int64(yyjson_obj_get(event, "ticket"), &t))
      ticket = (long long)t;
    if (!kind) {
    } else if (!strcmp(kind, "backend_connect"))
      len = snprintf(answer, size, "{\"ticket\":%lld,\"payload\":%s}", ticket, s->descriptor);
    else if (!strcmp(kind, "backend_invoke")) {
      yyjson_val *payload = yyjson_obj_get(data, "payload");
      const char *op = yyjson_get_str(yyjson_obj_get(data, "operation")), *id = yyjson_get_str(yyjson_obj_get(data, "id"));
      int64_t wait = 0;
      ext_int64(yyjson_obj_get(payload, "wait_ms"), &wait);
      if (wait > atomic_load(&s->a->longest_wait))
        atomic_store(&s->a->longest_wait, (int)wait);
      atomic_fetch_add(&s->a->calls, 1);
      size_t pn;
      char *json = yyjson_val_write(payload, 0, &pn), *waits = strstr(json, "\"wait_ms\":");
      if (waits && atomic_load(&s->a->hasty))
        pn = (size_t)(waits - json) + (size_t)sprintf(waits, "\"wait_ms\":0}");
      ext_pledge_call_options o = {sizeof o, 10000, NULL, NULL};
      ext_pledge_buffer out;
      ext_pledge_status status =
          ext_pledge_event_streams_call(s->a->set, (const uint8_t *)"host", 4, op, (const uint8_t *)json, pn, &o, &out);
      free(json);
      int fate = atomic_exchange(&s->a->next, ANSWER);
      if (fate == LOSE)
        len = snprintf(answer, size, "{\"ticket\":%lld,\"error\":{\"code\":\"operation_failed\",\"message\":\"lost\"}}", ticket);
      else if (fate == REFUSE)
        len = snprintf(answer, size, "{\"ticket\":%lld,\"payload\":{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"%s\",\"error\":%s}}",
                       ticket, id, s->a->fake);
      else if (fate == FAIL || status)
        len = snprintf(answer, size,
                       "{\"ticket\":%lld,\"payload\":{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"%s\",\"error\":{\"code\":\"%s\","
                       "\"message\":\"no\"}}}",
                       ticket, id, fate == FAIL ? "operation_failed" : ext_pledge_event_stream_error(status));
      else
        len = snprintf(answer, size, "{\"ticket\":%lld,\"payload\":{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"%s\",\"payload\":%.*s}}",
                       ticket, id, fate == FAKE ? (int)strlen(s->a->fake) : (int)out.len,
                       fate == FAKE ? s->a->fake : (const char *)out.data);
      ext_pledge_buffer_free(&out);
    } else if (strcmp(kind, "backend_close"))
      s->others++;
    if (len) {
      char *none = NULL;
      ext_pledge_call(s->host, "answer", answer, (size_t)len, &none, &n);
      ext_pledge_free(none);
    }
    free(answer);
    yyjson_doc_free(doc);
    ext_pledge_free(events);
  }
}
/* What the host is offered: no signal, the signal with services, or the signal alone. */
enum { SILENT, SERVICES, ALONE };
static session *connect_to(addon *a, int signals) {
  session *s = calloc(1, sizeof *s);
  char config[2048];
  s->a = a;
  s->descriptor = signals ? DESCRIPTOR(SIGNALS) : DESCRIPTOR("");
  snprintf(config, sizeof config,
           "{\"object\":\"host\",\"descriptor\":%s,\"backend\":{\"kind\":\"events\"},\"verify\":\"allow\",\"authorize\":"
           "\"allow\"%s}",
           s->descriptor, signals == SERVICES ? ",\"services\":{}" : "");
  s->host = opened(config, EXT_PLEDGE_OK);
  atomic_store(&a->host, s->host);
  atomic_store(&a->mute, !signals); /* a guest signals only what it declared */
  CHECK(!pthread_create(&s->thread, NULL, serve, s), "thread");
  ext_pledge_free(call(s->host, "start", "{\"timeout_ms\":5000}", EXT_PLEDGE_OK));
  return s;
}
static void disconnect(session *s) {
  ext_pledge_status closed = ext_pledge_close(s->host);
  CHECK(!closed || closed == EXT_PLEDGE_NOT_FOUND, "close the host");
  pthread_join(s->thread, NULL);
  CHECK(!s->others, "%d events a binding would have had to answer", s->others);
  free(s);
}
static uint64_t stream_on(session *s, const char *more) {
  char config[512];
  snprintf(config, sizeof config, "{\"object\":\"stream\",\"host\":%llu,%s}", (unsigned long long)s->host, more);
  uint64_t h = opened(config, EXT_PLEDGE_OK);
  ext_pledge_free(call(h, "start", NULL, EXT_PLEDGE_OK));
  return h;
}
static void close_handle(uint64_t h) { CHECK(!ext_pledge_close(h), "close a stream"); }

/* Everything arrives, in order, from a writer that is ahead of its limit. */
#define COUNT 3000
static void *write_all(void *arg) {
  addon *a = arg;
  char json[16];
  for (int i = 1; i <= COUNT; i++) {
    int n = snprintf(json, sizeof json, "%d", i);
    CHECK(!ext_pledge_event_stream_write(a->stream, (const uint8_t *)json, (size_t)n, EXT_PLEDGE_EVENT_WAIT_FOREVER), "write");
    if (i % 1000 == 0)
      pause_ms(20); /* let the host catch up, so it waits for a signal */
  }
  CHECK(!ext_pledge_event_stream_finish(a->stream, NULL, NULL), "finish");
  return NULL;
}
static void reads_all(int signals) {
  addon *a = addon_new();
  session *s = connect_to(a, signals);
  uint64_t h = stream_on(s, "\"parameters\":{\"n\":1}");
  pthread_t writer;
  CHECK(!pthread_create(&writer, NULL, write_all, a), "thread");
  long long seen = 0;
  int done = 0;
  int64_t began = ms();
  while (!done) {
    char *out = call(h, "read", "{\"timeout_ms\":4000,\"limit\":70}", EXT_PLEDGE_OK), ack[40];
    yyjson_doc *doc = ext_parse((const uint8_t *)out, strlen(out));
    yyjson_val *root = yyjson_doc_get_root(doc), *item;
    size_t i, n;
    yyjson_arr_foreach(yyjson_obj_get(root, "items"), i, n, item) {
      int64_t seq, value;
      CHECK(ext_int64(yyjson_obj_get(item, "seq"), &seq) && ext_int64(yyjson_obj_get(item, "value"), &value) &&
                seq == ++seen && value == seen,
            "item %lld of %s", seen, out);
    }
    done = yyjson_equals_str(yyjson_obj_get(root, "state"), "done");
    snprintf(ack, sizeof ack, "{\"seq\":%lld}", seen);
    ext_pledge_free(call(h, "ack", ack, EXT_PLEDGE_OK));
    yyjson_doc_free(doc);
    ext_pledge_free(out);
  }
  CHECK(seen == COUNT, "%lld items", seen);
  CHECK(ms() - began < 4000, "reads waited for the timer, not for the items: %d ms", (int)(ms() - began));
  pthread_join(writer, NULL);
  CHECK(signals ? !atomic_load(&a->longest_wait) : atomic_load(&a->longest_wait) > 0 && atomic_load(&a->longest_wait) <= 1000,
        "a read waited %d ms in the guest", atomic_load(&a->longest_wait));
  /* The end is known, so it is answered without the guest. */
  int calls = atomic_load(&a->calls);
  expect(h, "read", NULL, "{\"items\":[],\"state\":\"done\"}");
  CHECK(atomic_load(&a->calls) == calls, "a read after the end asked the guest");
  expect(h, "close", NULL, "null");
  close_handle(h);
  disconnect(s);
  addon_free(a);
}

/* A read that waits holds up neither input nor a stop, and wakes for what they cause. */
typedef struct {
  uint64_t h;
  const char *in;
  ext_pledge_status status;
  char *out;
  int64_t took;
} waiting;
static void *read_on(void *arg) {
  waiting *w = arg;
  size_t n;
  int64_t began = ms();
  w->status = ext_pledge_call(w->h, "read", w->in, strlen(w->in), &w->out, &n);
  w->took = ms() - began;
  return NULL;
}
static void both_ways(void) {
  addon *a = addon_new();
  session *s = connect_to(a, 1);
  uint64_t h = stream_on(s, "\"parameters\":null");
  waiting w = {h, "{\"timeout_ms\":20000}", 0, NULL, 0};
  pthread_t t;
  CHECK(!pthread_create(&t, NULL, read_on, &w), "thread");
  pause_ms(50);
  int64_t began = ms();
  char *at = call(h, "send", "{\"value\":{\"key\":\"y\"}}", EXT_PLEDGE_OK);
  CHECK(strstr(at, "\"lifetime\":\"process\",\"after\":0,\"ack\":0,\"input\":1"), "position %s", at);
  ext_pledge_free(at);
  ext_pledge_free(call(h, "send", "{\"value\":2}", EXT_PLEDGE_OK));
  refuse(h, "send", "{\"value\":3}", EXT_PLEDGE_CAPACITY);
  ext_pledge_buffer input;
  CHECK(!ext_pledge_event_stream_input(a->stream, 0, &input) && !strcmp((char *)input.data, "{\"key\":\"y\"}"), "input");
  ext_pledge_buffer_free(&input);
  ext_pledge_free(call(h, "send", "{\"value\":3}", EXT_PLEDGE_OK));
  expect(h, "stop", NULL, "null");
  CHECK(ext_pledge_event_stream_stopping(a->stream), "the work was not asked to stop");
  CHECK(ms() - began < 1000, "a waiting read held up the calls: %d ms", (int)(ms() - began));
  put(a, "\"bye\"");
  pthread_join(t, NULL);
  CHECK(!w.status && !strcmp(w.out, "{\"items\":[{\"seq\":1,\"value\":\"bye\"}],\"state\":\"running\"}"), "read %s", w.out);
  CHECK(w.took < 5000, "the signal did not wake the read: %d ms", (int)w.took);
  ext_pledge_free(w.out);
  CHECK(!ext_pledge_event_stream_finish(a->stream, "exit", "status 2"), "finish");
  expect(h, "read", NULL, "{\"items\":[],\"state\":\"failed\",\"error\":{\"code\":\"exit\",\"message\":\"status 2\"}}");
  expect(h, "read", NULL, "{\"items\":[],\"state\":\"failed\",\"error\":{\"code\":\"exit\",\"message\":\"status 2\"}}");
  refuse(h, "send", "{\"value\":4}", EXT_PLEDGE_SEQUENCE);
  close_handle(h);
  disconnect(s);
  addon_free(a);
}

/* Inputs go in while the signals for what they cause come back: neither waits for the other. */
#define ECHOES 2000
static void *echo_all(void *arg) {
  addon *a = arg;
  ext_pledge_buffer input;
  while (!ext_pledge_event_stream_input(a->stream, EXT_PLEDGE_EVENT_WAIT_FOREVER, &input)) {
    put(a, (const char *)input.data);
    ext_pledge_buffer_free(&input);
  }
  CHECK(!ext_pledge_event_stream_finish(a->stream, NULL, NULL), "finish");
  return NULL;
}
static void *read_echoes(void *arg) {
  uint64_t h = *(uint64_t *)arg;
  for (int seen = 0; seen < ECHOES;) {
    char *out = call(h, "read", "{\"timeout_ms\":20000}", EXT_PLEDGE_OK), ack[40];
    for (char *at = out; (at = strstr(at, "\"seq\":")); at++)
      seen++;
    ext_pledge_free(out);
    snprintf(ack, sizeof ack, "{\"seq\":%d}", seen);
    ext_pledge_free(call(h, "ack", ack, EXT_PLEDGE_OK));
  }
  return NULL;
}
static void echoes(void) {
  addon *a = addon_new();
  session *s = connect_to(a, 1);
  uint64_t h = stream_on(s, "\"parameters\":null,\"poll_ms\":60000");
  pthread_t work, reader;
  CHECK(!pthread_create(&work, NULL, echo_all, a) && !pthread_create(&reader, NULL, read_echoes, &h), "thread");
  for (int sent = 0; sent < ECHOES;) {
    char *out = NULL;
    size_t n;
    ext_pledge_status status = ext_pledge_call(h, "send", "{\"value\":1}", 11, &out, &n);
    ext_pledge_free(out);
    CHECK(!status || status == EXT_PLEDGE_CAPACITY, "send: %s", ext_pledge_code_name(status));
    if (status)
      pause_ms(1); /* the work has as many as it takes */
    else
      sent++;
  }
  pthread_join(reader, NULL);
  expect(h, "stop", NULL, "null");
  pthread_join(work, NULL);
  close_handle(h);
  disconnect(s);
  addon_free(a);
}

/* A signal is only a hint: the timer finds what a lost one would have told. A
 * read with nothing to read ends on time, and one can be canceled. */
static void timers(void) {
  addon *a = addon_new();
  session *s = connect_to(a, 1);
  uint64_t h = stream_on(s, "\"parameters\":{},\"poll_ms\":100");
  int64_t began = ms();
  expect(h, "read", "{\"timeout_ms\":30}", "{\"items\":[],\"state\":\"running\"}");
  CHECK(ms() - began >= 30 && ms() - began < 1000, "a read of 30 ms took %d", (int)(ms() - began));
  atomic_store(&a->mute, 1);
  waiting w = {h, "{\"timeout_ms\":20000}", 0, NULL, 0};
  pthread_t t;
  CHECK(!pthread_create(&t, NULL, read_on, &w), "thread");
  pause_ms(20);
  put(a, "1");
  pthread_join(t, NULL);
  CHECK(!w.status && strstr(w.out, "\"seq\":1") && w.took < 5000 && atomic_load(&a->signals) == 1, "read %s", w.out);
  ext_pledge_free(w.out);
  ext_pledge_free(call(h, "submit", "{\"op\":\"read\",\"input\":{\"timeout_ms\":20000}}", EXT_PLEDGE_OK));
  pause_ms(20);
  ext_pledge_free(call(h, "cancel", "{\"id\":1}", EXT_PLEDGE_OK));
  char *results = call(h, "results", "{\"timeout_ms\":5000}", EXT_PLEDGE_OK);
  CHECK(strstr(results, "\"code\":\"canceled\""), "results %s", results);
  ext_pledge_free(results);
  expect(s->host, "state", NULL, "\"ready\""); /* a read given up does not end the session */
  /* Closing the stream's handle, or its host, ends a waiting read. */
  w.out = NULL;
  CHECK(!pthread_create(&t, NULL, read_on, &w), "thread");
  pause_ms(20);
  close_handle(h);
  pthread_join(t, NULL);
  CHECK(w.status == EXT_PLEDGE_CLOSED && w.took < 5000, "read %s", ext_pledge_code_name(w.status));
  ext_pledge_event_stream *first = a->stream;
  w.h = stream_on(s, "\"parameters\":{}");
  CHECK(!pthread_create(&t, NULL, read_on, &w), "thread");
  pause_ms(20);
  CHECK(!ext_pledge_close(s->host), "close the host");
  pthread_join(t, NULL);
  CHECK(w.status == EXT_PLEDGE_CLOSED && w.took < 5000, "read %s", ext_pledge_code_name(w.status));
  close_handle(w.h);
  disconnect(s);
  /* Both streams' writers end now. */
  CHECK(!ext_pledge_event_stream_finish(first, NULL, NULL), "finish");
  CHECK(!ext_pledge_event_stream_finish(a->stream, NULL, NULL), "finish");
  addon_free(a);
}

/* A lost answer and a lost session: nothing is missed and nothing done twice. */
static void resumes(void) {
  addon *a = addon_new();
  session *s = connect_to(a, 1);
  uint64_t h = stream_on(s, "\"parameters\":{}");
  /* The guest took an input and answered nothing useful: the session goes on. */
  atomic_store(&a->next, FAIL);
  refuse(h, "send", "{\"value\":\"one\"}", EXT_PLEDGE_IO);
  ext_pledge_free(call(h, "send", "{\"value\":\"one\"}", EXT_PLEDGE_OK));
  atomic_store(&a->next, FAIL);
  refuse(h, "send", "{\"value\":\"two\"}", EXT_PLEDGE_IO);
  for (int i = 0; i < 2; i++) {
    ext_pledge_buffer input;
    CHECK(!ext_pledge_event_stream_input(a->stream, 0, &input) && !strcmp((char *)input.data, i ? "\"two\"" : "\"one\""),
          "input %d", i);
    ext_pledge_buffer_free(&input);
  }
  char *at = call(h, "send", "{\"value\":\"three\"}", EXT_PLEDGE_OK); /* after "two", which is not sent anew */
  CHECK(strstr(at, "\"input\":3"), "position %s", at);
  ext_pledge_free(at);
  ext_pledge_buffer input;
  CHECK(!ext_pledge_event_stream_input(a->stream, 0, &input) && !strcmp((char *)input.data, "\"three\""), "input");
  ext_pledge_buffer_free(&input);
  CHECK(ext_pledge_event_stream_input(a->stream, 0, &input) == EXT_PLEDGE_TIMEOUT, "an input came twice");

  put(a, "1");
  put(a, "2");
  put(a, "3");
  expect(h, "read", "{\"limit\":1}", "{\"items\":[{\"seq\":1,\"value\":1}],\"state\":\"running\"}");
  ext_pledge_free(call(h, "ack", "{\"seq\":1}", EXT_PLEDGE_OK));
  atomic_store(&a->next, LOSE);
  char *lost = NULL;
  size_t n;
  CHECK(ext_pledge_call(h, "read", NULL, 0, &lost, &n) && !lost, "a lost answer was read");
  at = call(h, "position", NULL, EXT_PLEDGE_OK);
  char id[49], more[160], want[200];
  snprintf(id, sizeof id, "%s", ext_pledge_event_stream_id(a->stream));
  snprintf(want, sizeof want, "{\"id\":\"%s\",\"lifetime\":\"process\",\"after\":1,\"ack\":1,\"input\":3}", id);
  CHECK(!strcmp(at, want), "position %s", at);
  ext_pledge_free(at);
  close_handle(h);
  disconnect(s);

  s = connect_to(a, 1);
  snprintf(more, sizeof more, "\"id\":\"%s\",\"after\":1,\"input\":3", id);
  h = stream_on(s, more);
  expect(h, "read", NULL, "{\"items\":[{\"seq\":2,\"value\":2},{\"seq\":3,\"value\":3}],\"state\":\"running\"}");
  at = call(h, "send", "{\"value\":\"four\"}", EXT_PLEDGE_OK);
  CHECK(strstr(at, "\"lifetime\":null") && strstr(at, "\"input\":4"), "position %s", at);
  ext_pledge_free(at);
  close_handle(h);
  /* Going back behind what was acknowledged is a refusal, never a gap. */
  snprintf(more, sizeof more, "\"id\":\"%s\",\"after\":0", id);
  h = stream_on(s, more);
  refuse(h, "read", NULL, EXT_PLEDGE_SEQUENCE);
  expect(h, "close", NULL, "null");
  refuse(h, "read", NULL, EXT_PLEDGE_NOT_FOUND);
  close_handle(h);
  CHECK(!ext_pledge_event_stream_finish(a->stream, NULL, NULL), "finish");
  disconnect(s);
  addon_free(a);
}

/* What the addon says when it refuses to open is passed on whole, whether or not the code is one of the
 * contract's, and the stream can be started again. */
static void refusals(void) {
  static const char *const errors[] = {"{\"code\":\"example/not_started\",\"message\":\"no such \\\"thing\\\"\"}",
                                       "{\"code\":\"busy\",\"message\":\"later\",\"retryAfterMilliseconds\":250}"};
  addon *a = addon_new();
  session *s = connect_to(a, 1);
  char config[256], want[256];
  snprintf(config, sizeof config, "{\"object\":\"stream\",\"host\":%llu,\"parameters\":1}", (unsigned long long)s->host);
  uint64_t h = opened(config, EXT_PLEDGE_OK);
  for (size_t i = 0; i < sizeof errors / sizeof errors[0]; i++) {
    a->fake = errors[i];
    atomic_store(&a->next, REFUSE);
    snprintf(want, sizeof want, "{\"error\":%s}", errors[i]);
    expect(h, "start", NULL, want);
    refuse(h, "read", NULL, EXT_PLEDGE_INVALID);
    /* The addon here opened it all the same. */
    CHECK(!ext_pledge_event_stream_finish(a->stream, NULL, NULL), "finish");
  }
  atomic_store(&a->next, LOSE);
  refuse(h, "start", NULL, EXT_PLEDGE_IO);
  CHECK(!ext_pledge_event_stream_finish(a->stream, NULL, NULL), "finish");
  close_handle(h);
  disconnect(s);
  addon_free(a);
}

/* What breaks the contract is not passed on, and does not move the position. */
static void violations(void) {
  static const char *const batches[] = {
      "{\"items\":[{\"seq\":2,\"value\":1}],\"state\":\"running\"}",
      "{\"items\":[{\"seq\":1,\"value\":1},{\"seq\":3,\"value\":1}],\"state\":\"running\"}",
      "{\"items\":[{\"seq\":1}],\"state\":\"running\"}",
      "{\"items\":[{\"seq\":1,\"value\":1},{\"seq\":2,\"value\":1},{\"seq\":3,\"value\":1}],\"state\":\"running\"}",
      "{\"items\":[],\"state\":\"paused\"}",
      "{\"items\":[],\"state\":\"failed\"}",
      "{\"items\":[],\"state\":\"done\",\"error\":{\"code\":\"x\"}}",
      "{\"items\":[],\"state\":\"running\",\"more\":true}",
      "{\"state\":\"running\"}",
      "[]"};
  addon *a = addon_new();
  session *s = connect_to(a, 1);
  uint64_t h = stream_on(s, "\"parameters\":{}");
  put(a, "7");
  for (size_t i = 0; i < sizeof batches / sizeof batches[0]; i++) {
    a->fake = batches[i];
    atomic_store(&a->next, FAKE);
    refuse(h, "read", "{\"limit\":2}", EXT_PLEDGE_PROTOCOL);
  }
  expect(h, "read", "{\"limit\":2}", "{\"items\":[{\"seq\":1,\"value\":7}],\"state\":\"running\"}");
  char config[512];
#define TRY(want, ...)                                                         \
  (snprintf(config, sizeof config, __VA_ARGS__), opened(config, want))
  unsigned long long host = s->host;
  TRY(EXT_PLEDGE_INVALID, "{\"object\":\"stream\",\"host\":%llu}", host);
  TRY(EXT_PLEDGE_INVALID, "{\"object\":\"stream\",\"host\":%llu,\"parameters\":1,\"id\":\"a\"}", host);
  TRY(EXT_PLEDGE_INVALID, "{\"object\":\"stream\",\"host\":%llu,\"parameters\":1,\"after\":1}", host);
  TRY(EXT_PLEDGE_INVALID, "{\"object\":\"stream\",\"host\":%llu,\"id\":\"\"}", host);
  TRY(EXT_PLEDGE_INVALID, "{\"object\":\"stream\",\"host\":%llu,\"id\":\"a\",\"after\":-1}", host);
  TRY(EXT_PLEDGE_INVALID, "{\"object\":\"stream\",\"host\":%llu,\"parameters\":1,\"call_timeout_ms\":1000}", host);
  TRY(EXT_PLEDGE_INVALID, "{\"object\":\"stream\",\"parameters\":1}");
  TRY(EXT_PLEDGE_NOT_FOUND, "{\"object\":\"stream\",\"host\":999999,\"parameters\":1}");
  uint64_t registry = opened("{\"object\":\"registry\"}", EXT_PLEDGE_OK);
  TRY(EXT_PLEDGE_INVALID, "{\"object\":\"stream\",\"host\":%llu,\"parameters\":1}", (unsigned long long)registry);
  CHECK(!ext_pledge_close(registry), "close the registry");
  uint64_t early = TRY(EXT_PLEDGE_OK, "{\"object\":\"stream\",\"host\":%llu,\"parameters\":1}", host);
  refuse(early, "read", NULL, EXT_PLEDGE_INVALID);
  expect(early, "position", NULL, "{\"id\":null,\"lifetime\":null,\"after\":0,\"ack\":0,\"input\":0}");
  close_handle(early);
  refuse(h, "ack", "{\"seq\":2}", EXT_PLEDGE_INVALID);
  refuse(h, "ack", NULL, EXT_PLEDGE_INVALID);
  refuse(h, "read", "{\"limit\":257}", EXT_PLEDGE_INVALID);
  refuse(h, "send", NULL, EXT_PLEDGE_INVALID);
  refuse(h, "rewind", NULL, EXT_PLEDGE_UNSUPPORTED);
  CHECK(!ext_pledge_event_stream_finish(a->stream, NULL, NULL), "finish");
  close_handle(h);
  disconnect(s);
  addon_free(a);
}

/* A stream over a host the application made itself, whose backend is this process. */
typedef struct {
  ext_pledge_event_streams *set;
  ext_pledge_event_stream *stream;
  ext_pledge_host *host;
  atomic_int refused, longest_wait;
} own_guest;
static ext_pledge_status own_open(void *user, const ext_pledge_call_options *o, const uint8_t *p, size_t n,
                                  ext_pledge_event_stream *e, void **work) {
  (void)o, (void)p, (void)n, (void)work;
  ((own_guest *)user)->stream = e;
  return EXT_PLEDGE_OK;
}
static void own_ready(void *user, const char *id) {
  own_guest *g = user;
  char frame[400];
  int n = snprintf(frame, sizeof frame,
                   "{\"frame\":\"reverse_request\",\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"s\",\"contract\":{\"name\":"
                   "\"ext.stream.signal\",\"version\":\"v2\"},\"operation\":\"ready\",\"deadline\":\"2099-01-01T00:00:00Z\","
                   "\"payload\":{\"id\":\"%s\"}}",
                   id);
  ext_pledge_reverse_ticket *ticket;
  ext_pledge_buffer answer;
  if (ext_pledge_host_backend_reverse_admit(g->host, (const uint8_t *)frame, (size_t)n, &ticket, &answer) || ticket ||
      !answer.data || !strstr((const char *)answer.data, "\"payload\":{}"))
    atomic_store(&g->refused, 1);
  ext_pledge_buffer_free(&answer);
}
static ext_pledge_status own_connect(void *user, const ext_pledge_call_options *o, ext_pledge_emit emit, void *context) {
  (void)user, (void)o;
  static const char d[] = DESCRIPTOR(SIGNALS);
  return emit(context, (const uint8_t *)d, sizeof d - 1);
}
static ext_pledge_status own_invoke(void *user, const uint8_t *request, size_t len, const ext_pledge_call_options *o,
                                    ext_pledge_emit emit, void *context) {
  own_guest *g = user;
  yyjson_doc *doc = ext_parse(request, len);
  yyjson_val *root = yyjson_doc_get_root(doc), *payload = yyjson_obj_get(root, "payload");
  int64_t wait = 0;
  size_t n;
  ext_int64(yyjson_obj_get(payload, "wait_ms"), &wait);
  if (wait > atomic_load(&g->longest_wait))
    atomic_store(&g->longest_wait, (int)wait);
  char *json = yyjson_val_write(payload, 0, &n), answer[1024];
  ext_pledge_buffer out;
  ext_pledge_status s = ext_pledge_event_streams_call(g->set, (const uint8_t *)"host", 4, yyjson_get_str(yyjson_obj_get(root, "operation")),
                                                      (const uint8_t *)json, n, o, &out);
  if (!s) {
    int size = snprintf(answer, sizeof answer, "{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"%s\",\"payload\":%.*s}",
                        yyjson_get_str(yyjson_obj_get(root, "id")), (int)out.len, (const char *)out.data);
    s = emit(context, (const uint8_t *)answer, (size_t)size);
  }
  ext_pledge_buffer_free(&out);
  free(json);
  yyjson_doc_free(doc);
  return s;
}
static void own_none(void *user) { (void)user; }
static int32_t own_allow(void *user, const uint8_t *json, size_t len) { return (void)user, (void)json, (void)len, 0; }
static void *own_late(void *arg) {
  own_guest *g = arg;
  pause_ms(200);
  CHECK(!ext_pledge_event_stream_write(g->stream, (const uint8_t *)"7", 1, 0), "write");
  CHECK(!ext_pledge_event_stream_finish(g->stream, NULL, NULL), "finish");
  return NULL;
}
static void own_host(void) {
  static const char d[] = DESCRIPTOR(SIGNALS);
  own_guest g = {0};
  ext_pledge_event_stream_options o = {0};
  o.struct_size = sizeof o, o.capacity = 1, o.user = &g, o.open = own_open, o.ready = own_ready;
  CHECK(!ext_pledge_event_streams_create(&o, &g.set), "streams");
  ext_pledge_backend_extension_context b = {sizeof b, EXT_PLEDGE_BACKEND_FRAMES, &g, own_connect, own_invoke, own_none, own_none, NULL};
  ext_pledge_backend_options backend = {sizeof backend, EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT, &b, sizeof b};
  ext_pledge_host_options h = {EXT_PLEDGE_HOST_ABI_VERSION, sizeof h, (const uint8_t *)d, sizeof d - 1, own_allow, own_allow, NULL};
  CHECK(!ext_pledge_host_create(&h, &backend, &g.host), "create");
  uint64_t stream = 9;
#define OWN(config, want) \
  CHECK(ext_pledge_host_open_stream(g.host, config, strlen(config), &stream) == want, "open over a host: %s", config)
  OWN("{\"parameters\":1,\"host\":1}", EXT_PLEDGE_INVALID);
  OWN("[]", EXT_PLEDGE_INVALID);
  CHECK(!stream, "a handle with a failure");
  OWN("{\"parameters\":1}", EXT_PLEDGE_OK);
  ext_pledge_call_options start = {sizeof start, 5000, NULL, NULL};
  CHECK(!ext_pledge_host_start_with_options(g.host, &start), "start");
  ext_pledge_free(call(stream, "start", NULL, EXT_PLEDGE_OK));
  pthread_t late;
  CHECK(!pthread_create(&late, NULL, own_late, &g), "thread");
  int64_t began = ms();
  char *first = call(stream, "read", "{\"timeout_ms\":4000}", EXT_PLEDGE_OK);
  CHECK(strstr(first, "\"value\":7") && ms() - began < 3000, "read over a host: %s after %d ms", first, (int)(ms() - began));
  ext_pledge_free(first);
  pthread_join(late, NULL);
  CHECK(!atomic_load(&g.refused) && !atomic_load(&g.longest_wait), "the signal was refused, or a read waited in the guest");
  close_handle(stream);
  ext_pledge_host_destroy(g.host);
  CHECK(!ext_pledge_event_streams_close(g.set) && !ext_pledge_event_streams_destroy(g.set), "a stream is left");
}

/* A guest that cannot wait answers at once: it is asked again after a pause, not in a tight loop, and
 * at once when it took input. */
static void hasty(void) {
  addon *a = addon_new();
  atomic_store(&a->hasty, 1);
  session *s = connect_to(a, SILENT);
  uint64_t h = stream_on(s, "\"parameters\":null");
  int calls = atomic_load(&a->calls);
  expect(h, "read", "{\"timeout_ms\":600}", "{\"items\":[],\"state\":\"running\"}");
  calls = atomic_load(&a->calls) - calls;
  CHECK(calls >= 4 && calls <= 14, "%d calls in 600 ms", calls);
  waiting w = {h, "{\"timeout_ms\":20000}", 0, NULL, 0};
  pthread_t t;
  CHECK(!pthread_create(&t, NULL, read_on, &w), "thread");
  pause_ms(400);
  put(a, "1");
  ext_pledge_free(call(h, "send", "{\"value\":2}", EXT_PLEDGE_OK));
  pthread_join(t, NULL);
  CHECK(!w.status && w.took < 5000 && !strcmp(w.out, "{\"items\":[{\"seq\":1,\"value\":1}],\"state\":\"running\"}"),
        "a read of a hasty guest: %s after %d ms", w.out ? w.out : ext_pledge_code_name(w.status), (int)w.took);
  ext_pledge_free(w.out);
  expect(h, "close", NULL, "null");
  CHECK(!ext_pledge_event_stream_finish(a->stream, NULL, NULL), "finish");
  close_handle(h);
  disconnect(s);
  addon_free(a);
}

int main(void) {
  reads_all(SILENT);
  reads_all(SERVICES);
  reads_all(ALONE);
  own_host();
  both_ways();
  echoes();
  hasty();
  timers();
  resumes();
  refusals();
  violations();
  puts("described stream checks passed: order, signals, timers, resume and violations.");
  return 0;
}

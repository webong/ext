/* ext.stream/v2, the addon's side: the shared cases
 * (testdata/v1/stream-cases.json), then what a sequence of calls cannot show:
 * threads that wait, readers, bounds in bytes and when the work is released.
 * Usage: ext_event_streams_test <path to the cases> */
#define _POSIX_C_SOURCE 200809L
#include "ext_pledge_stream.h"
#include "sync.h"
#include "wire.h"
#include <assert.h>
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

typedef struct {
  ext_pledge_event_stream *opened; /* by the last open */
  atomic_int ready, stops, releases;
  ext_pledge_status refuse;
} work_log;
static ext_pledge_status start(void *user, const ext_pledge_call_options *o, const uint8_t *p, size_t n,
                               ext_pledge_event_stream *e, void **work) {
  work_log *log = user;
  (void)o;
  assert(p && n);
  log->opened = e;
  *work = log;
  return log->refuse;
}
static void on_stop(void *user, void *work) {
  assert(user == work);
  atomic_fetch_add(&((work_log *)user)->stops, 1);
}
static void on_release(void *user, void *work) {
  assert(user == work);
  atomic_fetch_add(&((work_log *)user)->releases, 1);
}
static void on_ready(void *user, const char *id) {
  assert(strlen(id) == 48);
  atomic_fetch_add(&((work_log *)user)->ready, 1);
}
static ext_pledge_event_stream_options defaults(work_log *log) {
  ext_pledge_event_stream_options o = {0};
  o.struct_size = sizeof(o);
  o.capacity = 8;
  o.user = log;
  o.open = start;
  o.stop = on_stop;
  o.release = on_release;
  o.ready = on_ready;
  return o;
}
static ext_pledge_status call(ext_pledge_event_streams *s, const char *scope, const char *op, const char *json,
                              size_t len, ext_pledge_buffer *out) {
  ext_pledge_call_options o = {sizeof(o), 10000, NULL, NULL};
  return ext_pledge_event_streams_call(s, (const uint8_t *)scope, strlen(scope), op, (const uint8_t *)json, len,
                                       &o, out);
}

/* The shared cases. */
typedef struct {
  char name[16], id[65];
  ext_pledge_event_stream *stream;
  int finished;
} named;
static named *lookup(named *all, size_t n, const char *name) {
  for (size_t i = 0; i < n; i++)
    if (!strcmp(all[i].name, name))
      return &all[i];
  return NULL;
}
static uint32_t option(yyjson_val *options, const char *name, uint32_t otherwise) {
  int64_t v;
  return ext_int64(yyjson_obj_get(options, name), &v) ? (uint32_t)v : otherwise;
}
static void run_step(ext_pledge_event_streams *s, work_log *log, yyjson_val *step, named *all, size_t *count,
                     const char *at) {
  const char *op = yyjson_get_str(yyjson_obj_get(step, "call"));
  const char *who = yyjson_get_str(yyjson_obj_get(step, "stream"));
  named *n = lookup(all, *count, who ? who : "id");
  yyjson_val *v;
  if (op) {
    /* "$name" is the id of the stream opened under that name. */
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *payload = yyjson_val_mut_copy(doc, yyjson_obj_get(step, "payload"));
    yyjson_mut_doc_set_root(doc, payload);
    const char *id = yyjson_mut_get_str(yyjson_mut_obj_get(payload, "id"));
    if (id && *id == '$') {
      named *named_stream = lookup(all, *count, id + 1);
      CHECK(named_stream, "%s: no stream %s", at, id);
      yyjson_mut_obj_put(payload, yyjson_mut_str(doc, "id"), yyjson_mut_str(doc, named_stream->id));
    }
    size_t len;
    char *json = yyjson_mut_write(doc, 0, &len);
    const char *scope = yyjson_get_str(yyjson_obj_get(step, "scope"));
    ext_pledge_buffer out;
    ext_pledge_status status = call(s, scope ? scope : "host", op, json, len, &out);
    const char *code = yyjson_get_str(yyjson_obj_get(step, "error"));
    if (code) {
      const char *got = ext_pledge_event_stream_error(status);
      CHECK(got && !strcmp(got, code), "%s: %s gave %s, not %s", at, op, ext_pledge_host_status_string(status), code);
      CHECK(!out.data, "%s: a failure with a response", at);
    } else {
      CHECK(!status, "%s: %s gave %s", at, op, ext_pledge_host_status_string(status));
      yyjson_doc *got = ext_parse(out.data, out.len);
      CHECK(got, "%s: %s answered no JSON", at, op);
      yyjson_val *root = yyjson_doc_get_root(got), *want = yyjson_obj_get(step, "response");
      if (!strcmp(op, "open")) {
        named *opened = &all[(*count)++];
        assert(*count <= 8);
        const char *as = yyjson_get_str(yyjson_obj_get(step, "as"));
        snprintf(opened->name, sizeof(opened->name), "%s", as ? as : "id");
        const char *given = yyjson_get_str(yyjson_obj_get(root, "id"));
        CHECK(given, "%s: open answered no id", at);
        snprintf(opened->id, sizeof(opened->id), "%s", given);
        opened->stream = log->opened;
        opened->finished = 0;
        CHECK(yyjson_obj_size(root) == 2 && strlen(opened->id) == 48 &&
                  !strcmp(opened->id, ext_pledge_event_stream_id(opened->stream)) &&
                  yyjson_equals(yyjson_obj_get(root, "lifetime"), yyjson_obj_get(want, "lifetime")),
              "%s: open answered %.*s", at, (int)out.len, (char *)out.data);
      } else
        CHECK(yyjson_equals(root, want), "%s: %s answered %.*s", at, op, (int)out.len, (char *)out.data);
      yyjson_doc_free(got);
      ext_pledge_buffer_free(&out);
    }
    free(json);
    yyjson_mut_doc_free(doc);
  } else if ((v = yyjson_obj_get(step, "write"))) {
    size_t len;
    char *json = yyjson_val_write(v, 0, &len);
    ext_pledge_status want = yyjson_get_bool(yyjson_obj_get(step, "full"))     ? EXT_PLEDGE_CAPACITY
                             : yyjson_get_bool(yyjson_obj_get(step, "closed")) ? EXT_PLEDGE_CLOSED
                                                                               : EXT_PLEDGE_OK;
    ext_pledge_status got = ext_pledge_event_stream_write(n->stream, (const uint8_t *)json, len, 0);
    CHECK(got == want, "%s: write gave %s", at, ext_pledge_host_status_string(got));
    free(json);
  } else if ((v = yyjson_obj_get(step, "finish"))) {
    n->finished = 1;
    assert(!ext_pledge_event_stream_finish(n->stream, yyjson_get_str(yyjson_obj_get(v, "code")),
                                           yyjson_get_str(yyjson_obj_get(v, "message"))));
  } else if ((v = yyjson_obj_get(step, "input"))) {
    ext_pledge_buffer out;
    ext_pledge_status got = ext_pledge_event_stream_input(n->stream, 0, &out);
    CHECK(!got, "%s: input gave %s", at, ext_pledge_host_status_string(got));
    yyjson_doc *doc = ext_parse(out.data, out.len);
    CHECK(yyjson_equals(yyjson_doc_get_root(doc), v), "%s: input is %s", at, (char *)out.data);
    yyjson_doc_free(doc);
    ext_pledge_buffer_free(&out);
  } else if (yyjson_obj_get(step, "input_empty")) {
    ext_pledge_buffer out;
    CHECK(ext_pledge_event_stream_input(n->stream, 0, &out) == EXT_PLEDGE_TIMEOUT, "%s: there is input", at);
  } else if ((v = yyjson_obj_get(step, "stopping"))) {
    CHECK(ext_pledge_event_stream_stopping(n->stream) == yyjson_get_bool(v), "%s: stopping", at);
  } else if ((v = yyjson_obj_get(step, "ready"))) {
    int64_t want;
    assert(ext_int64(v, &want));
    int got = atomic_exchange(&log->ready, 0);
    CHECK(got == want, "%s: %d signals", at, got);
  } else
    CHECK(0, "%s: an unknown step", at);
}
static void shared_cases(const char *path) {
  FILE *f = fopen(path, "rb");
  CHECK(f, "cannot open %s", path);
  assert(!fseek(f, 0, SEEK_END));
  long size = ftell(f);
  rewind(f);
  uint8_t *text = malloc((size_t)size);
  assert(text && fread(text, 1, (size_t)size, f) == (size_t)size);
  fclose(f);
  yyjson_doc *doc = ext_parse(text, (size_t)size);
  yyjson_val *cases = yyjson_obj_get(yyjson_doc_get_root(doc), "cases"), *c;
  CHECK(yyjson_arr_size(cases) > 0, "no cases in %s", path);
  size_t i, count;
  yyjson_arr_foreach(cases, i, count, c) {
    yyjson_val *options = yyjson_obj_get(c, "options"), *step;
    work_log log = {0};
    ext_pledge_event_stream_options o = defaults(&log);
    o.capacity = option(options, "capacity", 8);
    o.max_items = option(options, "max_items", 0);
    o.max_inputs = option(options, "max_inputs", 0);
    o.lifetime = yyjson_get_str(yyjson_obj_get(options, "lifetime"));
    ext_pledge_event_streams *s;
    assert(!ext_pledge_event_streams_create(&o, &s));
    named all[8];
    size_t opened = 0, j, steps;
    yyjson_arr_foreach(yyjson_obj_get(c, "steps"), j, steps, step) {
      char at[160];
      snprintf(at, sizeof(at), "%s, step %d", yyjson_get_str(yyjson_obj_get(c, "name")), (int)j + 1);
      run_step(s, &log, step, all, &opened, at);
    }
    assert(!ext_pledge_event_streams_close(s));
    for (size_t k = 0; k < opened; k++)
      if (!all[k].finished) {
        assert(ext_pledge_event_streams_destroy(s) == EXT_PLEDGE_DRAINING);
        assert(!ext_pledge_event_stream_finish(all[k].stream, NULL, NULL));
      }
    assert(atomic_load(&log.releases) == (int)opened);
    assert(!ext_pledge_event_streams_destroy(s));
  }
  printf("%d shared stream cases passed\n", (int)count);
  yyjson_doc_free(doc);
  free(text);
}

/* One open stream, and calls on it. */
typedef struct {
  work_log log;
  ext_pledge_event_streams *s;
  ext_pledge_event_stream *e;
  char id[49];
} fixture;
static void fixture_open(fixture *f, const ext_pledge_event_stream_options *o) {
  ext_pledge_buffer out;
  assert(!ext_pledge_event_streams_create(o, &f->s));
  assert(!call(f->s, "host", "open", "{\"parameters\":{}}", 17, &out));
  memcpy(f->id, out.data + 7, 48);
  f->id[48] = 0;
  ext_pledge_buffer_free(&out);
  f->e = f->log.opened;
}
static ext_pledge_status read_call(fixture *f, int after, int ack, int limit, int wait_ms, const ext_pledge_cancel *cancel,
                                   ext_pledge_buffer *out) {
  char json[200];
  int n = snprintf(json, sizeof(json), "{\"id\":\"%s\",\"after\":%d,\"ack\":%d,\"limit\":%d,\"wait_ms\":%d}", f->id,
                   after, ack, limit, wait_ms);
  ext_pledge_call_options o = {sizeof(o), 10000, cancel, NULL};
  return ext_pledge_event_streams_call(f->s, (const uint8_t *)"host", 4, "read", (const uint8_t *)json, (size_t)n, &o,
                                       out);
}
static void id_call(fixture *f, const char *op) {
  char json[80];
  ext_pledge_buffer out;
  int n = snprintf(json, sizeof(json), "{\"id\":\"%s\"}", f->id);
  assert(!call(f->s, "host", op, json, (size_t)n, &out));
  ext_pledge_buffer_free(&out);
}
static void fixture_end(fixture *f) {
  assert(!ext_pledge_event_streams_close(f->s));
  assert(!ext_pledge_event_streams_destroy(f->s));
  assert(atomic_load(&f->log.releases) == 1);
}
static void pause_ms(long ms) {
  struct timespec t = {0, ms * 1000000};
  nanosleep(&t, NULL);
}

/* A writer on a thread of its own, ahead of a slow host: it waits, and not one
 * item is lost, repeated or out of order. */
#define FLOOD 5000
static void *flood(void *arg) {
  fixture *f = arg;
  char json[16];
  for (int i = 1; i <= FLOOD; i++) {
    int n = snprintf(json, sizeof(json), "%d", i);
    assert(!ext_pledge_event_stream_write(f->e, (const uint8_t *)json, (size_t)n, EXT_PLEDGE_EVENT_WAIT_FOREVER));
  }
  assert(!ext_pledge_event_stream_finish(f->e, NULL, NULL));
  return NULL;
}
static void slow_host(void) {
  fixture f = {0};
  ext_pledge_event_stream_options o = defaults(&f.log);
  o.max_items = 64;
  fixture_open(&f, &o);
  pthread_t writer;
  assert(!pthread_create(&writer, NULL, flood, &f));
  int seen = 0, done = 0;
  while (!done) {
    ext_pledge_buffer out;
    assert(!read_call(&f, seen, seen, 50, 1000, NULL, &out));
    yyjson_doc *doc = ext_parse(out.data, out.len);
    yyjson_val *root = yyjson_doc_get_root(doc), *item;
    size_t i, n;
    yyjson_arr_foreach(yyjson_obj_get(root, "items"), i, n, item) {
      int64_t seq, value;
      assert(ext_int64(yyjson_obj_get(item, "seq"), &seq) && ext_int64(yyjson_obj_get(item, "value"), &value));
      seen++;
      assert(seq == seen && value == seen);
    }
    done = yyjson_equals_str(yyjson_obj_get(root, "state"), "done");
    yyjson_doc_free(doc);
    ext_pledge_buffer_free(&out);
  }
  assert(seen == FLOOD);
  pthread_join(writer, NULL);
  fixture_end(&f);
}

/* What a waiting thread sees: a read an item, a cancellation and a close; a
 * writer and one that takes input, a close. */
typedef struct {
  fixture *f;
  const ext_pledge_cancel *cancel;
  int after, input;
  ext_pledge_status status;
  ext_pledge_buffer out;
} waiting;
static void *wait_read(void *arg) {
  waiting *w = arg;
  w->status = read_call(w->f, w->after, 0, 1, 1000, w->cancel, &w->out);
  return NULL;
}
static void *wait_producer(void *arg) {
  waiting *w = arg;
  w->status = w->input ? ext_pledge_event_stream_input(w->f->e, EXT_PLEDGE_EVENT_WAIT_FOREVER, &w->out)
                       : ext_pledge_event_stream_write(w->f->e, (const uint8_t *)"9", 1, EXT_PLEDGE_EVENT_WAIT_FOREVER);
  return NULL;
}
static void waits(void) {
  fixture f = {0};
  ext_pledge_event_stream_options o = defaults(&f.log);
  o.max_items = 1;
  fixture_open(&f, &o);
  pthread_t t, u;
  waiting r = {.f = &f};
  assert(!pthread_create(&t, NULL, wait_read, &r));
  pause_ms(20);
  assert(!ext_pledge_event_stream_write(f.e, (const uint8_t *)"1", 1, 0));
  pthread_join(t, NULL);
  assert(!r.status && r.out.len > 40);
  ext_pledge_buffer_free(&r.out);
  ext_pledge_cancel *cancel;
  assert(!ext_pledge_cancel_create(&cancel));
  r.cancel = cancel;
  r.after = 1;
  assert(!pthread_create(&t, NULL, wait_read, &r));
  pause_ms(20);
  ext_pledge_cancel_signal(cancel);
  pthread_join(t, NULL);
  assert(r.status == EXT_PLEDGE_CANCELED && !r.out.data);
  ext_pledge_cancel_destroy(cancel);
  /* A stop wakes the producer that waits for input; a close wakes all. */
  waiting input = {.f = &f, .input = 1}, write = {.f = &f};
  assert(!pthread_create(&t, NULL, wait_producer, &input));
  pause_ms(20);
  id_call(&f, "stop");
  pthread_join(t, NULL);
  assert(input.status == EXT_PLEDGE_CANCELED);
  assert(!pthread_create(&t, NULL, wait_producer, &write));
  r.cancel = NULL;
  assert(!pthread_create(&u, NULL, wait_read, &r));
  pause_ms(20);
  id_call(&f, "close");
  pthread_join(t, NULL);
  pthread_join(u, NULL);
  assert(write.status == EXT_PLEDGE_CLOSED && r.status == EXT_PLEDGE_NOT_FOUND);
  assert(atomic_load(&f.log.stops) == 1 && !atomic_load(&f.log.releases));
  assert(!ext_pledge_event_stream_finish(f.e, NULL, NULL));
  fixture_end(&f);
}

/* A reader: called while the host reads, never beyond the limit, one at a time. */
static int produced;
static ext_pledge_status pull(void *user, void *work, ext_pledge_event_stream *e, uint32_t limit, uint32_t wait_ms) {
  static atomic_int inside;
  (void)user;
  (void)work;
  (void)wait_ms;
  assert(!atomic_fetch_add(&inside, 1));
  ext_pledge_status status = EXT_PLEDGE_OK;
  if (produced == 7)
    status = EXT_PLEDGE_IO;
  for (uint32_t i = 0; i < limit && produced < 7; i++) {
    char json[16];
    int n = snprintf(json, sizeof(json), "%d", ++produced);
    assert(!ext_pledge_event_stream_write(e, (const uint8_t *)json, (size_t)n, EXT_PLEDGE_EVENT_WAIT_FOREVER));
  }
  if (!status && produced == 4) /* full: refused at once, though it asked to wait */
    assert(ext_pledge_event_stream_write(e, (const uint8_t *)"0", 1, EXT_PLEDGE_EVENT_WAIT_FOREVER) ==
           EXT_PLEDGE_CAPACITY);
  atomic_fetch_sub(&inside, 1);
  return status;
}
static void expect_read(fixture *f, int after, int ack, const char *want) {
  ext_pledge_buffer out;
  assert(!read_call(f, after, ack, 256, 0, NULL, &out));
  CHECK(out.len == strlen(want) && !memcmp(out.data, want, out.len), "read %.*s, not %s", (int)out.len,
        (char *)out.data, want);
  ext_pledge_buffer_free(&out);
}
static void readers(void) {
  fixture f = {0};
  ext_pledge_event_stream_options o = defaults(&f.log);
  o.read = pull;
  o.max_items = 4;
  fixture_open(&f, &o);
  expect_read(&f, 0, 0, "{\"items\":[{\"seq\":1,\"value\":1},{\"seq\":2,\"value\":2},{\"seq\":3,\"value\":3},"
                        "{\"seq\":4,\"value\":4}],\"state\":\"running\"}");
  expect_read(&f, 4, 0, "{\"items\":[],\"state\":\"running\"}"); /* nothing acknowledged: not called */
  assert(produced == 4);
  expect_read(&f, 4, 4, "{\"items\":[{\"seq\":5,\"value\":5},{\"seq\":6,\"value\":6},{\"seq\":7,\"value\":7}],"
                        "\"state\":\"running\"}");
  expect_read(&f, 7, 7, "{\"items\":[],\"state\":\"failed\",\"error\":{\"code\":\"failed\",\"message\":\"io\"}}");
  assert(!atomic_load(&f.log.ready));
  id_call(&f, "close"); /* releases at once: a reader has no thread */
  fixture_end(&f);
}

/* Bounds in bytes: a batch holds 1 MiB of items, an item no more than that. */
static void sizes(void) {
  fixture f = {0};
  ext_pledge_event_stream_options o = defaults(&f.log);
  o.max_bytes = EXT_PLEDGE_EVENT_MAX_BATCH_BYTES + 700000;
  fixture_open(&f, &o);
  size_t most = EXT_PLEDGE_EVENT_MAX_BATCH_BYTES;
  uint8_t *json = malloc(most + 1);
  assert(json);
  memset(json, 'x', most + 1);
  json[0] = json[most] = '"';
  assert(ext_pledge_event_stream_write(f.e, json, most + 1, 0) == EXT_PLEDGE_INVALID);
  json[599999] = '"';
  assert(!ext_pledge_event_stream_write(f.e, json, 600000, 0));
  assert(!ext_pledge_event_stream_write(f.e, json, 600000, 0));
  json[599999] = 'x';
  json[most - 1] = '"';
  assert(ext_pledge_event_stream_write(f.e, json, most, 0) == EXT_PLEDGE_CAPACITY);
  ext_pledge_buffer out;
  assert(!read_call(&f, 0, 0, 256, 0, NULL, &out) && out.len < 600100); /* one fits, two do not */
  ext_pledge_buffer_free(&out);
  assert(!read_call(&f, 2, 2, 256, 0, NULL, &out));
  ext_pledge_buffer_free(&out);
  assert(!ext_pledge_event_stream_write(f.e, json, most, 0));
  assert(!read_call(&f, 2, 2, 256, 0, NULL, &out) && out.len > most);
  ext_pledge_buffer_free(&out);
  free(json);
  /* What the work writes is checked, and so is its error. */
  assert(ext_pledge_event_stream_write(f.e, (const uint8_t *)"{", 1, 0) == EXT_PLEDGE_INVALID);
  /* An item or input nests at most as deep as an answer can carry. */
  char deep[300], nested[130];
  for (int levels = 60; levels <= 61; levels++) {
    memset(nested, '[', (size_t)levels);
    nested[levels] = '1';
    memset(nested + levels + 1, ']', (size_t)levels);
    nested[2 * levels + 1] = 0;
    ext_pledge_status want = levels == 60 ? EXT_PLEDGE_OK : EXT_PLEDGE_INVALID;
    int n = snprintf(deep, sizeof(deep), "{\"id\":\"%s\",\"input\":1,\"value\":%s}", f.id, nested);
    assert(call(f.s, "host", "send", deep, (size_t)n, &out) == want);
    ext_pledge_buffer_free(&out);
    assert(ext_pledge_event_stream_write(f.e, (const uint8_t *)nested, strlen(nested), 0) == want);
  }
  assert(ext_pledge_event_stream_finish(f.e, "", NULL) == EXT_PLEDGE_INVALID);
  assert(ext_pledge_event_stream_finish(f.e, "\xff", NULL) == EXT_PLEDGE_INVALID);
  assert(!ext_pledge_event_stream_finish(f.e, "exit", "a \"quoted\" reason"));
  fixture_end(&f);
}

static void refusals(void) {
  work_log log = {0};
  ext_pledge_event_stream_options o = defaults(&log);
  ext_pledge_event_streams *s;
  o.lifetime = "forever";
  assert(ext_pledge_event_streams_create(&o, &s) == EXT_PLEDGE_INVALID && !s);
  o.lifetime = NULL;
  o.capacity = 1;
  assert(!ext_pledge_event_streams_create(&o, &s));
  ext_pledge_buffer out;
  /* An open that fails takes no room and is neither stopped nor released. */
  log.refuse = EXT_PLEDGE_DENIED;
  for (int i = 0; i < 3; i++)
    assert(call(s, "host", "open", "{\"parameters\":{}}", 17, &out) == EXT_PLEDGE_DENIED && !out.data);
  assert(call(s, "", "open", "{\"parameters\":{}}", 17, &out) == EXT_PLEDGE_DENIED);
  assert(call(s, "host", "write", "{}", 2, &out) == EXT_PLEDGE_UNSUPPORTED);
  assert(call(s, "host", "open", "[]", 2, &out) == EXT_PLEDGE_INVALID);
  assert(ext_pledge_event_streams_destroy(s) == EXT_PLEDGE_DRAINING);
  assert(!ext_pledge_event_streams_close(s));
  assert(call(s, "host", "open", "{\"parameters\":{}}", 17, &out) == EXT_PLEDGE_CLOSED);
  assert(!ext_pledge_event_streams_destroy(s));
  assert(!atomic_load(&log.stops) && !atomic_load(&log.releases));
}

int main(int argc, char **argv) {
  assert(argc == 2);
  shared_cases(argv[1]);
  slow_host();
  waits();
  readers();
  sizes();
  refusals();
  puts("event stream threads, readers, bounds and release checks passed.");
  return 0;
}

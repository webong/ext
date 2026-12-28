/* Runs testdata/v1/bridge-cases.json on a bridge, through the engine's host API. See
 * bridge_cases.h; the vocabulary is the cases file's "about". */
#define _POSIX_C_SOURCE 200809L
#include "bridge_cases.h"
#include "yyjson.h"
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static char *read_file(const char *dir, const char *name, size_t *len) {
  char path[4096];
  if (dir)
    snprintf(path, sizeof(path), "%s/%s", dir, name);
  else
    snprintf(path, sizeof(path), "%s", name);
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  char *data = NULL;
  long n = -1;
  if (!fseek(f, 0, SEEK_END)) n = ftell(f);
  if (n >= 0 && !fseek(f, 0, SEEK_SET) && (data = malloc((size_t)n + 1)) &&
      fread(data, 1, (size_t)n, f) == (size_t)n) {
    data[n] = 0;
    *len = (size_t)n;
  } else {
    free(data);
    data = NULL;
  }
  fclose(f);
  return data;
}
static yyjson_doc *load(const char *dir, const char *name) {
  size_t len;
  char *text = read_file(dir, name, &len);
  if (!text) return NULL;
  yyjson_doc *doc = yyjson_read(text, len, 0);
  free(text);
  return doc;
}
static double now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}
static void sleep_ms(unsigned ms) {
  struct timespec t = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000L};
  while (nanosleep(&t, &t)) {
  }
}

/* ---- statuses ---------------------------------------------------------- */

static const struct {
  const char *name;
  ext_pledge_status status;
} statuses[] = {{"ok", EXT_PLEDGE_OK},         {"invalid", EXT_PLEDGE_INVALID},
                {"denied", EXT_PLEDGE_DENIED}, {"mismatch", EXT_PLEDGE_MISMATCH},
                {"unsupported", EXT_PLEDGE_UNSUPPORTED},
                {"closed", EXT_PLEDGE_CLOSED}, {"timeout", EXT_PLEDGE_TIMEOUT},
                {"io", EXT_PLEDGE_IO},         {"nomem", EXT_PLEDGE_NOMEM},
                {"canceled", EXT_PLEDGE_CANCELED}};
static const char *status_name(ext_pledge_status s) {
  for (size_t i = 0; i < sizeof(statuses) / sizeof(statuses[0]); i++)
    if (statuses[i].status == s) return statuses[i].name;
  return ext_pledge_host_status_string(s);
}
/* want is one name or a list of names; absent means ok. */
static int status_is(yyjson_val *want, ext_pledge_status got) {
  if (!want) return got == EXT_PLEDGE_OK;
  if (yyjson_is_str(want)) return !strcmp(yyjson_get_str(want), status_name(got));
  size_t i, n;
  yyjson_val *v;
  yyjson_arr_foreach(want, i, n, v) if (yyjson_is_str(v) && !strcmp(yyjson_get_str(v), status_name(got))) return 1;
  return 0;
}
static const char *state_name(ext_pledge_host_state s) {
  switch (s) {
  case EXT_PLEDGE_HOST_CREATED: return "created";
  case EXT_PLEDGE_HOST_READY: return "ready";
  case EXT_PLEDGE_HOST_DRAINING: return "draining";
  case EXT_PLEDGE_HOST_CLOSED: return "closed";
  case EXT_PLEDGE_HOST_FAILED: return "failed";
  }
  return "unknown";
}

/* ---- a case's failure message -------------------------------------------- */

typedef struct {
  char text[2048];
  int failed;
} verdict;
static void fail(verdict *v, const char *format, ...) {
  if (v->failed) return; /* keep the first reason */
  v->failed = 1;
  va_list a;
  va_start(a, format);
  vsnprintf(v->text, sizeof(v->text), format, a);
  va_end(a);
}
static char *show(yyjson_val *v) {
  if (!v) return strdup("(absent)");
  char *s = yyjson_val_write(v, 0, NULL);
  if (s && strlen(s) > 300) strcpy(s + 290, " ...");
  return s ? s : strdup("?");
}

/* ---- modules ------------------------------------------------------------- */

typedef struct {
  const ext_bridge *bridge;
  const ext_bridge_inputs *inputs;
  yyjson_val *root, *modules, *hexes, *services;
} context;
typedef struct {
  uint8_t *bytes;
  size_t len;
  char *descriptor;
  size_t descriptor_len;
} module;
static void module_free(module *m) {
  free(m->bytes);
  free(m->descriptor);
  memset(m, 0, sizeof(*m));
}
static int hex_value(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}
/* 0 loaded, 1 a built module the caller did not give, -1 broken fixtures (why says what). */
static int module_load(const context *c, const char *name, module *out, char *why, size_t why_len) {
  memset(out, 0, sizeof(*out));
  yyjson_val *m = yyjson_obj_get(c->modules, name);
  if (!m) {
    snprintf(why, why_len, "no module %s", name);
    return -1;
  }
  if (yyjson_obj_get(m, "build")) {
    const char *path = !strcmp(name, "conformance") ? c->inputs->conformance
                       : !strcmp(name, "reverse")   ? c->inputs->reverse
                                                    : NULL;
    if (!path) {
      snprintf(why, why_len, "module %s was not given", name);
      return 1;
    }
    out->bytes = (uint8_t *)read_file(NULL, path, &out->len);
    if (!out->bytes) {
      snprintf(why, why_len, "cannot read %s", path);
      return -1;
    }
  } else if (yyjson_is_str(yyjson_obj_get(m, "text"))) {
    yyjson_val *t = yyjson_obj_get(m, "text");
    out->len = yyjson_get_len(t);
    out->bytes = malloc(out->len + 1);
    memcpy(out->bytes, yyjson_get_str(t), out->len);
  } else {
    yyjson_val *h = yyjson_obj_get(c->hexes, name);
    size_t n = yyjson_get_len(h);
    if (!yyjson_is_str(h) || n % 2) {
      snprintf(why, why_len, "no hex for module %s in bridge-modules.json", name);
      return -1;
    }
    const char *s = yyjson_get_str(h);
    out->len = n / 2;
    out->bytes = malloc(out->len + 1);
    for (size_t i = 0; i < out->len; i++) {
      int hi = hex_value(s[2 * i]), lo = hex_value(s[2 * i + 1]);
      if (hi < 0 || lo < 0) {
        snprintf(why, why_len, "bad hex for module %s", name);
        module_free(out);
        return -1;
      }
      out->bytes[i] = (uint8_t)(hi << 4 | lo);
    }
  }
  yyjson_val *d = yyjson_obj_get(m, "descriptor");
  if (yyjson_is_str(d)) {
    out->descriptor = read_file(c->inputs->testdata, yyjson_get_str(d), &out->descriptor_len);
    while (out->descriptor && out->descriptor_len &&
           strchr(" \t\r\n", out->descriptor[out->descriptor_len - 1]))
      out->descriptor[--out->descriptor_len] = 0;
  } else if (yyjson_is_obj(d)) {
    out->descriptor = yyjson_val_write(d, 0, &out->descriptor_len);
  }
  if (!out->descriptor) {
    snprintf(why, why_len, "no descriptor for module %s", name);
    module_free(out);
    return -1;
  }
  return 0;
}

/* ---- the host's hooks ---------------------------------------------------- */

static int32_t allow(void *user, const uint8_t *json, size_t len) {
  (void)user;
  (void)json;
  (void)len;
  return 0;
}
/* The reverse request's operation, or "" (into out). */
static void operation_of(const uint8_t *json, size_t len, char *out, size_t out_len) {
  out[0] = 0;
  yyjson_doc *doc = yyjson_read((const char *)json, len, 0);
  yyjson_val *op = yyjson_obj_get(yyjson_doc_get_root(doc), "operation");
  if (yyjson_is_str(op)) snprintf(out, out_len, "%s", yyjson_get_str(op));
  yyjson_doc_free(doc);
}
static int listed(yyjson_val *list, const char *name) {
  size_t i, n;
  yyjson_val *v;
  yyjson_arr_foreach(list, i, n, v) if (yyjson_is_str(v) && !strcmp(yyjson_get_str(v), name)) return 1;
  return 0;
}
static int32_t reverse_authorize(void *user, const ext_pledge_call_options *o, const uint8_t *json, size_t len) {
  (void)o;
  const context *c = user;
  char op[256];
  operation_of(json, len, op, sizeof(op));
  return listed(yyjson_obj_get(c->services, "deny"), op);
}
static ext_pledge_status reverse_handle(void *user, const ext_pledge_call_options *o, const uint8_t *json,
                                        size_t len, ext_pledge_reverse_emit emit, void *sink) {
  (void)o;
  const context *c = user;
  char op[256];
  operation_of(json, len, op, sizeof(op));
  if (listed(yyjson_obj_get(c->services, "fail"), op)) return EXT_PLEDGE_IO;
  size_t n;
  char *answer = yyjson_val_write(yyjson_obj_get(c->services, "answer"), 0, &n);
  ext_pledge_status s = emit(sink, EXT_PLEDGE_HOST_REVERSE_PAYLOAD, (const uint8_t *)answer, n);
  free(answer);
  return s;
}

/* ---- one run of a case --------------------------------------------------- */

typedef struct {
  char text[4096];
  size_t used;
} diagnostics;
static void diagnose(void *sink, const uint8_t *data, size_t len) {
  diagnostics *d = sink;
  if (d->used + len + 2 >= sizeof(d->text)) return;
  memcpy(d->text + d->used, data, len);
  d->used += len;
  d->text[d->used++] = '\n';
  d->text[d->used] = 0;
}
typedef struct {
  ext_pledge_host *host, *target;
  const module *module; /* the case's module, for its descriptor's identity */
  unsigned calls;       /* request ids for guestDeadlineMs calls */
  ext_pledge_registry *registry;
  const char *target_name, *target_version;
  ext_pledge_host_services services;
} run;

/* Makes a host over a new backend for m. On failure *host is NULL and the status says why. */
static ext_pledge_status open_host(const context *c, const module *m, const ext_bridge_options *o,
                                   ext_pledge_host **host, void **backend_user) {
  *host = NULL;
  ext_pledge_backend_extension_context backend;
  memset(&backend, 0, sizeof(backend));
  ext_pledge_status s = c->bridge->create(c->bridge->user, m->bytes, m->len, o, &backend);
  if (s != EXT_PLEDGE_OK) return s;
  ext_pledge_backend_options b = {sizeof(b), EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT, &backend, sizeof(backend)};
  ext_pledge_host_options h = {EXT_PLEDGE_HOST_ABI_VERSION, sizeof(h), (const uint8_t *)m->descriptor,
                               m->descriptor_len, allow, allow, NULL};
  s = ext_pledge_host_create(&h, &b, host);
  if (s != EXT_PLEDGE_OK) {
    backend.release(backend.user);
    *host = NULL;
    return s;
  }
  if (backend_user) *backend_user = backend.user;
  return EXT_PLEDGE_OK;
}

static void close_run(run *r) {
  if (r->host) {
    ext_pledge_host_close(r->host);
    ext_pledge_host_destroy(r->host);
  }
  if (r->registry && r->target) ext_pledge_registry_unregister(r->registry, r->target_name, r->target_version);
  if (r->target) {
    ext_pledge_host_close(r->target);
    ext_pledge_host_destroy(r->target);
  }
  if (r->registry) ext_pledge_registry_destroy(r->registry);
  memset(r, 0, sizeof(*r));
}

/* Sets up the case's host and starts it. Returns the start status; *broken is set when the
 * fixtures or the bridge setup, not the start, went wrong. */
static ext_pledge_status open_run(const context *c, yyjson_val *kase, const module *m, diagnostics *d,
                                  run *r, verdict *v) {
  memset(r, 0, sizeof(*r));
  r->module = m;
  yyjson_val *options = yyjson_obj_get(kase, "options");
  ext_bridge_options o = {0, 0, diagnose, d};
  o.memory_limit_pages = (uint32_t)yyjson_get_uint(yyjson_obj_get(options, "memoryLimitPages"));
  o.instruction_limit = yyjson_get_uint(yyjson_obj_get(options, "instructionLimit"));
  void *backend_user = NULL;
  ext_pledge_status s = open_host(c, m, &o, &r->host, &backend_user);
  if (s != EXT_PLEDGE_OK) return s;
  const char *mode = yyjson_get_str(yyjson_obj_get(kase, "reverse"));
  if (mode && strcmp(mode, "unbound")) {
    if (!c->bridge->bind) {
      fail(v, "the case binds reverse calls and the bridge cannot");
      return EXT_PLEDGE_UNSUPPORTED;
    }
    if ((s = c->bridge->bind(c->bridge->user, backend_user, r->host)) != EXT_PLEDGE_OK) {
      fail(v, "bind: %s", status_name(s));
      return s;
    }
  }
  r->services = (ext_pledge_host_services){sizeof(r->services), (void *)c, reverse_authorize, reverse_handle, 0, 0, 0, NULL};
  if (mode && !strcmp(mode, "served")) {
    if ((s = ext_pledge_host_set_services(r->host, &r->services)) != EXT_PLEDGE_OK) {
      fail(v, "set_services: %s", status_name(s));
      return s;
    }
  } else if (mode && !strcmp(mode, "routed")) {
    yyjson_val *reg = yyjson_obj_get(kase, "registry");
    yyjson_val *from = yyjson_obj_get(reg, "from"), *to = yyjson_obj_get(reg, "to");
    module target;
    char why[256];
    int got = module_load(c, yyjson_get_str(yyjson_obj_get(reg, "target")), &target, why, sizeof(why));
    if (got) {
      fail(v, "registry target: %s", why);
      return EXT_PLEDGE_INVALID;
    }
    ext_bridge_options plain = {0, 0, diagnose, d};
    s = open_host(c, &target, &plain, &r->target, NULL);
    module_free(&target);
    if (s == EXT_PLEDGE_OK) s = ext_pledge_host_start(r->target, 20000);
    if (s != EXT_PLEDGE_OK) {
      fail(v, "the registry's target did not start: %s", status_name(s));
      return s;
    }
    r->target_name = yyjson_get_str(yyjson_obj_get(to, "name"));
    r->target_version = yyjson_get_str(yyjson_obj_get(to, "version"));
    ext_pledge_registry_edge edge = {sizeof(edge),
                                     yyjson_get_str(yyjson_obj_get(from, "name")),
                                     yyjson_get_str(yyjson_obj_get(from, "version")),
                                     yyjson_get_str(yyjson_obj_get(from, "operation")),
                                     r->target_name,
                                     r->target_version,
                                     yyjson_get_str(yyjson_obj_get(to, "operation"))};
    r->services.handle = NULL;
    if ((s = ext_pledge_registry_create(&r->registry)) != EXT_PLEDGE_OK ||
        (s = ext_pledge_registry_register(r->registry, r->target_name, r->target_version, r->target)) != EXT_PLEDGE_OK ||
        (s = ext_pledge_registry_route(r->registry, &edge)) != EXT_PLEDGE_OK ||
        (s = ext_pledge_registry_attach(r->registry, r->host, &r->services)) != EXT_PLEDGE_OK) {
      fail(v, "registry: %s", status_name(s));
      return s;
    }
  }
  return ext_pledge_host_start(r->host, 20000);
}

/* ---- steps --------------------------------------------------------------- */

typedef struct {
  ext_pledge_host *host;
  ext_pledge_cancel *cancel;
  unsigned after_ms;
} stopper;
static void *stop_later(void *p) {
  stopper *s = p;
  sleep_ms(s->after_ms);
  if (s->cancel)
    ext_pledge_cancel_signal(s->cancel);
  else
    ext_pledge_host_close(s->host);
  return NULL;
}
/* Every field of want's objects is in got and equal; anything else must be equal. */
static int subset(yyjson_val *want, yyjson_val *got) {
  if (!yyjson_is_obj(want)) return got && yyjson_equals(want, got);
  if (!yyjson_is_obj(got)) return 0;
  size_t i, n;
  yyjson_val *k, *w;
  yyjson_obj_foreach(want, i, n, k, w) {
    yyjson_val *g = yyjson_obj_getn(got, yyjson_get_str(k), yyjson_get_len(k));
    if (!g || !subset(w, g)) return 0;
  }
  return 1;
}
static int same_field(yyjson_val *want, yyjson_val *got, const char *name) {
  yyjson_val *w = yyjson_obj_get(want, name), *g = yyjson_obj_get(got, name);
  if (!w) return !g || (yyjson_is_num(g) && yyjson_get_num(g) == 0);
  return g && yyjson_equals(w, g);
}

/* now plus ms as an RFC 3339 UTC time */
static void deadline_in(unsigned ms, char out[64]) {
  struct timespec t;
  clock_gettime(CLOCK_REALTIME, &t);
  uint64_t at = (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000 + ms;
  time_t secs = (time_t)(at / 1000);
  struct tm tm;
  gmtime_r(&secs, &tm);
  snprintf(out, 64, "%04d-%02d-%02dT%02d:%02d:%02d.%03uZ", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
           tm.tm_hour, tm.tm_min, tm.tm_sec, (unsigned)(at % 1000));
}

static void call_once(const context *c, yyjson_val *kase, yyjson_val *step, run *r, verdict *v,
                      const char *where) {
  yyjson_val *contract = yyjson_obj_get(kase, "contract");
  if (!contract) contract = yyjson_obj_get(c->root, "contract");
  yyjson_mut_doc *in = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *obj = yyjson_mut_obj(in);
  yyjson_mut_doc_set_root(in, obj);
  yyjson_mut_obj_add_val(in, obj, "contract", yyjson_val_mut_copy(in, contract));
  yyjson_mut_obj_add_strcpy(in, obj, "operation", yyjson_get_str(yyjson_obj_get(step, "call")));
  size_t big = (size_t)yyjson_get_uint(yyjson_obj_get(step, "bigText"));
  char *text = NULL;
  if (big) {
    text = malloc(big + 1);
    memset(text, 'a', big);
    text[big] = 0;
    yyjson_mut_val *p = yyjson_mut_obj(in);
    yyjson_mut_obj_add_strn(in, p, "text", text, big);
    yyjson_mut_obj_add_val(in, obj, "payload", p);
  } else if (yyjson_obj_get(step, "payload")) {
    yyjson_mut_obj_add_val(in, obj, "payload", yyjson_val_mut_copy(in, yyjson_obj_get(step, "payload")));
  }
  /* guestDeadlineMs: a whole request, whose deadline the guest sees, sent with
   * ext_pledge_host_invoke while the host enforces timeoutMs. */
  unsigned guest_deadline = (unsigned)yyjson_get_uint(yyjson_obj_get(step, "guestDeadlineMs"));
  yyjson_doc *descriptor = NULL;
  if (guest_deadline) {
    char id[32], deadline[64];
    snprintf(id, sizeof(id), "bridge-%u", ++r->calls);
    deadline_in(guest_deadline, deadline);
    descriptor = yyjson_read(r->module->descriptor, r->module->descriptor_len, 0);
    yyjson_mut_obj_add_str(in, obj, "apiVersion", "ext.io.pc/v1");
    yyjson_mut_obj_add_strcpy(in, obj, "id", id);
    yyjson_mut_obj_add_val(in, obj, "plugin",
                           yyjson_val_mut_copy(in, yyjson_obj_get(yyjson_doc_get_root(descriptor), "identity")));
    yyjson_mut_obj_add_strcpy(in, obj, "deadline", deadline);
  }
  size_t in_len;
  char *input = yyjson_mut_write(in, 0, &in_len);
  /* The payload sent, for "echoed". */
  yyjson_doc *sent = yyjson_read(input, in_len, 0);
  yyjson_mut_doc_free(in);

  uint32_t timeout = (uint32_t)yyjson_get_uint(yyjson_obj_get(step, "timeoutMs"));
  if (!timeout) timeout = 3000;
  stopper st = {r->host, NULL, 0};
  pthread_t th;
  int threaded = 0;
  if ((st.after_ms = (unsigned)yyjson_get_uint(yyjson_obj_get(step, "cancelAfterMs")))) {
    ext_pledge_cancel_create(&st.cancel);
    threaded = !pthread_create(&th, NULL, stop_later, &st);
  } else if ((st.after_ms = (unsigned)yyjson_get_uint(yyjson_obj_get(step, "closeAfterMs")))) {
    threaded = !pthread_create(&th, NULL, stop_later, &st);
  }
  ext_pledge_call_options o = {sizeof(o), timeout, st.cancel, NULL};
  ext_pledge_buffer out = {0};
  double t0 = now();
  ext_pledge_status s = guest_deadline
                            ? ext_pledge_host_invoke_with_options(r->host, (const uint8_t *)input, in_len, &o, &out)
                            : ext_pledge_host_call(r->host, (const uint8_t *)input, in_len, &o, &out);
  double took = now() - t0;
  if (threaded) pthread_join(th, NULL);
  if (st.cancel) ext_pledge_cancel_destroy(st.cancel);
  free(input);
  free(text);

  yyjson_val *within = yyjson_obj_get(step, "withinMs");
  if (within && took > yyjson_get_num(within))
    fail(v, "%s: took %.0f ms, more than %.0f", where, took, yyjson_get_num(within));
  /* The outcome: a status, a remote error or a result. */
  yyjson_doc *doc = s == EXT_PLEDGE_OK ? yyjson_read((const char *)out.data, out.len, 0) : NULL;
  yyjson_val *envelope = yyjson_doc_get_root(doc);
  yyjson_val *error = yyjson_obj_get(envelope, "error");
  yyjson_val *payload = yyjson_obj_get(envelope, "payload");
  const char *outcome = s != EXT_PLEDGE_OK ? "status" : error ? "error" : "result";
  if (s == EXT_PLEDGE_OK && !yyjson_is_obj(envelope)) fail(v, "%s: the response is not an envelope", where);
  char got[512];
  if (s != EXT_PLEDGE_OK) {
    snprintf(got, sizeof(got), "status %s", status_name(s));
  } else {
    char *shown = show(error ? error : payload);
    snprintf(got, sizeof(got), "%s %s", outcome, shown);
    free(shown);
  }
  yyjson_val *want;
  if ((want = yyjson_obj_get(step, "status"))) {
    if (!status_is(want, s) || s == EXT_PLEDGE_OK) {
      char *w = show(want);
      fail(v, "%s: got %s, want status %s", where, got, w);
      free(w);
    }
  } else if ((want = yyjson_obj_get(step, "error"))) {
    if (!error || !same_field(want, error, "code") || !same_field(want, error, "message") ||
        !same_field(want, error, "retryAfterMilliseconds")) {
      char *w = show(want);
      fail(v, "%s: got %s, want error %s", where, got, w);
      free(w);
    }
  } else if ((want = yyjson_obj_get(step, "result"))) {
    int equal = strcmp(outcome, "result") ? 0 : payload ? yyjson_equals(want, payload) : yyjson_is_null(want);
    if (!equal) {
      char *w = show(want);
      fail(v, "%s: got %s, want result %s", where, got, w);
      free(w);
    }
  } else if ((want = yyjson_obj_get(step, "resultSubset"))) {
    if (strcmp(outcome, "result") || !subset(want, payload)) {
      char *w = show(want);
      fail(v, "%s: got %s, want a result with %s", where, got, w);
      free(w);
    }
  } else if (yyjson_get_bool(yyjson_obj_get(step, "echoed"))) {
    yyjson_val *p = yyjson_obj_get(yyjson_doc_get_root(sent), "payload");
    if (strcmp(outcome, "result") || !payload || !yyjson_equals(p, payload))
      fail(v, "%s: got %s, want the %zu-byte text echoed", where, got, big);
  } else if (yyjson_get_bool(yyjson_obj_get(step, "fails"))) {
    if (!strcmp(outcome, "result")) fail(v, "%s: got %s, want a failure", where, got);
  } else {
    fail(v, "%s: the step expects nothing", where);
  }
  yyjson_doc_free(doc);
  yyjson_doc_free(sent);
  yyjson_doc_free(descriptor);
  ext_pledge_buffer_free(&out);
}

static void run_steps(const context *c, yyjson_val *kase, run *r, verdict *v, int time) {
  size_t i, n;
  yyjson_val *step;
  yyjson_arr_foreach(yyjson_obj_get(kase, "steps"), i, n, step) {
    char where[96];
    if (time)
      snprintf(where, sizeof(where), "run %d, step %zu", time + 1, i + 1);
    else
      snprintf(where, sizeof(where), "step %zu", i + 1);
    if (yyjson_obj_get(step, "call")) {
      uint64_t repeat = yyjson_get_uint(yyjson_obj_get(step, "repeat"));
      for (uint64_t k = 0; k < (repeat ? repeat : 1) && !v->failed; k++) call_once(c, kase, step, r, v, where);
    } else if (yyjson_obj_get(step, "state")) {
      const char *want = yyjson_get_str(yyjson_obj_get(step, "state"));
      const char *got = state_name(ext_pledge_host_get_state(r->host));
      if (!want || strcmp(want, got)) fail(v, "%s: state %s, want %s", where, got, want ? want : "?");
    } else {
      fail(v, "%s: unknown step", where);
    }
    if (v->failed) return;
  }
}

/* ---- the cases ----------------------------------------------------------- */

static uint32_t ability(const char *name) {
  if (!strcmp(name, "memoryLimit")) return EXT_BRIDGE_MEMORY_LIMIT;
  if (!strcmp(name, "instructionLimit")) return EXT_BRIDGE_INSTRUCTION_LIMIT;
  if (!strcmp(name, "diagnostics")) return EXT_BRIDGE_DIAGNOSTICS;
  if (!strcmp(name, "reverse")) return EXT_BRIDGE_REVERSE;
  return 0;
}

/* 0 passed, 1 failed, 2 skipped, 3 not run for a missing module. */
static int run_case(const context *c, yyjson_val *kase, verdict *v) {
  size_t i, n;
  yyjson_val *need;
  yyjson_arr_foreach(yyjson_obj_get(kase, "requires"), i, n, need) {
    uint32_t a = yyjson_is_str(need) ? ability(yyjson_get_str(need)) : 0;
    if (!a) {
      fail(v, "unknown requirement");
      return 1;
    }
    if (!(c->bridge->abilities & a)) {
      snprintf(v->text, sizeof(v->text), "needs %s", yyjson_get_str(need));
      return 2;
    }
  }
  module m;
  char why[256];
  int got = module_load(c, yyjson_get_str(yyjson_obj_get(kase, "module")), &m, why, sizeof(why));
  if (got) {
    snprintf(v->text, sizeof(v->text), "%s", why);
    v->failed = got < 0;
    return got < 0 ? 1 : 3;
  }
  /* A routed case needs its registry's target module too. */
  yyjson_val *target = yyjson_obj_get(yyjson_obj_get(kase, "registry"), "target");
  if (target) {
    module t;
    got = module_load(c, yyjson_get_str(target), &t, why, sizeof(why));
    module_free(&t);
    if (got) {
      module_free(&m);
      snprintf(v->text, sizeof(v->text), "%s", why);
      v->failed = got < 0;
      return got < 0 ? 1 : 3;
    }
  }
  uint64_t times = yyjson_get_uint(yyjson_obj_get(kase, "times"));
  for (int t = 0; t < (int)(times ? times : 1) && !v->failed; t++) {
    diagnostics d = {{0}, 0};
    run r;
    ext_pledge_status s = open_run(c, kase, &m, &d, &r, v);
    yyjson_val *want = yyjson_obj_get(kase, "start");
    if (!v->failed && !status_is(want, s)) {
      char *w = show(want);
      fail(v, "start: %s, want %s%s%s", status_name(s), want ? w : "\"ok\"", d.used ? "; the bridge said: " : "",
           d.text);
      free(w);
    }
    const char *diagnostic = yyjson_get_str(yyjson_obj_get(kase, "diagnostic"));
    if (!v->failed && diagnostic && (c->bridge->abilities & EXT_BRIDGE_DIAGNOSTICS) && !strstr(d.text, diagnostic))
      fail(v, "the bridge's diagnostics do not say %s: %s", diagnostic, d.used ? d.text : "(nothing)");
    if (!v->failed && s == EXT_PLEDGE_OK) run_steps(c, kase, &r, v, times > 1 ? t : 0);
    close_run(&r);
  }
  module_free(&m);
  return v->failed ? 1 : 0;
}

int ext_bridge_cases_run(const ext_bridge *bridge, const ext_bridge_inputs *inputs, int allow_missing) {
  yyjson_doc *cases = load(inputs->testdata, "bridge-cases.json");
  yyjson_doc *hexes = load(inputs->testdata, "bridge-modules.json");
  if (!cases || !hexes) {
    fprintf(stderr, "cannot read bridge-cases.json and bridge-modules.json in %s\n", inputs->testdata);
    yyjson_doc_free(cases);
    yyjson_doc_free(hexes);
    return 1;
  }
  context c = {bridge, inputs, yyjson_doc_get_root(cases), NULL, yyjson_doc_get_root(hexes), NULL};
  c.modules = yyjson_obj_get(c.root, "modules");
  c.services = yyjson_obj_get(c.root, "services");
  int failed = 0, passed = 0, skipped = 0, missing = 0;
  size_t i, n;
  yyjson_val *kase;
  yyjson_arr_foreach(yyjson_obj_get(c.root, "cases"), i, n, kase) {
    const char *name = yyjson_get_str(yyjson_obj_get(kase, "name"));
    if (inputs->only && (!name || strcmp(name, inputs->only))) continue;
    verdict v;
    memset(&v, 0, sizeof(v));
    double t0 = now();
    switch (run_case(&c, kase, &v)) {
    case 0:
      passed++;
      printf("ok    %s (%.0f ms)\n", name, now() - t0);
      break;
    case 2:
      skipped++;
      printf("skip  %s: %s\n", name, v.text);
      break;
    case 3:
      missing++;
      printf("%s  %s: %s\n", allow_missing ? "miss" : "FAIL", name, v.text);
      break;
    default:
      failed++;
      printf("FAIL  %s: %s\n", name, v.text);
    }
    fflush(stdout);
  }
  printf("%s bridge: %d passed, %d failed, %d skipped, %d not run for a missing module\n", bridge->name, passed,
         failed, skipped, missing);
  yyjson_doc_free(cases);
  yyjson_doc_free(hexes);
  return failed + (allow_missing ? 0 : missing);
}

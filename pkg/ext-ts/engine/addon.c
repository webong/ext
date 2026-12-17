#define _POSIX_C_SOURCE 200809L
#include "ext_pledge_author.h"
#include "ext_pledge_host.h"
#include "ext_pledge_instance.h"
#include "ext_pledge_stream.h"
#include <node_api.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#if !defined(_WIN32)
#include <fcntl.h>
#include <uv.h>
#endif

static const napi_type_tag binding_tag = {0xd709f6b1ec467f01ULL,
                                          0xbac017ce5969d93fULL};
static const napi_type_tag registry_tag = {0x5a0e3c21b7d94f62ULL,
                                           0x8e41f07a2c6d19b5ULL};
static const napi_type_tag cancel_tag = {0x1f3308617d268b41ULL,
                                         0x9650dfcb91149861ULL};
static int external(napi_env env, napi_value value, const napi_type_tag *tag,
                    void **out) {
  bool tagged = false;
  return napi_check_object_type_tag(env, value, tag, &tagged) == napi_ok &&
         tagged && napi_get_value_external(env, value, out) == napi_ok;
}
/* A guest registry, counted: the JS handle holds one reference, and so does
 * each host attached to it or registered with it, so it is freed only once
 * none of them can call into it. */
typedef struct registry_ref registry_ref;
/* The registry behind a JS handle; a helper, since create_host names a local
 * "external". */
static int tagged_registry(napi_env env, napi_value value, registry_ref **out) {
  return external(env, value, &registry_tag, (void **)out);
}
struct registry_ref {
  ext_pledge_registry *registry;
  atomic_int refs;
};
static void registry_release(registry_ref *g) {
  if (g && atomic_fetch_sub(&g->refs, 1) == 1) {
    ext_pledge_registry_destroy(g->registry);
    free(g);
  }
}
/* A contract a host serves in a registry. */
typedef struct registration {
  struct registration *next;
  registry_ref *registry;
  char *name, *version;
} registration;
typedef struct {
  ext_pledge_host *host;
  ext_pledge_guest *guest;
  registry_ref *source_of;     /* the registry this host is a source of */
  registration *registrations; /* unregistered before the host is freed */
  napi_threadsafe_function verify, authorize, handle, observe;
  /* The host's reverse services: policy and handler for requests the plugin
   * makes on its host. */
  napi_threadsafe_function reverse_authorize, reverse_handle;
  napi_env env;
  int cleanup_hook;
  size_t jobs;
  int disposed;
} binding;
typedef struct {
  pthread_mutex_t mu;
  pthread_cond_t changed;
  atomic_int refs;
  int done;
  ext_pledge_status status;
  uint32_t kind, timeout;
  uint8_t *input, *output;
  size_t input_len, output_len;
} callback;
static void release_callback(callback *r) {
  if (atomic_fetch_sub(&r->refs, 1) != 1)
    return;
  pthread_cond_destroy(&r->changed);
  pthread_mutex_destroy(&r->mu);
  free(r->input);
  free(r->output);
  free(r);
}
static char *string(napi_env env, napi_value v, size_t *len) {
  if (napi_get_value_string_utf8(env, v, NULL, 0, len) != napi_ok ||
      *len > EXT_PLEDGE_HOST_MAX_FRAME)
    return NULL;
  char *s = malloc(*len + 1);
  if (!s)
    return NULL;
  if (napi_get_value_string_utf8(env, v, s, *len + 1, len) != napi_ok) {
    free(s);
    return NULL;
  }
  return s;
}
static napi_value undefined(napi_env env) {
  napi_value v;
  napi_get_undefined(env, &v);
  return v;
}
static napi_value failure(napi_env env, const char *message) {
  napi_throw_error(env, NULL, message);
  return NULL;
}
static int64_t now(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static void finish(callback *r, ext_pledge_status status, uint32_t kind,
                   uint8_t *output, size_t len) {
  pthread_mutex_lock(&r->mu);
  if (!r->done) {
    r->done = 1;
    r->status = status;
    r->kind = kind;
    r->output = output;
    r->output_len = len;
    output = NULL;
    pthread_cond_broadcast(&r->changed);
  }
  pthread_mutex_unlock(&r->mu);
  free(output);
}
static void reply_finalizer(napi_env env, void *data, void *hint) {
  (void)env;
  (void)hint;
  release_callback(data);
}
static napi_value reply(napi_env env, napi_callback_info info) {
  size_t count = 3;
  napi_value args[3];
  void *data = NULL;
  if (napi_get_cb_info(env, info, &count, args, NULL, &data) != napi_ok)
    return NULL;
  callback *r = data;
  int32_t status = EXT_PLEDGE_IO;
  uint32_t kind = 0;
  size_t len = 0;
  uint8_t *bytes = NULL;
  if (count != 3 || napi_get_value_int32(env, args[0], &status) != napi_ok ||
      napi_get_value_uint32(env, args[1], &kind) != napi_ok)
    status = EXT_PLEDGE_IO;
  else if (status == EXT_PLEDGE_OK) {
    bytes = (uint8_t *)string(env, args[2], &len);
    if (!bytes)
      status = EXT_PLEDGE_INVALID;
  }
  finish(r, status, kind, bytes, len);
  return undefined(env);
}
static void callback_js(napi_env env, napi_value function, void *context,
                        void *data) {
  (void)context;
  callback *r = data;
  if (!env || !function) {
    finish(r, EXT_PLEDGE_CLOSED, 0, NULL, 0);
    release_callback(r);
    return;
  }
  pthread_mutex_lock(&r->mu);
  int done = r->done;
  pthread_mutex_unlock(&r->mu);
  if (done) {
    release_callback(r);
    return;
  }
  napi_value args[3], result, receiver;
  if (napi_create_string_utf8(env, (char *)r->input, r->input_len, &args[0]) !=
          napi_ok ||
      napi_create_uint32(env, r->timeout, &args[1]) != napi_ok ||
      napi_create_function(env, "reply", NAPI_AUTO_LENGTH, reply, r,
                           &args[2]) != napi_ok) {
    finish(r, EXT_PLEDGE_IO, 0, NULL, 0);
    release_callback(r);
    return;
  }
  /* The reply function owns the queued reference. A promise may retain it after
   * a timed-out native call. No stack or engine handle is retained in r. */
  if (napi_add_finalizer(env, args[2], r, reply_finalizer, NULL, NULL) !=
      napi_ok) {
    finish(r, EXT_PLEDGE_IO, 0, NULL, 0);
    release_callback(r);
    return;
  }
  napi_get_undefined(env, &receiver);
  if (napi_call_function(env, receiver, function, 3, args, &result) !=
      napi_ok) {
    bool pending = false;
    napi_is_exception_pending(env, &pending);
    if (pending)
      napi_get_and_clear_last_exception(env, &result);
    finish(r, EXT_PLEDGE_IO, 0, NULL, 0);
  }
}
static ext_pledge_status invoke_js(napi_threadsafe_function fn, const uint8_t *input,
                            size_t len, const ext_pledge_call_options *o,
                            const ext_pledge_cancel *life, uint32_t *kind,
                            ext_pledge_buffer *out) {
  callback *r = calloc(1, sizeof(*r));
  if (!r)
    return EXT_PLEDGE_NOMEM;
  if (pthread_mutex_init(&r->mu, NULL)) {
    free(r);
    return EXT_PLEDGE_IO;
  }
  if (pthread_cond_init(&r->changed, NULL)) {
    pthread_mutex_destroy(&r->mu);
    free(r);
    return EXT_PLEDGE_IO;
  }
  atomic_init(&r->refs, 2);
  r->input = malloc(len ? len : 1);
  if (!r->input) {
    release_callback(r);
    release_callback(r);
    return EXT_PLEDGE_NOMEM;
  }
  memcpy(r->input, input, len);
  r->input_len = len;
  r->timeout = o->timeout_ms;
  if (napi_call_threadsafe_function(fn, r, napi_tsfn_nonblocking) != napi_ok) {
    release_callback(r);
    release_callback(r);
    return EXT_PLEDGE_CLOSED;
  }
  int64_t end = now() + o->timeout_ms;
  pthread_mutex_lock(&r->mu);
  while (!r->done) {
    if (ext_pledge_cancel_is_signaled(o->cancel) || ext_pledge_cancel_is_signaled(life) ||
        now() >= end) {
      r->done = 1;
      r->status = ext_pledge_cancel_is_signaled(o->cancel) ||
                          ext_pledge_cancel_is_signaled(life)
                      ? EXT_PLEDGE_CANCELED
                      : EXT_PLEDGE_TIMEOUT;
      break;
    }
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_nsec += 10000000;
    if (t.tv_nsec >= 1000000000) {
      t.tv_sec++;
      t.tv_nsec -= 1000000000;
    }
    pthread_cond_timedwait(&r->changed, &r->mu, &t);
  }
  ext_pledge_status status = r->status;
  *kind = r->kind;
  out->data = r->output;
  out->len = r->output_len;
  r->output = NULL;
  pthread_mutex_unlock(&r->mu);
  release_callback(r);
  return status;
}
static int32_t allow_placeholder(void *u, const uint8_t *p, size_t n) {
  (void)u;
  (void)p;
  (void)n;
  return 1;
}
static int32_t policy(binding *b, int verify, const ext_pledge_call_options *o,
                      const uint8_t *p, size_t n) {
  ext_pledge_buffer out = {0};
  uint32_t kind;
  ext_pledge_status s =
      invoke_js(verify ? b->verify : b->authorize, p, n, o, NULL, &kind, &out);
  ext_pledge_buffer_free(&out);
  return s == EXT_PLEDGE_OK ? 0 : 1;
}
static int32_t verify(void *u, const ext_pledge_call_options *o, const uint8_t *p,
                      size_t n) {
  return policy(u, 1, o, p, n);
}
static int32_t authorize(void *u, const ext_pledge_call_options *o, const uint8_t *p,
                         size_t n) {
  return policy(u, 0, o, p, n);
}
static ext_pledge_status handle(void *u, void *call, const uint8_t *p, size_t n,
                         uint32_t ms, ext_pledge_guest_emit emit, void *sink) {
  binding *b = u;
  ext_pledge_call_options o = *(ext_pledge_call_options *)call;
  o.timeout_ms = ms;
  ext_pledge_buffer out = {0};
  uint32_t kind = 0;
  ext_pledge_status s = invoke_js(b->handle, p, n, &o, NULL, &kind, &out);
  if (!s)
    s = emit(sink, kind, out.data, out.len);
  ext_pledge_buffer_free(&out);
  return s;
}
/* Reverse calls: the engine runs these on its own threads, up to max_in_flight
 * at a time, and each blocks until the JS function replies, as a policy does.
 * The options carry an engine-owned cancel signal and the time left. */
static int32_t reverse_authorize(void *u, const ext_pledge_call_options *o,
                                 const uint8_t *p, size_t n) {
  binding *b = u;
  ext_pledge_buffer out = {0};
  uint32_t kind;
  ext_pledge_status s = invoke_js(b->reverse_authorize, p, n, o, NULL, &kind, &out);
  ext_pledge_buffer_free(&out);
  return s == EXT_PLEDGE_OK ? 0 : 1;
}
static ext_pledge_status reverse_handle(void *u, const ext_pledge_call_options *o,
                                 const uint8_t *p, size_t n,
                                 ext_pledge_reverse_emit emit, void *sink) {
  binding *b = u;
  ext_pledge_buffer out = {0};
  uint32_t kind = 0;
  ext_pledge_status s = invoke_js(b->reverse_handle, p, n, o, NULL, &kind, &out);
  if (!s)
    s = emit(sink, kind, out.data, out.len);
  ext_pledge_buffer_free(&out);
  return s;
}
static int tsfn(napi_env env, napi_value function,
                napi_threadsafe_function *out) {
  napi_valuetype type;
  if (napi_typeof(env, function, &type) != napi_ok || type != napi_function)
    return 0;
  napi_value name;
  napi_create_string_utf8(env, "ext-engine-callback", NAPI_AUTO_LENGTH, &name);
  if (napi_create_threadsafe_function(env, function, NULL, name, 0, 1, NULL,
                                      NULL, NULL, callback_js, out) != napi_ok)
    return 0;
  napi_unref_threadsafe_function(env, *out);
  return 1;
}
static void observe_js(napi_env env, napi_value function, void *context,
                       void *data) {
  (void)context;
  char *json = data;
  if (env && function) {
    napi_value arg, receiver, result;
    napi_get_undefined(env, &receiver);
    if (napi_create_string_utf8(env, json, NAPI_AUTO_LENGTH, &arg) == napi_ok &&
        napi_call_function(env, receiver, function, 1, &arg, &result) !=
            napi_ok) {
      bool pending = false;
      napi_is_exception_pending(env, &pending);
      if (pending)
        napi_get_and_clear_last_exception(env, &result);
    }
  }
  free(json);
}
static void observe(void *user, const ext_pledge_call_options *call, const uint8_t *p,
                    size_t n) {
  (void)call;
  binding *b = user;
  if (!b->observe)
    return;
  char *json = malloc(n + 1);
  if (!json)
    return;
  memcpy(json, p, n);
  json[n] = 0;
  if (napi_call_threadsafe_function(b->observe, json, napi_tsfn_nonblocking) !=
      napi_ok)
    free(json);
}
static void cleanup_binding(void *data) {
  binding *b = data;
  b->cleanup_hook = 0;
  ext_pledge_host_close(b->host);
  if (b->verify) {
    napi_release_threadsafe_function(b->verify, napi_tsfn_abort);
    b->verify = NULL;
  }
  if (b->authorize) {
    napi_release_threadsafe_function(b->authorize, napi_tsfn_abort);
    b->authorize = NULL;
  }
  if (b->handle) {
    napi_release_threadsafe_function(b->handle, napi_tsfn_abort);
    b->handle = NULL;
  }
  if (b->observe) {
    napi_release_threadsafe_function(b->observe, napi_tsfn_abort);
    b->observe = NULL;
  }
  if (b->reverse_authorize) {
    napi_release_threadsafe_function(b->reverse_authorize, napi_tsfn_abort);
    b->reverse_authorize = NULL;
  }
  if (b->reverse_handle) {
    napi_release_threadsafe_function(b->reverse_handle, napi_tsfn_abort);
    b->reverse_handle = NULL;
  }
}
static void dispose_contents(binding *b) {
  if (b->registrations) {
    /* Calls routed here end once the host is closed; unregister waits for them. */
    ext_pledge_host_close(b->host);
    while (b->registrations) {
      registration *r = b->registrations;
      b->registrations = r->next;
      ext_pledge_registry_unregister(r->registry->registry, r->name, r->version);
      registry_release(r->registry);
      free(r->name);
      free(r->version);
      free(r);
    }
  }
  if (b->cleanup_hook)
    napi_remove_env_cleanup_hook(b->env, cleanup_binding, b);
  cleanup_binding(b);
  ext_pledge_host_destroy(b->host);
  b->host = NULL;
  ext_pledge_guest_destroy(b->guest);
  b->guest = NULL;
  registry_release(b->source_of);
  b->source_of = NULL;
}
static void destroy_binding(napi_env env, void *data, void *hint) {
  (void)env;
  (void)hint;
  binding *b = data;
  dispose_contents(b);
  free(b);
}
static int register_cleanup(napi_env env, binding *b) {
  b->env = env;
  if (napi_add_env_cleanup_hook(env, cleanup_binding, b) != napi_ok)
    return 0;
  b->cleanup_hook = 1;
  return 1;
}
static void free_strings(char **v) {
  if (v) {
    for (size_t i = 0; v[i]; i++)
      free(v[i]);
    free(v);
  }
}
static char **strings(napi_env env, napi_value array, uint32_t *count) {
  if (napi_get_array_length(env, array, count) != napi_ok || *count > 256)
    return NULL;
  char **out = calloc(*count + 1, sizeof(char *));
  if (!out)
    return NULL;
  for (uint32_t i = 0; i < *count; i++) {
    napi_value v;
    size_t n;
    if (napi_get_element(env, array, i, &v) != napi_ok ||
        !(out[i] = string(env, v, &n)) || strlen(out[i]) != n) {
      free_strings(out);
      return NULL;
    }
  }
  return out;
}
static napi_value create_host(napi_env env, napi_callback_info info) {
  size_t count = 11;
  napi_value args[11], external;
  if (napi_get_cb_info(env, info, &count, args, NULL, NULL) != napi_ok ||
      count != 11)
    return failure(env, "invalid host arguments");
  size_t pn = 0, dn = 0;
  char *path = string(env, args[0], &pn),
       *descriptor = string(env, args[1], &dn);
  uint32_t an = 0, en = 0;
  char **argv = strings(env, args[2], &an), **envp = strings(env, args[3], &en);
  binding *b = calloc(1, sizeof(*b));
  ext_pledge_status status = EXT_PLEDGE_INVALID;
  napi_valuetype authorize_type, handle_type;
  uint32_t bounds[3] = {0, 0, 0};
  int services = 0;
  if (!path || strlen(path) != pn || !descriptor || !argv || !envp || !b)
    goto done;
  if (!tsfn(env, args[4], &b->verify) || !tsfn(env, args[5], &b->authorize))
    goto done;
  napi_valuetype observer_type;
  if (napi_typeof(env, args[6], &observer_type) != napi_ok)
    goto done;
  if (observer_type != napi_undefined) {
    napi_value name;
    napi_create_string_utf8(env, "ext-engine-observer", NAPI_AUTO_LENGTH,
                            &name);
    if (observer_type != napi_function ||
        napi_create_threadsafe_function(env, args[6], NULL, name, 1024, 1, NULL,
                                        NULL, NULL, observe_js,
                                        &b->observe) != napi_ok)
      goto done;
    napi_unref_threadsafe_function(env, b->observe);
  }
  /* Reverse services are offered when both functions are given; the bounds are
   * [timeout ms, max payload bytes, max in flight], zero for the default. */
  if (napi_typeof(env, args[7], &authorize_type) != napi_ok ||
      napi_typeof(env, args[8], &handle_type) != napi_ok)
    goto done;
  /* With a registry (args[10]) the host is its source: the registry serves
   * the reverse calls, so only authorize is given. */
  napi_valuetype registry_type;
  registry_ref *source = NULL;
  if (napi_typeof(env, args[10], &registry_type) != napi_ok ||
      (registry_type != napi_undefined &&
       (!tagged_registry(env, args[10], &source) ||
        authorize_type != napi_function || handle_type != napi_undefined)))
    goto done;
  if (authorize_type != napi_undefined || handle_type != napi_undefined) {
    napi_value element;
    if (!tsfn(env, args[7], &b->reverse_authorize) ||
        (!source && !tsfn(env, args[8], &b->reverse_handle)))
      goto done;
    for (uint32_t i = 0; i < 3; i++)
      if (napi_get_element(env, args[9], i, &element) != napi_ok ||
          napi_get_value_uint32(env, element, &bounds[i]) != napi_ok)
        goto done;
    services = 1;
  }
  ext_pledge_jsonline_process_config process = {sizeof(process),           path,
                                         (const char *const *)argv, an,
                                         (const char *const *)envp, en};
  ext_pledge_backend_options backend = {sizeof(backend),
                                 EXT_PLEDGE_BACKEND_JSONLINE_PROCESS_CONFIG, &process,
                                 sizeof(process)};
  ext_pledge_host_options options = {EXT_PLEDGE_HOST_ABI_VERSION,
                              sizeof(options),
                              (uint8_t *)descriptor,
                              dn,
                              allow_placeholder,
                              allow_placeholder,
                              b};
  status = ext_pledge_host_create(&options, &backend, &b->host);
  if (!status) {
    ext_pledge_host_hooks hooks = {sizeof(hooks), b, verify, authorize, observe};
    status = ext_pledge_host_set_hooks(b->host, &hooks);
  }
  if (!status && services) {
    ext_pledge_host_services offered = {sizeof(offered),
                                 b,
                                 reverse_authorize,
                                 source ? NULL : reverse_handle,
                                 bounds[0],
                                 bounds[1],
                                 bounds[2],
                                 NULL};
    if (source) {
      status = ext_pledge_registry_attach(source->registry, b->host, &offered);
      if (!status) {
        atomic_fetch_add(&source->refs, 1);
        b->source_of = source;
      }
    } else {
      status = ext_pledge_host_set_services(b->host, &offered);
    }
  }
done:
  free(path);
  free(descriptor);
  free_strings(argv);
  free_strings(envp);
  if (status || !register_cleanup(env, b) ||
      napi_create_external(env, b, destroy_binding, NULL, &external) !=
          napi_ok) {
    if (b)
      destroy_binding(env, b, NULL);
    return failure(env, ext_pledge_host_status_string(status ? status : EXT_PLEDGE_IO));
  }
  if (napi_type_tag_object(env, external, &binding_tag) != napi_ok)
    return failure(env, "cannot tag native handle");
  return external;
}
static napi_value create_guest(napi_env env, napi_callback_info info) {
  size_t count = 3;
  napi_value args[3], external;
  if (napi_get_cb_info(env, info, &count, args, NULL, NULL) != napi_ok ||
      count != 3)
    return failure(env, "invalid guest arguments");
  size_t n = 0;
  char *descriptor = string(env, args[0], &n);
  uint32_t ms = 0;
  binding *b = calloc(1, sizeof(*b));
  ext_pledge_status status = EXT_PLEDGE_INVALID;
  if (descriptor && b && napi_get_value_uint32(env, args[1], &ms) == napi_ok &&
      tsfn(env, args[2], &b->handle)) {
    ext_pledge_guest_options options = {EXT_PLEDGE_HOST_ABI_VERSION,
                                 sizeof(options),
                                 (uint8_t *)descriptor,
                                 n,
                                 ms,
                                 b,
                                 handle};
    status = ext_pledge_guest_create(&options, &b->guest);
  }
  free(descriptor);
  if (status || !register_cleanup(env, b) ||
      napi_create_external(env, b, destroy_binding, NULL, &external) !=
          napi_ok) {
    if (b)
      destroy_binding(env, b, NULL);
    return failure(env, ext_pledge_host_status_string(status ? status : EXT_PLEDGE_IO));
  }
  if (napi_type_tag_object(env, external, &binding_tag) != napi_ok)
    return failure(env, "cannot tag native handle");
  return external;
}
static void destroy_cancel(napi_env env, void *data, void *hint) {
  (void)env;
  (void)hint;
  ext_pledge_cancel_destroy(data);
}
static napi_value new_cancel(napi_env env, napi_callback_info info) {
  (void)info;
  ext_pledge_cancel *c = NULL;
  napi_value out;
  ext_pledge_status s = ext_pledge_cancel_create(&c);
  if (s)
    return failure(env, ext_pledge_host_status_string(s));
  if (napi_create_external(env, c, destroy_cancel, NULL, &out) != napi_ok) {
    ext_pledge_cancel_destroy(c);
    return failure(env, "allocation failed");
  }
  if (napi_type_tag_object(env, out, &cancel_tag) != napi_ok)
    return failure(env, "cannot tag cancellation");
  return out;
}
static napi_value signal_cancel(napi_env env, napi_callback_info info) {
  size_t n = 1;
  napi_value arg;
  void *c = NULL;
  if (napi_get_cb_info(env, info, &n, &arg, NULL, NULL) != napi_ok || n != 1 ||
      !external(env, arg, &cancel_tag, &c))
    return failure(env, "invalid cancellation");
  ext_pledge_cancel_signal(c);
  return undefined(env);
}
static void finalize_registry(napi_env env, void *data, void *hint) {
  (void)env;
  (void)hint;
  registry_release(data);
}
static napi_value failure_status(napi_env env, ext_pledge_status status);
static napi_value create_registry(napi_env env, napi_callback_info info) {
  (void)info;
  registry_ref *g = calloc(1, sizeof(*g));
  napi_value out;
  ext_pledge_status s = g ? ext_pledge_registry_create(&g->registry) : EXT_PLEDGE_NOMEM;
  if (s) {
    free(g);
    return failure_status(env, s);
  }
  atomic_init(&g->refs, 1);
  if (napi_create_external(env, g, finalize_registry, NULL, &out) != napi_ok) {
    registry_release(g);
    return failure(env, "allocation failed");
  }
  if (napi_type_tag_object(env, out, &registry_tag) != napi_ok)
    return failure(env, "cannot tag registry");
  return out;
}
/* registryRegister(registry, name, version, host),
 * registryUnregister(registry, name, version) and
 * registryRoute(registry, fromName, fromVersion, fromOperation, toName,
 * toVersion, toOperation): undefined, or a throw with the engine's status. */
static napi_value registry_call(napi_env env, napi_callback_info info) {
  size_t count = 7;
  napi_value args[7];
  void *kind = NULL;
  registry_ref *g = NULL;
  if (napi_get_cb_info(env, info, &count, args, NULL, &kind) != napi_ok ||
      count < 3 || !external(env, args[0], &registry_tag, (void **)&g))
    return failure(env, "invalid registry arguments");
  int which = (int)(intptr_t)kind; /* 0 register, 1 unregister, 2 route */
  size_t want = which == 0 ? 4 : which == 1 ? 3 : 7, strings_n = which == 2 ? 6 : 2;
  if (count != want)
    return failure(env, "invalid registry arguments");
  char *text[6] = {0};
  ext_pledge_status s = EXT_PLEDGE_INVALID;
  for (size_t i = 0; i < strings_n; i++) {
    size_t n = 0;
    if (!(text[i] = string(env, args[i + 1], &n)) || strlen(text[i]) != n)
      goto done;
  }
  if (which == 0) {
    binding *b = NULL;
    registration *r = calloc(1, sizeof(*r));
    if (!r || !external(env, args[3], &binding_tag, (void **)&b) || !b->host ||
        b->disposed) {
      free(r);
      goto done;
    }
    s = ext_pledge_registry_register(g->registry, text[0], text[1], b->host);
    if (s) {
      free(r);
      goto done;
    }
    atomic_fetch_add(&g->refs, 1);
    r->registry = g;
    r->name = text[0];
    r->version = text[1];
    text[0] = text[1] = NULL;
    r->next = b->registrations;
    b->registrations = r;
  } else if (which == 1) {
    s = ext_pledge_registry_unregister(g->registry, text[0], text[1]);
  } else {
    ext_pledge_registry_edge edge = {sizeof(edge), text[0], text[1], text[2],
                              text[3],      text[4], text[5]};
    s = ext_pledge_registry_route(g->registry, &edge);
  }
done:
  for (size_t i = 0; i < 6; i++)
    free(text[i]);
  if (s)
    return failure_status(env, s);
  return undefined(env);
}
static napi_value close_host(napi_env env, napi_callback_info info) {
  size_t n = 1;
  napi_value arg;
  binding *b = NULL;
  if (napi_get_cb_info(env, info, &n, &arg, NULL, NULL) != napi_ok || n != 1 ||
      !external(env, arg, &binding_tag, (void **)&b))
    return failure(env, "invalid host");
  b->disposed = 1;
  ext_pledge_host_close(b->host);
  if (!b->jobs)
    dispose_contents(b);
  return undefined(env);
}
typedef struct {
  napi_async_work work;
  napi_deferred deferred;
  napi_ref owner, signal;
  binding *binding;
  ext_pledge_call_options options;
  char *operation;
  char *root;
  uint8_t *input;
  size_t input_len;
  ext_pledge_buffer output;
  ext_pledge_status status;
  /* A call that reports progress: the JS function each event is handed to, and
   * the rate the plugin may report at (zero uses the default). */
  napi_threadsafe_function progress;
  uint32_t events, bytes;
} job;
/* Passes one event to JS and waits for it to return, so every event has been
 * delivered before the call's promise settles. The engine runs this on the thread
 * that makes the call, or on its reader thread. */
static void progress_deliver(void *user, const uint8_t *json, size_t len) {
  job *j = user;
  ext_pledge_buffer out = {0};
  uint32_t kind = 0;
  (void)invoke_js(j->progress, json, len, &j->options, NULL, &kind, &out);
  ext_pledge_buffer_free(&out);
}
static void execute(napi_env env, void *data) {
  (void)env;
  job *j = data;
  binding *b = j->binding;
  if (j->root) {
    if (!strcmp(j->operation, "verify")) {
      j->status = ext_pledge_package_verify(j->input, j->input_len, j->root);
    } else if (!strcmp(j->operation, "digest")) {
      uint8_t hash[32];
      j->status = ext_pledge_directory_digest(j->root, hash);
      if (!j->status) {
        j->output.data = malloc(67);
        if (!j->output.data)
          j->status = EXT_PLEDGE_NOMEM;
        else {
          static const char hex[] = "0123456789abcdef";
          j->output.data[0] = j->output.data[65] = '"';
          for (size_t i = 0; i < 32; i++) {
            j->output.data[1 + i * 2] = hex[hash[i] >> 4];
            j->output.data[2 + i * 2] = hex[hash[i] & 15];
          }
          j->output.data[66] = 0;
          j->output.len = 66;
        }
      }
    } else
      j->status = EXT_PLEDGE_INVALID;
  } else if (!strcmp(j->operation, "start") && b->host)
    j->status = ext_pledge_host_start_with_options(b->host, &j->options);
  else if (!strcmp(j->operation, "invoke") && b->host)
    j->status = ext_pledge_host_invoke_with_options(b->host, j->input, j->input_len,
                                             &j->options, &j->output);
  else if (!strcmp(j->operation, "call") && b->host && j->progress) {
    ext_pledge_progress_options progress = {sizeof(progress), progress_deliver, j,
                                     j->events, j->bytes};
    j->status = ext_pledge_host_call_progress(b->host, j->input, j->input_len,
                                       &j->options, &progress, &j->output);
  } else if (!strcmp(j->operation, "call") && b->host)
    j->status =
        ext_pledge_host_call(b->host, j->input, j->input_len, &j->options, &j->output);
  else if (!strcmp(j->operation, "drain") && b->host)
    j->status = ext_pledge_host_drain_with_options(b->host, &j->options);
  else if (!strcmp(j->operation, "guest.invoke") && b->guest)
    j->status =
        ext_pledge_guest_invoke(b->guest, j->input, j->input_len,
                         j->options.timeout_ms, &j->options, &j->output);
  else if (!strcmp(j->operation, "descriptor") && b->guest)
    j->status = ext_pledge_guest_descriptor(b->guest, &j->output);
  else
    j->status = EXT_PLEDGE_INVALID;
  if (ext_pledge_cancel_is_signaled(j->options.cancel))
    j->status = EXT_PLEDGE_CANCELED;
}
static void free_job(napi_env env, job *j) {
  if (j->owner)
    napi_delete_reference(env, j->owner);
  if (j->signal)
    napi_delete_reference(env, j->signal);
  if (j->work)
    napi_delete_async_work(env, j->work);
  if (j->progress)
    napi_release_threadsafe_function(j->progress, napi_tsfn_abort);
  free(j->operation);
  free(j->root);
  free(j->input);
  ext_pledge_buffer_free(&j->output);
  free(j);
}
static void complete(napi_env env, napi_status code, void *data) {
  job *j = data;
  napi_value value;
  if (code != napi_ok && !j->status)
    j->status = EXT_PLEDGE_IO;
  if (j->status) {
    napi_value message, status;
    napi_create_string_utf8(env, ext_pledge_host_status_string(j->status),
                            NAPI_AUTO_LENGTH, &message);
    napi_create_error(env, NULL, message, &value);
    napi_create_int32(env, j->status, &status);
    napi_set_named_property(env, value, "status", status);
    napi_reject_deferred(env, j->deferred, value);
  } else {
    napi_create_string_utf8(env,
                            j->output.data ? (char *)j->output.data : "null",
                            j->output.data ? j->output.len : 4, &value);
    napi_resolve_deferred(env, j->deferred, value);
  }
  if (j->binding) {
    j->binding->jobs--;
    if (j->binding->disposed && !j->binding->jobs)
      dispose_contents(j->binding);
  }
  free_job(env, j);
}
static napi_value request(napi_env env, napi_callback_info info) {
  size_t count = 8;
  napi_value args[8], promise, name;
  /* (host, operation, input, timeout, cancel) and, for a call that reports
   * progress, (events function, events per second, bytes per second). */
  if (napi_get_cb_info(env, info, &count, args, NULL, NULL) != napi_ok ||
      (count != 5 && count != 8))
    return failure(env, "invalid call arguments");
  job *j = calloc(1, sizeof(*j));
  if (!j)
    return failure(env, "allocation failed");
  size_t on = 0;
  void *cancel = NULL;
  j->options.struct_size = sizeof(j->options);
  if (!external(env, args[0], &binding_tag, (void **)&j->binding) ||
      !external(env, args[4], &cancel_tag, &cancel) ||
      napi_get_value_uint32(env, args[3], &j->options.timeout_ms) != napi_ok ||
      !j->options.timeout_ms || !(j->operation = string(env, args[1], &on)) ||
      strlen(j->operation) != on ||
      !(j->input = (uint8_t *)string(env, args[2], &j->input_len)))
    goto invalid;
  if (j->binding->disposed)
    goto invalid;
  if (count == 8 &&
      (!tsfn(env, args[5], &j->progress) ||
       napi_get_value_uint32(env, args[6], &j->events) != napi_ok ||
       napi_get_value_uint32(env, args[7], &j->bytes) != napi_ok))
    goto invalid;
  j->options.cancel = cancel;
  if (napi_create_reference(env, args[0], 1, &j->owner) != napi_ok ||
      napi_create_reference(env, args[4], 1, &j->signal) != napi_ok ||
      napi_create_promise(env, &j->deferred, &promise) != napi_ok)
    goto invalid;
  napi_create_string_utf8(env, "ext-engine-call", NAPI_AUTO_LENGTH, &name);
  if (napi_create_async_work(env, NULL, name, execute, complete, j, &j->work) !=
          napi_ok ||
      napi_queue_async_work(env, j->work) != napi_ok)
    goto invalid;
  j->binding->jobs++;
  return promise;
invalid:
  free_job(env, j);
  return failure(env, "invalid call or allocation failure");
}
/* An error with the engine's status as .status, as a rejected call has. */
static napi_value status_error(napi_env env, ext_pledge_status status) {
  napi_value message, error, code;
  napi_create_string_utf8(env, ext_pledge_host_status_string(status), NAPI_AUTO_LENGTH,
                          &message);
  napi_create_error(env, NULL, message, &error);
  napi_create_int32(env, status, &code);
  napi_set_named_property(env, error, "status", code);
  return error;
}
static napi_value failure_status(napi_env env, ext_pledge_status status) {
  napi_throw(env, status_error(env, status));
  return NULL;
}
static napi_value service(napi_env env, napi_callback_info info) {
  size_t count = 2;
  napi_value args[2], result;
  if (napi_get_cb_info(env, info, &count, args, NULL, NULL) != napi_ok ||
      count != 2)
    return failure(env, "invalid service arguments");
  size_t on = 0, n = 0;
  char *op = string(env, args[0], &on), *input = string(env, args[1], &n);
  ext_pledge_buffer out = {0};
  ext_pledge_status status = op && strlen(op) == on && input
                          ? ext_pledge_services_call(op, (uint8_t *)input, n, &out)
                          : EXT_PLEDGE_INVALID;
  free(op);
  free(input);
  if (status) {
    ext_pledge_buffer_free(&out);
    return failure_status(env, status);
  }
  napi_status s =
      napi_create_string_utf8(env, (char *)out.data, out.len, &result);
  ext_pledge_buffer_free(&out);
  return s == napi_ok ? result : failure(env, "allocation failed");
}
static napi_value integrity(napi_env env, napi_callback_info info) {
  size_t count = 3, on = 0, rn = 0;
  napi_value args[3], promise, name;
  if (napi_get_cb_info(env, info, &count, args, NULL, NULL) != napi_ok ||
      count != 3)
    return failure(env, "invalid integrity arguments");
  job *j = calloc(1, sizeof(*j));
  if (!j)
    return failure(env, "allocation failed");
  j->operation = string(env, args[0], &on);
  j->root = string(env, args[1], &rn);
  j->input = (uint8_t *)string(env, args[2], &j->input_len);
  if (!j->operation || strlen(j->operation) != on || !j->root ||
      strlen(j->root) != rn || !rn || !j->input)
    goto invalid;
  if (napi_create_promise(env, &j->deferred, &promise) != napi_ok)
    goto invalid;
  napi_create_string_utf8(env, "ext-engine-integrity", NAPI_AUTO_LENGTH, &name);
  if (napi_create_async_work(env, NULL, name, execute, complete, j, &j->work) !=
          napi_ok ||
      napi_queue_async_work(env, j->work) != napi_ok)
    goto invalid;
  return promise;
invalid:
  free_job(env, j);
  return failure(env, "invalid integrity arguments or allocation failure");
}

/* Instance and stream managers. Their C callbacks run on engine threads and
 * block on one JS function per manager. Fields are NUL separated after the
 * operation name; keys and configuration therefore cannot contain NUL. Native
 * calls run on libuv workers so a callback can never wait on the JS thread. */
static const napi_type_tag manager_tag = {0x4e3f1a8c52d70b19ULL,
                                          0x91c0e5b7a6d24f38ULL};
static const napi_type_tag lease_tag = {0x7a21c4d90be35f68ULL,
                                        0x2bd8f6e1479a0c53ULL};
typedef struct {
  ext_pledge_instances *instances;
  ext_pledge_streams *streams;
  napi_threadsafe_function fn;
  napi_env env;
  int cleanup_hook, disposed;
  size_t jobs;
} manager;
typedef struct {
  ext_pledge_lease *lease;
} lease_box;
typedef struct {
  const uint8_t *p;
  size_t n;
} field;
static ext_pledge_status manager_call(manager *m, const ext_pledge_call_options *call,
                               const ext_pledge_cancel *life, ext_pledge_buffer *out,
                               const char *op, const field *fields,
                               size_t count) {
  ext_pledge_call_options fallback = {sizeof(fallback), 30000, NULL, NULL};
  if (!call)
    call = &fallback;
  size_t total = strlen(op) + 1;
  for (size_t i = 0; i < count; i++) {
    if (memchr(fields[i].p, 0, fields[i].n))
      return EXT_PLEDGE_INVALID;
    total += fields[i].n + (i + 1 < count ? 1 : 0);
  }
  uint8_t *frame = malloc(total ? total : 1), *at = frame;
  if (!frame)
    return EXT_PLEDGE_NOMEM;
  size_t n = strlen(op);
  memcpy(at, op, n);
  at += n;
  for (size_t i = 0; i < count; i++) {
    *at++ = 0;
    if (fields[i].n)
      memcpy(at, fields[i].p, fields[i].n);
    at += fields[i].n;
  }
  uint32_t kind = 0;
  ext_pledge_buffer scratch = {0};
  ext_pledge_status s = invoke_js(m->fn, frame, (size_t)(at - frame), call, life,
                           &kind, out ? out : &scratch);
  free(frame);
  ext_pledge_buffer_free(&scratch);
  return s;
}
static void *handle_id(ext_pledge_buffer *out, ext_pledge_status *status) {
  char *end = NULL;
  unsigned long long id = 0;
  if (*status || !out->data || !out->len)
    goto bad;
  char *text = malloc(out->len + 1);
  if (!text)
    goto bad;
  memcpy(text, out->data, out->len);
  text[out->len] = 0;
  id = strtoull(text, &end, 10);
  int valid = id && end && !*end;
  free(text);
  if (valid)
    return (void *)(uintptr_t)id;
bad:
  if (!*status)
    *status = EXT_PLEDGE_INVALID;
  return NULL;
}
static ext_pledge_status instance_validate(void *u, const uint8_t *p, size_t n) {
  field f[] = {{p, n}};
  return manager_call(u, NULL, NULL, NULL, "validate", f, 1);
}
static ext_pledge_status instance_create(void *u, const ext_pledge_call_options *call,
                                  const ext_pledge_cancel *life, const uint8_t *key,
                                  size_t kn, const uint8_t *config, size_t cn,
                                  void **value) {
  ext_pledge_buffer out = {0};
  field f[] = {{key, kn}, {config, cn}};
  ext_pledge_status s = manager_call(u, call, life, &out, "create", f, 2);
  *value = handle_id(&out, &s);
  ext_pledge_buffer_free(&out);
  return s;
}
static ext_pledge_status instance_dispose(void *u, void *value) {
  char id[32];
  snprintf(id, sizeof(id), "%llu", (unsigned long long)(uintptr_t)value);
  field f[] = {{(uint8_t *)id, strlen(id)}};
  return manager_call(u, NULL, NULL, NULL, "dispose", f, 1);
}
static ext_pledge_status stream_open(void *u, const ext_pledge_call_options *call,
                              const ext_pledge_cancel *life, const uint8_t *p,
                              size_t n, void **value) {
  ext_pledge_buffer out = {0};
  field f[] = {{p, n}};
  ext_pledge_status s = manager_call(u, call, life, &out, "open", f, 1);
  *value = handle_id(&out, &s);
  ext_pledge_buffer_free(&out);
  return s;
}
static ext_pledge_status stream_read(void *u, void *value, const ext_pledge_call_options *call,
                              const ext_pledge_cancel *life, uint32_t limit,
                              ext_pledge_emit emit, void *sink) {
  char id[32], count[16];
  snprintf(id, sizeof(id), "%llu", (unsigned long long)(uintptr_t)value);
  snprintf(count, sizeof(count), "%u", limit);
  field f[] = {{(uint8_t *)id, strlen(id)}, {(uint8_t *)count, strlen(count)}};
  ext_pledge_buffer out = {0};
  ext_pledge_status s = manager_call(u, call, life, &out, "read", f, 2);
  if (!s)
    s = emit(sink, out.data, out.len);
  ext_pledge_buffer_free(&out);
  return s;
}
static ext_pledge_status stream_close(void *u, void *value) {
  char id[32];
  snprintf(id, sizeof(id), "%llu", (unsigned long long)(uintptr_t)value);
  field f[] = {{(uint8_t *)id, strlen(id)}};
  return manager_call(u, NULL, NULL, NULL, "close", f, 1);
}
static void stream_release(void *u, void *value) {
  char id[32];
  snprintf(id, sizeof(id), "%llu", (unsigned long long)(uintptr_t)value);
  field f[] = {{(uint8_t *)id, strlen(id)}};
  (void)manager_call(u, NULL, NULL, NULL, "release", f, 1);
}
static void release_manager_function(manager *m) {
  if (m->fn) {
    napi_release_threadsafe_function(m->fn, napi_tsfn_abort);
    m->fn = NULL;
  }
}
static void cleanup_manager(void *data) {
  manager *m = data;
  m->cleanup_hook = 0;
  /* Environment teardown cannot wait for JS. The C manager is left for process
   * exit unless the application closed it explicitly. */
  release_manager_function(m);
}
static void finish_manager(manager *m) {
  if (m->cleanup_hook)
    napi_remove_env_cleanup_hook(m->env, cleanup_manager, m);
  m->cleanup_hook = 0;
  release_manager_function(m);
  m->disposed = 1;
}
static void destroy_manager_external(napi_env env, void *data, void *hint) {
  (void)env;
  (void)hint;
  manager *m = data;
  if (m->cleanup_hook)
    napi_remove_env_cleanup_hook(m->env, cleanup_manager, m);
  release_manager_function(m);
  /* Leak a still-live C manager rather than block the JS finalizer. */
  if (!m->instances && !m->streams && !m->jobs)
    free(m);
}
static napi_value wrap_manager(napi_env env, manager *m, ext_pledge_status status) {
  napi_value out;
  m->env = env;
  if (status || napi_add_env_cleanup_hook(env, cleanup_manager, m) != napi_ok)
    goto fail;
  m->cleanup_hook = 1;
  if (napi_create_external(env, m, destroy_manager_external, NULL, &out) !=
          napi_ok ||
      napi_type_tag_object(env, out, &manager_tag) != napi_ok)
    goto fail;
  return out;
fail:
  release_manager_function(m);
  if (m->instances)
    ext_pledge_instances_destroy(m->instances);
  if (m->streams)
    ext_pledge_streams_destroy(m->streams);
  if (m->cleanup_hook)
    napi_remove_env_cleanup_hook(env, cleanup_manager, m);
  free(m);
  return failure(env, ext_pledge_host_status_string(status ? status : EXT_PLEDGE_IO));
}
static napi_value create_instances(napi_env env, napi_callback_info info) {
  size_t count = 2;
  napi_value args[2];
  uint32_t capacity = 0;
  manager *m = calloc(1, sizeof(*m));
  if (!m || napi_get_cb_info(env, info, &count, args, NULL, NULL) != napi_ok ||
      count != 2 || napi_get_value_uint32(env, args[0], &capacity) != napi_ok ||
      !tsfn(env, args[1], &m->fn)) {
    if (m) {
      release_manager_function(m);
      free(m);
    }
    return failure(env, "invalid instance manager arguments");
  }
  ext_pledge_instance_options options = {sizeof(options),    capacity,
                                  m,                  instance_validate,
                                  instance_create,    instance_dispose,
                                  NULL};
  ext_pledge_status status = ext_pledge_instances_create(&options, &m->instances);
  return wrap_manager(env, m, status);
}
static napi_value create_streams(napi_env env, napi_callback_info info) {
  size_t count = 3;
  napi_value args[3];
  uint32_t capacity = 0, max_age = 0;
  manager *m = calloc(1, sizeof(*m));
  if (!m || napi_get_cb_info(env, info, &count, args, NULL, NULL) != napi_ok ||
      count != 3 || napi_get_value_uint32(env, args[0], &capacity) != napi_ok ||
      napi_get_value_uint32(env, args[1], &max_age) != napi_ok ||
      !tsfn(env, args[2], &m->fn)) {
    if (m) {
      release_manager_function(m);
      free(m);
    }
    return failure(env, "invalid stream manager arguments");
  }
  ext_pledge_stream_options options = {sizeof(options), capacity,      max_age, m,
                                stream_open,     stream_read,   stream_close,
                                stream_release};
  ext_pledge_status status = ext_pledge_streams_create(&options, &m->streams);
  return wrap_manager(env, m, status);
}
typedef struct {
  napi_async_work work;
  napi_deferred deferred;
  napi_ref owner, signal, lease_ref;
  manager *manager;
  lease_box *box;
  ext_pledge_lease *lease;
  ext_pledge_call_options options;
  char *operation;
  char *field[3];
  size_t length[3];
  ext_pledge_buffer output;
  ext_pledge_status status;
} manager_job;
static int is_op(const manager_job *j, const char *name) {
  return !strcmp(j->operation, name);
}
static void manager_execute(napi_env env, void *data) {
  (void)env;
  manager_job *j = data;
  manager *m = j->manager;
  const uint8_t *a = (uint8_t *)j->field[0], *b = (uint8_t *)j->field[1],
                *c = (uint8_t *)j->field[2];
  size_t an = j->length[0], bn = j->length[1], cn = j->length[2];
  if (m->instances) {
    if (is_op(j, "configure"))
      j->status =
          ext_pledge_instances_configure(m->instances, a, an, b, bn, c, cn, &j->options);
    else if (is_op(j, "acquire"))
      j->status = ext_pledge_instances_acquire(m->instances, a, an, &j->lease);
    else if (is_op(j, "release"))
      j->status = ext_pledge_lease_release(j->lease);
    else if (is_op(j, "remove"))
      j->status = ext_pledge_instances_remove(m->instances, a, an);
    else if (is_op(j, "close"))
      j->status = ext_pledge_instances_close(m->instances, &j->options);
    else if (is_op(j, "destroy")) {
      int64_t end = now() + j->options.timeout_ms;
      do {
        j->status = ext_pledge_instances_destroy(m->instances);
        if (j->status == EXT_PLEDGE_DRAINING)
          nanosleep(&(struct timespec){0, 10000000}, NULL);
      } while (j->status == EXT_PLEDGE_DRAINING &&
               !ext_pledge_cancel_is_signaled(j->options.cancel) && now() < end);
    } else
      j->status = EXT_PLEDGE_INVALID;
  } else if (m->streams) {
    if (is_op(j, "open"))
      j->status =
          ext_pledge_streams_open(m->streams, a, an, b, bn, &j->options, &j->output);
    else if (is_op(j, "read")) {
      char *end = NULL, *limit_end = NULL;
      unsigned long long sequence = strtoull(j->field[2], &end, 10);
      unsigned long limit = end && *end == ' ' ? strtoul(end + 1, &limit_end, 10)
                                              : 0;
      if (!limit_end || *limit_end || !limit || limit > 0xffffffffUL)
        j->status = EXT_PLEDGE_INVALID;
      else
        j->status = ext_pledge_streams_read(m->streams, a, an, j->field[1], sequence,
                                     (uint32_t)limit, &j->options, &j->output);
    } else if (is_op(j, "remove"))
      j->status = ext_pledge_streams_remove(m->streams, a, an, j->field[1]);
    else if (is_op(j, "close"))
      j->status = ext_pledge_streams_close(m->streams);
    else if (is_op(j, "destroy")) {
      int64_t end = now() + j->options.timeout_ms;
      do {
        j->status = ext_pledge_streams_destroy(m->streams);
        if (j->status == EXT_PLEDGE_DRAINING)
          nanosleep(&(struct timespec){0, 10000000}, NULL);
      } while (j->status == EXT_PLEDGE_DRAINING &&
               !ext_pledge_cancel_is_signaled(j->options.cancel) && now() < end);
    } else
      j->status = EXT_PLEDGE_INVALID;
  } else
    j->status = EXT_PLEDGE_CLOSED;
}
static void free_manager_job(napi_env env, manager_job *j) {
  if (j->owner)
    napi_delete_reference(env, j->owner);
  if (j->signal)
    napi_delete_reference(env, j->signal);
  if (j->lease_ref)
    napi_delete_reference(env, j->lease_ref);
  if (j->work)
    napi_delete_async_work(env, j->work);
  free(j->operation);
  for (int i = 0; i < 3; i++)
    free(j->field[i]);
  ext_pledge_buffer_free(&j->output);
  free(j);
}
static void free_lease_box(napi_env env, void *data, void *hint) {
  (void)env;
  (void)hint;
  /* An unreleased lease is intentionally leaked: releasing here could run a
   * disposer on the JS thread and wait on JS. Applications must release. */
  free(data);
}
static void manager_complete(napi_env env, napi_status code, void *data) {
  manager_job *j = data;
  manager *m = j->manager;
  napi_value value;
  if (code != napi_ok && !j->status)
    j->status = EXT_PLEDGE_IO;
  if (j->status) {
    napi_value message, status;
    napi_create_string_utf8(env, ext_pledge_host_status_string(j->status),
                            NAPI_AUTO_LENGTH, &message);
    napi_create_error(env, NULL, message, &value);
    napi_create_int32(env, j->status, &status);
    napi_set_named_property(env, value, "status", status);
    napi_reject_deferred(env, j->deferred, value);
  } else if (is_op(j, "acquire") && j->lease) {
    lease_box *box = malloc(sizeof(*box));
    if (box && napi_create_external(env, box, free_lease_box, NULL, &value) == napi_ok &&
        napi_type_tag_object(env, value, &lease_tag) == napi_ok) {
      box->lease = j->lease;
      napi_resolve_deferred(env, j->deferred, value);
    } else {
      free(box);
      ext_pledge_lease_release(j->lease);
      napi_value message;
      napi_create_string_utf8(env, "allocation failed", NAPI_AUTO_LENGTH,
                              &message);
      napi_create_error(env, NULL, message, &value);
      napi_reject_deferred(env, j->deferred, value);
    }
  } else {
    napi_create_string_utf8(env,
                            j->output.data ? (char *)j->output.data : "null",
                            j->output.data ? j->output.len : 4, &value);
    napi_resolve_deferred(env, j->deferred, value);
  }
  if (!j->status && is_op(j, "destroy")) {
    m->instances = NULL;
    m->streams = NULL;
    finish_manager(m);
  }
  m->jobs--;
  free_manager_job(env, j);
}
/* request(manager, operation, a, b, c, timeout, cancel[, lease]) */
static napi_value manager_request(napi_env env, napi_callback_info info) {
  size_t count = 8;
  napi_value args[8], promise, name;
  if (napi_get_cb_info(env, info, &count, args, NULL, NULL) != napi_ok ||
      count < 7)
    return failure(env, "invalid manager call arguments");
  manager_job *j = calloc(1, sizeof(*j));
  if (!j)
    return failure(env, "allocation failed");
  size_t on = 0;
  void *cancel = NULL;
  j->options.struct_size = sizeof(j->options);
  if (!external(env, args[0], &manager_tag, (void **)&j->manager) ||
      !external(env, args[6], &cancel_tag, &cancel) ||
      napi_get_value_uint32(env, args[5], &j->options.timeout_ms) != napi_ok ||
      !j->options.timeout_ms || !(j->operation = string(env, args[1], &on)) ||
      strlen(j->operation) != on)
    goto invalid;
  for (int i = 0; i < 3; i++)
    if (!(j->field[i] = string(env, args[2 + i], &j->length[i])))
      goto invalid;
  if (j->manager->disposed)
    goto invalid;
  if (count == 8) {
    lease_box *box = NULL;
    if (!external(env, args[7], &lease_tag, (void **)&box) || !box->lease)
      goto invalid;
    j->box = box;
    j->lease = box->lease;
    box->lease = NULL; /* exactly one release per lease */
    if (napi_create_reference(env, args[7], 1, &j->lease_ref) != napi_ok)
      goto invalid;
  }
  j->options.cancel = cancel;
  if (napi_create_reference(env, args[0], 1, &j->owner) != napi_ok ||
      napi_create_reference(env, args[6], 1, &j->signal) != napi_ok ||
      napi_create_promise(env, &j->deferred, &promise) != napi_ok)
    goto invalid;
  napi_create_string_utf8(env, "ext-engine-manager", NAPI_AUTO_LENGTH, &name);
  if (napi_create_async_work(env, NULL, name, manager_execute,
                             manager_complete, j, &j->work) != napi_ok ||
      napi_queue_async_work(env, j->work) != napi_ok)
    goto invalid;
  j->manager->jobs++;
  return promise;
invalid:
  if (j->box && !j->box->lease)
    j->box->lease = j->lease;
  free_manager_job(env, j);
  return failure(env, "invalid manager call or allocation failure");
}
static napi_value lease_info(napi_env env, napi_callback_info info) {
  size_t count = 1;
  napi_value arg, out, revision, id;
  lease_box *box = NULL;
  if (napi_get_cb_info(env, info, &count, &arg, NULL, NULL) != napi_ok ||
      count != 1 || !external(env, arg, &lease_tag, (void **)&box) ||
      !box->lease)
    return failure(env, "invalid lease");
  size_t n = 0;
  const uint8_t *rev = ext_pledge_lease_revision(box->lease, &n);
  if (napi_create_object(env, &out) != napi_ok ||
      napi_create_string_utf8(env, (const char *)rev, n, &revision) !=
          napi_ok ||
      napi_create_double(env, (double)(uintptr_t)ext_pledge_lease_value(box->lease),
                         &id) != napi_ok)
    return failure(env, "allocation failed");
  napi_set_named_property(env, out, "revision", revision);
  napi_set_named_property(env, out, "id", id);
  return out;
}
/* The package store (ext_store_*) and the read-only layered view over several
 * stores (ext_layered_*). Either is an external; its calls run on libuv
 * workers, since they read and write files, and resolve with the installed
 * manifest, the id list or a report as a string (a layered load resolves with
 * the manifest and the layer that served it). A job holds a reference to the
 * external, so it cannot be collected while one runs; closing with jobs
 * outstanding lets the last of them close it. */
static const napi_type_tag store_tag = {0x5b1d9e3a07c24f86ULL,
                                        0xa3f60d82e91b7c45ULL};
typedef struct {
  ext_pledge_store *store;
  ext_pledge_layered *layered;
  size_t jobs;
  int closing, finalized;
} store_box;
/* The arguments of resolveEntrypoint, in the order of ext_pledge_store_resolve_entrypoint:
 * id, contract, version, protocol, reviewed digest, os and arch, the last two
 * NULL for the platform the engine was built for. installArchive uses the first
 * two for the pinned SHA-256 and the expected id, and max_bytes for the archive
 * limit. */
#define STORE_FIELDS 7
typedef struct {
  napi_async_work work;
  napi_deferred deferred;
  napi_ref owner;
  store_box *box;
  char *operation, *argument;
  char *fields[STORE_FIELDS];
  uint32_t flags;
  uint64_t max_bytes;
  ext_pledge_buffer output;
  size_t layer;
  int with_layer;
  ext_pledge_status status;
} store_job;
static void settle_store(store_box *box) {
  if (box->jobs)
    return;
  if (box->closing || box->finalized) {
    if (box->store)
      ext_pledge_store_close(box->store);
    box->store = NULL;
    if (box->layered)
      ext_pledge_layered_close(box->layered);
    box->layered = NULL;
  }
  if (box->finalized)
    free(box);
}
static void destroy_store_external(napi_env env, void *data, void *hint) {
  (void)env;
  (void)hint;
  store_box *box = data;
  box->finalized = 1;
  settle_store(box);
}
static napi_value open_store(napi_env env, napi_callback_info info) {
  size_t count = 5, rn = 0, mn = 0;
  napi_value args[5], out;
  int64_t artifact = 0, tree_bytes = 0;
  uint32_t tree_files = 0;
  if (napi_get_cb_info(env, info, &count, args, NULL, NULL) != napi_ok ||
      count != 5)
    return failure(env, "invalid store arguments");
  char *root = string(env, args[0], &rn);
  if (!root || strlen(root) != rn || !rn ||
      napi_get_value_int64(env, args[1], &artifact) != napi_ok || artifact < 0 ||
      napi_get_value_uint32(env, args[2], &tree_files) != napi_ok ||
      napi_get_value_int64(env, args[3], &tree_bytes) != napi_ok ||
      tree_bytes < 0) {
    free(root);
    return failure(env, "invalid store arguments");
  }
  store_box *box = calloc(1, sizeof(*box));
  ext_pledge_store_limits limits = {(uint64_t)artifact, tree_files,
                             (uint64_t)tree_bytes};
  char *manifest = string(env,args[4],&mn);
  ext_pledge_store_layout layout={manifest,NULL};
  ext_pledge_status status = !manifest || strlen(manifest)!=mn ? EXT_PLEDGE_INVALID : box ? ext_pledge_store_open_with_layout(root, &limits, &layout, &box->store) : EXT_PLEDGE_NOMEM;
  free(manifest);
  free(root);
  if (status) {
    free(box);
    return failure_status(env, status);
  }
  if (napi_create_external(env, box, destroy_store_external, NULL, &out) !=
      napi_ok) {
    ext_pledge_store_close(box->store);
    free(box);
    return failure(env, "allocation failed");
  }
  /* The external owns the box from here on. */
  if (napi_type_tag_object(env, out, &store_tag) != napi_ok)
    return failure(env, "allocation failed");
  return out;
}
static napi_value open_layered(napi_env env, napi_callback_info info) {
  size_t count = 5;
  napi_value args[5], out;
  int64_t artifact = 0, tree_bytes = 0;
  uint32_t tree_files = 0, length = 0;
  bool is_array = false;
  if (napi_get_cb_info(env, info, &count, args, NULL, NULL) != napi_ok ||
      count != 5 || napi_is_array(env, args[0], &is_array) != napi_ok ||
      !is_array || napi_get_array_length(env, args[0], &length) != napi_ok ||
      !length || napi_get_value_int64(env, args[1], &artifact) != napi_ok ||
      artifact < 0 || napi_get_value_uint32(env, args[2], &tree_files) != napi_ok ||
      napi_get_value_int64(env, args[3], &tree_bytes) != napi_ok ||
      tree_bytes < 0)
    return failure(env, "invalid layered store arguments");
  char **roots = calloc(length, sizeof(*roots));
  store_box *box = calloc(1, sizeof(*box));
  ext_pledge_status status = roots && box ? EXT_PLEDGE_OK : EXT_PLEDGE_NOMEM;
  for (uint32_t i = 0; !status && i < length; i++) {
    napi_value item;
    size_t n = 0;
    if (napi_get_element(env, args[0], i, &item) != napi_ok ||
        !(roots[i] = string(env, item, &n)) || strlen(roots[i]) != n || !n)
      status = EXT_PLEDGE_INVALID;
  }
  ext_pledge_store_limits limits = {(uint64_t)artifact, tree_files,
                             (uint64_t)tree_bytes};
  size_t mn=0; char *manifest=string(env,args[4],&mn);
  ext_pledge_store_layout layout={manifest,NULL};
  if(!manifest || strlen(manifest)!=mn) status=EXT_PLEDGE_INVALID;
  if (!status)
    status = ext_pledge_layered_open_with_layout((const char *const *)roots, length, &limits, &layout,
                              &box->layered);
  free(manifest);
  for (uint32_t i = 0; roots && i < length; i++)
    free(roots[i]);
  free(roots);
  if (status) {
    free(box);
    return failure_status(env, status);
  }
  if (napi_create_external(env, box, destroy_store_external, NULL, &out) !=
      napi_ok) {
    ext_pledge_layered_close(box->layered);
    free(box);
    return failure(env, "allocation failed");
  }
  /* The external owns the box from here on. */
  if (napi_type_tag_object(env, out, &store_tag) != napi_ok)
    return failure(env, "allocation failed");
  return out;
}
static void layered_execute(store_job *j) {
  ext_pledge_layered *l = j->box->layered;
  if (!strcmp(j->operation, "load")) {
    j->with_layer = 1;
    j->status = ext_pledge_layered_load(l, j->argument, &j->output, &j->layer);
  } else if (!strcmp(j->operation, "list"))
    j->status = ext_pledge_layered_list(l, &j->output);
  else if (!strcmp(j->operation, "verify"))
    j->status = ext_pledge_layered_verify(l, &j->output);
  else if (!strcmp(j->operation, "listUnverified"))
    j->status = ext_pledge_layered_list_unverified(l, &j->output);
  else
    j->status = EXT_PLEDGE_INVALID;
}
static void store_execute(napi_env env, void *data) {
  (void)env;
  store_job *j = data;
  ext_pledge_store *s = j->box->store;
  if (j->box->layered) {
    layered_execute(j);
    return;
  }
  if (!strcmp(j->operation, "install"))
    j->status = ext_pledge_store_install(s, j->argument, j->flags, &j->output);
  else if (!strcmp(j->operation, "upgrade"))
    j->status = ext_pledge_store_upgrade(s, j->argument, j->flags, &j->output);
  else if (!strcmp(j->operation, "replace"))
    j->status = ext_pledge_store_replace(s, j->argument, j->flags, &j->output);
  else if (!strcmp(j->operation, "remove"))
    j->status = ext_pledge_store_remove(s, j->argument);
  else if (!strcmp(j->operation, "installArchive"))
    j->status = ext_pledge_store_install_archive(s, j->argument,
                                          j->fields[0] ? j->fields[0] : "",
                                          j->fields[1], j->flags, j->max_bytes,
                                          &j->output);
  else if (!strcmp(j->operation, "receipt"))
    j->status = ext_pledge_store_receipt(s, j->argument, &j->output);
  else if (!strcmp(j->operation, "load"))
    j->status = ext_pledge_store_load(s, j->argument, &j->output);
  else if (!strcmp(j->operation, "ids"))
    j->status = ext_pledge_store_ids(s, &j->output);
  else if (!strcmp(j->operation, "list"))
    j->status = ext_pledge_store_list(s, &j->output);
  else if (!strcmp(j->operation, "verify"))
    j->status = ext_pledge_store_verify(s, &j->output);
  else if (!strcmp(j->operation, "listUnverified"))
    j->status = ext_pledge_store_list_unverified(s, &j->output);
  else if (!strcmp(j->operation, "resolveEntrypoint"))
    j->status = ext_pledge_store_resolve_entrypoint(
        s, j->fields[0], j->fields[1], j->fields[2], j->fields[3], j->fields[4],
        j->fields[5], j->fields[6], &j->output);
  else
    j->status = EXT_PLEDGE_INVALID;
}
static void free_store_job(napi_env env, store_job *j) {
  if (j->owner)
    napi_delete_reference(env, j->owner);
  if (j->work)
    napi_delete_async_work(env, j->work);
  free(j->operation);
  free(j->argument);
  for (size_t i = 0; i < STORE_FIELDS; i++)
    free(j->fields[i]);
  ext_pledge_buffer_free(&j->output);
  free(j);
}
/* Reads the STORE_FIELDS strings of a resolveEntrypoint call; null or undefined
 * leaves a field NULL. */
static int store_fields(napi_env env, napi_value list, char **fields) {
  bool is_array = false;
  uint32_t length = 0;
  if (napi_is_array(env, list, &is_array) != napi_ok || !is_array ||
      napi_get_array_length(env, list, &length) != napi_ok ||
      length != STORE_FIELDS)
    return 0;
  for (uint32_t i = 0; i < length; i++) {
    napi_value item;
    napi_valuetype type;
    size_t n = 0;
    if (napi_get_element(env, list, i, &item) != napi_ok ||
        napi_typeof(env, item, &type) != napi_ok)
      return 0;
    if (type == napi_null || type == napi_undefined)
      continue;
    if (!(fields[i] = string(env, item, &n)) || strlen(fields[i]) != n)
      return 0;
  }
  return 1;
}
static void store_complete(napi_env env, napi_status code, void *data) {
  store_job *j = data;
  store_box *box = j->box;
  napi_value value;
  if (code != napi_ok && !j->status)
    j->status = EXT_PLEDGE_IO;
  if (j->status) {
    napi_value message, status;
    napi_create_string_utf8(env, ext_pledge_host_status_string(j->status),
                            NAPI_AUTO_LENGTH, &message);
    napi_create_error(env, NULL, message, &value);
    napi_create_int32(env, j->status, &status);
    napi_set_named_property(env, value, "status", status);
    napi_reject_deferred(env, j->deferred, value);
  } else {
    napi_create_string_utf8(env,
                            j->output.data ? (char *)j->output.data : "null",
                            j->output.data ? j->output.len : 4, &value);
    if (j->with_layer) {
      napi_value result, layer;
      napi_create_object(env, &result);
      napi_set_named_property(env, result, "manifest", value);
      napi_create_double(env, (double)j->layer, &layer);
      napi_set_named_property(env, result, "layer", layer);
      value = result;
    }
    napi_resolve_deferred(env, j->deferred, value);
  }
  free_store_job(env, j);
  box->jobs--;
  settle_store(box);
}
/* storeRequest(store, operation, argument, flags[, fields[, maxBytes]]). */
static napi_value store_request(napi_env env, napi_callback_info info) {
  size_t count = 6, on = 0, an = 0;
  napi_value args[6], promise, name;
  int64_t max_bytes = 0;
  if (napi_get_cb_info(env, info, &count, args, NULL, NULL) != napi_ok ||
      count < 4 || count > 6)
    return failure(env, "invalid store call");
  store_job *j = calloc(1, sizeof(*j));
  if (!j)
    return failure(env, "allocation failed");
  if (!external(env, args[0], &store_tag, (void **)&j->box) ||
      !(j->box->store || j->box->layered) || j->box->closing ||
      !(j->operation = string(env, args[1], &on)) ||
      strlen(j->operation) != on ||
      !(j->argument = string(env, args[2], &an)) || strlen(j->argument) != an ||
      napi_get_value_uint32(env, args[3], &j->flags) != napi_ok ||
      (count >= 5 && !store_fields(env, args[4], j->fields)) ||
      (count == 6 && (napi_get_value_int64(env, args[5], &max_bytes) != napi_ok ||
                      max_bytes < 0)))
    goto invalid;
  j->max_bytes = (uint64_t)max_bytes;
  if (napi_create_reference(env, args[0], 1, &j->owner) != napi_ok ||
      napi_create_promise(env, &j->deferred, &promise) != napi_ok)
    goto invalid;
  napi_create_string_utf8(env, "ext-engine-store", NAPI_AUTO_LENGTH, &name);
  if (napi_create_async_work(env, NULL, name, store_execute, store_complete, j,
                             &j->work) != napi_ok ||
      napi_queue_async_work(env, j->work) != napi_ok)
    goto invalid;
  j->box->jobs++;
  return promise;
invalid:
  free_store_job(env, j);
  return failure(env, "invalid store call or allocation failure");
}
static napi_value close_store(napi_env env, napi_callback_info info) {
  size_t count = 1;
  napi_value arg;
  store_box *box = NULL;
  if (napi_get_cb_info(env, info, &count, &arg, NULL, NULL) != napi_ok ||
      count != 1 || !external(env, arg, &store_tag, (void **)&box))
    return failure(env, "invalid store");
  box->closing = 1;
  settle_store(box);
  return undefined(env);
}
/* Writer handles are used only on the JS thread. The scoped JS helper retains
 * the external across awaited store jobs; collection is a fallback release. */
static const napi_type_tag writer_tag = {0x25b846124fce4981ULL, 0x9ab1448a06de3990ULL};
typedef struct { uint64_t handle; } writer_box;
static ext_pledge_status release_writer(writer_box *box) {
  uint64_t handle = box->handle;
  box->handle = 0;
  return handle ? ext_pledge_close(handle) : EXT_PLEDGE_OK;
}
static void destroy_writer(napi_env env, void *data, void *hint) {
  (void)env; (void)hint;
  release_writer(data);
  free(data);
}
static napi_value open_writer(napi_env env, napi_callback_info info) {
  size_t count = 1, len = 0;
  napi_value arg, out;
  if (napi_get_cb_info(env, info, &count, &arg, NULL, NULL) != napi_ok || count != 1)
    return failure(env, "invalid writer config");
  char *config = string(env, arg, &len);
  if (!config) return failure(env, "invalid writer config");
  writer_box *box = calloc(1, sizeof(*box));
  ext_pledge_status s = box ? ext_pledge_open(config, len, &box->handle) : EXT_PLEDGE_NOMEM;
  free(config);
  if (s) { free(box); return failure_status(env, s); }
  if (napi_create_external(env, box, destroy_writer, NULL, &out) != napi_ok) {
    release_writer(box); free(box); return failure(env, "allocation failed");
  }
  if (napi_type_tag_object(env, out, &writer_tag) != napi_ok)
    return failure(env, "allocation failed");
  return out;
}
static napi_value close_writer(napi_env env, napi_callback_info info) {
  size_t count = 1;
  napi_value arg;
  writer_box *box = NULL;
  if (napi_get_cb_info(env, info, &count, &arg, NULL, NULL) != napi_ok ||
      count != 1 || !external(env, arg, &writer_tag, (void **)&box))
    return failure(env, "invalid writer");
  ext_pledge_status s = release_writer(box);
  return s ? failure_status(env, s) : undefined(env);
}

static const napi_type_tag peer_tag = {0xd2659abebee33bb4ULL,
                                       0x9882671665046271ULL};
typedef struct {
  uint64_t handle;
#if !defined(_WIN32)
  int notify_fd;
#endif
} peer_box;
typedef struct {
  napi_async_work work;
  napi_deferred deferred;
  napi_ref owner;
  uint64_t handle;
  char *operation, *input, *output;
  size_t input_len, output_len;
  ext_pledge_status status;
  bool close;
} peer_job;

static napi_value peer_status_error(napi_env env, ext_pledge_status status) {
  napi_value error = status_error(env, status), code;
  if (napi_create_string_utf8(env, ext_pledge_code_name(status), NAPI_AUTO_LENGTH,
                             &code) == napi_ok)
    napi_set_named_property(env, error, "code", code);
  return error;
}

static void destroy_peer(napi_env env, void *data, void *hint) {
  (void)env;
  (void)hint;
  peer_box *box = data;
  if (box->handle)
    ext_pledge_close(box->handle);
#if !defined(_WIN32)
  if (box->notify_fd >= 0)
    close(box->notify_fd);
#endif
  free(box);
}

static napi_value open_peer(napi_env env, napi_callback_info info) {
  size_t count = 1, len = 0;
  napi_value arg, result;
  if (napi_get_cb_info(env, info, &count, &arg, NULL, NULL) != napi_ok ||
      count != 1)
    return failure(env, "invalid peer config");
  char *config = string(env, arg, &len);
  if (!config)
    return failure(env, "invalid peer config");
  peer_box *box = calloc(1, sizeof(*box));
#if !defined(_WIN32)
  if (box)
    box->notify_fd = -1;
#endif
  ext_pledge_status status =
      box ? ext_pledge_open(config, len, &box->handle) : EXT_PLEDGE_NOMEM;
  free(config);
  if (status) {
    free(box);
    napi_throw(env, peer_status_error(env, status));
    return NULL;
  }
#if !defined(_WIN32)
  {
    char *fd_text = NULL;
    size_t fd_len = 0;
    if (ext_pledge_call(box->handle, "notify_fd", "{}", 2, &fd_text, &fd_len) ==
            EXT_PLEDGE_OK &&
        fd_text && fd_len) {
      long long raw = strtoll(fd_text, NULL, 10);
      if (raw >= 0)
        box->notify_fd = fcntl((int)raw, F_DUPFD_CLOEXEC, 3);
    }
    ext_pledge_free(fd_text);
  }
#endif
  if (napi_create_external(env, box, destroy_peer, NULL, &result) != napi_ok) {
    destroy_peer(env, box, NULL);
    return failure(env, "allocation failed");
  }
  if (napi_type_tag_object(env, result, &peer_tag) != napi_ok)
    return failure(env, "allocation failed");
  return result;
}

#if !defined(_WIN32)
typedef struct {
  napi_env env;
  napi_deferred deferred;
  napi_ref owner;
  uint64_t handle;
  uint32_t max;
  int poll_fd;
  int settled;
  int closing_handles;
  uv_poll_t poll;
  uv_timer_t timer;
} peer_poll_job;

static void on_peer_uv_close(uv_handle_t *h) {
  peer_poll_job *j = h->data;
  if (h == (uv_handle_t *)&j->poll && j->poll_fd >= 0) {
    close(j->poll_fd);
    j->poll_fd = -1;
  }
  if (--j->closing_handles == 0)
    free(j);
}

static void settle_peer_poll(peer_poll_job *j, ext_pledge_status status,
                             char *out, size_t out_len) {
  if (j->settled) {
    ext_pledge_free(out);
    return;
  }
  j->settled = 1;
  uv_poll_stop(&j->poll);
  uv_timer_stop(&j->timer);

  napi_handle_scope scope = NULL;
  if (napi_open_handle_scope(j->env, &scope) == napi_ok) {
    napi_value reply = NULL;
    if (!status &&
        napi_create_string_utf8(j->env, out ? out : "[]", out ? out_len : 2,
                                &reply) != napi_ok)
      status = EXT_PLEDGE_IO;
    if (status)
      napi_reject_deferred(j->env, j->deferred, peer_status_error(j->env, status));
    else
      napi_resolve_deferred(j->env, j->deferred, reply);
    if (j->owner) {
      napi_delete_reference(j->env, j->owner);
      j->owner = NULL;
    }
    napi_close_handle_scope(j->env, scope);
  }
  ext_pledge_free(out);
  uv_close((uv_handle_t *)&j->poll, on_peer_uv_close);
  uv_close((uv_handle_t *)&j->timer, on_peer_uv_close);
}

static void on_peer_poll(uv_poll_t *handle, int uv_status, int events) {
  (void)events;
  peer_poll_job *j = handle->data;
  if (j->settled)
    return;
  char req[64];
  int rlen = snprintf(req, sizeof req, "{\"timeout_ms\":0,\"max\":%u}", j->max);
  char *out = NULL;
  size_t out_len = 0;
  ext_pledge_status s =
      ext_pledge_call(j->handle, "events", req, (size_t)rlen, &out, &out_len);
  if (s == EXT_PLEDGE_OK && out && out_len == 2 && !memcmp(out, "[]", 2) &&
      uv_status >= 0) {
    ext_pledge_free(out);
    return; /* spurious wakeup or another waiter drained first */
  }
  settle_peer_poll(j, s, out, out_len);
}

static void on_peer_timer(uv_timer_t *handle) {
  peer_poll_job *j = handle->data;
  if (j->settled)
    return;
  char req[64];
  int rlen = snprintf(req, sizeof req, "{\"timeout_ms\":0,\"max\":%u}", j->max);
  char *out = NULL;
  size_t out_len = 0;
  ext_pledge_status s =
      ext_pledge_call(j->handle, "events", req, (size_t)rlen, &out, &out_len);
  settle_peer_poll(j, s, out, out_len);
}
#endif

static void free_peer_job(napi_env env, peer_job *job);
static void execute_peer(napi_env env, void *data);
static void complete_peer(napi_env env, napi_status code, void *data);

static napi_value wait_peer_events(napi_env env, napi_callback_info info) {
  size_t count = 3;
  napi_value args[3], promise;
  peer_box *box = NULL;
  uint32_t timeout_ms = 0, max = 64;
  if (napi_get_cb_info(env, info, &count, args, NULL, NULL) != napi_ok ||
      count != 3 || !external(env, args[0], &peer_tag, (void **)&box) ||
      napi_get_value_uint32(env, args[1], &timeout_ms) != napi_ok ||
      napi_get_value_uint32(env, args[2], &max) != napi_ok || !max)
    return failure(env, "invalid peer events call");
  if (!box->handle) {
    napi_throw(env, peer_status_error(env, EXT_PLEDGE_CLOSED));
    return NULL;
  }

  /* Fast non-blocking drain directly on the JS event-loop thread. */
  char req[64];
  int rlen = snprintf(req, sizeof req, "{\"timeout_ms\":0,\"max\":%u}", max);
  char *out = NULL;
  size_t out_len = 0;
  ext_pledge_status s =
      ext_pledge_call(box->handle, "events", req, (size_t)rlen, &out, &out_len);
  if (s != EXT_PLEDGE_OK || timeout_ms == 0 ||
      !(out && out_len == 2 && !memcmp(out, "[]", 2))) {
    napi_deferred deferred = NULL;
    if (napi_create_promise(env, &deferred, &promise) != napi_ok) {
      ext_pledge_free(out);
      return failure(env, "allocation failed");
    }
    napi_value reply = NULL;
    if (!s &&
        napi_create_string_utf8(env, out ? out : "[]", out ? out_len : 2,
                                &reply) != napi_ok)
      s = EXT_PLEDGE_IO;
    if (s)
      napi_reject_deferred(env, deferred, peer_status_error(env, s));
    else
      napi_resolve_deferred(env, deferred, reply);
    ext_pledge_free(out);
    return promise;
  }
  ext_pledge_free(out);

#if !defined(_WIN32)
  uv_loop_t *loop = NULL;
  if (box->notify_fd >= 0 && napi_get_uv_event_loop(env, &loop) == napi_ok &&
      loop) {
    int poll_fd = fcntl(box->notify_fd, F_DUPFD_CLOEXEC, 3);
    if (poll_fd >= 0) {
      peer_poll_job *j = calloc(1, sizeof *j);
      if (!j) {
        close(poll_fd);
        return failure_status(env, EXT_PLEDGE_NOMEM);
      }
      j->env = env;
      j->handle = box->handle;
      j->max = max;
      j->poll_fd = poll_fd;
      j->closing_handles = 2;
      if (napi_create_reference(env, args[0], 1, &j->owner) != napi_ok ||
          napi_create_promise(env, &j->deferred, &promise) != napi_ok) {
        if (j->owner)
          napi_delete_reference(env, j->owner);
        close(poll_fd);
        free(j);
        return failure(env, "allocation failed");
      }
      if (uv_poll_init(loop, &j->poll, poll_fd) != 0) {
        napi_delete_reference(env, j->owner);
        close(poll_fd);
        free(j);
        return failure(env, "poll init failed");
      }
      j->poll.data = j;
      if (uv_timer_init(loop, &j->timer) != 0) {
        j->closing_handles = 1;
        napi_delete_reference(env, j->owner);
        uv_close((uv_handle_t *)&j->poll, on_peer_uv_close);
        return failure(env, "timer init failed");
      }
      j->timer.data = j;
      if (uv_poll_start(&j->poll, UV_READABLE, on_peer_poll) != 0 ||
          uv_timer_start(&j->timer, on_peer_timer, timeout_ms, 0) != 0) {
        uv_poll_stop(&j->poll);
        uv_timer_stop(&j->timer);
        napi_delete_reference(env, j->owner);
        j->owner = NULL;
        uv_close((uv_handle_t *)&j->poll, on_peer_uv_close);
        uv_close((uv_handle_t *)&j->timer, on_peer_uv_close);
        return failure(env, "poll start failed");
      }
      return promise;
    }
  }
#endif

  /* Fallback when notify_fd / uv_poll_t is unavailable (e.g. Windows). */
  napi_value name;
  peer_job *job = calloc(1, sizeof(*job));
  if (!job)
    return failure_status(env, EXT_PLEDGE_NOMEM);
  job->handle = box->handle;
  job->operation = strdup("events");
  char fb[80];
  int flen = snprintf(fb, sizeof fb, "{\"timeout_ms\":%u,\"max\":%u}",
                      timeout_ms, max);
  job->input = strdup(fb);
  job->input_len = (size_t)flen;
  if (!job->operation || !job->input ||
      napi_create_reference(env, args[0], 1, &job->owner) != napi_ok ||
      napi_create_promise(env, &job->deferred, &promise) != napi_ok ||
      napi_create_string_utf8(env, "ext-engine-peer", NAPI_AUTO_LENGTH, &name) !=
          napi_ok ||
      napi_create_async_work(env, NULL, name, execute_peer, complete_peer, job,
                             &job->work) != napi_ok ||
      napi_queue_async_work(env, job->work) != napi_ok) {
    free_peer_job(env, job);
    return failure(env, "invalid peer events call or allocation failure");
  }
  return promise;
}

static void free_peer_job(napi_env env, peer_job *job) {
  if (job->owner)
    napi_delete_reference(env, job->owner);
  if (job->work)
    napi_delete_async_work(env, job->work);
  free(job->operation);
  free(job->input);
  ext_pledge_free(job->output);
  free(job);
}

static void execute_peer(napi_env env, void *data) {
  (void)env;
  peer_job *job = data;
  if (job->close) {
    job->status = ext_pledge_close(job->handle);
  } else {
    job->status =
        ext_pledge_call(job->handle, job->operation, job->input, job->input_len,
                        &job->output, &job->output_len);
  }
}

static void complete_peer(napi_env env, napi_status code, void *data) {
  peer_job *job = data;
  napi_value reply = NULL;
  if (code != napi_ok && !job->status)
    job->status = EXT_PLEDGE_IO;
  if (!job->status && !job->close &&
      napi_create_string_utf8(env, job->output ? job->output : "null",
                              job->output ? job->output_len : 4, &reply) != napi_ok)
    job->status = EXT_PLEDGE_IO;
  if (job->status) {
    napi_reject_deferred(env, job->deferred, peer_status_error(env, job->status));
  } else {
    napi_resolve_deferred(env, job->deferred,
                          job->close ? undefined(env) : reply);
  }
  free_peer_job(env, job);
}

/* The native handle table pins calls already in flight during close. Keep the
 * JS external alive until each job returns so its finalizer cannot race close. */
static napi_value request_peer(napi_env env, napi_callback_info info) {
  size_t count = 3, len = 0;
  napi_value args[3], promise, name;
  void *data = NULL;
  peer_box *box = NULL;
  if (napi_get_cb_info(env, info, &count, args, NULL, &data) != napi_ok ||
      count != (data ? 1u : 3u) ||
      !external(env, args[0], &peer_tag, (void **)&box))
    return failure(env, "invalid peer call");
  if (!box->handle) {
    napi_throw(env, peer_status_error(env, EXT_PLEDGE_CLOSED));
    return NULL;
  }
  peer_job *job = calloc(1, sizeof(*job));
  if (!job)
    return failure_status(env, EXT_PLEDGE_NOMEM);
  job->handle = box->handle;
  job->close = data != NULL;
  if (!job->close &&
      (!(job->operation = string(env, args[1], &len)) ||
       strlen(job->operation) != len ||
       !(job->input = string(env, args[2], &job->input_len))))
    goto invalid;
  if (napi_create_reference(env, args[0], 1, &job->owner) != napi_ok ||
      napi_create_promise(env, &job->deferred, &promise) != napi_ok ||
      napi_create_string_utf8(env, "ext-engine-peer", NAPI_AUTO_LENGTH, &name) !=
          napi_ok ||
      napi_create_async_work(env, NULL, name, execute_peer, complete_peer, job,
                             &job->work) != napi_ok ||
      napi_queue_async_work(env, job->work) != napi_ok)
    goto invalid;
  if (job->close)
    box->handle = 0;
  return promise;
invalid:
  free_peer_job(env, job);
  return failure(env, "invalid peer call or allocation failure");
}

static napi_value init(napi_env env, napi_value exports) {
  const napi_property_descriptor properties[] = {
      {"openWriter", NULL, open_writer, NULL, NULL, NULL, napi_default, NULL},
      {"closeWriter", NULL, close_writer, NULL, NULL, NULL, napi_default, NULL},
      {"openPeer", NULL, open_peer, NULL, NULL, NULL, napi_default, NULL},
      {"peerEvents", NULL, wait_peer_events, NULL, NULL, NULL, napi_default, NULL},
      {"peerRequest", NULL, request_peer, NULL, NULL, NULL, napi_default, NULL},
      {"closePeer", NULL, request_peer, NULL, NULL, NULL, napi_default, (void *)1},
      {"createHost", NULL, create_host, NULL, NULL, NULL, napi_default, NULL},
      {"createGuest", NULL, create_guest, NULL, NULL, NULL, napi_default, NULL},
      {"createRegistry", NULL, create_registry, NULL, NULL, NULL, napi_default,
       NULL},
      {"registryRegister", NULL, registry_call, NULL, NULL, NULL, napi_default,
       (void *)0},
      {"registryUnregister", NULL, registry_call, NULL, NULL, NULL,
       napi_default, (void *)1},
      {"registryRoute", NULL, registry_call, NULL, NULL, NULL, napi_default,
       (void *)2},
      {"newCancel", NULL, new_cancel, NULL, NULL, NULL, napi_default, NULL},
      {"cancel", NULL, signal_cancel, NULL, NULL, NULL, napi_default, NULL},
      {"closeHost", NULL, close_host, NULL, NULL, NULL, napi_default, NULL},
      {"request", NULL, request, NULL, NULL, NULL, napi_default, NULL},
      {"service", NULL, service, NULL, NULL, NULL, napi_default, NULL},
      {"integrity", NULL, integrity, NULL, NULL, NULL, napi_default, NULL},
      {"createInstances", NULL, create_instances, NULL, NULL, NULL,
       napi_default, NULL},
      {"createStreams", NULL, create_streams, NULL, NULL, NULL, napi_default,
       NULL},
      {"managerRequest", NULL, manager_request, NULL, NULL, NULL, napi_default,
       NULL},
      {"leaseInfo", NULL, lease_info, NULL, NULL, NULL, napi_default, NULL},
      {"openStore", NULL, open_store, NULL, NULL, NULL, napi_default, NULL},
      {"openLayered", NULL, open_layered, NULL, NULL, NULL, napi_default,
       NULL},
      {"storeRequest", NULL, store_request, NULL, NULL, NULL, napi_default,
       NULL},
      {"closeStore", NULL, close_store, NULL, NULL, NULL, napi_default, NULL}};
  napi_define_properties(
      env, exports, sizeof(properties) / sizeof(properties[0]), properties);
  return exports;
}
NAPI_MODULE(NODE_GYP_MODULE_NAME, init)

#define _POSIX_C_SOURCE 200809L
#include "interface_peer.h"
#include "channel.h"
#include "peer_io.h"
#include "platform.h"
#include "progress.h"
#include "reactor.h"
#include "runtime.h"
#include "wire.h"
#include <stdlib.h>
#include <string.h>
#ifdef EXT_PEER_SUPPORTED
#include "sync.h"
#include <stdio.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef HMODULE ledger_image;
typedef void (*ledger_export)(void);
#define ledger_symbol(image, name) (ledger_export)GetProcAddress(image, name)
#define close_ledger FreeLibrary

static ledger_image open_ledger(const char *path) {
  int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
  if (!n || n > 32768)
    return NULL;
  wchar_t *wide = malloc((size_t)n * sizeof *wide);
  if (!wide)
    return NULL;
  ledger_image library = NULL;
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, n))
    library = LoadLibraryExW(wide, NULL,
                             LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
                             LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  free(wide);
  return library;
}
#else
#include <dlfcn.h>
typedef void *ledger_image;
typedef void *ledger_export;
#define ledger_symbol dlsym
#define close_ledger dlclose

static ledger_image open_ledger(const char *path) {
  return dlopen(path, RTLD_NOW | RTLD_LOCAL);
}
#endif
#define get yyjson_obj_get
#define ROOT(d) yyjson_doc_get_root(d)
#define CONNECTIONS 16
struct peer_connection;
struct ext_interface_peer {
  pthread_mutex_t mu;
  pthread_cond_t conn_cv;
  pthread_t worker;
  ext_runtime *runtime;
  int started, stop, forced, mode, active_conns;
  /* Signalled once stop is set, so the server's accept wait ends at once. */
  ext_notifier wake;
  int has_wake;
  const char *state;
  ext_pledge_status code;
  ext_interface_host *events;
  yyjson_doc *config, *ad, *input, *result;
  ext_peer_listener *listener;
  char digest[65];
  struct peer_connection *connections;
  ledger_image ledger;
  int (*ledger_open)(const char *, size_t, uint64_t *);
  int (*ledger_call)(uint64_t, const char *, const char *, size_t, char **,
                     size_t *);
  int (*ledger_close)(uint64_t);
  void (*ledger_free)(void *);
  const char *(*ledger_code)(int);
  uint32_t (*ledger_abi)(void);
};
struct peer_connection {
  ext_interface_peer *peer;
  ext_peer_handle fd;
  int active;
};
static const char *str(yyjson_val *v, const char *k) {
  yyjson_val *value = get(v, k);
  const char *s = yyjson_get_str(value);
  return s && strlen(s) == yyjson_get_len(value) ? s : NULL;
}
static int64_t now(void) { return ext_mono_ns() / 1000000; }
static yyjson_doc *clone_value(yyjson_val *v) {
  size_t n = 0;
  char *s = yyjson_val_write(v, 0, &n);
  if (!s)
    return NULL;
  yyjson_doc *d = ext_parse((uint8_t *)s, n);
  free(s);
  return d;
}
static yyjson_mut_doc *object(void) {
  yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
  if (d)
    yyjson_mut_doc_set_root(d, yyjson_mut_obj(d));
  return d;
}
static int copy(yyjson_mut_doc *d, yyjson_mut_val *o, const char *k,
                yyjson_val *v) {
  return v && yyjson_mut_obj_add_val(d, o, k, yyjson_val_mut_copy(d, v));
}
static ext_pledge_status named(const char *name) {
  if (name)
    for (int i = 0; i <= EXT_PLEDGE_CAPACITY; i++)
      if (!strcmp(name, ext_pledge_code_name(i)))
        return (ext_pledge_status)i;
  return EXT_PLEDGE_IO;
}
/* Asks the worker to stop; the caller holds h->mu. */
static void request_stop(ext_interface_peer *h) {
  h->stop = 1;
  if (h->has_wake)
    ext_notifier_signal(&h->wake);
}
static int canceled(void *p) {
  ext_interface_peer *h = p;
  pthread_mutex_lock(&h->mu);
  int v = h->stop;
  pthread_mutex_unlock(&h->mu);
  return v;
}
static void state(ext_interface_peer *h, const char *value,
                  ext_pledge_status code) {
  pthread_mutex_lock(&h->mu);
  h->state = value;
  h->code = code;
  pthread_mutex_unlock(&h->mu);
}
static ext_pledge_status event(ext_interface_peer *h, const char *kind,
                               yyjson_val *input, int64_t until,
                               yyjson_doc **out) {
  int64_t left = until - now();
  if (left <= 0)
    return EXT_PLEDGE_TIMEOUT;
  size_t n = 0, len = 0;
  char *json = yyjson_val_write(input, 0, &n), *result = NULL;
  if (!json)
    return EXT_PLEDGE_NOMEM;
  ext_pledge_status s = ext_interface_events_request(
      h->events, kind, (uint8_t *)json, n, (uint32_t)left, &result, &len);
  free(json);
  if (s == EXT_PLEDGE_CANCELED && now() >= until)
    s = EXT_PLEDGE_TIMEOUT;
  if (!s && out) {
    *out = ext_parse((uint8_t *)result, len);
    if (!*out)
      s = EXT_PLEDGE_INVALID;
  }
  free(result);
  return s;
}
static ext_pledge_status directory(ext_interface_peer *h, const char *op,
                                   yyjson_mut_doc *in, int64_t until,
                                   yyjson_doc **out) {
  *out = NULL;
  int64_t left = until - now();
  if (left <= 0)
    return EXT_PLEDGE_TIMEOUT;
  yyjson_mut_obj_add_int(in, yyjson_mut_doc_get_root(in), "timeout_ms", left);
  size_t n = 0, len = 0;
  char *json = yyjson_mut_write(in, 0, &n), *result = NULL;
  if (!json)
    return EXT_PLEDGE_NOMEM;
  ext_pledge_status s = EXT_PLEDGE_OK;
  if (h->ledger) {
    yyjson_mut_doc *config = object();
    yyjson_mut_val *o = yyjson_mut_doc_get_root(config);
    yyjson_mut_obj_add_str(config, o, "object", "store");
    yyjson_mut_obj_add_str(config, o, "backend", "file");
    yyjson_mut_obj_add_str(config, o, "path",
                           str(ROOT(h->config), "ledger_path"));
    size_t cn = 0;
    char *cj = yyjson_mut_write(config, 0, &cn);
    uint64_t handle = 0;
    int rc = cj ? h->ledger_open(cj, cn, &handle) : -1;
    free(cj);
    yyjson_mut_doc_free(config);
    if (!rc) {
      rc = h->ledger_call(handle, op, json, n, &result, &len);
      h->ledger_close(handle);
    }
    if (rc)
      s = named(h->ledger_code(rc));
    if (!s) {
      *out = ext_parse((uint8_t *)result, len);
      if (!*out)
        s = EXT_PLEDGE_INVALID;
    }
    h->ledger_free(result);
  } else {
    yyjson_doc *input = ext_parse((uint8_t *)json, n);
    yyjson_mut_doc *envelope = object();
    yyjson_mut_val *o = yyjson_mut_doc_get_root(envelope);
    yyjson_mut_obj_add_str(envelope, o, "operation", op);
    copy(envelope, o, "input", ROOT(input));
    size_t en = 0;
    char *ej = yyjson_mut_write(envelope, 0, &en);
    yyjson_doc *request = ext_parse((uint8_t *)ej, en);
    s = event(h, "peer_directory", ROOT(request), until, out);
    free(ej);
    yyjson_doc_free(input);
    yyjson_doc_free(request);
    yyjson_mut_doc_free(envelope);
  }
  free(json);
  return s;
}
static int session_id(const char *s) {
  if (!s || !*s || strlen(s) > 256)
    return 0;
  for (size_t i = 0; s[i]; i++) {
    unsigned char c = (unsigned char)s[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9'))
      continue;
    if (!i || !strchr("._:+/-", c))
      return 0;
  }
  return 1;
}
static int advertisement(yyjson_val *ad) {
  yyjson_val *desc = get(ad, "descriptor"), *session = get(ad, "session");
  const char *ns = str(session, "namespace"), *path = str(ad, "socket");
  return ns && *ns && ext_peer_endpoint_valid(path) &&
         session_id(str(session, "id")) && ext_descriptor(desc) &&
         yyjson_arr_size(get(desc, "contracts")) == 1 &&
         !yyjson_arr_size(get(desc, "reverse"));
}
static int digest_ok(const char *s) {
  return s && strlen(s) == 64 && strspn(s, "0123456789abcdef") == 64;
}
static ext_pledge_status list(ext_interface_peer *h, int64_t until,
                              yyjson_doc **out) {
  yyjson_mut_doc *d = object();
  ext_pledge_status s = directory(h, "peer_list", d, until, out);
  yyjson_mut_doc_free(d);
  return s;
}
static ext_pledge_status pin(ext_interface_peer *h, int64_t until) {
  yyjson_doc *rows = NULL;
  ext_pledge_status s = list(h, until, &rows);
  if (s)
    return s;
  s = EXT_PLEDGE_NOT_FOUND;
  size_t i, n;
  yyjson_val *r;
  yyjson_arr_foreach(ROOT(rows), i, n, r) {
    yyjson_val *attr = get(r, "attributes"), *ad = get(attr, "registration");
    if (!ext_same(get(r, "id"), get(get(ROOT(h->ad), "session"), "id")))
      continue;
    const char *digest = str(attr, "binding_digest");
    if (!advertisement(ad) || !digest_ok(digest) ||
        !yyjson_equals(ad, ROOT(h->ad)) ||
        (*h->digest && strcmp(h->digest, digest)))
      s = EXT_PLEDGE_MISMATCH;
    else {
      s = EXT_PLEDGE_OK;
      if (!*h->digest)
        memcpy(h->digest, digest, 65);
    }
    break;
  }
  yyjson_doc_free(rows);
  return s;
}
static ext_pledge_status publish(ext_interface_peer *h, int withdraw,
                                 int64_t until) {
  yyjson_mut_doc *d = object();
  yyjson_mut_val *o = yyjson_mut_doc_get_root(d);
  copy(d, o, "id", get(get(ROOT(h->ad), "session"), "id"));
  if (!withdraw) {
    copy(d, o, "registration", ROOT(h->ad));
    yyjson_mut_obj_add_int(d, o, "lease_ms", 3000);
  }
  yyjson_doc *answer = NULL;
  ext_pledge_status s = directory(
      h, withdraw ? "peer_withdraw" : "peer_publish", d, until, &answer);
  yyjson_doc_free(answer);
  yyjson_mut_doc_free(d);
  return s;
}
static ext_pledge_status review(ext_interface_peer *h, int64_t until) {
  return event(h, "peer_review", ROOT(h->ad), until, NULL);
}
static void *connection(void *p) {
  struct peer_connection *c = p;
  ext_interface_peer *h = c->peer;
  int64_t until = now() + 7000;
  ext_peer_message message;
  ext_pledge_status s =
      ext_peer_receive(c->fd, 0, until, canceled, h, &message);
  yyjson_doc *request = NULL, *answer = NULL;
  char *body = NULL;
  size_t length = 0;
  if (!s && strcmp(message.session, str(get(ROOT(h->ad), "session"), "id")))
    s = EXT_PLEDGE_DENIED;
  if (!s)
    s = review(h, until);
  if (!s)
    s = pin(h, until);
  if (!s && !strcmp(message.path, "/descriptor"))
    body = yyjson_val_write(get(ROOT(h->ad), "descriptor"), 0, &length);
  else if (!s) {
    request = ext_parse((uint8_t *)message.body, message.length);
    int64_t deadline = 0;
    s = request ? ext_request(get(ROOT(h->ad), "descriptor"), ROOT(request),
                              &deadline)
                : EXT_PLEDGE_INVALID;
    int64_t left = deadline - ext_wall_ms();
    if (left > 5000)
      left = 5000;
    if (!s && left <= 0)
      s = EXT_PLEDGE_TIMEOUT;
    if (!s) {
      yyjson_mut_doc *envelope = object();
      yyjson_mut_val *o = yyjson_mut_doc_get_root(envelope);
      copy(envelope, o, "request", ROOT(request));
      yyjson_mut_obj_add_int(envelope, o, "timeout_ms", left);
      yyjson_mut_obj_add_int(envelope, o, "deadline_ms", ext_wall_ms() + left);
      size_t n = 0;
      char *json = yyjson_mut_write(envelope, 0, &n);
      yyjson_doc *d = ext_parse((uint8_t *)json, n);
      s = event(h, "peer_invoke", ROOT(d), now() + left, &answer);
      yyjson_doc_free(d);
      free(json);
      yyjson_mut_doc_free(envelope);
      if (!s)
        s = ext_response(ROOT(answer), str(ROOT(request), "id"));
      if (!s)
        body = yyjson_val_write(ROOT(answer), 0, &length);
    }
  }
  if (!s && !body)
    s = EXT_PLEDGE_NOMEM;
  int status = s == EXT_PLEDGE_OK        ? 200
               : s == EXT_PLEDGE_TIMEOUT ? 504
               : s == EXT_PLEDGE_INVALID ? 400
                                         : 403;
  if (!ext_peer_send(c->fd, NULL, NULL, status, body, length, until, canceled, h))
    ext_peer_finish(c->fd, until, canceled, h);
  free(body);
  free(message.body);
  yyjson_doc_free(request);
  yyjson_doc_free(answer);
  ext_peer_close(c->fd);
  pthread_mutex_lock(&h->mu);
  c->active = 0;
  h->active_conns--;
  pthread_cond_broadcast(&h->conn_cv);
  pthread_mutex_unlock(&h->mu);
  return NULL;
}
static void connection_pool_entry(void *arg) { (void)connection(arg); }
static void pause_tick(void) {
  struct timespec t = {0, 10000000};
  nanosleep(&t, NULL);
}
static void *server(void *p) {
  ext_interface_peer *h = p;
  ext_pledge_status s = publish(h, 0, now() + 2000);
  int published = !s;
  if (!s)
    s = pin(h, now() + 1000);
  if (!s)
    state(h, "ready", EXT_PLEDGE_OK);
  int64_t renew = now() + 1000;
  while (!s && !canceled(h)) {
    if (now() >= renew) {
      int64_t until = renew + 900;
      s = pin(h, until);
      if (!s)
        s = event(h, "peer_renew", ROOT(h->ad), until, NULL);
      if (!s)
        s = publish(h, 0, until);
      renew = now() + 1000;
      if (s)
        break;
    }
    /* Sleep until a client arrives, stop is asked or the registration is due
     * for renewal; without a notifier, fall back to a short tick. */
    int64_t due = renew - now();
    ext_pledge_status ready =
        h->has_wake ? ext_peer_accept_wait(h->listener,
                                           (intptr_t)ext_notifier_fd(&h->wake),
                                           due > 0 ? (int)due : 0)
                    : (pause_tick(), EXT_PLEDGE_OK);
    if (ready == EXT_PLEDGE_TIMEOUT)
      continue;
    if (ready) {
      s = ready;
      break;
    }
    ext_peer_handle fd = EXT_PEER_INVALID;
    ext_pledge_status a = ext_peer_accept(h->listener, &fd);
    if (!a) {
      pthread_mutex_lock(&h->mu);
      int i;
      for (i = 0; i < CONNECTIONS && h->connections[i].active; i++)
        ;
      if (i == CONNECTIONS) {
        pthread_mutex_unlock(&h->mu);
        ext_peer_close(fd);
      } else {
        struct peer_connection *c = h->connections + i;
        c->fd = fd;
        c->peer = h;
        c->active = 1;
        h->active_conns++;
        pthread_mutex_unlock(&h->mu);
        if (ext_worker_pool_submit(ext_runtime_workers(h->runtime),
                                   connection_pool_entry, c) != EXT_PLEDGE_OK) {
          pthread_mutex_lock(&h->mu);
          c->active = 0;
          h->active_conns--;
          pthread_cond_broadcast(&h->conn_cv);
          pthread_mutex_unlock(&h->mu);
          ext_peer_close(fd);
        }
      }
    } else if (a != EXT_PLEDGE_TIMEOUT && a != EXT_PLEDGE_DENIED)
      s = a;
  }
  pthread_mutex_lock(&h->mu);
  h->stop = 1;
  pthread_mutex_unlock(&h->mu);
  ext_peer_unlisten(h->listener);
  h->listener = NULL;
  pthread_mutex_lock(&h->mu);
  while (h->active_conns > 0)
    pthread_cond_wait(&h->conn_cv, &h->mu);
  pthread_mutex_unlock(&h->mu);
  /* Never withdraw a registration we failed to acquire, or a replacement
   * generation installed after our lease expired. */
  if (published) {
    int64_t until = now() + 1000;
    ext_pledge_status withdrawal = pin(h, until);
    if (!withdrawal)
      withdrawal = publish(h, 1, until);
    if (!s && withdrawal != EXT_PLEDGE_NOT_FOUND &&
        withdrawal != EXT_PLEDGE_MISMATCH)
      s = withdrawal;
  }
  state(h, s ? "failed" : "closed", s);
  return NULL;
}
static ext_pledge_status discover(ext_interface_peer *h, int64_t until,
                                  yyjson_doc **result) {
  yyjson_doc *rows = NULL;
  ext_pledge_status s = list(h, until, &rows);
  if (s)
    return s;
  yyjson_val *in = ROOT(h->input), *want = get(in, "selection");
  int select = !strcmp(str(in, "operation"), "select");
  if (select && (!ext_identity(get(want, "identity")) ||
                 !ext_ref(get(want, "contract")))) {
    yyjson_doc_free(rows);
    return EXT_PLEDGE_INVALID;
  }
  yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *array = yyjson_mut_arr(d);
  yyjson_mut_doc_set_root(d, array);
  size_t i, n;
  yyjson_val *row;
  int count = 0;
  yyjson_arr_foreach(ROOT(rows), i, n, row) {
    yyjson_val *attr = get(row, "attributes"), *ad = get(attr, "registration"),
               *desc = get(ad, "descriptor");
    const char *digest = str(attr, "binding_digest");
    if (!advertisement(ad) || !digest_ok(digest) ||
        !ext_same(get(row, "id"), get(get(ad, "session"), "id")))
      continue;
    if (select &&
        (!ext_same_identity(get(desc, "identity"), get(want, "identity")) ||
         !ext_same_ref(yyjson_arr_get_first(get(desc, "contracts")),
                       get(want, "contract")) ||
         (get(want, "session") &&
          !yyjson_equals(get(ad, "session"), get(want, "session"))) ||
         (get(want, "operation") &&
          !ext_lookup(desc, get(want, "contract"), get(want, "operation")))))
      continue;
    yyjson_mut_val *entry = yyjson_val_mut_copy(d, ad);
    yyjson_mut_obj_add_str(d, entry, "binding_digest", digest);
    yyjson_mut_arr_append(array, entry);
    count++;
  }
  if (select && count != 1)
    s = count ? EXT_PLEDGE_AMBIGUOUS : EXT_PLEDGE_NOT_FOUND;
  if (!s) {
    if (select)
      yyjson_mut_doc_set_root(d, yyjson_mut_arr_get_first(array));
    size_t n = 0;
    char *j = yyjson_mut_write(d, 0, &n);
    *result = j ? ext_parse((uint8_t *)j, n) : NULL;
    free(j);
    if (!*result)
      s = EXT_PLEDGE_NOMEM;
  }
  yyjson_mut_doc_free(d);
  yyjson_doc_free(rows);
  return s;
}
static void *client(void *p) {
  ext_interface_peer *h = p;
  yyjson_val *in = ROOT(h->input);
  int64_t timeout = 7000;
  ext_int64(get(in, "timeout_ms"), &timeout);
  int64_t until = now() + timeout;
  yyjson_doc *answer = NULL;
  ext_pledge_status s = EXT_PLEDGE_OK;
  if (h->mode == 2)
    s = discover(h, until, &answer);
  else {
    ext_peer_handle fd = EXT_PEER_INVALID;
    const char *op = str(in, "operation");
    yyjson_val *request = get(in, "request");
    s = pin(h, until);
    if (!s && !strcmp(op, "call")) {
      int64_t deadline = 0;
      s = ext_request(get(ROOT(h->ad), "descriptor"), request, &deadline);
      if (!s) {
        int64_t left = deadline - ext_wall_ms();
        if (left <= 0)
          s = EXT_PLEDGE_TIMEOUT;
        else if (now() + left < until)
          until = now() + left;
      }
    }
    if (!s)
      s = ext_peer_connect(str(ROOT(h->ad), "socket"), until, canceled, h, &fd);
    size_t n = 0;
    char *body = request ? yyjson_val_write(request, 0, &n) : NULL;
    if (!s)
      s = ext_peer_send(fd, !strcmp(op, "call") ? "/call" : "/descriptor",
                        str(get(ROOT(h->ad), "session"), "id"), 0, body, n,
                        until, canceled, h);
    free(body);
    ext_peer_message m = {0};
    if (!s)
      s = ext_peer_receive(fd, 1, until, canceled, h, &m);
    ext_peer_close(fd);
    if (!s && m.status != 200)
      s = m.status == 504   ? EXT_PLEDGE_TIMEOUT
          : m.status == 400 ? EXT_PLEDGE_INVALID
                            : EXT_PLEDGE_DENIED;
    if (!s) {
      answer = ext_parse((uint8_t *)m.body, m.length);
      if (!answer)
        s = EXT_PLEDGE_INVALID;
    }
    free(m.body);
    if (!s)
      s = !strcmp(op, "call") ? ext_response(ROOT(answer), str(request, "id"))
          : ext_match(get(ROOT(h->ad), "descriptor"), ROOT(answer))
              ? EXT_PLEDGE_OK
              : EXT_PLEDGE_MISMATCH;
    if (!s)
      s = pin(h, until);
  }
  pthread_mutex_lock(&h->mu);
  h->result = answer;
  h->code = s;
  h->state = s ? "failed" : "done";
  pthread_mutex_unlock(&h->mu);
  return NULL;
}
ext_pledge_status ext_interface_peer_open(yyjson_val *config,
                                          ext_interface_peer **out) {
  *out = NULL;
  const char *mode = str(config, "mode");
  if (!mode)
    return EXT_PLEDGE_INVALID;
  int m = !strcmp(mode, "server")      ? 0
          : !strcmp(mode, "client")    ? 1
          : !strcmp(mode, "directory") ? 2
                                       : -1;
  if (m < 0)
    return EXT_PLEDGE_INVALID;
  ext_interface_peer *h = calloc(1, sizeof *h);
  if (!h)
    return EXT_PLEDGE_NOMEM;
  pthread_mutex_init(&h->mu, NULL);
  pthread_cond_init(&h->conn_cv, NULL);
  h->has_wake = ext_notifier_init(&h->wake) == EXT_PLEDGE_OK;
  h->mode = m;
  h->state = "idle";
  h->config = clone_value(config);
  h->events = ext_interface_events_new();
  ext_pledge_status s = EXT_PLEDGE_OK;
  if (!h->config || !h->events) {
    s = EXT_PLEDGE_NOMEM;
    goto fail;
  }
  const char *lib = str(config, "ledger_library"),
             *path = str(config, "ledger_path");
  if (lib || path) {
    if (!ext_path_is_absolute(lib) || !ext_path_is_absolute(path)) {
      s = EXT_PLEDGE_INVALID;
      goto fail;
    }
    h->ledger = open_ledger(lib);
    if (!h->ledger) {
      s = EXT_PLEDGE_IO;
      goto fail;
    }
#define SYMBOL(field, name)                                                    \
  ledger_export symbol_##field = ledger_symbol(h->ledger, name);                \
  memcpy(&h->field, &symbol_##field, sizeof h->field);                           \
  if (!h->field) {                                                             \
    s = EXT_PLEDGE_MISMATCH;                                                   \
    goto fail;                                                                 \
  }
    SYMBOL(ledger_open, "ext_ledger_open");
    SYMBOL(ledger_call, "ext_ledger_call");
    SYMBOL(ledger_close, "ext_ledger_close");
    SYMBOL(ledger_free, "ext_ledger_free");
    SYMBOL(ledger_code, "ext_ledger_code_name");
    SYMBOL(ledger_abi, "ext_ledger_abi_version");
#undef SYMBOL
    if (h->ledger_abi() != 1) {
      s = EXT_PLEDGE_MISMATCH;
      goto fail;
    }
  }
  if (m == 0) {
    const char *ns = str(config, "namespace"), *id = str(config, "session_id");
    char random[33];
    if (!id) {
      uint8_t bytes[16];
      if (ext_random_bytes(bytes, sizeof bytes)) {
        s = EXT_PLEDGE_IO;
        goto fail;
      }
      for (int i = 0; i < 16; i++)
        snprintf(random + 2 * i, 3, "%02x", bytes[i]);
      id = random;
    }
    if (!ns || !*ns || !session_id(id)) {
      s = EXT_PLEDGE_INVALID;
      goto fail;
    }
    h->connections = calloc(CONNECTIONS, sizeof *h->connections);
    if (!h->connections) {
      s = EXT_PLEDGE_NOMEM;
      goto fail;
    }
    s = ext_runtime_acquire(&h->runtime);
    if (s)
      goto fail;
    s = ext_peer_listen(&h->listener);
    if (s)
      goto fail;
    yyjson_mut_doc *d = object();
    yyjson_mut_val *o = yyjson_mut_doc_get_root(d),
                   *session = yyjson_mut_obj(d);
    yyjson_mut_obj_add_str(d, session, "namespace", ns);
    yyjson_mut_obj_add_str(d, session, "id", id);
    yyjson_mut_obj_add_val(d, o, "session", session);
    yyjson_mut_obj_add_str(d, o, "socket", ext_peer_endpoint(h->listener));
    copy(d, o, "descriptor", get(config, "descriptor"));
    size_t n = 0;
    char *j = yyjson_mut_write(d, 0, &n);
    h->ad = j ? ext_parse((uint8_t *)j, n) : NULL;
    free(j);
    yyjson_mut_doc_free(d);
    if (!h->ad || !advertisement(ROOT(h->ad))) {
      s = EXT_PLEDGE_INVALID;
      goto fail;
    }
  } else if (m == 1) {
    yyjson_val *ad = get(config, "advertisement");
    const char *digest = str(config, "binding_digest");
    if (!advertisement(ad) || !digest_ok(digest)) {
      s = EXT_PLEDGE_INVALID;
      goto fail;
    }
    h->ad = clone_value(ad);
    memcpy(h->digest, digest, 65);
  }
  *out = h;
  return EXT_PLEDGE_OK;
fail:
  ext_interface_peer_free(h);
  return s;
}
ext_pledge_status ext_interface_peer_call(ext_interface_peer *h, const char *op,
                                          yyjson_val *in, char **out,
                                          size_t *len) {
  if (!strcmp(op, "events") || !strcmp(op, "answer") || !strcmp(op, "sequence"))
    return ext_interface_host_call(h->events, op, in, out, len);
  pthread_mutex_lock(&h->mu);
  ext_pledge_status s = EXT_PLEDGE_OK;
  if (!strcmp(op, "start")) {
    if (h->started || h->stop)
      s = EXT_PLEDGE_CLOSED;
    else {
      const char *operation = str(in, "operation");
      int64_t timeout = 7000;
      if (h->mode &&
          (!operation ||
           (strcmp(operation, h->mode == 2 ? "list" : "descriptor") &&
            strcmp(operation, h->mode == 2 ? "select" : "call"))))
        s = EXT_PLEDGE_INVALID;
      if (get(in, "timeout_ms") &&
          (!ext_int64(get(in, "timeout_ms"), &timeout) || timeout <= 0 ||
           timeout > 7000))
        s = EXT_PLEDGE_INVALID;
      if (!s) {
        h->input = clone_value(in);
        h->state = h->mode ? "running" : "starting";
        if (!h->input)
          s = EXT_PLEDGE_NOMEM;
        else if (pthread_create(&h->worker, NULL, h->mode ? client : server, h))
          s = EXT_PLEDGE_IO;
        else
          h->started = 1;
      }
    }
  } else if (!strcmp(op, "stop")) {
    request_stop(h);
    if (!h->started || !strcmp(h->state, "done") || !strcmp(h->state, "failed"))
      h->state = "closed";
  } else if (strcmp(op, "status"))
    s = EXT_PLEDGE_UNSUPPORTED;
  yyjson_mut_doc *d = object();
  yyjson_mut_val *o = yyjson_mut_doc_get_root(d);
  yyjson_mut_obj_add_str(d, o, "state", h->state);
  yyjson_mut_obj_add_str(d, o, "code", ext_pledge_code_name(h->code));
  if (h->ad)
    copy(d, o, "advertisement", ROOT(h->ad));
  if (h->result)
    copy(d, o, "result", ROOT(h->result));
  if (!s) {
    *out = yyjson_mut_write(d, 0, len);
    if (!*out)
      s = EXT_PLEDGE_NOMEM;
  }
  yyjson_mut_doc_free(d);
  pthread_mutex_unlock(&h->mu);
  return s;
}
void ext_interface_peer_shutdown(ext_interface_peer *h) {
  if (!h)
    return;
  pthread_mutex_lock(&h->mu);
  request_stop(h);
  pthread_mutex_unlock(&h->mu);
  if (h->events)
    ext_interface_host_shutdown(h->events);
}
void ext_interface_peer_free(ext_interface_peer *h) {
  if (!h)
    return;
  ext_interface_peer_shutdown(h);
  if (h->started)
    pthread_join(h->worker, NULL);
  ext_peer_unlisten(h->listener);
  free(h->connections);
  yyjson_doc_free(h->config);
  yyjson_doc_free(h->ad);
  yyjson_doc_free(h->input);
  yyjson_doc_free(h->result);
  if (h->events)
    ext_interface_host_free(h->events);
  if (h->ledger)
    close_ledger(h->ledger);
  ext_runtime_release(h->runtime);
  if (h->has_wake)
    ext_notifier_destroy(&h->wake);
  pthread_cond_destroy(&h->conn_cv);
  pthread_mutex_destroy(&h->mu);
  free(h);
}
ext_interface_host *ext_interface_peer_events(ext_interface_peer *h) { return h ? h->events : NULL; }
#else
ext_pledge_status ext_interface_peer_open(yyjson_val *c,
                                          ext_interface_peer **out) {
  (void)c;
  *out = NULL;
  return EXT_PLEDGE_UNSUPPORTED;
}
ext_pledge_status ext_interface_peer_call(ext_interface_peer *p, const char *op,
                                          yyjson_val *in, char **out,
                                          size_t *len) {
  (void)p;
  (void)op;
  (void)in;
  (void)out;
  (void)len;
  return EXT_PLEDGE_UNSUPPORTED;
}
void ext_interface_peer_shutdown(ext_interface_peer *p) { (void)p; }
void ext_interface_peer_free(ext_interface_peer *p) { (void)p; }
ext_interface_host *ext_interface_peer_events(ext_interface_peer *h) { (void)h; return NULL; }
#endif

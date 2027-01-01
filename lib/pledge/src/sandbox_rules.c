/* The sandbox contract's rules, as pure services (services.md, "Sandbox rules"). An absent field and
 * a null one mean the same, except where a report must state its grant and what was enforced. */
#include "sandbox_rules.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define get yyjson_obj_get
#define absent(v) (!(v) || yyjson_is_null(v))
#define COUNT(a) (sizeof(a) / sizeof *(a))

enum {
  MAX_PATHS = 256, MAX_PATH_BYTES = 4096, MAX_PORTS = 256, MAX_HOSTS = 256, MAX_HOST_BYTES = 253,
  MAX_DEVICES = 64, MAX_DEVICE_BYTES = 128, MAX_ENV_NAMES = 256, MAX_ENV_BYTES = 32768,
  MAX_NAME_BYTES = 256, MAX_REF_BYTES = 1024,
  MAX_ADMISSION_ARGS = 256, MAX_ADMISSION_ENV = 1024, MAX_ADMISSION_VALUE_BYTES = 32 << 10,
  MAX_ADMISSION_TIMEOUT_MS = 24 * 60 * 60 * 1000, MAX_ADMISSION_OUTPUT_BYTES = 1 << 20
};

static const char *const boundaries[EXT_SANDBOX_BOUNDARIES] = {"in-process", "process", "confined", "runtime", "container", "kernel"};
static const char *const accesses[] = {"read", "write", "execute"};
static const char *const bounds[] = {"memoryBytes", "milliCpu", "pids", "cpuTimeMs", "wallTimeMs", "openFiles", "writeBytes"};
static const char *const reasons[] = {"unsupported", "permission", "tool_missing"};
/* In the order a grant's required classes are listed. */
const char *const ext_sandbox_classes[EXT_SANDBOX_CLASSES] = {
    "filesystem", "network.none", "network.ports", "network.proxy", "network.open", "process", "devices", "environment",
    "resources.memoryBytes", "resources.milliCpu", "resources.pids", "resources.cpuTimeMs", "resources.wallTimeMs",
    "resources.openFiles", "resources.writeBytes", "lifecycle.fresh", "lifecycle.workspace",
    "lifecycle.snapshot.filesystem", "lifecycle.snapshot.memory", "desktop.own", "desktop.user"};
/* A refusal names the policy class, with the bound for resources and without a mode for the others. */
static const char *const refusal_classes[] = {
    "filesystem", "network", "process", "devices", "environment", "resources.memoryBytes", "resources.milliCpu",
    "resources.pids", "resources.cpuTimeMs", "resources.wallTimeMs", "resources.openFiles", "resources.writeBytes",
    "lifecycle", "desktop"};

static int word(yyjson_val *v, const char *const *names, size_t count) {
  for (size_t i = 0; yyjson_is_str(v) && i < count; i++)
    if (yyjson_equals_str(v, names[i])) return (int)i;
  return -1;
}
int ext_sandbox_boundary(yyjson_val *v) { return word(v, boundaries, COUNT(boundaries)); }
int ext_sandbox_class(yyjson_val *v) { return word(v, ext_sandbox_classes, EXT_SANDBOX_CLASSES); }
int ext_sandbox_class_named(const char *name) {
  for (int i = 0; i < EXT_SANDBOX_CLASSES; i++)
    if (!strcmp(name, ext_sandbox_classes[i])) return i;
  return -1;
}

/* A string of at least low and at most high bytes, without a NUL. */
static bool text(yyjson_val *v, size_t low, size_t high) {
  size_t n = yyjson_get_len(v);
  return yyjson_is_str(v) && n >= low && n <= high && !memchr(yyjson_get_str(v), 0, n);
}
/* Absent, or a list of at most high items. */
static bool list(yyjson_val *v, size_t high) {
  return absent(v) || (yyjson_is_arr(v) && yyjson_arr_size(v) <= high);
}
static bool has(yyjson_val *array, yyjson_val *item) {
  size_t i, n;
  yyjson_val *v;
  yyjson_arr_foreach(array, i, n, v) if (ext_same(v, item)) return true;
  return false;
}
/* Whether the item at position at repeats an earlier one. */
static bool repeated(yyjson_val *array, size_t at, yyjson_val *item) {
  size_t i, n;
  yyjson_val *v;
  EXT_ARR_BEFORE(array, at, i, n, v) if (ext_same(v, item)) return true;
  return false;
}
static bool object(yyjson_val *v) { return absent(v) || yyjson_is_obj(v); }
static bool alnum(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }

static bool env_name(const char *s, size_t n) {
  if (!n || n > MAX_NAME_BYTES || (s[0] >= '0' && s[0] <= '9')) return false;
  for (size_t i = 0; i < n; i++)
    if (s[i] != '_' && !alnum(s[i])) return false;
  return true;
}
static bool file_name(yyjson_val *v) {
  const char *s = yyjson_get_str(v);
  if (!text(v, 1, MAX_NAME_BYTES) || !strcmp(s, ".") || !strcmp(s, "..")) return false;
  for (; *s; s++)
    if (!alnum(*s) && !strchr("._-", *s)) return false;
  return true;
}
static bool device_name(yyjson_val *v) {
  const char *s = yyjson_get_str(v);
  if (!text(v, 1, MAX_DEVICE_BYTES)) return false;
  for (; *s; s++)
    if ((!alnum(*s) && !strchr("._-/", *s)) || (*s >= 'A' && *s <= 'Z')) return false;
  return true;
}
/* A lowercase name or address, in labels of at most 63 bytes. */
static bool host_name(yyjson_val *v) {
  const char *s = yyjson_get_str(v);
  if (!text(v, 1, MAX_HOST_BYTES)) return false;
  for (;;) {
    size_t n = strcspn(s, ".");
    if (!n || n > 63 || s[0] == '-' || s[n - 1] == '-') return false;
    for (size_t i = 0; i < n; i++)
      if ((!alnum(s[i]) && s[i] != '-') || (s[i] >= 'A' && s[i] <= 'Z')) return false;
    if (!s[n]) return true;
    s += n + 1;
  }
}
static bool port(yyjson_val *v) {
  int64_t n;
  return ext_int64(v, &n) && n >= 1 && n <= 65535;
}
static bool same_number(yyjson_val *a, yyjson_val *b) {
  int64_t x, y;
  return ext_int64(a, &x) && ext_int64(b, &y) && x == y;
}

/* The length of the root a path begins with ("/" or "C:/"), or 0. */
static size_t root_length(const char *s) {
  if (s[0] == '/') return 1;
  return s[0] >= 'A' && s[0] <= 'Z' && s[1] == ':' && s[2] == '/' ? 3 : 0;
}
static bool path_valid(yyjson_val *v) {
  const char *s = yyjson_get_str(v);
  if (!text(v, 1, MAX_PATH_BYTES) || strchr(s, '\\')) return false;
  size_t root = root_length(s);
  if (!root) return false;
  for (s += root; *s;) {
    size_t n = strcspn(s, "/");
    if (!n || (n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.')) return false;
    s += n;
    if (*s && !*++s) return false; /* a trailing slash */
  }
  return true;
}
/* Whether a valid path is base or below it. */
static bool within(const char *path, const char *base) {
  size_t n = strlen(base);
  return !strncmp(path, base, n) && (!path[n] || path[n] == '/' || root_length(base) == n);
}

static bool filesystem_valid(yyjson_val *fs) {
  size_t i, n, j, m;
  yyjson_val *entry, *other, *access, *path;
  if (!list(fs, MAX_PATHS)) return false;
  yyjson_arr_foreach(fs, i, n, entry) {
    if (!EXT_FIELDS(entry, "path", "access") || !path_valid(path = get(entry, "path"))) return false;
    EXT_ARR_BEFORE(fs, i, j, m, other) if (ext_same(get(other, "path"), path)) return false;
    yyjson_val *kinds = get(entry, "access");
    if (!yyjson_arr_size(kinds)) return false;
    yyjson_arr_foreach(kinds, j, m, access)
      if (word(access, accesses, COUNT(accesses)) < 0 || repeated(kinds, j, access)) return false;
  }
  return true;
}

static const char *mode(yyjson_val *policy, const char *class, const char *otherwise) {
  const char *s = yyjson_get_str(get(get(policy, class), "mode"));
  return s && *s ? s : otherwise;
}
const char *ext_sandbox_network_mode(yyjson_val *policy) { return mode(policy, "network", "none"); }
const char *ext_sandbox_desktop_mode(yyjson_val *policy) { return mode(policy, "desktop", "none"); }

static bool same_host(yyjson_val *a, yyjson_val *b) {
  return ext_same(get(a, "host"), get(b, "host")) && same_number(get(a, "port"), get(b, "port"));
}
static bool network_valid(yyjson_val *policy) {
  yyjson_val *net = get(policy, "network"), *ports = get(net, "ports"), *hosts = get(net, "hosts"), *v, *other;
  size_t i, n, j, m;
  if (absent(net)) return true;
  if (!EXT_FIELDS(net, "mode", "ports", "hosts") || (!absent(get(net, "mode")) && !text(get(net, "mode"), 0, 16)) ||
      !list(ports, MAX_PORTS) || !list(hosts, MAX_HOSTS))
    return false;
  const char *name = ext_sandbox_network_mode(policy);
  bool by_port = !strcmp(name, "ports"), by_host = !strcmp(name, "proxy");
  if (!by_port && !by_host && strcmp(name, "none") && strcmp(name, "open")) return false;
  if ((!by_port && yyjson_arr_size(ports)) || (!by_host && yyjson_arr_size(hosts))) return false;
  yyjson_arr_foreach(ports, i, n, v) {
    if (!port(v)) return false;
    EXT_ARR_BEFORE(ports, i, j, m, other) if (same_number(v, other)) return false;
  }
  yyjson_arr_foreach(hosts, i, n, v) {
    if (!EXT_FIELDS(v, "host", "port") || !host_name(get(v, "host")) || !port(get(v, "port"))) return false;
    EXT_ARR_BEFORE(hosts, i, j, m, other) if (same_host(v, other)) return false;
  }
  return true;
}

/* The name an entry or a secret supplies. */
static const char *supplied(yyjson_val *v, size_t *length) {
  const char *s = yyjson_get_str(yyjson_is_obj(v) ? get(v, "name") : v);
  *length = s ? strcspn(s, "=") : 0;
  return s;
}
static bool supplies(yyjson_val *v, const char *name, size_t length) {
  size_t n;
  const char *s = supplied(v, &n);
  return s && n == length && !memcmp(s, name, n);
}
static bool environment_valid(yyjson_val *env) {
  yyjson_val *names = get(env, "names"), *entries = get(env, "entries"), *secrets = get(env, "secrets"), *v, *other;
  size_t i, n, j, m, length;
  if (absent(env)) return true;
  if (!EXT_FIELDS(env, "names", "entries", "secrets") || !list(names, MAX_ENV_NAMES) || !list(entries, MAX_ENV_NAMES) ||
      !list(secrets, MAX_ENV_NAMES) || yyjson_arr_size(entries) + yyjson_arr_size(secrets) > MAX_ENV_NAMES)
    return false;
  yyjson_arr_foreach(names, i, n, v)
    if (!text(v, 1, MAX_NAME_BYTES) || !env_name(yyjson_get_str(v), yyjson_get_len(v)) || repeated(names, i, v)) return false;
  yyjson_arr_foreach(entries, i, n, v) {
    if (!text(v, 1, MAX_ENV_BYTES)) return false;
    const char *s = supplied(v, &length);
    if (!s[length] || !env_name(s, length)) return false;
    EXT_ARR_BEFORE(entries, i, j, m, other) if (supplies(other, s, length)) return false;
  }
  yyjson_arr_foreach(secrets, i, n, v) {
    if (!EXT_FIELDS(v, "name", "ref") || !text(get(v, "name"), 1, MAX_NAME_BYTES) || !text(get(v, "ref"), 1, MAX_REF_BYTES)) return false;
    const char *s = yyjson_get_str(get(v, "name"));
    length = strlen(s);
    if (!env_name(s, length)) return false;
    yyjson_arr_foreach(entries, j, m, other) if (supplies(other, s, length)) return false;
    EXT_ARR_BEFORE(secrets, i, j, m, other) if (supplies(other, s, length)) return false;
  }
  return true;
}

static bool lifecycle_valid(yyjson_val *policy) {
  yyjson_val *life = get(policy, "lifecycle"), *name = get(life, "name"), *restore = get(life, "restore");
  if (absent(life)) return true;
  if (!EXT_FIELDS(life, "mode", "name", "restore") || (!absent(get(life, "mode")) && !text(get(life, "mode"), 0, 16)) ||
      (!absent(name) && !text(name, 0, MAX_NAME_BYTES)) || (!absent(restore) && !text(restore, 0, 16)))
    return false;
  const char *kind = mode(policy, "lifecycle", "fresh");
  bool named = yyjson_get_len(name) > 0, restores = yyjson_get_len(restore) > 0;
  if (!strcmp(kind, "fresh")) return !named && !restores;
  if (named && !file_name(name)) return false;
  if (!strcmp(kind, "workspace")) return !restores;
  return !strcmp(kind, "snapshot") && (yyjson_equals_str(restore, "filesystem") || yyjson_equals_str(restore, "memory"));
}

static bool resources_valid(yyjson_val *resources) {
  if (absent(resources)) return true;
  if (!ext_fields(resources, bounds, COUNT(bounds))) return false;
  for (size_t i = 0; i < COUNT(bounds); i++) {
    yyjson_val *v = get(resources, bounds[i]);
    int64_t n;
    if (!absent(v) && (!ext_int64(v, &n) || n <= 0)) return false;
  }
  return true;
}

ext_pledge_status ext_sandbox_policy_check(yyjson_val *p) {
  yyjson_val *process = get(p, "process"), *desktop = get(p, "desktop"), *devices = get(p, "devices"), *v;
  size_t i, n;
  if (!EXT_FIELDS(p, "filesystem", "network", "process", "devices", "resources", "environment", "lifecycle", "desktop") ||
      !filesystem_valid(get(p, "filesystem")) || !network_valid(p) || !resources_valid(get(p, "resources")) ||
      !environment_valid(get(p, "environment")) || !lifecycle_valid(p) || !list(devices, MAX_DEVICES) ||
      !object(process) || !object(desktop))
    return EXT_PLEDGE_INVALID;
  if (!absent(process) && (!EXT_FIELDS(process, "children") ||
                           (!absent(get(process, "children")) && !yyjson_is_bool(get(process, "children")))))
    return EXT_PLEDGE_INVALID;
  if (!absent(desktop) && (!EXT_FIELDS(desktop, "mode") || (!absent(get(desktop, "mode")) && !text(get(desktop, "mode"), 0, 16))))
    return EXT_PLEDGE_INVALID;
  const char *display = ext_sandbox_desktop_mode(p);
  if (strcmp(display, "none") && strcmp(display, "own") && strcmp(display, "user")) return EXT_PLEDGE_INVALID;
  yyjson_arr_foreach(devices, i, n, v) if (!device_name(v) || repeated(devices, i, v)) return EXT_PLEDGE_INVALID;
  return EXT_PLEDGE_OK;
}

/* A set of boundaries: distinct is what an admission asks for, and accepting needs only known ones. */
static bool boundary_set(yyjson_val *set, bool distinct) {
  size_t i, n;
  yyjson_val *v;
  if (!absent(set) && !yyjson_is_arr(set)) return false;
  yyjson_arr_foreach(set, i, n, v) if (ext_sandbox_boundary(v) < 0 || (distinct && repeated(set, i, v))) return false;
  return true;
}
static ext_pledge_status boundary_accept(yyjson_val *accepted, yyjson_val *boundary) {
  if (ext_sandbox_boundary(boundary) < 0 || !boundary_set(accepted, false)) return EXT_PLEDGE_INVALID;
  return !yyjson_arr_size(accepted) || has(accepted, boundary) ? EXT_PLEDGE_OK : EXT_PLEDGE_DENIED;
}

/* What an operation answers with. Out of memory shows as a missing value, which finish reports. */
typedef struct {
  yyjson_mut_doc *doc;
  bool failed;
} answer;
static yyjson_mut_val *keep(answer *a, yyjson_mut_val *v) {
  if (!v) a->failed = true;
  return v;
}
static yyjson_mut_val *obj(answer *a) { return keep(a, yyjson_mut_obj(a->doc)); }
static yyjson_mut_val *arr(answer *a) { return keep(a, yyjson_mut_arr(a->doc)); }
static yyjson_mut_val *copy(answer *a, yyjson_val *v) { return keep(a, yyjson_val_mut_copy(a->doc, v)); }
static void put(answer *a, yyjson_mut_val *o, const char *key, yyjson_mut_val *v) {
  if (!a->failed && !yyjson_mut_obj_add_val(a->doc, o, key, v)) a->failed = true;
}
/* key must outlive the answer, as every name of the contract does. */
static void put_word(answer *a, yyjson_mut_val *o, const char *key, const char *value) {
  put(a, o, key, keep(a, yyjson_mut_str(a->doc, value)));
}
static void push(answer *a, yyjson_mut_val *list, yyjson_mut_val *v) {
  if (!a->failed && !yyjson_mut_arr_append(list, v)) a->failed = true;
}
static void put_list(answer *a, yyjson_mut_val *o, const char *key, yyjson_mut_val *list) {
  if (!a->failed && yyjson_mut_arr_size(list)) put(a, o, key, list);
}
static ext_pledge_status finish(answer *a, yyjson_mut_val *root, ext_pledge_buffer *out) {
  if (!a->failed) out->data = (uint8_t *)yyjson_mut_val_write(root, 0, &out->len);
  yyjson_mut_doc_free(a->doc);
  return out->data ? EXT_PLEDGE_OK : EXT_PLEDGE_NOMEM;
}
static ext_pledge_status echo(yyjson_val *v, ext_pledge_buffer *out) {
  out->data = (uint8_t *)yyjson_val_write(v, 0, &out->len);
  return out->data ? EXT_PLEDGE_OK : EXT_PLEDGE_NOMEM;
}
static ext_pledge_status null_answer(ext_pledge_buffer *out) {
  out->data = malloc(5);
  if (!out->data) return EXT_PLEDGE_NOMEM;
  memcpy(out->data, "null", 5);
  out->len = 4;
  return EXT_PLEDGE_OK;
}

static yyjson_mut_val *refuse(answer *a, yyjson_mut_val *refused, const char *class) {
  yyjson_mut_val *r = obj(a);
  put_word(a, r, "class", class);
  push(a, refused, r);
  return r;
}

static void grant_filesystem(answer *a, yyjson_val *request, yyjson_val *policy, yyjson_mut_val *grant, yyjson_mut_val *refused) {
  yyjson_val *want, *have, *kind;
  yyjson_mut_val *paths = arr(a);
  size_t i, n, j, m, k, l;
  yyjson_arr_foreach(get(request, "filesystem"), i, n, want) {
    const char *path = yyjson_get_str(get(want, "path"));
    unsigned allowed = 0, wanted = 0;
    yyjson_arr_foreach(get(want, "access"), k, l, kind) wanted |= 1u << word(kind, accesses, COUNT(accesses));
    yyjson_arr_foreach(get(policy, "filesystem"), j, m, have)
      if (within(path, yyjson_get_str(get(have, "path"))))
        yyjson_arr_foreach(get(have, "access"), k, l, kind) allowed |= 1u << word(kind, accesses, COUNT(accesses));
    yyjson_mut_val *granted = arr(a), *missing = arr(a);
    for (size_t x = 0; x < COUNT(accesses); x++)
      if (wanted & 1u << x) push(a, allowed & 1u << x ? granted : missing, keep(a, yyjson_mut_str(a->doc, accesses[x])));
    if (wanted & allowed) {
      yyjson_mut_val *entry = obj(a);
      put(a, entry, "path", copy(a, get(want, "path")));
      put(a, entry, "access", granted);
      push(a, paths, entry);
    }
    if (wanted & ~allowed) {
      yyjson_mut_val *r = refuse(a, refused, "filesystem");
      put(a, r, "path", copy(a, get(want, "path")));
      put(a, r, "access", missing);
    }
  }
  put_list(a, grant, "filesystem", paths);
}

static void grant_network(answer *a, yyjson_val *request, yyjson_val *policy, yyjson_mut_val *grant, yyjson_mut_val *refused) {
  const char *want = ext_sandbox_network_mode(request), *have = ext_sandbox_network_mode(policy), *given = "none";
  yyjson_mut_val *net = obj(a), *items = arr(a);
  bool open = !strcmp(have, "open"), by_host = !strcmp(want, "proxy");
  const char *key = by_host ? "hosts" : "ports";
  yyjson_val *v, *other;
  size_t i, n, j, m;
  if (!strcmp(want, "none"))
    ;
  else if (!open && strcmp(want, have))
    refuse(a, refused, "network");
  else {
    yyjson_arr_foreach(get(get(request, "network"), key), i, n, v) {
      bool allowed = open;
      yyjson_arr_foreach(get(get(policy, "network"), key), j, m, other)
        allowed = allowed || (by_host ? same_host(v, other) : same_number(v, other));
      if (allowed)
        push(a, items, copy(a, v));
      else
        put(a, refuse(a, refused, "network"), by_host ? "host" : "port", copy(a, v));
    }
    if (open || yyjson_mut_arr_size(items)) given = want;
  }
  put_word(a, net, "mode", given);
  put_list(a, net, key, items);
  put(a, grant, "network", net);
}

static void grant_resources(answer *a, yyjson_val *request, yyjson_val *policy, yyjson_mut_val *grant, yyjson_mut_val *refused) {
  yyjson_mut_val *out = obj(a);
  for (size_t i = 0; i < COUNT(bounds); i++) {
    yyjson_val *want = get(get(request, "resources"), bounds[i]), *have = get(get(policy, "resources"), bounds[i]);
    int64_t w = 0, h = 0;
    bool asked = ext_int64(want, &w), bound = ext_int64(have, &h);
    if (!asked && !bound) continue;
    put(a, out, bounds[i], copy(a, asked && (!bound || w <= h) ? want : have));
    if (asked && bound && w > h) {
      int class = 8 + (int)i; /* where the resource classes begin */
      refuse(a, refused, ext_sandbox_classes[class]);
    }
  }
  if (!a->failed && yyjson_mut_obj_size(out)) put(a, grant, "resources", out);
}

/* One name a request asks for: what the policy supplies for it, never what the request gave. */
static void grant_name(answer *a, yyjson_val *env, const char *name, size_t length, yyjson_mut_val *entries,
                       yyjson_mut_val *secrets, yyjson_mut_val *refused) {
  size_t i, n;
  yyjson_val *v;
  bool found = false;
  yyjson_arr_foreach(get(env, "entries"), i, n, v) if (supplies(v, name, length)) {
    push(a, entries, copy(a, v));
    found = true;
  }
  yyjson_arr_foreach(get(env, "secrets"), i, n, v) if (supplies(v, name, length)) {
    push(a, secrets, copy(a, v));
    found = true;
  }
  if (!found) put(a, refuse(a, refused, "environment"), "name", keep(a, yyjson_mut_strncpy(a->doc, name, length)));
}
static void grant_environment(answer *a, yyjson_val *request, yyjson_val *policy, yyjson_mut_val *grant, yyjson_mut_val *refused) {
  yyjson_val *want = get(request, "environment"), *have = get(policy, "environment"), *v, *other;
  yyjson_val *asked[] = {get(want, "names"), get(want, "entries"), get(want, "secrets")};
  yyjson_mut_val *entries = arr(a), *secrets = arr(a), *env = obj(a);
  size_t i, n, j, m;
  for (size_t at = 0; at < COUNT(asked); at++)
    yyjson_arr_foreach(asked[at], i, n, v) {
      size_t length;
      const char *name = supplied(v, &length);
      bool again = false;
      for (size_t before = 0; before < at; before++)
        yyjson_arr_foreach(asked[before], j, m, other) again = again || supplies(other, name, length);
      if (!again) grant_name(a, have, name, length, entries, secrets, refused);
    }
  put_list(a, env, "entries", entries);
  put_list(a, env, "secrets", secrets);
  if (!a->failed && yyjson_mut_obj_size(env)) put(a, grant, "environment", env);
}

static void grant_rest(answer *a, yyjson_val *request, yyjson_val *policy, yyjson_mut_val *grant, yyjson_mut_val *refused) {
  const char *kind = mode(policy, "lifecycle", "fresh"), *want = mode(request, "lifecycle", "");
  yyjson_val *have = get(policy, "lifecycle");
  yyjson_mut_val *life = obj(a);
  put_word(a, life, "mode", kind);
  if (yyjson_get_len(get(have, "name"))) put(a, life, "name", copy(a, get(have, "name")));
  if (yyjson_get_len(get(have, "restore"))) put(a, life, "restore", copy(a, get(have, "restore")));
  put(a, grant, "lifecycle", life);
  if (*want && (strcmp(want, kind) ||
                (!strcmp(want, "snapshot") && !ext_same(get(get(request, "lifecycle"), "restore"), get(have, "restore")))))
    refuse(a, refused, "lifecycle");

  const char *display = ext_sandbox_desktop_mode(request);
  if (!strcmp(display, "none")) return;
  if (strcmp(display, ext_sandbox_desktop_mode(policy))) {
    refuse(a, refused, "desktop");
    return;
  }
  yyjson_mut_val *desktop = obj(a);
  put_word(a, desktop, "mode", display);
  put(a, grant, "desktop", desktop);
}

/* Fills grant and refused with the overlap of a request and a policy. */
static ext_pledge_status grant_compute(answer *a, yyjson_val *request, yyjson_val *policy, yyjson_mut_val *grant, yyjson_mut_val *refused) {
  yyjson_val *v;
  size_t i, n;
  if (ext_sandbox_policy_check(request) || ext_sandbox_policy_check(policy)) return EXT_PLEDGE_INVALID;
  /* A policy that keeps or restores state names it. */
  if (strcmp(mode(policy, "lifecycle", "fresh"), "fresh") && !yyjson_get_len(get(get(policy, "lifecycle"), "name"))) return EXT_PLEDGE_INVALID;
  grant_filesystem(a, request, policy, grant, refused);
  grant_network(a, request, policy, grant, refused);
  if (yyjson_get_bool(get(get(request, "process"), "children"))) {
    if (yyjson_get_bool(get(get(policy, "process"), "children"))) {
      yyjson_mut_val *process = obj(a);
      put(a, process, "children", keep(a, yyjson_mut_bool(a->doc, true)));
      put(a, grant, "process", process);
    } else
      refuse(a, refused, "process");
  }
  yyjson_mut_val *devices = arr(a);
  yyjson_arr_foreach(get(request, "devices"), i, n, v) {
    if (has(get(policy, "devices"), v))
      push(a, devices, copy(a, v));
    else
      put(a, refuse(a, refused, "devices"), "name", copy(a, v));
  }
  put_list(a, grant, "devices", devices);
  grant_resources(a, request, policy, grant, refused);
  grant_environment(a, request, policy, grant, refused);
  grant_rest(a, request, policy, grant, refused);
  return a->failed ? EXT_PLEDGE_NOMEM : EXT_PLEDGE_OK;
}

/* The classes a valid grant needs enforced, as a bit for each of ext_sandbox_classes. */
static uint32_t required(yyjson_val *grant) {
  char name[64];
  uint32_t need = 1u << ext_sandbox_class_named("filesystem") | 1u << ext_sandbox_class_named("process") |
                  1u << ext_sandbox_class_named("devices") | 1u << ext_sandbox_class_named("environment");
#define NEED(prefix, suffix)                                                   \
  do {                                                                         \
    strcpy(name, prefix);                                                      \
    strcat(name, suffix);                                                      \
    need |= 1u << ext_sandbox_class_named(name);                               \
  } while (0)
  NEED("network.", ext_sandbox_network_mode(grant));
  for (size_t i = 0; i < COUNT(bounds); i++)
    if (!absent(get(get(grant, "resources"), bounds[i]))) NEED("resources.", bounds[i]);
  const char *kind = mode(grant, "lifecycle", "fresh");
  if (strcmp(kind, "snapshot"))
    NEED("lifecycle.", kind);
  else
    NEED("lifecycle.snapshot.", yyjson_get_str(get(get(grant, "lifecycle"), "restore")));
  const char *display = ext_sandbox_desktop_mode(grant);
  if (strcmp(display, "none")) NEED("desktop.", display);
#undef NEED
  return need;
}

static bool driver_valid(yyjson_val *v) { return absent(v) || (yyjson_is_str(v) && !yyjson_get_len(v)) || file_name(v); }

static ext_pledge_status capabilities_check(yyjson_val *caps) {
  yyjson_val *classes = get(caps, "classes"), *key, *support;
  size_t i, n;
  if (!EXT_FIELDS(caps, "boundary", "driver", "classes") || ext_sandbox_boundary(get(caps, "boundary")) < 0 ||
      !driver_valid(get(caps, "driver")) || !object(classes))
    return EXT_PLEDGE_INVALID;
  if (absent(classes)) return EXT_PLEDGE_OK;
  yyjson_obj_foreach(classes, i, n, key, support) {
    yyjson_val *reason = get(support, "reason");
    if (ext_sandbox_class(key) < 0 || !EXT_FIELDS(support, "enforced", "reason") || !yyjson_is_bool(get(support, "enforced"))) return EXT_PLEDGE_INVALID;
    if (yyjson_get_bool(get(support, "enforced")) ? !absent(reason) && !yyjson_equals_str(reason, "")
                                                  : word(reason, reasons, COUNT(reasons)) < 0)
      return EXT_PLEDGE_INVALID;
  }
  return EXT_PLEDGE_OK;
}

int ext_sandbox_class_set(yyjson_val *names, uint32_t *set, int distinct) {
  size_t i, n;
  yyjson_val *v;
  if (!absent(names) && !yyjson_is_arr(names)) return false;
  yyjson_arr_foreach(names, i, n, v) {
    int class = ext_sandbox_class(v);
    if (class < 0 || (distinct && *set & 1u << class)) return false;
    *set |= 1u << class;
  }
  return true;
}

/* Checks a grant against valid capabilities. UNSUPPORTED is a grant that needs a class that is
 * neither enforced nor accepted unenforced; the lists say which either way. */
static ext_pledge_status enforce(answer *a, uint32_t need, yyjson_val *caps, yyjson_val *accept, yyjson_mut_val *enforced,
                                 yyjson_mut_val *missing, yyjson_mut_val *unenforced) {
  uint32_t accepted = 0;
  bool refused = false;
  if (!ext_sandbox_class_set(accept, &accepted, false)) return EXT_PLEDGE_INVALID;
  for (int i = 0; i < EXT_SANDBOX_CLASSES; i++) {
    const char *class = ext_sandbox_classes[i];
    yyjson_val *support = get(get(caps, "classes"), class);
    if (!(need & 1u << i)) continue;
    if (yyjson_get_bool(get(support, "enforced"))) {
      push(a, enforced, keep(a, yyjson_mut_str(a->doc, class)));
      continue;
    }
    yyjson_mut_val *m = obj(a);
    put_word(a, m, "class", class);
    if (support)
      put(a, m, "reason", copy(a, get(support, "reason")));
    else
      put_word(a, m, "reason", "unsupported");
    push(a, missing, m);
    if (accepted & 1u << i)
      push(a, unenforced, keep(a, yyjson_mut_str(a->doc, class)));
    else
      refused = true;
  }
  if (a->failed) return EXT_PLEDGE_NOMEM;
  return refused ? EXT_PLEDGE_UNSUPPORTED : EXT_PLEDGE_OK;
}

static ext_pledge_status report_check(yyjson_val *r) {
  yyjson_val *refused = get(r, "refused"), *v;
  uint32_t seen = 0;
  size_t i, n;
  if (!EXT_FIELDS(r, "boundary", "driver", "grant", "refused", "enforced", "unenforced") || ext_sandbox_boundary(get(r, "boundary")) < 0 ||
      !driver_valid(get(r, "driver")) || ext_sandbox_policy_check(get(r, "grant")) || !yyjson_is_arr(get(r, "enforced")) ||
      !ext_sandbox_class_set(get(r, "enforced"), &seen, true) || !ext_sandbox_class_set(get(r, "unenforced"), &seen, true) || (required(get(r, "grant")) & ~seen) ||
      (!absent(refused) && !yyjson_is_arr(refused)))
    return EXT_PLEDGE_INVALID;
  yyjson_arr_foreach(refused, i, n, v)
    if (!EXT_FIELDS(v, "class", "path", "access", "host", "port", "name") || word(get(v, "class"), refusal_classes, COUNT(refusal_classes)) < 0)
      return EXT_PLEDGE_INVALID;
  return EXT_PLEDGE_OK;
}
static bool sandboxed(yyjson_val *r) {
  return !report_check(r) && ext_sandbox_boundary(get(r, "boundary")) >= 2 && !yyjson_arr_size(get(r, "unenforced")) &&
         strcmp(ext_sandbox_network_mode(get(r, "grant")), "open") && strcmp(ext_sandbox_desktop_mode(get(r, "grant")), "user");
}

static ext_pledge_status grant_service(yyjson_val *v, ext_pledge_buffer *out) {
  answer a = {yyjson_mut_doc_new(NULL), false};
  if (!a.doc) return EXT_PLEDGE_NOMEM;
  yyjson_mut_val *root = obj(&a), *grant = obj(&a), *refused = arr(&a);
  ext_pledge_status s = grant_compute(&a, get(v, "request"), get(v, "policy"), grant, refused);
  if (s) {
    yyjson_mut_doc_free(a.doc);
    return s;
  }
  put(&a, root, "grant", grant);
  put(&a, root, "refused", refused);
  return finish(&a, root, out);
}

/* A decision that can be no for a reason the caller shows: {code, <key>: {...}}, where code is null or
 * "unsupported". Any other failure is the operation's own. */
static ext_pledge_status decide(answer *a, ext_pledge_status s, const char *key, yyjson_mut_val *value, ext_pledge_buffer *out) {
  if (s && s != EXT_PLEDGE_UNSUPPORTED) {
    yyjson_mut_doc_free(a->doc);
    return s;
  }
  yyjson_mut_val *root = obj(a);
  put(a, root, "code", keep(a, s ? yyjson_mut_str(a->doc, "unsupported") : yyjson_mut_null(a->doc)));
  put(a, root, key, value);
  return finish(a, root, out);
}
static ext_pledge_status enforce_service(yyjson_val *v, ext_pledge_buffer *out) {
  yyjson_val *grant = get(v, "grant"), *caps = get(v, "capabilities");
  if (ext_sandbox_policy_check(grant) || capabilities_check(caps)) return EXT_PLEDGE_INVALID;
  answer a = {yyjson_mut_doc_new(NULL), false};
  if (!a.doc) return EXT_PLEDGE_NOMEM;
  yyjson_mut_val *outcome = obj(&a), *enforced = arr(&a), *missing = arr(&a), *unenforced = arr(&a);
  ext_pledge_status s = enforce(&a, required(grant), caps, get(v, "accept"), enforced, missing, unenforced);
  put(&a, outcome, "enforced", enforced);
  put_list(&a, outcome, "missing", missing);
  put_list(&a, outcome, "unenforced", unenforced);
  return decide(&a, s, "outcome", outcome, out);
}
static ext_pledge_status plan_service(yyjson_val *v, ext_pledge_buffer *out) {
  yyjson_val *caps = get(v, "capabilities");
  ext_pledge_status s = capabilities_check(caps);
  if (!s) s = boundary_accept(get(v, "accepted"), get(caps, "boundary"));
  if (s) return s;
  answer a = {yyjson_mut_doc_new(NULL), false};
  if (!a.doc) return EXT_PLEDGE_NOMEM;
  yyjson_mut_val *report = obj(&a), *grant = obj(&a), *refused = arr(&a), *enforced = arr(&a), *missing = arr(&a), *unenforced = arr(&a);
  s = grant_compute(&a, get(v, "request"), get(v, "policy"), grant, refused);
  if (!s) {
    /* The grant as the rules read one. */
    yyjson_doc *read = yyjson_mut_val_imut_copy(grant, NULL);
    s = read ? enforce(&a, required(yyjson_doc_get_root(read)), caps, get(v, "acceptUnenforced"), enforced, missing, unenforced) : EXT_PLEDGE_NOMEM;
    yyjson_doc_free(read);
  }
  put(&a, report, "boundary", copy(&a, get(caps, "boundary")));
  if (yyjson_get_len(get(caps, "driver"))) put(&a, report, "driver", copy(&a, get(caps, "driver")));
  put(&a, report, "grant", grant);
  put_list(&a, report, "refused", refused);
  put(&a, report, "enforced", enforced);
  put_list(&a, report, "unenforced", unenforced);
  return decide(&a, s, "report", report, out);
}

ext_pledge_status ext_sandbox_report(yyjson_val *grant, yyjson_val *caps, yyjson_val *accept, ext_pledge_buffer *out) {
  answer a = {yyjson_mut_doc_new(NULL), false};
  if (!a.doc) return EXT_PLEDGE_NOMEM;
  yyjson_mut_val *report = obj(&a), *enforced = arr(&a), *missing = arr(&a), *unenforced = arr(&a);
  ext_pledge_status s = enforce(&a, required(grant), caps, accept, enforced, missing, unenforced), written;
  if (s && s != EXT_PLEDGE_UNSUPPORTED) {
    yyjson_mut_doc_free(a.doc);
    return s;
  }
  put(&a, report, "boundary", copy(&a, get(caps, "boundary")));
  put(&a, report, "driver", copy(&a, get(caps, "driver")));
  put(&a, report, "grant", copy(&a, grant));
  put(&a, report, "enforced", enforced);
  put_list(&a, report, "unenforced", unenforced);
  return (written = finish(&a, report, out)) ? written : s;
}

/* Whether a runner's report meets what a consumer accepts: sandboxed, and its grant within the policy. */
static ext_pledge_status admit(yyjson_val *v) {
  yyjson_val *report = get(v, "report"), *accept = get(v, "accept");
  if (report_check(report) || !yyjson_arr_size(accept)) return EXT_PLEDGE_INVALID;
  ext_pledge_status s = boundary_accept(accept, get(report, "boundary"));
  if (s) return s;
  if (!sandboxed(report)) return EXT_PLEDGE_DENIED;
  answer a = {yyjson_mut_doc_new(NULL), false};
  if (!a.doc) return EXT_PLEDGE_NOMEM;
  yyjson_mut_val *refused = arr(&a);
  s = grant_compute(&a, get(report, "grant"), get(v, "policy"), obj(&a), refused);
  if (!s && yyjson_mut_arr_size(refused)) s = EXT_PLEDGE_DENIED;
  yyjson_mut_doc_free(a.doc);
  return s;
}

/* A path from the root, a Windows drive or a UNC share. */
static bool absolute(yyjson_val *v) {
  const char *s = yyjson_get_str(v);
  if (!text(v, 1, MAX_ADMISSION_VALUE_BYTES)) return false;
  if (s[0] == '/' || (s[0] == '\\' && s[1] == '\\')) return true;
  return alnum(s[0]) && !(s[0] >= '0' && s[0] <= '9') && s[1] == ':' && (s[2] == '\\' || s[2] == '/');
}
static ext_pledge_status admission_request_check(yyjson_val *r) {
  yyjson_val *dir = get(r, "dir"), *args = get(r, "args"), *env = get(r, "env"), *accept = get(r, "accept"), *v;
  int64_t timeout, output = 0;
  size_t i, n;
  if (!EXT_FIELDS(r, "path", "args", "env", "dir", "accept", "policy", "timeoutMs", "maxOutputBytes") || !absolute(get(r, "path")) ||
      (!absent(dir) && !yyjson_equals_str(dir, "") && !absolute(dir)) || !list(args, MAX_ADMISSION_ARGS) || !list(env, MAX_ADMISSION_ENV) ||
      !yyjson_arr_size(accept) || !boundary_set(accept, true) || !ext_int64(get(r, "timeoutMs"), &timeout) || timeout <= 0 ||
      timeout > MAX_ADMISSION_TIMEOUT_MS || (!absent(get(r, "maxOutputBytes")) && !ext_int64(get(r, "maxOutputBytes"), &output)) ||
      output < 0 || output > MAX_ADMISSION_OUTPUT_BYTES)
    return EXT_PLEDGE_INVALID;
  yyjson_arr_foreach(args, i, n, v) if (!text(v, 0, MAX_ADMISSION_VALUE_BYTES)) return EXT_PLEDGE_INVALID;
  yyjson_arr_foreach(env, i, n, v) {
    const char *s = yyjson_get_str(v);
    if (!text(v, 1, MAX_ADMISSION_VALUE_BYTES) || s[0] == '=' || !strchr(s, '=')) return EXT_PLEDGE_INVALID;
  }
  return ext_sandbox_policy_check(get(r, "policy"));
}

ext_pledge_status ext_sandbox_service(const char *op, yyjson_val *v, ext_pledge_buffer *out) {
  ext_pledge_status s;
  op += strlen("sandbox.");
  if (!strcmp(op, "boundary.accept")) {
    if (!EXT_FIELDS(v, "accepted", "boundary")) return EXT_PLEDGE_INVALID;
    s = boundary_accept(get(v, "accepted"), get(v, "boundary"));
    return s ? s : null_answer(out);
  }
  if (!strcmp(op, "policy.validate")) return (s = ext_sandbox_policy_check(v)) ? s : echo(v, out);
  if (!strcmp(op, "capabilities.validate")) return (s = capabilities_check(v)) ? s : echo(v, out);
  if (!strcmp(op, "report.validate")) return (s = report_check(v)) ? s : echo(v, out);
  if (!strcmp(op, "admission.request.validate")) return (s = admission_request_check(v)) ? s : echo(v, out);
  if (!strcmp(op, "grant")) return EXT_FIELDS(v, "request", "policy") ? grant_service(v, out) : EXT_PLEDGE_INVALID;
  if (!strcmp(op, "enforce")) return EXT_FIELDS(v, "grant", "capabilities", "accept") ? enforce_service(v, out) : EXT_PLEDGE_INVALID;
  if (!strcmp(op, "plan"))
    return EXT_FIELDS(v, "request", "policy", "accepted", "capabilities", "acceptUnenforced") ? plan_service(v, out) : EXT_PLEDGE_INVALID;
  if (!strcmp(op, "admit")) {
    if (!EXT_FIELDS(v, "report", "accept", "policy")) return EXT_PLEDGE_INVALID;
    return (s = admit(v)) ? s : null_answer(out);
  }
  if (strcmp(op, "required") && strcmp(op, "sandboxed")) return EXT_PLEDGE_UNSUPPORTED;
  answer a = {yyjson_mut_doc_new(NULL), false};
  if (!a.doc) return EXT_PLEDGE_NOMEM;
  if (!strcmp(op, "sandboxed")) return finish(&a, keep(&a, yyjson_mut_bool(a.doc, sandboxed(v))), out);
  if (ext_sandbox_policy_check(v)) {
    yyjson_mut_doc_free(a.doc);
    return EXT_PLEDGE_INVALID;
  }
  yyjson_mut_val *classes = arr(&a);
  uint32_t need = required(v);
  for (int i = 0; i < EXT_SANDBOX_CLASSES; i++)
    if (need & 1u << i) push(&a, classes, keep(&a, yyjson_mut_str(a.doc, ext_sandbox_classes[i])));
  return finish(&a, classes, out);
}

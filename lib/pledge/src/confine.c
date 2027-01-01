/* The portable half of confinement: reading a launch's sandbox, picking the driver, the program's whole
 * environment, and the decision and report of sandbox_rules.c over what the driver enforces here. */
#include "confine.h"
#include "channel.h"
#include "confine_appcontainer.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define get yyjson_obj_get
#define absent(v) (!(v) || yyjson_is_null(v))

#if defined(EXT_CONFINE_SEATBELT)
const ext_confine_driver *const ext_confine_drivers[] = {&ext_confine_seatbelt};
const size_t ext_confine_driver_count = 1;
#elif defined(EXT_CONFINE_LANDLOCK)
const ext_confine_driver *const ext_confine_drivers[] = {&ext_confine_landlock};
const size_t ext_confine_driver_count = 1;
#elif defined(EXT_CONFINE_APPCONTAINER)
const ext_confine_driver *const ext_confine_drivers[] = {&ext_confine_appcontainer};
const size_t ext_confine_driver_count = 1;
#else
const ext_confine_driver *const ext_confine_drivers[] = {NULL};
const size_t ext_confine_driver_count = 0;
#endif

static const char *string(yyjson_val *v) {
  const char *s = yyjson_get_str(v);
  return s && strlen(s) == yyjson_get_len(v) ? s : NULL;
}

/* What a driver enforces, with the classes the caller enforces itself. */
static yyjson_mut_val *capabilities(yyjson_mut_doc *doc, const ext_confine_driver *driver, const ext_confine_support *support, uint32_t runner) {
  yyjson_mut_val *caps = yyjson_mut_obj(doc), *classes = yyjson_mut_obj(doc);
  int ok = caps && classes && yyjson_mut_obj_add_str(doc, caps, "boundary", "confined") &&
           yyjson_mut_obj_add_str(doc, caps, "driver", driver->name) && yyjson_mut_obj_add_val(doc, caps, "classes", classes);
  for (int i = 0; ok && i < EXT_SANDBOX_CLASSES; i++) {
    yyjson_mut_val *one = yyjson_mut_obj(doc);
    int enforced = !support[i].reason || (runner & 1u << i);
    ok = one && yyjson_mut_obj_add_bool(doc, one, "enforced", enforced) &&
         (enforced || yyjson_mut_obj_add_str(doc, one, "reason", support[i].reason)) &&
         yyjson_mut_obj_add_val(doc, classes, ext_sandbox_classes[i], one);
  }
  return ok ? caps : NULL;
}

ext_pledge_status ext_sandbox_drivers(ext_pledge_buffer *out) {
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *all = doc ? yyjson_mut_arr(doc) : NULL;
  int ok = all != NULL;
  for (size_t i = 0; ok && i < ext_confine_driver_count; i++) {
    ext_confine_support support[EXT_SANDBOX_CLASSES];
    ext_confine_drivers[i]->capabilities(support);
    yyjson_mut_val *caps = capabilities(doc, ext_confine_drivers[i], support, 0);
    ok = caps && yyjson_mut_arr_append(all, caps);
  }
  if (ok) out->data = (uint8_t *)yyjson_mut_val_write(all, 0, &out->len);
  yyjson_mut_doc_free(doc);
  return out->data ? EXT_PLEDGE_OK : EXT_PLEDGE_NOMEM;
}

/* The driver a launch names, or the only one that enforces anything here. */
static const ext_confine_driver *pick(const char *name, ext_confine_support support[EXT_SANDBOX_CLASSES]) {
  const ext_confine_driver *found = NULL;
  for (size_t i = 0; i < ext_confine_driver_count; i++) {
    ext_confine_support here[EXT_SANDBOX_CLASSES];
    int something = 0;
    ext_confine_drivers[i]->capabilities(here);
    for (int c = 0; c < EXT_SANDBOX_CLASSES; c++) something |= !here[c].reason;
    if (!something || (name && *name && strcmp(name, ext_confine_drivers[i]->name))) continue;
    if (found) return NULL; /* several, and the launch names none */
    found = ext_confine_drivers[i];
    memcpy(support, here, sizeof here);
  }
  return found;
}

/* Whether two paths, or two names of the environment, begin alike. On Windows case does not tell either
 * apart, and a path is written with either slash. */
static int alike(const char *a, const char *b, size_t length) {
#ifdef _WIN32
  for (size_t i = 0; i < length; i++) {
    char x = a[i] == '\\' ? '/' : a[i], y = b[i] == '\\' ? '/' : b[i];
    if (x >= 'A' && x <= 'Z') x = (char)(x + 'a' - 'A');
    if (y >= 'A' && y <= 'Z') y = (char)(y + 'a' - 'A');
    if (x != y) return 0;
    if (!x) break;
  }
  return 1;
#else
  return !strncmp(a, b, length);
#endif
}
static int separates(char c) {
#ifdef _WIN32
  if (c == '\\') return 1;
#endif
  return c == '/';
}
/* Whether a granted path at or above the program allows executing it. */
static int executable(yyjson_val *grant, const char *path) {
  size_t i, n, j, m;
  yyjson_val *entry, *access;
  yyjson_arr_foreach(get(grant, "filesystem"), i, n, entry) {
    const char *base = yyjson_get_str(get(entry, "path"));
    size_t length = strlen(base);
    if (!alike(path, base, length) || (path[length] && !separates(path[length]) && base[length - 1] != '/')) continue;
    yyjson_arr_foreach(get(entry, "access"), j, m, access) if (yyjson_equals_str(access, "execute")) return 1;
  }
  return 0;
}

static ext_pledge_status add(char **list, size_t *count, const char *name, const char *value) {
  size_t length = strcspn(name, "=");
  if (!length || (!value && !name[length])) return EXT_PLEDGE_INVALID;
  for (size_t i = 0; i < *count; i++)
    if (alike(list[i], name, length) && list[i][length] == '=') return EXT_PLEDGE_INVALID;
  size_t size = strlen(name) + (value ? strlen(value) + 1 : 0) + 1;
  if (!(list[*count] = malloc(size))) return EXT_PLEDGE_NOMEM;
  snprintf(list[(*count)++], size, "%s%s%s", name, value ? "=" : "", value ? value : "");
  return EXT_PLEDGE_OK;
}
/* curl reads only http_proxy in lower case, others only the upper. */
static const char *const proxy_names[] = {"HTTP_PROXY", "HTTPS_PROXY", "http_proxy", "https_proxy"};
#define PROXY_AT "%s=http://127.0.0.1:%u"
void ext_sandbox_proxy_at(const ext_sandbox *s, unsigned port) {
  for (int i = 0; i < EXT_SANDBOX_PROXY_NAMES; i++) /* in the room 65535 took */
    snprintf(s->proxy[i], strlen(proxy_names[i]) + sizeof "=http://127.0.0.1:65535", PROXY_AT, proxy_names[i], port);
}
/* The program's whole environment. A name appears once. */
static ext_pledge_status environment(ext_sandbox *s, char *const *given, yyjson_val *secrets) {
  yyjson_val *granted = get(s->grant, "environment"), *v;
  size_t count = 0, total = 0, i, n;
  ext_pledge_status status = EXT_PLEDGE_OK;
  for (; given && given[total]; total++)
    ;
  s->environment = calloc(total + yyjson_arr_size(get(granted, "entries")) + yyjson_arr_size(get(granted, "secrets")) + EXT_SANDBOX_PROXY_NAMES + 4, sizeof *s->environment);
  if (!s->environment) return EXT_PLEDGE_NOMEM;
  for (i = 0; !status && i < total; i++) status = add(s->environment, &count, given[i], NULL);
  yyjson_arr_foreach(get(granted, "entries"), i, n, v) if (!status) status = add(s->environment, &count, yyjson_get_str(v), NULL);
  yyjson_arr_foreach(get(granted, "secrets"), i, n, v) if (!status) {
    const char *name = yyjson_get_str(get(v, "name")), *value = string(get(secrets, name));
    status = value ? add(s->environment, &count, name, value) : EXT_PLEDGE_INVALID;
  }
  for (i = 0; !status && s->by_host && i < EXT_SANDBOX_PROXY_NAMES; i++)
    if (!(status = add(s->environment, &count, proxy_names[i], "http://127.0.0.1:65535"))) s->proxy[i] = s->environment[count - 1];
#if defined(EXT_CONFINE_APPCONTAINER)
  /* Creating a process in a container puts the container's own folder in each of these. It finds the folder
   * below what the first says, which so has to be the user's. One the launch gave stays. */
  static const char *const folders[] = {"LOCALAPPDATA", "TEMP", "TMP"};
  char *local = ext_appcontainer_local_folder();
  if (!local && !status) status = EXT_PLEDGE_IO;
  for (i = 0; !status && i < 3; i++)
    if ((status = add(s->environment, &count, folders[i], local)) == EXT_PLEDGE_INVALID) status = EXT_PLEDGE_OK;
  free(local);
#endif
  return status;
}

void ext_sandbox_close(ext_sandbox *s) {
  if (!s) return;
  for (char **e = s->environment; e && *e; e++) free(*e);
  free(s->environment);
  free(s->report);
  free(s->path);
  yyjson_doc_free(s->config);
  free(s);
}

static ext_pledge_status read_desktop(ext_sandbox *s, yyjson_val *desktop) {
  if (absent(desktop)) return EXT_PLEDGE_OK;
  yyjson_val *runtime = get(desktop, "runtime_dir"), *x11 = get(desktop, "x11_dir");
  s->runtime_dir = string(runtime);
  s->x11_dir = yyjson_get_len(x11) ? string(x11) : NULL;
  if (!EXT_FIELDS(desktop, "runtime_dir", "x11_dir") || strcmp(ext_sandbox_desktop_mode(s->grant), "own") || !s->runtime_dir ||
      s->runtime_dir[0] != '/' || (!absent(x11) && !string(x11)) || (s->x11_dir && s->x11_dir[0] != '/'))
    return EXT_PLEDGE_INVALID;
  return EXT_PLEDGE_OK;
}

static ext_pledge_status open_sandbox(ext_sandbox *s, char *const *given, char **refused) {
  yyjson_val *config = yyjson_doc_get_root(s->config), *name = get(config, "driver"), *secrets = get(config, "secrets");
  ext_confine_support support[EXT_SANDBOX_CLASSES];
  uint32_t runner = 0;
  int64_t fd = -1;
  s->grant = get(config, "grant");
  if (!EXT_FIELDS(config, "grant", "accept", "runner", "driver", "secrets", "desktop", "report_fd") || ext_sandbox_policy_check(s->grant) ||
      !s->path || (!absent(name) && !string(name)) || (!absent(secrets) && !yyjson_is_obj(secrets)) ||
      !ext_sandbox_class_set(get(config, "runner"), &runner, 0) || read_desktop(s, get(config, "desktop")) ||
      (!absent(get(config, "report_fd")) && (!ext_int64(get(config, "report_fd"), &fd) || fd < 0 || fd > INT_MAX)))
    return EXT_PLEDGE_INVALID;
  s->report_fd = (int)fd;
  if (!(s->driver = pick(yyjson_get_str(name), support))) return EXT_PLEDGE_UNSUPPORTED;
  if (!executable(s->grant, s->path)) return EXT_PLEDGE_DENIED;
  int named = ext_sandbox_class_named("network.proxy");
  s->by_host = !strcmp(ext_sandbox_network_mode(s->grant), "proxy") && !support[named].reason && !(runner & 1u << named);
  ext_pledge_status status = environment(s, given, secrets);
  if (status) return status;

  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *caps = doc ? capabilities(doc, s->driver, support, runner) : NULL;
  yyjson_doc *read = caps ? yyjson_mut_val_imut_copy(caps, NULL) : NULL;
  yyjson_mut_doc_free(doc);
  if (!read) return EXT_PLEDGE_NOMEM;
  ext_pledge_buffer report = {0};
  status = ext_sandbox_report(s->grant, yyjson_doc_get_root(read), get(config, "accept"), &report);
  yyjson_doc_free(read);
  s->report = (char *)report.data;
  s->report_len = report.len;
  /* No driver maps a device's name to what the OS has: every one denies them all. */
  if (!status && yyjson_arr_size(get(s->grant, "devices"))) status = EXT_PLEDGE_UNSUPPORTED;
  int own = ext_sandbox_class_named("desktop.own");
  s->isolate_desktop = !strcmp(ext_sandbox_desktop_mode(s->grant), "own") && !support[own].reason && !(runner & 1u << own);
  if (!status && s->isolate_desktop && !s->runtime_dir) status = EXT_PLEDGE_INVALID;
  if (!status && s->driver->check) status = s->driver->check(s);
  if (status == EXT_PLEDGE_UNSUPPORTED && refused) {
    *refused = s->report;
    s->report = NULL;
  }
  return status;
}

ext_pledge_status ext_sandbox_open(const char *path, char *const *given, yyjson_val *config, ext_sandbox **out, char **refused) {
  *out = NULL;
  if (refused) *refused = NULL;
  if (!ext_path_is_absolute(path) || !yyjson_is_obj(config)) return ext_confine_driver_count ? EXT_PLEDGE_INVALID : EXT_PLEDGE_UNSUPPORTED;
  ext_sandbox *s = calloc(1, sizeof *s);
  if (!s) return EXT_PLEDGE_NOMEM;
  s->report_fd = -1;
  /* A copy the parser makes, so that it is read as the rest of the engine reads JSON. */
  size_t length = 0;
  char *text = yyjson_val_write(config, 0, &length);
  s->config = text ? ext_parse((const uint8_t *)text, length) : NULL;
  s->path = strdup(path);
  free(text);
  ext_pledge_status status = s->config && s->path ? open_sandbox(s, given, refused) : EXT_PLEDGE_NOMEM;
  if (status) {
    ext_sandbox_close(s);
    return status;
  }
  *out = s;
  return EXT_PLEDGE_OK;
}

/* {executable, environment?, sandbox}: what starting it would answer, without starting it. */
ext_pledge_status ext_sandbox_prepare(yyjson_val *in, ext_pledge_buffer *out) {
  yyjson_val *given = get(in, "environment"), *v;
  size_t i, n;
  if (!EXT_FIELDS(in, "executable", "environment", "sandbox") || !string(get(in, "executable")) ||
      (!absent(given) && (!yyjson_is_arr(given) || yyjson_arr_size(given) > 256)))
    return EXT_PLEDGE_INVALID;
  char *entries[257] = {0}, *refused = NULL;
  yyjson_arr_foreach(given, i, n, v) if (!(entries[i] = (char *)string(v))) return EXT_PLEDGE_INVALID;
  ext_sandbox *s = NULL;
  ext_pledge_status status = ext_sandbox_open(string(get(in, "executable")), entries, get(in, "sandbox"), &s, &refused);
  if (status && status != EXT_PLEDGE_UNSUPPORTED) return status;
  const char *report = s ? s->report : refused ? refused : "null", *code = s ? "null" : "\"unsupported\"";
  size_t size = strlen(report) + 40;
  if ((out->data = malloc(size))) out->len = (size_t)snprintf((char *)out->data, size, "{\"code\":%s,\"report\":%s}", code, report);
  free(refused);
  ext_sandbox_close(s);
  return out->data ? EXT_PLEDGE_OK : EXT_PLEDGE_NOMEM;
}

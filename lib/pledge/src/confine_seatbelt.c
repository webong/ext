/* macOS: a Seatbelt profile made from the grant. The parent compiles it, so a profile the OS refuses is
 * found before anything starts, and the child applies it with one system call; the program inherits it.
 * Third parties have no supported interface to either step (docs/adr-sandboxing.md, decision 3): without
 * these functions the driver enforces nothing and every launch that needs it is refused. */
#include "confine.h"
#if defined(EXT_CONFINE_SEATBELT)
#include "confine_rlimit.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define get yyjson_obj_get

static struct {
  void *(*compile)(const char *profile, void *parameters, char **error);
  int (*apply)(void *compiled);
  void (*free)(void *compiled);
  void (*free_error)(char *error);
} seatbelt;
static pthread_once_t seatbelt_once = PTHREAD_ONCE_INIT;
static void seatbelt_load(void) {
  void *library = dlopen("/usr/lib/libsandbox.1.dylib", RTLD_NOW | RTLD_LOCAL);
  if (!library) return;
  *(void **)&seatbelt.compile = dlsym(library, "sandbox_compile_string");
  *(void **)&seatbelt.free = dlsym(library, "sandbox_free_profile");
  *(void **)&seatbelt.free_error = dlsym(library, "sandbox_free_error");
  *(void **)&seatbelt.apply = dlsym(library, "sandbox_apply");
  if (!seatbelt.compile || !seatbelt.free) seatbelt.apply = NULL;
}

static void capabilities(ext_confine_support classes[EXT_SANDBOX_CLASSES]) {
  /* Missing: remote ports can be filtered only for loopback, which is enough for the egress proxy; macOS does not enforce RLIMIT_AS; RLIMIT_NPROC counts every process of the user; only
   * something that outlives the program bounds wall time; RLIMIT_FSIZE bounds each file, not the total;
   * lifecycles and desktops are the caller's. */
  static const char *const enforced[] = {"filesystem", "network.none", "network.proxy", "network.open", "process", "devices", "environment",
                                         "resources.cpuTimeMs", "resources.openFiles"};
  pthread_once(&seatbelt_once, seatbelt_load);
  for (int i = 0; i < EXT_SANDBOX_CLASSES; i++) classes[i].reason = "unsupported";
  for (size_t i = 0; seatbelt.apply && i < sizeof enforced / sizeof *enforced; i++) classes[ext_sandbox_class_named(enforced[i])].reason = NULL;
}

/* What any program needs to start on macOS: the dynamic linker and the system's libraries (read and
 * map, never write) and the harmless devices. It is in every profile and not part of the grant. */
static const char *const base[] = {
    "/usr/lib", "/System/Library", "/System/Cryptexes", "/System/Volumes/Preboot/Cryptexes", "/private/var/db/dyld",
    "/Library/Apple/usr/lib", "/dev/null", "/dev/zero", "/dev/random", "/dev/urandom"};

typedef struct {
  char *text;
  size_t length, size;
  int failed;
} profile;
static void append(profile *p, const char *text, size_t length) {
  if (p->failed || p->length + length + 1 > p->size) {
    size_t size = (p->length + length + 1) * 2;
    char *grown = p->failed ? NULL : realloc(p->text, size);
    if (!grown) {
      p->failed = 1;
      return;
    }
    p->text = grown;
    p->size = size;
  }
  memcpy(p->text + p->length, text, length);
  p->length += length;
  p->text[p->length] = 0;
}
static void line(profile *p, const char *text) { append(p, text, strlen(text)); }
/* A rule for a path and everything below it, with the path as an SBPL string. */
static void subpath(profile *p, const char *allow, const char *path) {
  line(p, allow);
  line(p, " (subpath \"");
  for (; *path; path++) {
    if (*path == '\\' || *path == '"') append(p, "\\", 1);
    append(p, path, 1);
  }
  line(p, "\"))\n");
}

/* Everything denied, then the base, then the grant. Metadata (stat, not listings or contents) is
 * readable everywhere, since resolving any path stats its parents. */
static void write_profile(profile *p, yyjson_val *grant, unsigned proxy, int terminal) {
  size_t i, n, j, m;
  yyjson_val *entry, *access;
  line(p, "(version 1)\n(deny default)\n(allow file-read-metadata)\n"
          /* The dynamic linker opens the root directory itself, nothing below it, at start. */
          "(allow file-read* (literal \"/\"))\n"
          "(allow sysctl-read)\n(allow process-info* (target self))\n"
          /* Its own launch: what it started, and no other program of the same grant. */
          "(allow signal (target same-sandbox))\n"
          "(allow file-write-data (literal \"/dev/null\"))\n");
  for (i = 0; i < sizeof base / sizeof *base; i++) subpath(p, "(allow file-read* file-map-executable", base[i]);
  yyjson_arr_foreach(get(grant, "filesystem"), i, n, entry) {
    const char *path = yyjson_get_str(get(entry, "path"));
    yyjson_arr_foreach(get(entry, "access"), j, m, access)
      subpath(p, yyjson_equals_str(access, "read")    ? "(allow file-read*"
                 : yyjson_equals_str(access, "write") ? "(allow file-write*"
                                                      : "(allow process-exec file-map-executable file-read-data", path);
  }
  if (yyjson_get_bool(get(get(grant, "process"), "children"))) line(p, "(allow process-fork)\n");
  if (!strcmp(ext_sandbox_network_mode(grant), "open")) line(p, "(allow network*)\n(allow system-socket)\n(allow mach-lookup)\n");
  if (proxy) { /* one port of this machine, where the egress proxy listens */
    char rule[80];
    snprintf(rule, sizeof rule, "(allow network-outbound (remote tcp \"localhost:%u\"))\n", proxy);
    line(p, rule);
  }
  char name[128];
  if (terminal && !ttyname_r(terminal, name, sizeof name)) { /* its own, by both its names */
    subpath(p, "(allow file-read* file-write* file-ioctl", "/dev/tty");
    subpath(p, "(allow file-read* file-write* file-ioctl", name);
  }
}

struct ext_confinement {
  void *compiled;
  int listener; /* or -1 */
  ext_confine_limits limits;
};
static void close_seatbelt(ext_confinement *c) {
  if (c && c->compiled) seatbelt.free(c->compiled);
  if (c && c->listener >= 0) close(c->listener);
  free(c);
}
/* A port nothing else has, held before the profile names it. */
static int listen_here(int *listener, unsigned *port) {
  struct sockaddr_in a = {0};
  socklen_t n = sizeof a;
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (fd < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) || bind(fd, (struct sockaddr *)&a, sizeof a) || listen(fd, 64) ||
      getsockname(fd, (struct sockaddr *)&a, &n)) {
    if (fd >= 0) close(fd);
    return 0;
  }
  *listener = fd;
  *port = ntohs(a.sin_port);
  return 1;
}
static ext_pledge_status open_seatbelt(const ext_sandbox *s, ext_confinement **out) {
  profile p = {0};
  char *error = NULL;
  ext_confinement *c = calloc(1, sizeof *c);
  unsigned port = 0;
  ext_pledge_status status = c ? EXT_PLEDGE_OK : EXT_PLEDGE_NOMEM;
  if (c) c->listener = -1;
  if (c && s->by_host) {
    if (listen_here(&c->listener, &port))
      ext_sandbox_proxy_at(s, port);
    else
      status = EXT_PLEDGE_IO;
  }
  if (!status) write_profile(&p, s->grant, port, s->terminal);
  if (p.failed) status = EXT_PLEDGE_NOMEM;
  if (!status) {
    ext_confine_limits_of(s->grant, &c->limits);
    /* The error quotes the profile, and with it the grant's paths, so it goes no further. */
    if (!(c->compiled = seatbelt.compile(p.text, NULL, &error))) status = EXT_PLEDGE_IO;
    if (error && seatbelt.free_error) seatbelt.free_error(error);
  }
  free(p.text);
  if (status) {
    close_seatbelt(c);
    return status;
  }
  *out = c;
  return EXT_PLEDGE_OK;
}
static int apply(const ext_confinement *c, int gate) {
  (void)gate;
  int error = ext_confine_limits_apply(&c->limits);
  if (error) return error;
  return seatbelt.apply(c->compiled) ? EPERM : 0;
}
static int listener(ext_confinement *c, int gate) {
  (void)gate;
  int fd = c->listener;
  c->listener = -1;
  return fd;
}
const ext_confine_driver ext_confine_seatbelt = {"seatbelt", capabilities, NULL, open_seatbelt, apply, listener, close_seatbelt};
#else
typedef int ext_confine_seatbelt_is_macos_only;
#endif

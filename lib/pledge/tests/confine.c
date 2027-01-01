/* Confined launches, through the library interface: what a program in a sandbox can and cannot do on this
 * machine, every launch that is refused, and what each object reports. tests/confine_probe.c is what runs
 * inside. On a machine whose OS lacks the mechanism, and where the engine has no driver, every launch must
 * be refused: the test checks that and stops. EXT_TEST_CONFINE=require makes a missing mechanism a failure. */
#define _GNU_SOURCE
#include "ext_pledge_host.h"
#include "wire.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#endif

static int failures;
#define CHECK(ok, ...)                                                                                                                        \
  do {                                                                                                                                       \
    if (!(ok)) {                                                                                                                             \
      fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                                                                    \
      fprintf(stderr, __VA_ARGS__);                                                                                                           \
      fputc('\n', stderr);                                                                                                                    \
      failures++;                                                                                                                             \
    }                                                                                                                                        \
  } while (0)

static ext_pledge_status call(uint64_t h, const char *op, const char *in, char **out) {
  size_t n = 0;
  *out = NULL;
  return ext_pledge_call(h, op, in, strlen(in), out, &n);
}
static const char *name_of(ext_pledge_status s) { return s ? ext_pledge_code_name(s) : "ok"; }

#ifdef _WIN32
int main(void) {
  char *out = NULL;
  CHECK(!call(0, "sandbox_drivers", "{}", &out) && !strcmp(out, "[]"), "drivers on Windows: %s", out ? out : "none");
  ext_pledge_free(out);
  ext_pledge_status s = call(0, "sandbox_prepare", "{\"executable\":\"C:/Windows/System32/cmd.exe\",\"sandbox\":{\"grant\":{}}}", &out);
  CHECK(!s && !strcmp(out, "{\"code\":\"unsupported\",\"report\":null}"), "prepare on Windows: %s %s", name_of(s), out ? out : "");
  ext_pledge_free(out);
  printf("confine: no driver here, and every launch is refused\n");
  return failures != 0;
}
#else
static char probe[PATH_MAX], probe_dir[PATH_MAX], root[PATH_MAX];
static char readable[PATH_MAX + 16], writable[PATH_MAX + 16], outside[PATH_MAX + 16];
static uint64_t graph;
static int null_fd;

static char *format(const char *f, ...) {
  va_list a;
  char *s = NULL;
  va_start(a, f);
  int n = vasprintf(&s, f, a);
  va_end(a);
  if (n < 0) abort();
  return s;
}
static void put(const char *directory, const char *name, mode_t mode) {
  char *path = format("%s/%s", directory, name);
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
  CHECK(fd >= 0 && write(fd, "data", 4) == 4, "write %s", path);
  close(fd);
  free(path);
}
static char *slurp(int fd) {
  static char text[65536];
  size_t n = 0;
  ssize_t got;
  while (n < sizeof text - 1 && (got = read(fd, text + n, sizeof text - 1 - n)) != 0) {
    if (got < 0 && errno != EINTR) break;
    if (got > 0) n += (size_t)got;
  }
  text[n] = 0;
  close(fd);
  return text;
}
static void *accept_all(void *fd) {
  int c;
  while ((c = accept((int)(intptr_t)fd, NULL, NULL)) >= 0) close(c);
  return NULL;
}
static void serve(int fd) {
  pthread_t t;
  CHECK(!listen(fd, 16) && !pthread_create(&t, NULL, accept_all, (void *)(intptr_t)fd) && !pthread_detach(t), "listen");
}
static int serve_tcp(void) {
  struct sockaddr_in a = {0};
  socklen_t n = sizeof a;
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  CHECK(!bind(fd, (struct sockaddr *)&a, sizeof a) && !getsockname(fd, (struct sockaddr *)&a, &n), "bind");
  serve(fd);
  return ntohs(a.sin_port);
}
static void serve_unix(const char *name, int abstract) {
  struct sockaddr_un a = {0};
  size_t n = strlen(name);
  a.sun_family = AF_UNIX;
  CHECK(n + 2 <= sizeof a.sun_path, "socket path too long: %s", name);
  if (n + 2 > sizeof a.sun_path) return;
  memcpy(a.sun_path + abstract, name, n);
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  CHECK(!bind(fd, (struct sockaddr *)&a, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + n + 1)), "bind %s", name);
  serve(fd);
}

/* Starts the probe as a command node; its output, exit code and boundary. */
typedef struct {
  ext_pledge_status status;
  char *boundary, *output;
  int exit;
} outcome;
static outcome run(const char *sandbox, const char *more, const char *op, const char *arg) {
  static outcome o;
  int out[2];
  free(o.boundary);
  o = (outcome){0, NULL, "", -1};
  CHECK(!pipe(out), "pipe");
  fcntl(out[0], F_SETFD, FD_CLOEXEC);
  fcntl(out[1], F_SETFD, FD_CLOEXEC);
  char *in = format("{\"executable\":\"%s\",\"arguments\":[\"%s\",\"%s\"],\"environment\":[\"PATH=/usr/bin\"],\"standard\":[%d,%d,%d]%s%s%s}", probe, op, arg,
                    null_fd, out[1], 2, more, sandbox ? ",\"sandbox\":" : "", sandbox ? sandbox : "");
  char *id = NULL, *json = NULL;
  o.status = call(graph, "process_start", in, &id);
  close(out[1]);
  free(in);
  o.output = slurp(out[0]);
  if (o.status) return o;
  in = format("{\"id\":%s}", id);
  CHECK(!call(graph, "process_boundary", in, &json), "process_boundary");
  o.boundary = strdup(json ? json : "");
  ext_pledge_free(json);
  for (int i = 0; i < 500 && o.exit < 0; i++) {
    CHECK(!call(graph, "process_poll", in, &json), "process_poll");
    o.exit = atoi(strstr(json, "\"exit\":") + 7);
    ext_pledge_free(json);
    if (o.exit < 0) nanosleep(&(struct timespec){0, 10000000}, NULL);
  }
  CHECK(!call(graph, "process_close", in, &json), "process_close");
  ext_pledge_free(json);
  ext_pledge_free(id);
  free(in);
  return o;
}
/* The grant every case starts from; rest continues the object, and files its filesystem list. */
static char *grant_of(const char *files, const char *rest) {
  return format("{\"filesystem\":[{\"path\":\"%s\",\"access\":[\"read\",\"execute\"]},{\"path\":\"%s\",\"access\":[\"read\"]},"
                "{\"path\":\"%s\",\"access\":[\"read\",\"write\"]}%s],\"lifecycle\":{\"mode\":\"fresh\"}%s}",
                probe_dir, readable, writable, files, rest);
}
static char *sandbox_of(const char *files, const char *rest, const char *more) {
  char *grant = grant_of(files, rest), *s = format("{\"grant\":%s,\"runner\":[\"lifecycle.fresh\"]%s}", grant, more);
  free(grant);
  return s;
}
#define CLOSED ",\"network\":{\"mode\":\"none\"}"
#define OPEN ",\"network\":{\"mode\":\"open\"},\"process\":{\"children\":true}"
static void expect(const char *what, const char *sandbox, const char *op, const char *arg, const char *want) {
  outcome o = run(sandbox, "", op, arg);
  CHECK(!o.status && !strcmp(o.output, want), "%s: %s, \"%s\" (exit %d), want \"%s\"", what, name_of(o.status), o.output, o.exit, want);
  CHECK(o.status || strstr(o.boundary, "\"boundary\":\"confined\""), "%s: boundary %s", what, o.boundary);
}

static void confined_program(void) {
  char *none = sandbox_of("", CLOSED, ""), *open = sandbox_of("", OPEN, "");
  char *in_readable = format("%s/f", readable), *new_readable = format("%s/g", readable), *in_writable = format("%s/g", writable);
  char *in_outside = format("%s/f", outside), *new_outside = format("%s/g", outside), *socket_path = format("%s/s", writable);
  char *port = format("%d", serve_tcp()), *other = format("%s/program", outside);
  serve_unix(socket_path, 0);
  struct {
    const char *what, *sandbox, *op, *arg, *want;
  } cases[] = {
      {"reads a granted file", none, "read", in_readable, "ok"},
      {"does not read outside the grant", none, "read", in_outside, "refused"},
      {"does not write what it may read", none, "write", new_readable, "refused"},
      {"writes a writable directory", none, "write", in_writable, "ok"},
      {"does not write outside the grant", none, "write", new_outside, "refused"},
      {"writes /dev/null", none, "write", "/dev/null", "ok"},
      {"has no network", none, "connect", port, "refused"},
      {"has no local socket without a network, though its directory is granted", none, "unix", socket_path, "refused"},
      {"may make a socket pair", none, "socketpair", "", "ok"},
      {"may make a thread", none, "thread", "", "ok"},
      {"does not fork", none, "fork", "", "refused"},
      {"does not execute what the grant leaves out", none, "exec", other, "refused"},
      {"has an open network", open, "connect", port, "ok"},
      {"has local sockets with an open network", open, "unix", socket_path, "ok"},
      {"forks with children granted", open, "fork", "", "ok"},
      {"still reads only the grant", open, "read", in_outside, "refused"},
#ifdef __linux__
      {"makes no namespace", none, "unshare", "", "refused"},
      {"makes no namespace with everything granted", open, "unshare", "", "refused"},
      {"traces nothing", open, "ptrace", "", "refused"},
#endif
  };
  for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) expect(cases[i].what, cases[i].sandbox, cases[i].op, cases[i].arg, cases[i].want);

  outcome o = run(none, "", "exec", probe);
  CHECK(!o.status && !o.exit, "executes a granted program: %s, exit %d, \"%s\"", name_of(o.status), o.exit, o.output);
  o = run(none, "", "exit", "7");
  CHECK(!o.status && o.exit == 7, "exit code %d of a confined program", o.exit);

  /* The environment is what the launch gives, then the grant's entries and its secrets' values. */
  char *s = sandbox_of("", CLOSED ",\"environment\":{\"entries\":[\"LANG=C\"],\"secrets\":[{\"name\":\"TOKEN\",\"ref\":\"test:token\"}]}",
                       ",\"secrets\":{\"TOKEN\":\"s3cret\"}");
  expect("the environment", s, "env", "", "PATH=/usr/bin;LANG=C;TOKEN=s3cret");
  free(s);
  char *directory = format(",\"directory\":\"%s\"", readable);
  o = run(none, directory, "directory", "");
  CHECK(!o.status && !strcmp(o.output, readable), "directory: %s \"%s\"", name_of(o.status), o.output);
  free(directory);

  /* A descriptor of the host's that no one marked close-on-exec does not reach a confined program. */
  int leaked = fcntl(null_fd, F_DUPFD, 90);
  s = sandbox_of("", CLOSED ",\"resources\":{\"openFiles\":32,\"cpuTimeMs\":1500}", "");
  signal(SIGUSR1, SIG_DFL);
  expect("what the child is given", s, "state", "", "descriptors=3 files=32 cpu=2 leader=1 pipe=1 user=1 masked=0");
  free(s);
  char *extra = format(",\"extra_fds\":[%d,%d]", leaked, null_fd);
  o = run(none, extra, "state", "");
  CHECK(!o.status && !strncmp(o.output, "descriptors=5 ", 14), "named descriptors: %s \"%s\"", name_of(o.status), o.output);
  free(extra);
  close(leaked);

  /* The report is written once the child is confined, and before the program can write anything. */
  int report[2];
  CHECK(!pipe(report), "pipe");
  fcntl(report[0], F_SETFD, FD_CLOEXEC);
  char *more = format(",\"report_fd\":%d", report[1]);
  s = sandbox_of("", CLOSED, more);
  fcntl(report[1], F_SETFD, FD_CLOEXEC);
  o = run(s, "", "exit", "0");
  close(report[1]);
  char *boundary = o.status ? strdup("") : strdup(o.boundary), *want = format("{\"report\":%s}\n", boundary), *line = slurp(report[0]);
  CHECK(!o.status && !strcmp(line, want), "report line: %s %s, want %s", name_of(o.status), line, want);
  free(boundary), free(want), free(more), free(s);

  o = run(NULL, "", "read", in_outside);
  CHECK(!o.status && !strcmp(o.output, "ok") && !strcmp(o.boundary, "{\"boundary\":\"process\"}"), "unconfined: %s \"%s\" %s", name_of(o.status), o.output,
        o.boundary);
  free(none), free(open), free(in_readable), free(new_readable), free(in_writable), free(in_outside), free(new_outside), free(socket_path), free(port), free(other);
}

/* A server that answers a request with what it was sent, and a tunnel's "ping" with "pong". */
static void *answer_one(void *fd) {
  int c = (int)(intptr_t)fd;
  char text[4096];
  size_t n = 0;
  ssize_t got;
  while (n < sizeof text - 1 && (got = read(c, text + n, sizeof text - 1 - n)) > 0) {
    n += (size_t)got;
    text[n] = 0;
    if (strstr(text, "\r\n\r\n")) break;
  }
  text[n] = 0;
  char *out = !strcmp(text, "ping") ? strdup("pong") : format("HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n%s", text);
  CHECK(write(c, out, strlen(out)) == (ssize_t)strlen(out), "answer");
  free(out);
  close(c);
  return NULL;
}
static void *answer_all(void *fd) {
  int c;
  pthread_t t;
  while ((c = accept((int)(intptr_t)fd, NULL, NULL)) >= 0)
    if (!pthread_create(&t, NULL, answer_one, (void *)(intptr_t)c)) pthread_detach(t);
  return NULL;
}
/* Named hosts: the program reaches what the grant names, through the proxy, and nothing else. */
static void named_hosts(const char *drivers) {
  struct sockaddr_in a = {0};
  socklen_t n = sizeof a;
  pthread_t t;
  int fd = socket(AF_INET, SOCK_STREAM, 0), other = serve_tcp();
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  CHECK(!bind(fd, (struct sockaddr *)&a, sizeof a) && !getsockname(fd, (struct sockaddr *)&a, &n) && !listen(fd, 16) &&
            !pthread_create(&t, NULL, answer_all, (void *)(intptr_t)fd) && !pthread_detach(t), "serve");
  int port = ntohs(a.sin_port);
  char *rest = format(",\"network\":{\"mode\":\"proxy\",\"hosts\":[{\"host\":\"localhost\",\"port\":%d},{\"host\":\"2130706433\",\"port\":%d},"
                      "{\"host\":\"nowhere.invalid\",\"port\":80},{\"host\":\"localhost\",\"port\":1}]}", port, port);
  char *s = sandbox_of("", rest, ""), *local = format("%s/s", outside);
  if (!strstr(drivers, "\"network.proxy\":{\"enforced\":true")) {
    outcome o = run(s, "", "exit", "0");
    CHECK(o.status == EXT_PLEDGE_UNSUPPORTED, "named hosts without namespaces: %s", name_of(o.status));
    CHECK(!getenv("EXT_TEST_CONFINE_DESKTOP"), "no namespaces here: %s", drivers);
    printf("confine: named hosts are refused here (no unprivileged namespaces)\n");
    free(rest), free(s), free(local);
    return;
  }
  serve_unix(local, 0);
#define REFUSED "ext: the grant does not name this host and port\n"
#define MALFORMED "400 ext: this proxy takes CONNECT host:port and http:// requests\n"
  struct {
    const char *what, *op;
    char *arg, *want;
  } cases[] = {
      {"tunnels to a named host", "proxy", format("localhost:%d", port), strdup("200 pong")},
      {"a name is the same in any case, and with its final dot", "proxy", format("LocalHost.:%d", port), strdup("200 pong")},
      {"requests from a named host", "proxy", format("http://localhost:%d/a?b", port),
       format("200 GET /a?b HTTP/1.1\r\nHost: localhost:%d\r\nConnection: close\r\nX-Kept: yes\r\n\r\n", port)},
      {"requests the root of a named host", "proxy", format("http://localhost:%d", port),
       format("200 GET / HTTP/1.1\r\nHost: localhost:%d\r\nConnection: close\r\nX-Kept: yes\r\n\r\n", port)},
      {"does not reach another port of it", "proxy", format("http://localhost:%d/", other), strdup("403 " REFUSED)},
      {"does not reach a named host by its address", "proxy", format("http://127.0.0.1:%d/", port), strdup("403 " REFUSED)},
      {"does not tunnel elsewhere", "proxy", strdup("example.com:443"), strdup("403")},
      {"does not reach a local address through a name", "proxy", format("http://2130706433:%d/", port), strdup("403 ext: the host's name leads to a local address\n")},
      {"hears that a host has no address", "proxy", strdup("http://nowhere.invalid/"), strdup("502 ext: the host could not be reached\n")},
      {"hears that a host does not answer", "proxy", strdup("http://localhost:1/"), strdup("502 ext: the host could not be reached\n")},
      {"takes no user name", "proxy", format("http://localhost@localhost:%d/", port), strdup(MALFORMED)},
      {"takes no other scheme", "proxy", strdup("ftp://localhost/"), strdup("400")},
      {"does not connect by itself, to a port the grant names", "connect", format("%d", port), strdup("refused")},
      {"does not connect to the proxy's port elsewhere", "proxy-port", strdup("192.0.2.1"), strdup("refused")},
      {"has no local socket", "unix", strdup(local), strdup("refused")},
  };
  for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
    expect(cases[i].what, s, cases[i].op, cases[i].arg, cases[i].want);
    free(cases[i].arg), free(cases[i].want);
  }
  outcome o = run(s, "", "exit", "0");
  CHECK(!o.status && strstr(o.boundary, "\"enforced\":[\"filesystem\",\"network.proxy\""), "report of named hosts: %s", o.status ? name_of(o.status) : o.boundary);
  free(s);
  s = sandbox_of("", rest, ",\"accept\":[\"network.proxy\"]");
  expect("is the same with the class accepted as well", s, "proxy", "example.com:443", "403");
  free(s);
  char *taken = format("%s,\"environment\":{\"entries\":[\"https_proxy=http://elsewhere\"]}", rest);
  s = sandbox_of("", taken, "");
  o = run(s, "", "exit", "0");
  CHECK(o.status == EXT_PLEDGE_INVALID, "a proxy of the caller's beside ours: %s", name_of(o.status));
  free(rest), free(s), free(local), free(taken);
}

static void refused_launches(void) {
  char *plain = grant_of("", ""), *shares = grant_of("", ",\"resources\":{\"milliCpu\":500}"), *devices = grant_of("", ",\"devices\":[\"gpu/0\"]");
  char *secret = grant_of("", ",\"environment\":{\"secrets\":[{\"name\":\"TOKEN\",\"ref\":\"r\"}]}"), *twice = grant_of("", ",\"environment\":{\"entries\":[\"PATH=/x\"]}");
  char *own = grant_of("", ",\"desktop\":{\"mode\":\"own\"}"), *ports = grant_of("", ",\"network\":{\"mode\":\"ports\",\"ports\":[443]}");
  char *readonly = format("{\"filesystem\":[{\"path\":\"%s\",\"access\":[\"read\"]}]}", probe_dir);
  char *desktop = format(",\"runner\":[\"lifecycle.fresh\"],\"desktop\":{\"runtime_dir\":\"%s\"}", readable);
#define RUNNER ",\"runner\":[\"lifecycle.fresh\"]"
  struct {
    const char *what, *grant, *more;
    ext_pledge_status want;
  } cases[] = {
      {"a lifecycle nobody enforces", plain, "", EXT_PLEDGE_UNSUPPORTED},
      {"a lifecycle accepted unenforced", plain, ",\"accept\":[\"lifecycle.fresh\"]", EXT_PLEDGE_OK},
      {"a class nobody enforces", shares, RUNNER, EXT_PLEDGE_UNSUPPORTED},
      {"a network no driver holds", ports, RUNNER, EXT_PLEDGE_UNSUPPORTED},
      {"a program the grant does not execute", readonly, "", EXT_PLEDGE_DENIED},
      {"an unknown runner class", plain, ",\"runner\":[\"lifecycle.fresh\",\"everything\"]", EXT_PLEDGE_INVALID},
      {"an unknown driver", plain, RUNNER ",\"driver\":\"nope\"", EXT_PLEDGE_UNSUPPORTED},
      {"an unknown field", plain, RUNNER ",\"surprise\":1", EXT_PLEDGE_INVALID},
      {"a secret without a value", secret, RUNNER, EXT_PLEDGE_INVALID},
      {"a name given twice", twice, RUNNER, EXT_PLEDGE_INVALID},
      {"a named device", devices, RUNNER, EXT_PLEDGE_UNSUPPORTED},
      {"a desktop the grant does not have", plain, desktop, EXT_PLEDGE_INVALID},
      {"a relative runtime directory", own, RUNNER ",\"desktop\":{\"runtime_dir\":\"run\"}", EXT_PLEDGE_INVALID},
      {"a relative X11 directory", own, RUNNER ",\"desktop\":{\"runtime_dir\":\"/run\",\"x11_dir\":\"x\"}", EXT_PLEDGE_INVALID},
      {"no grant", NULL, RUNNER, EXT_PLEDGE_INVALID},
  };
  for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
    char *s = format("{\"grant\":%s%s}", cases[i].grant ? cases[i].grant : "null", cases[i].more), *out = NULL;
    outcome o = run(s, "", "exit", "0");
    CHECK(o.status == cases[i].want, "%s: %s, want %s", cases[i].what, name_of(o.status), name_of(cases[i].want));
    /* Asking first answers the same, and runs nothing. */
    char *in = format("{\"executable\":\"%s\",\"environment\":[\"PATH=/usr/bin\"],\"sandbox\":%s}", probe, s);
    ext_pledge_status status = call(0, "sandbox_prepare", in, &out);
    if (cases[i].want == EXT_PLEDGE_UNSUPPORTED)
      CHECK(!status && !strncmp(out, "{\"code\":\"unsupported\",\"report\":", 31), "prepare %s: %s %s", cases[i].what, name_of(status), out ? out : "");
    else
      CHECK(status == cases[i].want && (status || !strncmp(out, "{\"code\":null,\"report\":{", 23)), "prepare %s: %s %s", cases[i].what, name_of(status), out ? out : "");
    ext_pledge_free(out);
    free(in), free(s);
  }
  free(plain), free(shares), free(devices), free(secret), free(twice), free(own), free(ports), free(readonly), free(desktop);
}

#define DESCRIPTOR                                                                                                                            \
  "{\"apiVersion\":\"ext.io.pc/v1\",\"identity\":{\"id\":\"confined/guest\",\"revision\":\"r1\"},\"contracts\":[{\"name\":\"test.read\","     \
  "\"version\":\"v1\",\"operations\":[{\"name\":\"read\"}]}]}"
static void confined_session(void) {
  char *sandbox = sandbox_of("", CLOSED, ""), *out = NULL, *quoted = NULL;
  /* The descriptor as an argument: the probe answers the handshake with it. */
  quoted = malloc(2 * sizeof DESCRIPTOR);
  char *q = quoted;
  for (const char *d = DESCRIPTOR; *d; d++) {
    if (*d == '"') *q++ = '\\';
    *q++ = *d;
  }
  *q = 0;
  for (int confined = 0; confined < 2; confined++) {
    char *config = format("{\"object\":\"host\",\"verify\":\"allow\",\"authorize\":\"allow\",\"descriptor\":%s,\"backend\":{\"kind\":\"process\",\"executable\":\"%s\","
                          "\"arguments\":[\"guest\",\"%s\"]%s%s}}", DESCRIPTOR, probe, quoted, confined ? ",\"sandbox\":" : "", confined ? sandbox : "");
    uint64_t h = 0;
    ext_pledge_status s = ext_pledge_open(config, strlen(config), &h);
    CHECK(!s, "open a session: %s", name_of(s));
    CHECK(call(h, "boundary", "{}", &out) == EXT_PLEDGE_CLOSED, "a boundary before the guest runs");
    s = call(h, "start", "{\"timeout_ms\":20000}", &out);
    CHECK(!s, "start a %s session: %s", confined ? "confined" : "plain", name_of(s));
    ext_pledge_free(out);
    s = call(h, "boundary", "{}", &out);
    CHECK(!s && (confined ? strstr(out, "\"boundary\":\"confined\"") != NULL : !strcmp(out, "{\"boundary\":\"process\"}")), "session boundary: %s %s", name_of(s), out ? out : "");
    ext_pledge_free(out);
    for (int inside = 0; inside < 2; inside++) {
      char *in = format("{\"timeout_ms\":20000,\"call\":{\"contract\":{\"name\":\"test.read\",\"version\":\"v1\"},\"operation\":\"read\",\"payload\":{\"path\":\"%s/f\"}}}",
                        inside ? readable : outside);
      s = call(h, "call", in, &out);
      CHECK(!s && strstr(out, inside || !confined ? "\"read\":true" : "\"read\":false"), "a %s guest reads %s: %s %s", confined ? "confined" : "plain",
            inside ? "the grant" : "outside", name_of(s), out ? out : "");
      ext_pledge_free(out);
      free(in);
    }
    ext_pledge_close(h);
    free(config);
  }
  /* A command guest is called over the loopback network, which this grant does not give it. */
  char *config = format("{\"object\":\"host\",\"verify\":\"allow\",\"authorize\":\"allow\",\"descriptor\":%s,\"backend\":{\"kind\":\"command\",\"executable\":\"%s\","
                        "\"standard\":[0,1,2],\"sandbox\":%s}}", DESCRIPTOR, probe, sandbox);
  uint64_t h = 0;
  CHECK(ext_pledge_open(config, strlen(config), &h) == EXT_PLEDGE_UNSUPPORTED, "a command guest without a network");
  free(config);
  config = format("{\"object\":\"host\",\"verify\":\"allow\",\"authorize\":\"allow\",\"descriptor\":%s,\"backend\":{\"kind\":\"events\",\"sandbox\":%s}}", DESCRIPTOR, sandbox);
  CHECK(ext_pledge_open(config, strlen(config), &h), "a sandbox for a backend that starts nothing");
  free(config), free(quoted), free(sandbox);
}

/* A package of a graph, confined by its launch. */
static void confined_graph(void) {
  char *package = format("%s/package", root), *temp = format("%s/temp", root), *artifact = format("%s/guest", package), *manifest_path = format("%s/ext.json", package);
  CHECK(!mkdir(package, 0700) && !mkdir(temp, 0700), "graph directories");
  char *copy = format("cp '%s' '%s'", probe, artifact), *out = NULL, *digest = NULL, *manifest = NULL;
  CHECK(!system(copy), "copy the guest");
  char *in = format("{\"root\":\"%s\",\"os\":\"%s\",\"arch\":\"arm64\",\"manifest\":{\"apiVersion\":\"ext.io/v1\",\"kind\":\"package\",\"identity\":{\"id\":\"confined/guest\","
                    "\"revision\":\"r1\"},\"contracts\":[{\"name\":\"test.read\",\"version\":\"v1\",\"operations\":[{\"name\":\"read\"}]}],\"artifacts\":[{\"name\":\"exe\",\"path\":\"guest\"}],"
                    "\"entrypoints\":[{\"name\":\"main\",\"runtime\":\"process\",\"artifact\":\"exe\",\"protocols\":[\"ext.io.pc/v1\"]}]}}", package,
#ifdef __APPLE__
                    "darwin"
#else
                    "linux"
#endif
  );
  ext_pledge_status s = call(0, "package_seal", in, &manifest);
  CHECK(!s, "seal: %s", name_of(s));
  FILE *f = fopen(manifest_path, "w");
  CHECK(f && manifest && fputs(manifest, f) >= 0 && !fclose(f), "write the manifest");
  free(in);
  in = format("{\"root\":\"%s\"}", package);
  CHECK(!call(0, "directory_digest", in, &digest), "digest");
  free(in);
  char quoted[2 * sizeof DESCRIPTOR], *q = quoted;
  for (const char *d = DESCRIPTOR; *d; d++) {
    if (*d == '"') *q++ = '\\';
    *q++ = *d;
  }
  *q = 0;
  /* The guest is a private copy under temp_root, so that is what the grant executes. */
  char *files = format(",{\"path\":\"%s\",\"access\":[\"read\",\"execute\"]}", temp);
  char *sandbox = sandbox_of(files, CLOSED, ""), *narrow = sandbox_of("", CLOSED, "");
  for (int allowed = 0; allowed < 2; allowed++) {
    /* A graph gives its guests no arguments, so the probe finds its descriptor in the environment. */
    char *config = format("{\"object\":\"execution_graph\",\"layout\":{\"manifest_path\":\"ext.json\"},\"temp_root\":\"%s\",\"os\":\"%s\",\"arch\":\"arm64\",\"root\":{\"identity\":{\"id\":\"confined/guest\",\"revision\":\"r1\"},"
                          "\"contract\":{\"name\":\"test.read\",\"version\":\"v1\"}},\"packages\":[{\"directory\":\"%s\",\"manifest\":%s,"
                          "\"launch\":{\"kind\":\"process\",\"environment\":[\"EXT_TEST_DESCRIPTOR=%s\"],\"sandbox\":%s}}]}",
                          temp,
#ifdef __APPLE__
                          "darwin",
#else
                          "linux",
#endif
                          package, manifest, quoted, allowed ? sandbox : narrow);
    uint64_t g = 0;
    s = ext_pledge_open(config, strlen(config), &g);
    CHECK(!s, "open a graph: %s", name_of(s));
    in = format("{\"reviews\":[{\"identity\":{\"id\":\"confined/guest\",\"revision\":\"r1\"},\"digest\":%s}],\"timeout_ms\":20000}", digest);
    s = call(g, "start", in, &out);
    CHECK(s == (allowed ? EXT_PLEDGE_OK : EXT_PLEDGE_DENIED), "start a confined graph: %s", name_of(s));
    ext_pledge_free(out);
    free(in);
    if (allowed) {
      s = call(g, "observe", "{}", &out);
      CHECK(!s && strstr(out, "\"boundary\":{\"boundary\":\"confined\""), "observe a confined graph: %s %s", name_of(s), out ? out : "");
      ext_pledge_free(out);
      for (int inside = 0; inside < 2; inside++) {
        in = format("{\"timeout_ms\":20000,\"call\":{\"contract\":{\"name\":\"test.read\",\"version\":\"v1\"},\"operation\":\"read\",\"payload\":{\"path\":\"%s/f\"}}}", inside ? readable : outside);
        s = call(g, "call", in, &out);
        CHECK(!s && strstr(out, inside ? "\"read\":true" : "\"read\":false"), "a confined graph reads %s: %s %s", inside ? "the grant" : "outside", name_of(s), out ? out : "");
        ext_pledge_free(out);
        free(in);
      }
    }
    ext_pledge_close(g);
    free(config);
  }
  ext_pledge_free(digest), ext_pledge_free(manifest);
  free(package), free(temp), free(artifact), free(manifest_path), free(copy), free(files), free(sandbox), free(narrow);
}

/* Launches from several threads at once: each child is confined by its own grant. */
static void *launch_many(void *grant) {
  for (int i = 0; i < 8; i++) {
    int out[2];
    char text[32] = {0}, *id = NULL;
    if (pipe(out)) return "pipe";
    fcntl(out[0], F_SETFD, FD_CLOEXEC), fcntl(out[1], F_SETFD, FD_CLOEXEC);
    char *in = format("{\"executable\":\"%s\",\"arguments\":[\"read\",\"%s/f\"],\"environment\":[],\"standard\":[%d,%d,%d],\"sandbox\":%s}", probe, outside,
                      null_fd, out[1], null_fd, (char *)grant);
    ext_pledge_status s = call(graph, "process_start", in, &id);
    free(in);
    close(out[1]);
    size_t n = 0;
    for (ssize_t got; n < sizeof text - 1 && (got = read(out[0], text + n, sizeof text - 1 - n)) > 0;) n += (size_t)got;
    close(out[0]);
    if (s || strcmp(text, "refused")) return "a launch beside others";
    in = format("{\"id\":%s}", id);
    ext_pledge_free(id);
    call(graph, "process_close", in, &id);
    ext_pledge_free(id);
    free(in);
  }
  return NULL;
}
static void concurrent_launches(const char *drivers) {
  pthread_t threads[6];
  char *sandbox = sandbox_of("", CLOSED, "");
  /* Half of them each with an egress proxy of its own. */
  char *hosts = sandbox_of("", strstr(drivers, "\"network.proxy\":{\"enforced\":true") ? ",\"network\":{\"mode\":\"proxy\"}" : CLOSED, "");
  for (int i = 0; i < 6; i++) CHECK(!pthread_create(&threads[i], NULL, launch_many, i % 2 ? hosts : sandbox), "thread");
  for (int i = 0; i < 6; i++) {
    void *problem = NULL;
    pthread_join(threads[i], &problem);
    CHECK(!problem, "%s", (char *)problem);
  }
  free(sandbox), free(hosts);
}

#ifdef __linux__
static void own_desktop(const char *drivers) {
  char *host_run = format("%s/host-run", root), *desktop_run = format("%s/desktop-run", root), *none = sandbox_of("", ",\"desktop\":{\"mode\":\"own\"}", "");
  mkdir(host_run, 0700), mkdir(desktop_run, 0700);
  outcome o = run(none, "", "exit", "0");
  if (!strstr(drivers, "\"desktop.own\":{\"enforced\":true")) {
    CHECK(o.status == EXT_PLEDGE_UNSUPPORTED, "a desktop of its own without namespaces: %s", name_of(o.status));
    CHECK(!getenv("EXT_TEST_CONFINE_DESKTOP"), "no namespaces here: %s", drivers);
    printf("confine: a desktop of its own is refused here (no unprivileged namespaces)\n");
  } else {
    CHECK(o.status == EXT_PLEDGE_INVALID, "a desktop without its directories: %s", name_of(o.status));
    setenv("XDG_RUNTIME_DIR", host_run, 1);
    char *more = format(",\"desktop\":{\"runtime_dir\":\"%s\"}", desktop_run), *s = sandbox_of("", ",\"desktop\":{\"mode\":\"own\"}", more);
    char *host_socket = format("%s/wayland-0", host_run), *own_socket = format("%s/wayland-0", desktop_run), *abstract = format("ext-confine-%d", (int)getpid());
    char *port = format("%d", serve_tcp()), *secret = format("%s/f", outside), *inside = format(",\"desktop\":{\"runtime_dir\":\"%s\"}", host_run);
    serve_unix(host_socket, 0), serve_unix(own_socket, 0), serve_unix(abstract, 1);
    expect("reaches its own desktop", s, "unix", own_socket, "ok");
    expect("does not reach the user's", s, "unix", host_socket, "refused");
    expect("does not reach abstract sockets", s, "abstract", abstract, "refused");
    expect("has no network", s, "connect", port, "refused");
    expect("reads only the grant", s, "read", secret, "refused");
    o = run(s, "", "exit", "0");
    CHECK(!o.status && strstr(o.boundary, "\"desktop.own\""), "report of a desktop: %s", o.status ? name_of(o.status) : o.boundary);
    char *hidden = sandbox_of("", ",\"desktop\":{\"mode\":\"own\"}", inside);
    o = run(hidden, "", "exit", "0");
    CHECK(o.status == EXT_PLEDGE_INVALID || o.status == EXT_PLEDGE_IO, "a desktop inside the user's: %s", name_of(o.status));
    free(more), free(s), free(host_socket), free(own_socket), free(abstract), free(port), free(secret), free(inside), free(hidden);
  }
  free(host_run), free(desktop_run), free(none);
}
#endif

int main(void) {
  char *drivers = NULL, *slash, template[] = "/tmp/ext-confine-XXXXXX";
  signal(SIGPIPE, SIG_IGN);
  CHECK(!call(0, "sandbox_drivers", "{}", &drivers), "sandbox_drivers");
  CHECK(realpath(EXT_TEST_PROBE, probe) && mkdtemp(template) && realpath(template, root), "set up");
  strcpy(probe_dir, probe);
  if ((slash = strrchr(probe_dir, '/'))) *slash = 0;
  snprintf(readable, sizeof readable, "%s/readable", root), snprintf(writable, sizeof writable, "%s/writable", root), snprintf(outside, sizeof outside, "%s/outside", root);
  CHECK(!mkdir(readable, 0700) && !mkdir(writable, 0700) && !mkdir(outside, 0700), "directories");
  put(readable, "f", 0600), put(outside, "f", 0600), put(outside, "program", 0700);
  null_fd = open("/dev/null", O_RDWR | O_CLOEXEC);
  const char *config = "{\"object\":\"execution_graph\",\"mode\":\"commands\"}";
  CHECK(!ext_pledge_open(config, strlen(config), &graph), "open a command graph");
  const char *mode = getenv("EXT_TEST_CONFINE");
  if (!strstr(drivers ? drivers : "", "\"filesystem\":{\"enforced\":true")) {
    char *s = sandbox_of("", CLOSED, "");
    outcome o = run(s, "", "exit", "0");
    CHECK(o.status == EXT_PLEDGE_UNSUPPORTED, "without a mechanism: %s", name_of(o.status));
    CHECK(!mode || strcmp(mode, "require"), "no mechanism here: %s", drivers);
    printf("confine: nothing here confines a program, and every launch is refused\n");
    free(s);
  } else {
    confined_program();
    named_hosts(drivers);
    refused_launches();
    confined_session();
    confined_graph();
    concurrent_launches(drivers);
#ifdef __linux__
    own_desktop(drivers);
#endif
    if (!failures) printf("confine: confined launches passed\n");
  }
  ext_pledge_close(graph);
  ext_pledge_free(drivers);
  char *clean = format("rm -rf '%s'", root);
  CHECK(!system(clean), "clean up");
  free(clean);
  return failures != 0;
}
#endif

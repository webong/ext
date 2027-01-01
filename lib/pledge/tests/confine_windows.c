/* Confined launches on Windows, through the library interface: tests/confine.c is the same for POSIX, and
 * tests/confine_probe_windows.c is what runs inside. */
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include "ext_pledge_host.h"
#include "wire.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static LONG failures;
#define CHECK(ok, ...)                                                                                                                        \
  do {                                                                                                                                       \
    if (!(ok)) {                                                                                                                             \
      fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                                                                    \
      fprintf(stderr, __VA_ARGS__);                                                                                                           \
      fputc('\n', stderr);                                                                                                                    \
      InterlockedIncrement(&failures);                                                                                                        \
    }                                                                                                                                        \
  } while (0)

static ext_pledge_status call(uint64_t h, const char *op, const char *in, char **out) {
  size_t n = 0;
  *out = NULL;
  return ext_pledge_call(h, op, in, strlen(in), out, &n);
}
static const char *name_of(ext_pledge_status s) { return s ? ext_pledge_code_name(s) : "ok"; }
static char *format(const char *f, ...) {
  va_list a;
  va_start(a, f);
  int n = vsnprintf(NULL, 0, f, a);
  va_end(a);
  char *s = malloc((size_t)n + 1);
  if (!s) abort();
  va_start(a, f);
  vsnprintf(s, (size_t)n + 1, f, a);
  va_end(a);
  return s;
}

static char probe[MAX_PATH], probe_dir[MAX_PATH], root[MAX_PATH], readable[MAX_PATH + 16], writable[MAX_PATH + 16], outside[MAX_PATH + 16], windows[MAX_PATH];
static uint64_t graph;
static void slashes(char *s) {
  for (; *s; s++)
    if (*s == '\\') *s = '/';
}
static void put(const char *directory, const char *name) {
  char *path = format("%s/%s", directory, name);
  FILE *f = fopen(path, "wb");
  CHECK(f && fputs("data", f) >= 0 && !fclose(f), "write %s", path);
  free(path);
}
static int serve_with(LPTHREAD_START_ROUTINE run) {
  struct sockaddr_in a = {0};
  int n = sizeof a;
  a.sin_family = AF_INET;
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
  CHECK(!bind(s, (struct sockaddr *)&a, sizeof a) && !getsockname(s, (struct sockaddr *)&a, &n) && !listen(s, 16), "serve");
  CloseHandle(CreateThread(NULL, 0, run, (void *)s, 0, NULL));
  return ntohs(a.sin_port);
}
/* Answers a tunnel's "ping" with "pong" and a request with its first line. */
static DWORD WINAPI answer_all(void *raw) {
  SOCKET c;
  while ((c = accept((SOCKET)raw, NULL, NULL)) != INVALID_SOCKET) {
    char text[4096], out[4096];
    int n = 0, got;
    while (n < (int)sizeof text - 1 && (got = recv(c, text + n, (int)sizeof text - 1 - n, 0)) > 0) {
      text[n += got] = 0;
      if (strstr(text, "\r\n\r\n")) break;
    }
    text[n] = 0;
    if (!strcmp(text, "ping")) strcpy(out, "pong");
    else snprintf(out, sizeof out, "HTTP/1.1 200 OK\r\n\r\n%.*s", (int)strcspn(text, "\r"), text);
    send(c, out, (int)strlen(out), 0);
    closesocket(c);
  }
  return 0;
}

typedef struct {
  ext_pledge_status status;
  char *boundary, output[4096];
  int exit;
} outcome;
static void run_into(outcome *o, const char *sandbox, const char *more, const char *op, const char *arg) {
  HANDLE in = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL), out, write;
  memset(o, 0, sizeof *o);
  o->exit = -1;
  CHECK(CreatePipe(&out, &write, NULL, 0), "pipe");
  char *config = format("{\"executable\":\"%s\",\"arguments\":[\"%s\",\"%s\"],\"environment\":[\"SystemRoot=%s\"],\"standard\":[%llu,%llu,%llu]%s%s%s}", probe, op, arg,
                        windows, (unsigned long long)(uintptr_t)in, (unsigned long long)(uintptr_t)write, (unsigned long long)(uintptr_t)write, more,
                        sandbox ? ",\"sandbox\":" : "", sandbox ? sandbox : ""),
       *id = NULL, *json = NULL;
  o->status = call(graph, "process_start", config, &id);
  free(config);
  CloseHandle(write), CloseHandle(in);
  size_t n = 0;
  DWORD got = 0;
  while (n < sizeof o->output - 1 && ReadFile(out, o->output + n, (DWORD)(sizeof o->output - 1 - n), &got, NULL) && got) n += got;
  CloseHandle(out);
  if (o->status) return;
  config = format("{\"id\":%s}", id);
  CHECK(!call(graph, "process_boundary", config, &json), "process_boundary");
  o->boundary = json;
  for (int i = 0; i < 1000 && o->exit < 0; i++) {
    CHECK(!call(graph, "process_poll", config, &json), "process_poll");
    o->exit = atoi(strstr(json, "\"exit\":") + 7);
    ext_pledge_free(json);
    if (o->exit < 0) Sleep(10);
  }
  CHECK(!call(graph, "process_close", config, &json), "process_close");
  ext_pledge_free(json), ext_pledge_free(id);
  free(config);
}
static outcome run(const char *sandbox, const char *more, const char *op, const char *arg) {
  static outcome o;
  ext_pledge_free(o.boundary);
  run_into(&o, sandbox, more, op, arg);
  return o;
}
static char *grant_of(const char *rest) {
  return format("{\"filesystem\":[{\"path\":\"%s\",\"access\":[\"read\",\"execute\"]},{\"path\":\"%s\",\"access\":[\"read\"]},"
                "{\"path\":\"%s\",\"access\":[\"read\",\"write\"]},{\"path\":\"C:/does/not/exist\",\"access\":[\"read\"]},{\"path\":\"/usr\",\"access\":[\"read\"]}],"
                "\"lifecycle\":{\"mode\":\"fresh\"}%s}", probe_dir, readable, writable, rest);
}
static char *sandbox_of(const char *rest, const char *more) {
  char *grant = grant_of(rest), *s = format("{\"grant\":%s,\"runner\":[\"lifecycle.fresh\"]%s}", grant, more);
  free(grant);
  return s;
}
static void expect(const char *what, const char *sandbox, const char *op, const char *arg, const char *want) {
  outcome o = run(sandbox, "", op, arg);
  CHECK(!o.status && !strcmp(o.output, want), "%s: %s, \"%s\" (exit %d), want \"%s\"", what, name_of(o.status), o.output, o.exit, want);
  CHECK(o.status || strstr(o.boundary, "\"boundary\":\"confined\""), "%s: boundary %s", what, o.boundary);
}
/* A file's access list, as text. */
static char *access_of(const char *path) {
  PSECURITY_DESCRIPTOR d = NULL;
  char *text = NULL;
  CHECK(!GetNamedSecurityInfoA(path, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, NULL, NULL, &d) &&
            ConvertSecurityDescriptorToStringSecurityDescriptorA(d, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &text, NULL), "access of %s", path);
  LocalFree(d);
  return text;
}

/* How many folders of containers there are; one is left where a host was killed. */
static int profiles(void) {
  WIN32_FIND_DATAA found;
  char *all = format("%s\\Packages\\ext.sandbox.*", getenv("LOCALAPPDATA"));
  HANDLE search = FindFirstFileA(all, &found);
  int n = search != INVALID_HANDLE_VALUE;
  free(all);
  if (!n) return 0;
  while (FindNextFileA(search, &found)) n++;
  FindClose(search);
  return n;
}

static void confined_program(void) {
  int had = profiles();
  char *none = sandbox_of("", ""), *open = sandbox_of(",\"network\":{\"mode\":\"open\"},\"process\":{\"children\":true}", "");
  char *in_readable = format("%s/f", readable), *new_readable = format("%s/g", readable), *in_writable = format("%s/g", writable), *over = format("%s/h", writable);
  char *in_outside = format("%s/f", outside), *new_outside = format("%s/g", outside), *port = format("%d", serve_with(answer_all)), *me = format("%lu", GetCurrentProcessId());
  char *before = access_of(readable), *before_file = access_of(in_readable);
  struct {
    const char *what, *sandbox, *op, *arg, *want;
  } cases[] = {
      {"reads a granted file", none, "read", in_readable, "ok"},
      {"does not read outside the grant", none, "read", in_outside, "refused"},
      {"does not write what it may read", none, "write", in_readable, "refused"},
      {"does not add to what it may read", none, "write", new_readable, "refused"},
      {"does not remove what it may read", none, "remove", in_readable, "refused"},
      {"writes a writable directory", none, "write", in_writable, "ok"},
      {"makes and removes in a writable directory", none, "replace", over, "ok"},
      {"does not write outside the grant", none, "write", new_outside, "refused"},
      {"does not open up what it may not read", none, "open-up", in_outside, "refused"},
      {"does not open up what it may read", none, "open-up", in_readable, "refused"},
      {"has no network", none, "remote", "1.1.1.1", "refused"},
      {"does not reach this machine", none, "connect", port, "refused"},
      {"starts nothing", none, "start", probe, "refused"},
      {"does not reach its parent", none, "parent", me, "refused"},
      {"does not read the clipboard", none, "clipboard", "", "refused"},
      {"starts a granted program with children granted", open, "start", probe, "ok"},
      {"does not reach this machine with an open network", open, "connect", port, "refused"},
      {"still reads only the grant", open, "read", in_outside, "refused"},
  };
  for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) expect(cases[i].what, cases[i].sandbox, cases[i].op, cases[i].arg, cases[i].want);
  outcome o = run(none, "", "exit", "7");
  CHECK(!o.status && o.exit == 7, "exit code %d of a confined program", o.exit);

  /* The launch leaves nothing of itself behind. */
  char *after = access_of(readable), *after_file = access_of(in_readable);
  CHECK(!strcmp(strchr(before, '('), strchr(after, '(')) && !strcmp(strchr(before_file, '('), strchr(after_file, '(')), "access lists: %s, then %s; %s, then %s", before, after, before_file, after_file);
  LocalFree(before), LocalFree(after), LocalFree(before_file), LocalFree(after_file);
  CHECK(profiles() == had, "%d profiles, %d before", profiles(), had);

  char *s = sandbox_of(",\"environment\":{\"secrets\":[{\"name\":\"TOKEN\",\"ref\":\"r\"}]},\"resources\":{\"memoryBytes\":67108864}", ",\"secrets\":{\"TOKEN\":\"s3cret\"}");
  expect("has the grant's secret", s, "environment", "TOKEN", "s3cret");
  o = run(s, "", "environment", "TEMP");
  CHECK(strstr(o.output, "\\Packages\\ext.sandbox."), "its own temporary folder: \"%s\"", o.output);
  expect("writes its own temporary folder", s, "write-temp", "", "ok");
  expect("allocates within its bound", s, "allocate", "16", "ok");
  expect("does not allocate past it", s, "allocate", "128", "refused");
  free(s);
  s = sandbox_of(",\"process\":{\"children\":true},\"resources\":{\"pids\":1,\"milliCpu\":500}", "");
  expect("starts no more processes than it may", s, "start", probe, "refused");
  free(s);
  char *directory = format(",\"directory\":\"%s\"", readable);
  o = run(none, directory, "directory", "");
  slashes(o.output);
  CHECK(!o.status && !_stricmp(o.output, readable), "directory: %s \"%s\"", name_of(o.status), o.output);
  free(directory);

  HANDLE report, write;
  char line[65536];
  DWORD n = 0;
  CHECK(CreatePipe(&report, &write, NULL, 65536), "pipe");
  char *more = format(",\"report_fd\":%llu", (unsigned long long)(uintptr_t)write);
  s = sandbox_of("", more);
  o = run(s, "", "exit", "0");
  CloseHandle(write);
  ReadFile(report, line, sizeof line - 1, &n, NULL);
  line[n] = 0;
  char *want = format("{\"report\":%s}\n", o.boundary ? o.boundary : "");
  CHECK(!o.status && !strcmp(line, want), "report line: %s %s, want %s", name_of(o.status), line, want);
  CloseHandle(report);
  free(more), free(s), free(want);

  o = run(NULL, "", "read", in_outside);
  CHECK(!o.status && !strcmp(o.output, "ok") && !strcmp(o.boundary, "{\"boundary\":\"process\"}"), "unconfined: %s \"%s\" %s", name_of(o.status), o.output, o.boundary);
  free(none), free(open), free(in_readable), free(new_readable), free(in_writable), free(over), free(in_outside), free(new_outside), free(port), free(me);
}

static void named_hosts(void) {
  int port = serve_with(answer_all), other = serve_with(answer_all);
  char *rest = format(",\"network\":{\"mode\":\"proxy\",\"hosts\":[{\"host\":\"localhost\",\"port\":%d},{\"host\":\"nowhere.invalid\",\"port\":80}]}", port);
  char *s = sandbox_of(rest, "");
  struct {
    const char *what, *op;
    char *arg;
    const char *want;
  } cases[] = {
      {"tunnels to a named host", "proxy", format("localhost:%d", port), "200 pong"},
      {"requests from a named host", "proxy", format("http://localhost:%d/a", port), "200 GET /a HTTP/1.1"},
      {"does not reach another port of it", "proxy", format("http://localhost:%d/", other), "403 ext: the grant does not name this host and port\n"},
      {"does not tunnel elsewhere", "proxy", format("example.com:443"), "403"},
      {"hears that a host has no address", "proxy", format("http://nowhere.invalid/"), "502 ext: the host could not be reached\n"},
      {"does not connect by itself", "connect", format("%d", port), "refused"},
      {"does not connect to the world", "remote", format("1.1.1.1"), "refused"},
  };
  for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
    expect(cases[i].what, s, cases[i].op, cases[i].arg, cases[i].want);
    free(cases[i].arg);
  }
  free(rest), free(s);
}

static void refused_launches(void) {
  char *plain = grant_of(""), *cpu = grant_of(",\"resources\":{\"cpuTimeMs\":500}"), *ports = grant_of(",\"network\":{\"mode\":\"ports\",\"ports\":[443]}");
  char *own = grant_of(",\"desktop\":{\"mode\":\"own\"}"), *twice = grant_of(",\"environment\":{\"entries\":[\"SYSTEMROOT=x\"]}");
  char *readonly = format("{\"filesystem\":[{\"path\":\"%s\",\"access\":[\"read\"]}]}", probe_dir);
#define RUNNER ",\"runner\":[\"lifecycle.fresh\"]"
  struct {
    const char *what, *grant, *more;
    ext_pledge_status want;
  } cases[] = {
      {"a lifecycle nobody enforces", plain, "", EXT_PLEDGE_UNSUPPORTED},
      {"a class nobody enforces", cpu, RUNNER, EXT_PLEDGE_UNSUPPORTED},
      {"a network no driver holds", ports, RUNNER, EXT_PLEDGE_UNSUPPORTED},
      {"a desktop of its own", own, RUNNER, EXT_PLEDGE_UNSUPPORTED},
      {"a program the grant does not execute", readonly, "", EXT_PLEDGE_DENIED},
      {"a name given twice, in another case", twice, RUNNER, EXT_PLEDGE_INVALID},
      {"an unknown field", plain, RUNNER ",\"surprise\":1", EXT_PLEDGE_INVALID},
  };
  for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
    char *s = format("{\"grant\":%s%s}", cases[i].grant, cases[i].more);
    outcome o = run(s, "", "exit", "0");
    CHECK(o.status == cases[i].want, "%s: %s, want %s", cases[i].what, name_of(o.status), name_of(cases[i].want));
    free(s);
  }
  free(plain), free(cpu), free(ports), free(own), free(twice), free(readonly);
}

#define DESCRIPTOR                                                                                                                            \
  "{\"apiVersion\":\"ext.io.pc/v1\",\"identity\":{\"id\":\"confined/guest\",\"revision\":\"r1\"},\"contracts\":[{\"name\":\"test.read\","     \
  "\"version\":\"v1\",\"operations\":[{\"name\":\"read\"}]}]}"
static void confined_session(void) {
  char *sandbox = sandbox_of("", ""), *out = NULL, quoted[2 * sizeof DESCRIPTOR], *q = quoted;
  for (const char *d = DESCRIPTOR; *d; d++) {
    if (*d == '"') *q++ = '\\';
    *q++ = *d;
  }
  *q = 0;
  char *config = format("{\"object\":\"host\",\"verify\":\"allow\",\"authorize\":\"allow\",\"descriptor\":%s,\"backend\":{\"kind\":\"process\",\"executable\":\"%s\","
                        "\"arguments\":[\"guest\",\"%s\"],\"environment\":[\"SystemRoot=%s\"],\"sandbox\":%s}}", DESCRIPTOR, probe, quoted, windows, sandbox);
  uint64_t h = 0;
  ext_pledge_status s = ext_pledge_open(config, strlen(config), &h);
  CHECK(!s, "open a session: %s", name_of(s));
  s = call(h, "start", "{\"timeout_ms\":20000}", &out);
  CHECK(!s, "start a confined session: %s", name_of(s));
  ext_pledge_free(out);
  for (int inside = 0; inside < 2; inside++) {
    char *in = format("{\"timeout_ms\":20000,\"call\":{\"contract\":{\"name\":\"test.read\",\"version\":\"v1\"},\"operation\":\"read\",\"payload\":{\"path\":\"%s/f\"}}}",
                      inside ? readable : outside);
    s = call(h, "call", in, &out);
    CHECK(!s && strstr(out, inside ? "\"read\":true" : "\"read\":false"), "a confined guest reads %s: %s %s", inside ? "the grant" : "outside", name_of(s), out ? out : "");
    ext_pledge_free(out);
    free(in);
  }
  ext_pledge_close(h);
  free(config), free(sandbox);
}

/* Launches from several threads at once, over the same files. */
static DWORD WINAPI launch_many(void *sandbox) {
  char *in = format("%s/f", readable);
  for (int i = 0; i < 4; i++) {
    outcome o;
    run_into(&o, sandbox, "", "read", in);
    CHECK(!o.status && !strcmp(o.output, "ok"), "a launch beside others: %s \"%s\"", name_of(o.status), o.output);
    ext_pledge_free(o.boundary);
  }
  free(in);
  return 0;
}
static void concurrent_launches(void) {
  HANDLE threads[4];
  char *none = sandbox_of("", ""), *hosts = sandbox_of(",\"network\":{\"mode\":\"proxy\"}", "");
  for (int i = 0; i < 4; i++) threads[i] = CreateThread(NULL, 0, launch_many, i % 2 ? hosts : none, 0, NULL);
  WaitForMultipleObjects(4, threads, TRUE, INFINITE);
  for (int i = 0; i < 4; i++) CloseHandle(threads[i]);
  free(none), free(hosts);
}

int main(void) {
  char temp[MAX_PATH], *drivers = NULL, *slash;
  WSADATA data;
  WSAStartup(MAKEWORD(2, 2), &data);
  GetTempPathA(MAX_PATH, temp), GetWindowsDirectoryA(windows, MAX_PATH);
  snprintf(root, sizeof root, "%.200sext-confine-%lu", temp, GetCurrentProcessId());
  slashes(root), slashes(windows);
  strcpy(probe, EXT_TEST_PROBE), slashes(probe), strcpy(probe_dir, probe);
  if ((slash = strrchr(probe_dir, '/'))) *slash = 0;
  snprintf(readable, sizeof readable, "%s/readable", root), snprintf(writable, sizeof writable, "%s/writable", root), snprintf(outside, sizeof outside, "%s/outside", root);
  CHECK(CreateDirectoryA(root, NULL) && CreateDirectoryA(readable, NULL) && CreateDirectoryA(writable, NULL) && CreateDirectoryA(outside, NULL), "directories");
  put(readable, "f"), put(outside, "f");
  const char *config = "{\"object\":\"execution_graph\",\"mode\":\"commands\"}";
  CHECK(!ext_pledge_open(config, strlen(config), &graph), "open a command graph");
  CHECK(!call(0, "sandbox_drivers", "{}", &drivers) && strstr(drivers, "\"driver\":\"appcontainer\"") && strstr(drivers, "\"filesystem\":{\"enforced\":true"), "drivers: %s",
        drivers ? drivers : "none");
  ext_pledge_free(drivers);
  confined_program();
  named_hosts();
  refused_launches();
  confined_session();
  concurrent_launches();
  ext_pledge_close(graph);
  char *left = access_of(readable);
  CHECK(!strstr(left, "S-1-15-2-"), "a container is still named: %s", left);
  LocalFree(left);
  char *clean = format("rmdir /s /q \"%s\"", root);
  for (char *c = strchr(clean, '"'); *c; c++)
    if (*c == '/') *c = '\\';
  CHECK(!system(clean), "clean up");
  free(clean);
  if (!failures) printf("confine: confined launches passed\n");
  return failures != 0;
}

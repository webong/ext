/* A command in a pseudo console, on Windows: what tests/terminal.c is for POSIX. tests/confine_probe_windows.c
 * is what runs in it. */
#define WIN32_LEAN_AND_MEAN
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef NTDDI_VERSION
#define NTDDI_VERSION 0x0A000006
#endif
#include <windows.h>
#include "ext_pledge_host.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static uint64_t graph;
static char probe[MAX_PATH], probe_dir[MAX_PATH], windows[MAX_PATH];
static ext_pledge_status call(uint64_t h, const char *op, const char *in, char **out) {
  size_t n = 0;
  *out = NULL;
  return ext_pledge_call(h, op, in, strlen(in), out, &n);
}
static const char *name_of(ext_pledge_status s) { return s ? ext_pledge_code_name(s) : "ok"; }

typedef struct {
  HPCON console;
  HANDLE keys, screen;
  int id;
  size_t n;
  char text[65536];
} session;
static session s;

static ext_pledge_status start(const char *op, const char *more) {
  HANDLE in = NULL, out = NULL;
  char config[8192], *id = NULL;
  memset(&s, 0, sizeof s);
  CHECK(CreatePipe(&in, &s.keys, NULL, 0) && CreatePipe(&s.screen, &out, NULL, 0), "pipes");
  CHECK(SUCCEEDED(CreatePseudoConsole((COORD){80, 24}, in, out, 0, &s.console)), "a pseudo console");
  CloseHandle(in), CloseHandle(out);
  snprintf(config, sizeof config, "{\"executable\":\"%s\",\"arguments\":[\"%s\"],\"environment\":[\"SystemRoot=%s\"],\"terminal\":%llu%s}", probe, op, windows,
           (unsigned long long)(uintptr_t)s.console, more);
  ext_pledge_status status = call(graph, "process_start", config, &id);
  if (!status) s.id = atoi(id);
  ext_pledge_free(id);
  return status;
}
/* What the program wrote, without the sequences that draw it. */
static void keep(const char *data, DWORD n) {
  static int escape;
  for (DWORD i = 0; i < n && s.n < sizeof s.text - 1; i++) {
    unsigned char c = (unsigned char)data[i];
    if (c == 27) escape = 1;
    else if (escape == 1) escape = c == '[' ? 2 : c == ']' ? 3 : 0;
    else if (escape == 2) escape = c >= 0x40 && c <= 0x7e ? 0 : 2;
    else if (escape == 3) escape = c == 7 ? 0 : 3;
    else s.text[s.n++] = (char)c;
  }
  s.text[s.n] = 0;
}
static int until(const char *want) {
  for (int i = 0; i < 1000; i++) {
    char data[4096];
    DWORD ready = 0, got = 0;
    if (strstr(s.text, want)) return 1;
    if (!PeekNamedPipe(s.screen, NULL, 0, NULL, &ready, NULL)) return 0;
    if (ready && ReadFile(s.screen, data, sizeof data, &got, NULL)) keep(data, got);
    else Sleep(10);
  }
  return 0;
}
static int exit_of(void) {
  char in[64], *out;
  int code = -1;
  snprintf(in, sizeof in, "{\"id\":%d}", s.id);
  for (int i = 0; i < 1000 && code == -1; i++) {
    if (call(graph, "process_poll", in, &out)) return -2;
    code = atoi(strstr(out, "\"exit\":") + 7);
    ext_pledge_free(out);
    if (code == -1) Sleep(10);
  }
  return code;
}
static DWORD WINAPI drain(void *pipe) {
  char data[4096];
  DWORD got;
  while (ReadFile(pipe, data, sizeof data, &got, NULL)) {
  }
  return 0;
}
static void end(int started) {
  char in[64], *out;
  snprintf(in, sizeof in, "{\"id\":%d}", s.id);
  if (started) {
    CHECK(!call(graph, "process_close", in, &out), "process_close");
    ext_pledge_free(out);
  }
  /* Older systems write a last frame while closing, and wait for it to be read. */
  HANDLE reader = CreateThread(NULL, 0, drain, s.screen, 0, NULL);
  ClosePseudoConsole(s.console);
  WaitForSingleObject(reader, 10000);
  CloseHandle(reader), CloseHandle(s.screen), CloseHandle(s.keys);
}

static void a_terminal(const char *what, const char *more) {
  DWORD n;
  ext_pledge_status status = start("terminal", more);
  CHECK(!status, "%s: start: %s", what, name_of(status));
  if (!status) {
    CHECK(until("size 80x24."), "%s: size: \"%s\"", what, s.text);
    CHECK(WriteFile(s.keys, "hello\r", 6, &n, NULL) && until("got [hello]."), "%s: what was typed: \"%s\"", what, s.text);
    CHECK(SUCCEEDED(ResizePseudoConsole(s.console, (COORD){120, 40})) && until("now 120x40."), "%s: a new size: \"%s\"", what, s.text);
    int code = exit_of();
    CHECK(code == 7, "%s: exit code %d", what, code);
  }
  end(!status);
}
/* This process ignores the key, and the program hears it all the same. */
static void interrupted(const char *what, const char *more) {
  DWORD n;
  ext_pledge_status status = start("wait", more);
  CHECK(!status, "%s: start: %s", what, name_of(status));
  if (!status) {
    CHECK(until("waits."), "%s: waits: \"%s\"", what, s.text);
    CHECK(WriteFile(s.keys, "\x03", 1, &n, NULL), "%s: the interrupt key", what);
    int code = exit_of();
    CHECK(code == (int)0xC000013A, "%s: exit code %d after the interrupt key", what, code);
  }
  end(!status);
}
static void ends_everything(const char *what, const char *more) {
  unsigned long pids[2] = {0};
  ext_pledge_status status = start("tree", more);
  CHECK(!status, "%s: start: %s", what, name_of(status));
  if (!status) {
    char *at;
    CHECK(until("pids ") && until(".") && (at = strstr(s.text, "pids ")) && sscanf(at, "pids %lu %lu.", pids, pids + 1) == 2, "%s: pids: \"%s\"", what, s.text);
  }
  HANDLE both[2] = {OpenProcess(SYNCHRONIZE, FALSE, pids[0]), OpenProcess(SYNCHRONIZE, FALSE, pids[1])};
  CHECK(both[0] && both[1] && WaitForMultipleObjects(2, both, FALSE, 0) == WAIT_TIMEOUT, "%s: both run before it ends", what);
  end(!status);
  CHECK(WaitForMultipleObjects(2, both, TRUE, 5000) == WAIT_OBJECT_0, "%s: a program outlives its terminal", what);
  CloseHandle(both[0]), CloseHandle(both[1]);
}

int main(void) {
  const char *config = "{\"object\":\"execution_graph\",\"mode\":\"commands\"}";
  char grant[2048], alone[1024], *out;
  CHECK(GetFullPathNameA(EXT_TEST_PROBE, sizeof probe, probe, NULL), "the probe");
  GetEnvironmentVariableA("SystemRoot", windows, sizeof windows);
  for (char *p = probe; *p; p++) if (*p == '\\') *p = '/';
  for (char *p = windows; *p; p++) if (*p == '\\') *p = '/';
  strcpy(probe_dir, probe);
  *strrchr(probe_dir, '/') = 0;
  CHECK(!ext_pledge_open(config, strlen(config), &graph), "open a command graph");
  SetConsoleCtrlHandler(NULL, TRUE);
  a_terminal("a terminal", "");
  interrupted("a terminal", "");
  ends_everything("a terminal", "");
  snprintf(alone, sizeof alone, ",\"sandbox\":{\"runner\":[\"lifecycle.fresh\"],\"grant\":{\"filesystem\":[{\"path\":\"%s\",\"access\":[\"read\",\"execute\"]}],\"lifecycle\":{\"mode\":\"fresh\"}}}", probe_dir);
  snprintf(grant, sizeof grant, ",\"sandbox\":{\"runner\":[\"lifecycle.fresh\"],\"grant\":{\"filesystem\":[{\"path\":\"%s\",\"access\":[\"read\",\"execute\"]}],\"process\":{\"children\":true},\"lifecycle\":{\"mode\":\"fresh\"}}}", probe_dir);
  a_terminal("confined", alone);
  a_terminal("confined with children", grant);
  ends_everything("confined with children", grant);
  interrupted("confined", alone);
  CHECK(call(graph, "process_start", "{\"executable\":\"C:/x.exe\",\"arguments\":[],\"environment\":[],\"terminal\":1,\"standard\":[1,1,1]}", &out) == EXT_PLEDGE_INVALID, "a terminal and standard streams");
  CHECK(!ext_pledge_close(graph), "close");
  if (!failures) printf("terminal: passed\n");
  return failures != 0;
}

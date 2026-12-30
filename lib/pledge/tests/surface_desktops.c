/* The desktops of a provider whose machines are scripted, and not to be trusted. */
#include "ext_pledge_surface.h"
#include "yyjson.h"
#include "sync.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DESKTOP "ext.system.surface.desktop"
#define SESSION "ext.system.surface.session"
#define MEDIA "ext.system.media"
#define H(n) "00000000-0000-4000-8000-0000000000" n

typedef struct {
  const char *handle, *window; /* what its guest claims */
  int up;
} machine;

/* The script, and what was seen. */
static pthread_mutex_t lock;
static struct {
  const char *handles[4], *windows[4];
  int opened, stopped, released, stop_fails, open_fails, dies;
  int64_t within;
  const char *instead; /* the guest's answer to anything */
  char request[4096];
} world;

static int reply_text(ext_pledge_surface_reply *reply, int code, const char *text) {
  ext_pledge_surface_reply_write(reply, text, strlen(text));
  return code;
}
static int open_machine(void *user, const ext_pledge_surface_size *size, int64_t within_ms, void **out, ext_pledge_surface_reply *reply) {
  assert(user == &world && size->width == 800 && size->height == 600 && size->scale == 2 && within_ms <= 60000);
  if (world.open_fails) return reply_text(reply, EXT_PLEDGE_SURFACE_DENIED, "no hypervisor");
  machine *m = calloc(1, sizeof *m);
  pthread_mutex_lock(&lock);
  m->handle = world.handles[world.opened % 4];
  m->window = world.windows[world.opened++ % 4];
  pthread_mutex_unlock(&lock);
  m->up = 1;
  *out = m;
  return EXT_PLEDGE_SURFACE_OK;
}
static int call_machine(void *user, void *opened, const char *contract, const char *operation, const char *request, size_t len,
                        int64_t within_ms, ext_pledge_surface_reply *reply) {
  machine *m = opened;
  char text[2048];
  (void)user;
  assert(!request[len]);
  pthread_mutex_lock(&lock);
  world.within = within_ms;
  snprintf(world.request, sizeof world.request, "%s", request);
  const char *instead = world.instead;
  if (world.dies) m->up = 0;
  pthread_mutex_unlock(&lock);
  if (world.dies) return reply_text(reply, EXT_PLEDGE_SURFACE_UNAVAILABLE, "gone");
  if (instead) return reply_text(reply, EXT_PLEDGE_SURFACE_OK, instead);
#define PLACE "\"bounds\":{\"x\":0,\"y\":0,\"width\":80,\"height\":60}"
#define SHAPE "\"displays\":[{\"id\":\"display:1\"," PLACE ",\"scale\":2,\"primary\":true}],\"features\":{\"capture\":\"available\",\"pointer\":\"available\",\"keyboard\":\"available\",\"accessibility\":\"unsupported\"}"
  if (!strcmp(contract, MEDIA)) {
    if (!strcmp(operation, "endpoints"))
      snprintf(text, sizeof text, "{\"endpoints\":[{\"id\":\"%s\"},{\"id\":\"" H("99") "\"}],\"maxDurationMs\":300000}", m->handle);
    else if (!strcmp(operation, "open")) snprintf(text, sizeof text, "{\"session\":\"" H("51") "\"}");
    else snprintf(text, sizeof text, "{\"from\":\"%s\"}", m->handle);
  } else if (!strcmp(contract, SESSION) && strcmp(operation, "discover")) {
    snprintf(text, sizeof text, "{\"from\":\"%s\"}", m->handle);
  } else if (!strcmp(operation, "create")) {
    snprintf(text, sizeof text, "{\"desktop\":\"%s\",\"boundary\":\"confined\"," SHAPE "}", m->handle);
  } else if (!strcmp(operation, "describe")) {
    snprintf(text, sizeof text, "{\"state\":\"running\"," SHAPE "}");
  } else if (!strcmp(operation, "launch")) {
    snprintf(text, sizeof text, "{\"pid\":7,\"process_start_id\":\"1\"}");
  } else if (!strcmp(operation, "wait")) {
    snprintf(text, sizeof text, "{\"cursor\":\"1\",\"events\":[{\"kind\":\"window-opened\",\"window\":\"%s\"," PLACE "}]}", m->window);
  } else {
    snprintf(text, sizeof text, "{\"windows\":[{\"window\":\"%s\",\"id\":\"window:1\",\"pid\":7," PLACE "}]}", m->window);
  }
  return reply_text(reply, EXT_PLEDGE_SURFACE_OK, text);
}
static int running(void *user, void *opened) {
  (void)user;
  pthread_mutex_lock(&lock);
  int up = ((machine *)opened)->up;
  pthread_mutex_unlock(&lock);
  return up;
}
static int stop(void *user, void *opened, ext_pledge_surface_reply *reply) {
  (void)user;
  if (world.stop_fails) return reply_text(reply, EXT_PLEDGE_SURFACE_TIMEOUT, "it did not stop");
  pthread_mutex_lock(&lock);
  ((machine *)opened)->up = 0;
  world.stopped++;
  pthread_mutex_unlock(&lock);
  return EXT_PLEDGE_SURFACE_OK;
}
static void release(void *user, void *opened) {
  (void)user;
  pthread_mutex_lock(&lock);
  world.released++;
  pthread_mutex_unlock(&lock);
  free(opened);
}
static const char *variable(void *user, const char *name) {
  (void)user;
  return !strcmp(name, "HOME") ? "/home/me" : NULL;
}

static ext_pledge_surface_desktops *start(unsigned max) {
  ext_pledge_surface_desktops_options options = {sizeof options, max, "kernel", &world, open_machine, call_machine, running, stop, release, variable};
  ext_pledge_surface_desktops *all;
  memset(&world, 0, sizeof world);
  static const char *const handles[4] = {H("d1"), H("d2"), H("d3"), H("d4")}, *const windows[4] = {H("a1"), H("a2"), H("a3"), H("a4")};
  memcpy(world.handles, handles, sizeof handles);
  memcpy(world.windows, windows, sizeof windows);
  assert(!ext_pledge_surface_desktops_create(&options, &all));
  return all;
}
/* Everything opened was stopped and freed. */
static void finish(ext_pledge_surface_desktops *all) {
  ext_pledge_surface_desktops_destroy(all);
  assert(world.released == world.opened);
}
/* Expects code, and for an answer that it holds part. */
static void expect(ext_pledge_surface_desktops *all, const char *contract, const char *operation, const char *request, int code, const char *part) {
  char *text;
  size_t len;
  int got = ext_pledge_surface_desktops_call(all, contract, operation, request, strlen(request), 5000, &text, &len);
  if (got != code || !text || strlen(text) != len || (part && !strstr(text, part))) {
    fprintf(stderr, "%s: %s %s, want %s with %s\n", operation, ext_pledge_surface_code_name(got), text ? text : "", ext_pledge_surface_code_name(code), part ? part : "anything");
    abort();
  }
  ext_pledge_free(text);
}
#define CREATE "{\"width\":800,\"height\":600,\"scale\":2,\"timeout_ms\":60000}"
#define ON(n) "{\"desktop\":\"" H(n) "\"}"
#define WINDOWS(n) "{\"desktop\":\"" H(n) "\",\"limit\":4}"
#define WINDOW(n) "{\"window\":\"" H(n) "\"}"

static void one_desktop(void) {
  ext_pledge_surface_desktops *all = start(2);
  expect(all, DESKTOP, "describe", ON("d1"), EXT_PLEDGE_SURFACE_STALE, NULL);
  expect(all, DESKTOP, "create", "{\"width\":0}", EXT_PLEDGE_SURFACE_INVALID, NULL);
  expect(all, DESKTOP, "pause", "{}", EXT_PLEDGE_SURFACE_UNSUPPORTED, NULL);
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_OK, "\"boundary\":\"kernel\"");
  /* The guest gets less time than the caller. */
  assert(world.within <= 5000 && strstr(world.request, "\"timeout_ms\":4"));
  expect(all, DESKTOP, "describe", ON("d1"), EXT_PLEDGE_SURFACE_OK, "running");
  expect(all, DESKTOP, "launch", "{\"desktop\":\"" H("d1") "\",\"argv\":[\"a\"],\"environment\":[\"HOME\",\"OTHER\"],\"timeout_ms\":1000}", EXT_PLEDGE_SURFACE_OK, "\"pid\":7");
  assert(strstr(world.request, "\"values\":{\"HOME\":\"/home/me\"}") && strstr(world.request, "\"timeout_ms\":1000"));
  expect(all, DESKTOP, "launch", "{\"desktop\":\"" H("d1") "\",\"argv\":[\"a\"],\"environment\":[],\"timeout_ms\":1,\"values\":{}}", EXT_PLEDGE_SURFACE_INVALID, NULL);
  /* A window is known once the guest has named it. */
  expect(all, SESSION, "bind", WINDOW("a1"), EXT_PLEDGE_SURFACE_STALE, NULL);
  expect(all, DESKTOP, "wait", "{\"desktop\":\"" H("d1") "\",\"events\":[\"window-opened\"],\"limit\":1,\"timeout_ms\":1}", EXT_PLEDGE_SURFACE_OK, "\"cursor\"");
  expect(all, SESSION, "bind", WINDOW("a1"), EXT_PLEDGE_SURFACE_OK, H("d1"));
  /* Media goes by the endpoint, then by its session. */
  expect(all, MEDIA, "open", "{\"endpoint\":\"" H("d2") "\",\"kinds\":[\"video\"],\"durationMs\":1}", EXT_PLEDGE_SURFACE_STALE, NULL);
  expect(all, MEDIA, "open", "{\"endpoint\":\"" H("d1") "\",\"kinds\":[\"video\"],\"durationMs\":1}", EXT_PLEDGE_SURFACE_OK, H("51"));
  expect(all, MEDIA, "read", "{\"session\":\"" H("51") "\"}", EXT_PLEDGE_SURFACE_OK, H("d1"));
  /* One that does not stop keeps its handle, and can be tried again. */
  world.stop_fails = 1;
  expect(all, DESKTOP, "destroy", ON("d1"), EXT_PLEDGE_SURFACE_TIMEOUT, "did not stop");
  world.stop_fails = 0;
  expect(all, DESKTOP, "destroy", ON("d1"), EXT_PLEDGE_SURFACE_OK, "{}");
  assert(world.released == 1);
  expect(all, DESKTOP, "destroy", ON("d1"), EXT_PLEDGE_SURFACE_STALE, NULL);
  expect(all, SESSION, "bind", WINDOW("a1"), EXT_PLEDGE_SURFACE_STALE, NULL);
  finish(all);
}

static void ended(void) {
  ext_pledge_surface_desktops *all = start(1);
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_OK, NULL);
  world.dies = 1;
  expect(all, DESKTOP, "describe", ON("d1"), EXT_PLEDGE_SURFACE_OK, "\"state\":\"ended\"");
  world.dies = 0;
  expect(all, DESKTOP, "windows", WINDOWS("d1"), EXT_PLEDGE_SURFACE_UNAVAILABLE, "has ended");
  expect(all, SESSION, "discover", "{\"pid\":7,\"limit\":9}", EXT_PLEDGE_SURFACE_OK, "{\"windows\":[]}");
  expect(all, MEDIA, "endpoints", "{}", EXT_PLEDGE_SURFACE_UNAVAILABLE, NULL);
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_LIMIT, NULL); /* it holds its place until destroy */
  expect(all, DESKTOP, "destroy", ON("d1"), EXT_PLEDGE_SURFACE_OK, NULL);
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_OK, NULL);
  finish(all);
}

static void several(void) {
  ext_pledge_surface_desktops *all = start(2);
  world.windows[1] = H("a1"); /* the second claims a window of the first */
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_OK, H("d1"));
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_OK, H("d2"));
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_LIMIT, NULL);
  expect(all, DESKTOP, "windows", WINDOWS("d1"), EXT_PLEDGE_SURFACE_OK, H("a1"));
  expect(all, DESKTOP, "windows", WINDOWS("d2"), EXT_PLEDGE_SURFACE_OK, "{\"windows\":[]}");
  expect(all, SESSION, "bind", WINDOW("a1"), EXT_PLEDGE_SURFACE_OK, H("d1"));
  expect(all, MEDIA, "endpoints", "{}", EXT_PLEDGE_SURFACE_OK, H("d1"));
  expect(all, MEDIA, "endpoints", "{}", EXT_PLEDGE_SURFACE_OK, H("d2"));
  char *text;
  size_t len;
  assert(!ext_pledge_surface_desktops_call(all, MEDIA, "endpoints", "{}", sizeof "{}" - 1, 5000, &text, &len) && !strstr(text, H("99")));
  ext_pledge_free(text);
  finish(all);

  all = start(2);
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_OK, NULL);
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_OK, NULL);
  assert(!ext_pledge_surface_desktops_call(all, SESSION, "discover", "{\"pid\":7,\"limit\":9}", sizeof "{\"pid\":7,\"limit\":9}" - 1, 5000, &text, &len));
  assert(strstr(text, H("a1")) && strstr(text, H("a2")));
  ext_pledge_free(text);
  assert(!ext_pledge_surface_desktops_call(all, SESSION, "discover", "{\"pid\":7,\"limit\":1}", sizeof "{\"pid\":7,\"limit\":1}" - 1, 5000, &text, &len));
  assert(!strstr(text, H("a1")) != !strstr(text, H("a2")));
  ext_pledge_free(text);
  finish(all);
}

static void broken(void) {
  static const char *const answers[] = {"", "[]", "nonsense", "{}", "{\"windows\":[{\"window\":\"x\"}]}", NULL};
  ext_pledge_surface_desktops *all = start(1);
  world.open_fails = 1;
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_DENIED, "no hypervisor");
  world.open_fails = 0;
  world.instead = "{\"desktop\":\"" H("d1") "\"}";
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_UNAVAILABLE, "broke the protocol");
  assert(world.stopped == 1 && world.released == 1);
  world.instead = NULL;
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_OK, NULL); /* the place is free again */
  for (int i = 0; answers[i]; i++) {
    world.instead = answers[i];
    expect(all, DESKTOP, "windows", WINDOWS("d2"), EXT_PLEDGE_SURFACE_UNAVAILABLE, "broke the protocol");
  }
  finish(all);

  /* A second desktop with the first one's handle is refused, and the first unharmed. */
  all = start(2);
  world.handles[1] = H("d1");
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_OK, NULL);
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_UNAVAILABLE, NULL);
  expect(all, DESKTOP, "windows", WINDOWS("d1"), EXT_PLEDGE_SURFACE_OK, H("a1"));
  finish(all);

  /* One that create could not hand out and that does not stop still counts. */
  all = start(1);
  world.instead = "{}";
  world.stop_fails = 1;
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_UNAVAILABLE, NULL);
  world.instead = NULL;
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_LIMIT, NULL);
  expect(all, SESSION, "discover", "{\"pid\":7,\"limit\":9}", EXT_PLEDGE_SURFACE_OK, "{\"windows\":[]}");
  world.stop_fails = 0;
  finish(all);
}

/* A guest that names windows without end is forgotten from the oldest on. */
static void many_windows(void) {
  ext_pledge_surface_desktops *all = start(1);
  char request[128], answer[256], first[EXT_PLEDGE_SURFACE_HANDLE_SIZE], handle[EXT_PLEDGE_SURFACE_HANDLE_SIZE] = "";
  expect(all, DESKTOP, "create", CREATE, EXT_PLEDGE_SURFACE_OK, NULL);
  for (int i = 0; i < 4097; i++) {
    snprintf(handle, sizeof handle, "%08x-0000-4000-8000-000000000000", i);
    if (!i) memcpy(first, handle, sizeof first);
    snprintf(answer, sizeof answer, "{\"windows\":[{\"window\":\"%s\",\"id\":\"window:1\",\"pid\":7," PLACE "}]}", handle);
    world.instead = answer;
    expect(all, DESKTOP, "windows", WINDOWS("d1"), EXT_PLEDGE_SURFACE_OK, handle);
  }
  world.instead = NULL;
  snprintf(request, sizeof request, "{\"window\":\"%s\"}", handle);
  expect(all, SESSION, "bind", request, EXT_PLEDGE_SURFACE_OK, NULL);
  snprintf(request, sizeof request, "{\"window\":\"%s\"}", first);
  expect(all, SESSION, "bind", request, EXT_PLEDGE_SURFACE_STALE, NULL);
  finish(all);
}

#ifdef _WIN32
#define THREAD static DWORD WINAPI
typedef HANDLE thread;
#define run_thread(t, f, a) assert((*(t) = CreateThread(NULL, 0, f, a, 0, NULL)))
#define join_thread(t) (WaitForSingleObject(t, INFINITE), CloseHandle(t))
#else
#define THREAD static void *
typedef pthread_t thread;
#define run_thread(t, f, a) assert(!pthread_create(t, NULL, f, a))
#define join_thread(t) pthread_join(t, NULL)
#endif
/* Any answer will do here; the sanitizers and the counts are the test. */
THREAD caller(void *all) {
  static const char *const calls[][3] = {{DESKTOP, "create", CREATE},         {DESKTOP, "windows", WINDOWS("d1")}, {DESKTOP, "describe", ON("d2")},
                                         {SESSION, "bind", WINDOW("a1")},     {MEDIA, "endpoints", "{}"},          {DESKTOP, "destroy", ON("d1")},
                                         {DESKTOP, "windows", WINDOWS("d3")}, {DESKTOP, "destroy", ON("d2")},      {DESKTOP, "destroy", ON("d3")}};
  for (int i = 0; i < 400; i++)
    for (size_t j = 0; j < sizeof calls / sizeof *calls; j++) {
      char *text;
      size_t len;
      ext_pledge_surface_desktops_call(all, calls[j][0], calls[j][1], calls[j][2], strlen(calls[j][2]), 5000, &text, &len);
      assert(text);
      ext_pledge_free(text);
    }
  return 0;
}
static void at_once(void) {
  ext_pledge_surface_desktops *all = start(3);
  thread threads[6];
  for (int i = 0; i < 6; i++) run_thread(&threads[i], caller, all);
  for (int i = 0; i < 6; i++) join_thread(threads[i]);
  finish(all);
  assert(world.opened > 1);
}

int main(void) {
  pthread_mutex_init(&lock, NULL);
  one_desktop();
  ended();
  several();
  broken();
  many_windows();
  at_once();
  puts("desktops ok");
  return 0;
}

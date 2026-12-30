/* The user's own desktop, as a provider that only looks at it shows it. */
#include "ext_pledge_surface.h"
#include "yyjson.h"
#include "sync.h"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DESKTOP "ext.system.surface.desktop"
#define SHAPE "\"displays\":[{\"id\":\"display:1\",\"bounds\":{\"x\":0,\"y\":0,\"width\":800,\"height\":600},\"scale\":2,\"primary\":true}]," \
              "\"features\":{\"capture\":\"available\",\"pointer\":\"denied\",\"keyboard\":\"unsupported\",\"accessibility\":\"unsupported\"}"
#define WINDOW(id, x, seen) "{\"id\":\"window:" id "\",\"pid\":7,\"process_start_id\":\"7:1\",\"bounds\":{\"x\":" x ",\"y\":0,\"width\":80,\"height\":60},\"on_screen\":" seen "}"
#define LOOK(focused, windows) "{" SHAPE ",\"focused\":\"window:" focused "\",\"windows\":[" windows "]}"
#define ALL "\"window-opened\",\"window-closed\",\"window-moved\",\"window-focused\""

static pthread_mutex_t lock;
static const char *shown;       /* what the desktop looks like */
static const char *next_shown;  /* and from the look numbered next_at on */
static int looks, next_at, looking, fails;

static int observe(void *user, int64_t within_ms, ext_pledge_surface_reply *reply) {
  assert(user == &shown && within_ms > 0);
  pthread_mutex_lock(&lock);
  assert(!looking++);
  if (++looks >= next_at && next_shown) shown = next_shown, next_shown = NULL;
  const char *text = fails ? "locked" : shown;
  int code = fails;
  pthread_mutex_unlock(&lock);
  ext_pledge_surface_reply_write(reply, text, strlen(text));
  pthread_mutex_lock(&lock);
  looking--;
  pthread_mutex_unlock(&lock);
  return code;
}
static void show(const char *text) {
  pthread_mutex_lock(&lock);
  shown = text;
  pthread_mutex_unlock(&lock);
}

static ext_pledge_surface_user *user;
static char handle[EXT_PLEDGE_SURFACE_HANDLE_SIZE], cursor[64];

static yyjson_doc *call(int want, const char *operation, const char *request) {
  char *text;
  size_t len;
  int code = ext_pledge_surface_user_call(user, DESKTOP, operation, request, strlen(request), 5000, &text, &len);
  if (code != want) fprintf(stderr, "%s %s: %s (%s)\n", operation, request, ext_pledge_surface_code_name(code), text ? text : "");
  assert(code == want && text && strlen(text) == len);
  if (!code) {
    const char *why = "";
    int fine = ext_pledge_surface_check_response(DESKTOP, operation, request, strlen(request), text, len, &why);
    if (fine) fprintf(stderr, "%s: %s\n%s\n", operation, why, text);
    assert(!fine);
  }
  yyjson_doc *doc = code ? NULL : yyjson_read(text, len, 0);
  ext_pledge_free(text);
  return doc;
}
static yyjson_doc *on(int want, const char *operation, const char *more) {
  char request[1024];
  snprintf(request, sizeof request, "{\"desktop\":\"%s\"%s}", handle, more);
  return call(want, operation, request);
}
static const char *field(yyjson_val *value, const char *key) {
  const char *text = yyjson_get_str(yyjson_obj_get(value, key));
  assert(text);
  return text;
}
static void attach(void) {
  yyjson_doc *doc = call(0, "attach", "{}");
  snprintf(handle, sizeof handle, "%s", field(yyjson_doc_get_root(doc), "desktop"));
  yyjson_doc_free(doc);
  *cursor = 0;
}
static yyjson_doc *wait_for(int want, const char *kinds, int limit, int timeout) {
  char more[512];
  snprintf(more, sizeof more, ",\"after\":\"%s\",\"events\":[%s],\"limit\":%d,\"timeout_ms\":%d", cursor, kinds, limit, timeout);
  yyjson_doc *doc = on(want, "wait", more);
  if (doc) snprintf(cursor, sizeof cursor, "%s", field(yyjson_doc_get_root(doc), "cursor"));
  return doc;
}
/* Waits, and wants these kinds in this order. */
static void expect(const char *kinds, int limit, const char *want) {
  char got[4096] = "";
  yyjson_doc *doc = wait_for(0, kinds, limit, 1);
  size_t i, n;
  yyjson_val *event;
  yyjson_arr_foreach(yyjson_obj_get(yyjson_doc_get_root(doc), "events"), i, n, event) {
    strcat(got, *got ? " " : "");
    strcat(got, field(event, "kind") + strlen("window-"));
  }
  if (strcmp(got, want)) fprintf(stderr, "got \"%s\", want \"%s\"\n", got, want);
  assert(!strcmp(got, want));
  yyjson_doc_free(doc);
}
/* The handle of the window with this id, or "" when it is not listed. */
static const char *window(const char *id) {
  static char found[EXT_PLEDGE_SURFACE_HANDLE_SIZE];
  yyjson_doc *doc = on(0, "windows", ",\"limit\":256");
  size_t i, n;
  yyjson_val *w;
  *found = 0;
  yyjson_arr_foreach(yyjson_obj_get(yyjson_doc_get_root(doc), "windows"), i, n, w)
    if (!strcmp(field(w, "id"), id)) snprintf(found, sizeof found, "%s", field(w, "window"));
  yyjson_doc_free(doc);
  return found;
}

static void *waiter(void *unused) {
  (void)unused;
  yyjson_doc_free(wait_for(EXT_PLEDGE_SURFACE_STALE, ALL, 9, 4000));
  return NULL;
}
static void rest(int ms) {
  struct timespec t = {0, ms * 1000000L};
  nanosleep(&t, NULL);
}

int main(void) {
  ext_pledge_surface_user_options options = {sizeof options, 5, &shown, observe};
  char first[EXT_PLEDGE_SURFACE_HANDLE_SIZE], *id;
  pthread_mutex_init(&lock, NULL);
  assert(ext_pledge_surface_user_create(NULL, &user) == EXT_PLEDGE_SURFACE_INVALID && !user);
  options.struct_size--;
  assert(ext_pledge_surface_user_create(&options, &user) == EXT_PLEDGE_SURFACE_INVALID);
  options.struct_size++;
  assert(!ext_pledge_surface_user_create(&options, &user));

  /* Attaching. The windows that are there are no news, and the one with the keyboard is. */
  show(LOOK("a", WINDOW("a", "0", "true") "," WINDOW("hidden", "0", "false")));
  attach();
  expect(ALL, 9, "focused");
  expect(ALL, 9, "");
  yyjson_doc_free(on(0, "describe", ""));
  snprintf(first, sizeof first, "%s", handle);
  attach();
  assert(!strcmp(first, handle)); /* there is only one */
  expect(ALL, 9, "focused");

  /* What it can't do. */
  on(EXT_PLEDGE_SURFACE_UNSUPPORTED, "destroy", "");
  on(EXT_PLEDGE_SURFACE_UNSUPPORTED, "launch", ",\"argv\":[\"a\"],\"environment\":[],\"timeout_ms\":1");
  call(EXT_PLEDGE_SURFACE_UNSUPPORTED, "create", "{\"width\":1,\"height\":1,\"scale\":1,\"timeout_ms\":1}");
  wait_for(EXT_PLEDGE_SURFACE_UNSUPPORTED, "\"damage\"", 9, 1);
  call(EXT_PLEDGE_SURFACE_STALE, "describe", "{\"desktop\":\"00000000-0000-4000-8000-000000000000\"}");
  call(EXT_PLEDGE_SURFACE_INVALID, "attach", "{\"width\":1}");

  /* A window keeps its handle while it exists, and is not known until it has been seen. */
  char a[EXT_PLEDGE_SURFACE_HANDLE_SIZE];
  snprintf(a, sizeof a, "%s", window("window:a"));
  assert(*a && !*window("window:hidden"));
  assert(!ext_pledge_surface_user_window(user, a, &id) && !strcmp(id, "window:a"));
  ext_pledge_free(id);
  show(LOOK("b", WINDOW("b", "0", "true") "," WINDOW("a", "5", "true") "," WINDOW("hidden", "0", "true")));
  expect(ALL, 9, "opened moved opened focused");
  assert(!strcmp(a, window("window:a")) && *window("window:hidden"));
  show(LOOK("b", WINDOW("a", "-9", "false") "," WINDOW("b", "0", "true"))); /* a is minimized */
  expect(ALL, 9, "closed");
  assert(!strcmp(a, window("window:a")));
  show(LOOK("b", WINDOW("b", "0", "true")));
  expect(ALL, 9, "closed");
  assert(ext_pledge_surface_user_window(user, a, &id) == EXT_PLEDGE_SURFACE_STALE && !id);
  assert(ext_pledge_surface_user_window(user, "a", &id) == EXT_PLEDGE_SURFACE_INVALID);

  /* The cursor: a limit leaves the rest, kinds that were not asked for are passed over. */
  show(LOOK("d", WINDOW("c", "0", "true") "," WINDOW("d", "0", "true")));
  expect(ALL, 1, "closed");
  expect(ALL, 2, "opened opened");
  expect("\"window-moved\"", 9, "");
  expect(ALL, 9, "");
  snprintf(cursor, sizeof cursor, "c:999999");
  wait_for(EXT_PLEDGE_SURFACE_INVALID, ALL, 9, 1);
  snprintf(cursor, sizeof cursor, "c:1x");
  wait_for(EXT_PLEDGE_SURFACE_INVALID, ALL, 9, 1);
  *cursor = 0;
  yyjson_doc_free(wait_for(0, ALL, 256, 1));

  /* A list that is cut short keeps what can be seen. */
  show(LOOK("c", WINDOW("c", "0", "false") "," WINDOW("d", "0", "true")));
  yyjson_doc *doc = on(0, "windows", ",\"limit\":1");
  assert(!strcmp(field(yyjson_arr_get_first(yyjson_obj_get(yyjson_doc_get_root(doc), "windows")), "id"), "window:d"));
  yyjson_doc_free(doc);

  /* A look that can't be used changes nothing. */
  yyjson_doc_free(wait_for(0, ALL, 256, 1));
  show("{\"windows\":[]");
  on(EXT_PLEDGE_SURFACE_UNAVAILABLE, "describe", "");
  show(LOOK("d", WINDOW("d", "9", "true") "," WINDOW("d", "0", "true")));
  on(EXT_PLEDGE_SURFACE_UNAVAILABLE, "windows", ",\"limit\":9");
  fails = EXT_PLEDGE_SURFACE_DENIED;
  on(EXT_PLEDGE_SURFACE_DENIED, "describe", "");
  fails = 0;
  show(LOOK("c", WINDOW("d", "0", "true") "," WINDOW("c", "0", "true")));
  expect(ALL, 9, "");

  /* A wait looks again until there is something, and only while it waits. */
  pthread_mutex_lock(&lock);
  next_shown = LOOK("e", WINDOW("d", "0", "true") "," WINDOW("c", "0", "true") "," WINDOW("e", "0", "true"));
  next_at = looks + 4;
  pthread_mutex_unlock(&lock);
  doc = wait_for(0, "\"window-opened\"", 9, 4000);
  assert(yyjson_arr_size(yyjson_obj_get(yyjson_doc_get_root(doc), "events")) == 1);
  yyjson_doc_free(doc);
  int before = looks;
  rest(30);
  assert(looks == before);

  /* A caller that falls behind is told, unless it starts over. */
  static const char left[] = LOOK("d", WINDOW("d", "1", "true")), right[] = LOOK("d", WINDOW("d", "2", "true"));
  for (int i = 0; i < 1100; i++) {
    show(i % 2 ? left : right);
    yyjson_doc_free(on(0, "describe", ""));
  }
  doc = wait_for(0, "\"window-moved\"", 256, 1);
  assert(yyjson_is_true(yyjson_obj_get(yyjson_doc_get_root(doc), "dropped")));
  yyjson_doc_free(doc);
  doc = wait_for(0, "\"window-moved\"", 256, 1);
  assert(!yyjson_obj_get(yyjson_doc_get_root(doc), "dropped") && yyjson_arr_size(yyjson_obj_get(yyjson_doc_get_root(doc), "events")) == 256);
  yyjson_doc_free(doc);

  /* Detaching ends a wait and every handle. Attaching again is a new start. */
  yyjson_doc_free(wait_for(0, ALL, 256, 1));
  for (int i = 0; i < 4; i++) yyjson_doc_free(wait_for(0, ALL, 256, 1));
  pthread_t thread;
  assert(!pthread_create(&thread, NULL, waiter, NULL));
  rest(50);
  yyjson_doc_free(on(0, "detach", ""));
  pthread_join(thread, NULL);
  on(EXT_PLEDGE_SURFACE_STALE, "windows", ",\"limit\":9");
  on(EXT_PLEDGE_SURFACE_STALE, "detach", "");
  snprintf(first, sizeof first, "%s", handle);
  attach();
  assert(strcmp(first, handle));
  expect(ALL, 9, "focused");

  ext_pledge_surface_user_destroy(user);
  ext_pledge_surface_user_destroy(NULL);
  puts("user's desktop ok");
  return 0;
}

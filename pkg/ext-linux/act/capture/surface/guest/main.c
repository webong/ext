/* system.surface.linux: serves the X11 desktop it runs on. The ledger says what windows there are, the
 * engine keeps their handles and events, and ../src captures one and sends it input. */
#define _GNU_SOURCE
#include "guest_io.h"

#include "ext_ledger.h"
#include "ext_pledge_surface.h"
#include "ext_x11_surface.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* What fits in a frame once it is in base64, with room for the rest of the answer. */
#define MAX_PNG_BYTES (17 << 20)

static ext_pledge_surface_user *desktop;

static const char *text(yyjson_val *object, const char *key) { return yyjson_get_str(yyjson_obj_get(object, key)); }
static int32_t integer(yyjson_val *object, const char *key) { return (int32_t)yyjson_get_sint(yyjson_obj_get(object, key)); }

/* The ledger's look at every window, or NULL with the code and a message of the contract. */
static yyjson_doc *look(int64_t within_ms, const char **code, char message[256]) {
  struct timespec now;
  clock_gettime(CLOCK_REALTIME, &now);
  ext_ledger_context context = {0, (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000 + within_ms};
  char *out = NULL;
  size_t size = 0;
  int failed = ext_ledger_collect(&context, "windows", &out, &size);
  yyjson_doc *doc = failed ? NULL : yyjson_read(out, size, 0);
  ext_ledger_free(out);
  snprintf(message, 256, "the desktop could not be read");
  *code = failed ? ext_ledger_code_name(failed) : doc ? NULL : "unavailable";
  static const char *const parts[] = {"display_status", "window_status"};
  for (int i = 0; doc && !*code && i < 2; i++) {
    yyjson_val *status = yyjson_obj_get(yyjson_doc_get_root(doc), parts[i]);
    const char *state = text(status, "state"), *detail = text(status, "detail");
    if (state && (!strcmp(state, "complete") || !strcmp(state, "partial"))) continue;
    *code = state && !strcmp(state, "unsupported") ? "unsupported" : state && !strcmp(state, "permission-denied") ? "denied" : "unavailable";
    if (detail) snprintf(message, 256, "%s", detail);
  }
  if (!*code) return doc;
  yyjson_doc_free(doc);
  return NULL;
}

static bool takes_input(void) {
  ext_x11 *x;
  bool takes = !ext_x11_open(NULL, &x) && ext_x11_takes_input(x);
  ext_x11_close(x);
  return takes;
}

static int observe(void *user, int64_t within_ms, ext_pledge_surface_reply *out) {
  (void)user;
  const char *code;
  char message[256];
  yyjson_doc *seen = look(within_ms, &code, message);
  if (!seen) {
    ext_pledge_surface_reply_write(out, message, strlen(message));
    return ext_pledge_surface_code_of(code);
  }
  yyjson_mut_doc *doc = yyjson_doc_mut_copy(seen, NULL);
  yyjson_doc_free(seen);
  yyjson_mut_val *features = yyjson_mut_obj_add_obj(doc, yyjson_mut_doc_get_root(doc), "features");
  static const char *const kinds[] = {"pointer-move", "pointer-click", "pointer-drag", "pointer-scroll", "keyboard-text", "keyboard-key"};
  const char *input = takes_input() ? "available" : "unsupported";
  yyjson_mut_obj_add_str(doc, features, "capture", "available");
  yyjson_mut_obj_add_str(doc, features, "pointer", input);
  yyjson_mut_obj_add_str(doc, features, "keyboard", input);
  yyjson_mut_obj_add_str(doc, features, "accessibility", "unsupported");
  yyjson_mut_val *list = yyjson_mut_obj_add_arr(doc, features, "input_kinds");
  for (int i = 0; i < 6 && *input == 'a'; i++) yyjson_mut_arr_add_str(doc, list, kinds[i]);
  size_t size;
  char *body = yyjson_mut_write(doc, 0, &size);
  yyjson_mut_doc_free(doc);
  if (body) ext_pledge_surface_reply_write(out, body, size);
  free(body);
  return body ? EXT_PLEDGE_SURFACE_OK : EXT_PLEDGE_SURFACE_UNAVAILABLE;
}

static ext_pledge_status refuse_x11(struct sink *sink, ext_x11_status status) {
  static const struct { const char *code, *message; } said[] = {
      [EXT_X11_INVALID] = {"invalid", "the input does not fit the window, or is not one that can be typed"},
      [EXT_X11_STALE] = {"stale", "the window is gone, or it has moved"},
      [EXT_X11_LIMIT] = {"limit", "the result is over the limit"},
      [EXT_X11_UNSUPPORTED] = {"unsupported", "the X server or its keyboard cannot do this"},
      [EXT_X11_TIMEOUT] = {"timeout", "the time was up"},
      [EXT_X11_UNAVAILABLE] = {"unavailable", "the window cannot be seen now, or the X server refused"},
      [EXT_X11_NOT_FOCUSED] = {"not_focused", "the window does not have the focus, or another one covers the point"},
      [EXT_X11_BUSY] = {"busy", "a key or a button is held, or a menu or a lock screen has the keyboard"},
  };
  return refuse(sink, said[status].code, said[status].message);
}

static ext_pledge_status capture(struct sink *sink, ext_x11 *x, const ext_x11_window *window, yyjson_val *request, int64_t within_ms) {
  ext_x11_image image;
  uint8_t *png = NULL;
  size_t size = 0, most = (size_t)integer(request, "max_bytes");
  char at[40];
  struct timespec now;
  struct tm utc;
  ext_x11_status status = ext_x11_capture(x, window, integer(request, "max_pixels"), within_ms, &image);
  if (status) return refuse_x11(sink, status);
  clock_gettime(CLOCK_REALTIME, &now);
  gmtime_r(&now.tv_sec, &utc);
  size_t n = strftime(at, sizeof at, "%Y-%m-%dT%H:%M:%S", &utc);
  snprintf(at + n, sizeof at - n, ".%03ldZ", now.tv_nsec / 1000000);
  int failed = guest_png(image.pixels, image.width, image.height, most < MAX_PNG_BYTES ? most : MAX_PNG_BYTES, &png, &size);
  free(image.pixels);
  if (failed) return refuse_x11(sink, failed == IMAGE_TOO_LARGE ? EXT_X11_LIMIT : EXT_X11_UNAVAILABLE);
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *out = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, out);
  yyjson_mut_obj_add_str(doc, out, "format", "image/png");
  yyjson_mut_obj_add_int(doc, out, "width", image.width);
  yyjson_mut_obj_add_int(doc, out, "height", image.height);
  add_bytes(doc, out, "data", png, size);
  yyjson_mut_obj_add_str(doc, out, "captured_at", at);
  free(png);
  return reply_doc(sink, doc);
}

static ext_pledge_status input(struct sink *sink, ext_x11 *x, const ext_x11_window *window, yyjson_val *request, int64_t within_ms) {
  static const char *const kinds[] = {[EXT_X11_MOVE] = "pointer-move", [EXT_X11_CLICK] = "pointer-click", [EXT_X11_DRAG] = "pointer-drag",
                                      [EXT_X11_SCROLL] = "pointer-scroll", [EXT_X11_TEXT] = "keyboard-text", [EXT_X11_KEY] = "keyboard-key"};
  yyjson_val *in = yyjson_obj_get(request, "input"), *point = yyjson_obj_get(in, "point"), *end = yyjson_obj_get(in, "end"), *item;
  const char *button = text(in, "button");
  ext_x11_input what = {.x = integer(point, "x"), .y = integer(point, "y"), .end_x = integer(end, "x"), .end_y = integer(end, "y"),
                        .delta_x = integer(in, "delta_x"), .delta_y = integer(in, "delta_y"), .text = text(in, "text"), .key = text(in, "key")};
  while (strcmp(kinds[what.kind], text(in, "kind"))) what.kind++; /* the rules know no other */
  if (button && *button) what.button = *button == 'r' ? EXT_X11_RIGHT : *button == 'm' ? EXT_X11_MIDDLE : EXT_X11_LEFT;
  size_t i, n;
  yyjson_arr_foreach(yyjson_obj_get(in, "modifiers"), i, n, item) {
    const char *name = yyjson_get_str(item);
    what.modifiers |= !strcmp(name, "shift") ? EXT_X11_SHIFT : !strcmp(name, "control") ? EXT_X11_CONTROL : !strcmp(name, "alt") ? EXT_X11_ALT : EXT_X11_COMMAND;
  }
  ext_x11_status status = ext_x11_send(x, window, &what, within_ms);
  return status ? refuse_x11(sink, status) : reply(sink, false, "{}", 2);
}

/* Whether the look has the target, of the same process. */
static bool listed(yyjson_doc *seen, yyjson_val *target) {
  size_t i, n;
  yyjson_val *window;
  yyjson_arr_foreach(yyjson_obj_get(yyjson_doc_get_root(seen), "windows"), i, n, window) {
    if (yyjson_equals(yyjson_obj_get(window, "id"), yyjson_obj_get(target, "id")))
      return integer(window, "pid") == integer(target, "pid") &&
             yyjson_equals(yyjson_obj_get(window, "process_start_id"), yyjson_obj_get(target, "process_start_id"));
  }
  return false;
}

static ext_pledge_status control(struct sink *sink, const char *operation, yyjson_val *request, int64_t within_ms) {
  yyjson_val *target = yyjson_obj_get(request, "target"), *bounds = yyjson_obj_get(target, "bounds");
  const char *code;
  char message[256];
  int64_t asked = yyjson_get_sint(yyjson_obj_get(request, "timeout_ms"));
  if (asked < within_ms) within_ms = asked;
  yyjson_doc *seen = look(within_ms, &code, message);
  if (!seen) return refuse(sink, code, message);
  bool found = listed(seen, target);
  yyjson_doc_free(seen);
  if (!found) return refuse_x11(sink, EXT_X11_STALE);
  ext_x11 *x;
  ext_x11_status status = ext_x11_open(NULL, &x);
  if (status) return refuse_x11(sink, status);
  ext_x11_window window = {text(target, "id"), text(target, "process_start_id"), integer(target, "pid"),
                           integer(bounds, "x"), integer(bounds, "y"), integer(bounds, "width"), integer(bounds, "height")};
  ext_pledge_status sent = !strcmp(operation, "capture") ? capture(sink, x, &window, request, within_ms) : input(sink, x, &window, request, within_ms);
  ext_x11_close(x);
  return sent;
}

static ext_pledge_status handle(void *user, void *call_user, const uint8_t *request, size_t length, uint32_t remaining,
                                ext_pledge_guest_emit emit, void *to) {
  struct sink sink = {emit, to};
  (void)user, (void)call_user;
  yyjson_doc *doc = yyjson_read((const char *)request, length, 0);
  yyjson_val *root = yyjson_doc_get_root(doc), *payload = yyjson_obj_get(root, "payload");
  const char *contract = text(yyjson_obj_get(root, "contract"), "name"), *operation = text(root, "operation"), *problem;
  size_t size = 0;
  char *asked = yyjson_val_write(payload, 0, &size), *answer = NULL;
  int64_t within_ms = remaining > 20 ? remaining - 10 : remaining; /* what is left after this process's own part */
  ext_pledge_status status;
  if (!asked) {
    status = EXT_PLEDGE_INVALID;
  } else if (!strcmp(contract, "ext.system.surface")) {
    int code = ext_pledge_surface_check_request(contract, operation, asked, size, 0, NULL, &problem);
    status = code ? refuse(&sink, ext_pledge_surface_code_name(code), problem) : control(&sink, operation, payload, within_ms);
  } else {
    int code = ext_pledge_surface_user_call(desktop, contract, operation, asked, size, within_ms, &answer, &size);
    status = code ? refuse(&sink, ext_pledge_surface_code_name(code), answer ? answer : "") : reply(&sink, false, answer, size);
    ext_pledge_free(answer);
  }
  free(asked);
  yyjson_doc_free(doc);
  return status;
}

int main(int argc, char **argv) {
  static const struct guest_contract contracts[] = {
      {"ext.system.surface", "?capture input", NULL, 0},
      {"ext.system.surface.desktop", "?attach ?describe ?windows ?wait ?detach", NULL, 0},
  };
  if (argc == 2 && !strcmp(argv[1], "licenses")) return fputs(guest_licenses, stdout) < 0;
  if (argc != 2 || strcmp(argv[1], "run")) {
    fprintf(stderr, "usage: surface-linux run|licenses\n");
    return 2;
  }
  ext_pledge_surface_user_options options = {.struct_size = sizeof options, .observe = observe};
  if (ext_pledge_surface_user_create(&options, &desktop)) return 1;
  int failed = guest_serve(&(struct guest){"system.surface.linux", "1.0.0", contracts, 2, 3600000, handle, NULL});
  ext_pledge_surface_user_destroy(desktop);
  return failed;
}

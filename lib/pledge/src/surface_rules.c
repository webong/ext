/* The rules of the four contracts, held to tests/fixtures/system. */
#include "surface_rules.h"

#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static const char *const code_names[] = {"ok",          "invalid", "stale",       "limit",    "denied",
                                         "unsupported", "timeout", "unavailable", "canceled", "not_focused"};
#define CODES (sizeof code_names / sizeof *code_names)

const char *ext_pledge_surface_code_name(int code) {
  return code >= 0 && (size_t)code < CODES ? code_names[code] : code_names[EXT_PLEDGE_SURFACE_UNAVAILABLE];
}
int ext_pledge_surface_code_of(const char *word) {
  for (size_t i = 1; word && i < CODES; i++)
    if (!strcmp(word, code_names[i])) return (int)i;
  return EXT_PLEDGE_SURFACE_UNAVAILABLE;
}

int ext_pledge_surface_is_handle(const char *text) {
  if (!text || strlen(text) != EXT_PLEDGE_SURFACE_HANDLE_SIZE - 1) return 0;
  for (int i = 0; i < EXT_PLEDGE_SURFACE_HANDLE_SIZE - 1; i++) {
    char c = text[i];
    bool dash = i == 8 || i == 13 || i == 18 || i == 23;
    if (dash ? c != '-' : !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
  }
  return 1;
}

/* A string without a NUL inside, or NULL. */
static const char *string(yyjson_val *value) {
  const char *s = yyjson_get_str(value);
  return s && strlen(s) == yyjson_get_len(value) ? s : NULL;
}
static const char *text(yyjson_val *object, const char *key) { return string(yyjson_obj_get(object, key)); }

static bool in_range(yyjson_val *object, const char *key, int64_t low, int64_t high) {
  yyjson_val *value = yyjson_obj_get(object, key);
  if (!yyjson_is_int(value) || (yyjson_is_uint(value) && yyjson_get_uint(value) > INT64_MAX)) return false;
  return yyjson_get_sint(value) >= low && yyjson_get_sint(value) <= high;
}
static bool within(yyjson_val *object, const char *key, double low, double high) {
  yyjson_val *value = yyjson_obj_get(object, key);
  double n = yyjson_get_num(value);
  return yyjson_is_num(value) && isfinite(n) && n >= low && n <= high;
}

/* Whether word is one of names, a list with a space around each. */
static bool one_of(const char *word, const char *names) {
  char want[64];
  int n = word ? snprintf(want, sizeof want, " %s ", word) : 0;
  return n > 2 && (size_t)n < sizeof want && !strchr(word, ' ') && strstr(names, want);
}
/* Every key is one of names, once. */
static bool only(yyjson_val *object, const char *names) {
  size_t i, n, j, m;
  yyjson_val *key, *value, *other, *ignored;
  if (yyjson_obj_size(object) > 64) return false;
  yyjson_obj_foreach(object, i, n, key, value) {
    if (!one_of(string(key), names)) return false;
    yyjson_obj_foreach(object, j, m, other, ignored) if (j > i && yyjson_equals(key, other)) return false;
  }
  return true;
}
/* Strings, each once. */
static bool unique(yyjson_val *list) {
  size_t i, j, n, m;
  yyjson_val *a, *b;
  yyjson_arr_foreach(list, i, n, a) {
    if (!string(a)) return false;
    yyjson_arr_foreach(list, j, m, b) if (j > i && yyjson_equals(a, b)) return false;
  }
  return true;
}
/* Absent, or a boolean. */
static bool flag(yyjson_val *object, const char *key) {
  yyjson_val *value = yyjson_obj_get(object, key);
  return !value || yyjson_is_bool(value);
}

bool ext_surface_bounds(yyjson_val *b) {
  return in_range(b, "x", INT32_MIN, INT32_MAX) && in_range(b, "y", INT32_MIN, INT32_MAX) &&
         in_range(b, "width", 1, INT32_MAX) && in_range(b, "height", 1, INT32_MAX);
}

static bool process_start(yyjson_val *object, bool required) {
  yyjson_val *id = yyjson_obj_get(object, "process_start_id");
  if (!id) return !required;
  return string(id) && yyjson_get_len(id) <= EXT_PLEDGE_SURFACE_MAX_PROCESS_START_ID_BYTES && (!required || yyjson_get_len(id));
}

static bool env_name(yyjson_val *value) {
  const char *s = string(value);
  size_t n = yyjson_get_len(value);
  if (!s || !n || n > EXT_PLEDGE_SURFACE_MAX_ENV_NAME_BYTES) return false;
  for (size_t i = 0; i < n; i++)
    if (!(s[i] == '_' || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= 'a' && s[i] <= 'z') || (i && s[i] >= '0' && s[i] <= '9')))
      return false;
  return true;
}

static const char *check_create(yyjson_val *p) {
  if (!in_range(p, "width", 1, EXT_PLEDGE_SURFACE_MAX_POINTS) || !in_range(p, "height", 1, EXT_PLEDGE_SURFACE_MAX_POINTS))
    return "the size is out of range";
  return within(p, "scale", 1, EXT_PLEDGE_SURFACE_MAX_SCALE) ? NULL : "the scale is out of range";
}

/* values are looked up one by one, so names bounds them. */
static const char *check_values(yyjson_val *values) {
  size_t i, n;
  yyjson_val *key, *value;
  if (!yyjson_is_obj(values) || yyjson_obj_size(values) > EXT_PLEDGE_SURFACE_MAX_ENV_NAMES)
    return "values must be an object of at most 256 variables";
  yyjson_obj_foreach(values, i, n, key, value) if (!env_name(key) || !string(value))
    return "values must give each variable as text";
  return NULL;
}

static const char *check_launch(yyjson_val *p) {
  yyjson_val *argv = yyjson_obj_get(p, "argv"), *names = yyjson_obj_get(p, "environment"), *item;
  size_t i, n;
  if (yyjson_arr_size(argv) < 1 || yyjson_arr_size(argv) > EXT_PLEDGE_SURFACE_MAX_ARGS)
    return "launch needs a program and at most 256 arguments";
  yyjson_arr_foreach(argv, i, n, item) {
    const char *s = string(item);
    if (!s || strlen(s) > EXT_PLEDGE_SURFACE_MAX_ARG_BYTES || (!i && !*s)) return "an argument is empty, too long or not text";
  }
  if (!yyjson_is_arr(names) || yyjson_arr_size(names) > EXT_PLEDGE_SURFACE_MAX_ENV_NAMES || !unique(names))
    return "environment must list at most 256 names, each once";
  yyjson_arr_foreach(names, i, n, item) if (!env_name(item)) return "environment must list names without values";
  return NULL;
}

#define EVENT_KINDS " window-opened window-closed window-moved window-focused damage "
static const char *check_wait(yyjson_val *p) {
  yyjson_val *kinds = yyjson_obj_get(p, "events"), *item, *after = yyjson_obj_get(p, "after");
  size_t i, n;
  if (after && (!string(after) || yyjson_get_len(after) > EXT_PLEDGE_SURFACE_MAX_CURSOR_BYTES))
    return "the cursor must be text of at most 256 bytes";
  if (yyjson_arr_size(kinds) < 1 || yyjson_arr_size(kinds) > 5 || !unique(kinds))
    return "wait needs the event kinds it wants, each once";
  yyjson_arr_foreach(kinds, i, n, item) if (!one_of(string(item), EVENT_KINDS)) return "an event kind is unknown";
  return in_range(p, "limit", 1, EXT_PLEDGE_SURFACE_MAX_EVENTS) ? NULL : "the limit must be from 1 to 256";
}

static bool point(yyjson_val *input, const char *key) {
  yyjson_val *at = yyjson_obj_get(input, key);
  return yyjson_is_obj(at) && only(at, " x y ") && in_range(at, "x", 0, INT32_MAX) && in_range(at, "y", 0, INT32_MAX);
}

static const char *check_input_event(yyjson_val *p) {
  yyjson_val *input = yyjson_obj_get(p, "input"), *item;
  const char *kind = text(input, "kind");
  size_t i, n;
  if (!in_range(p, "max_text_runes", 1, 1000000)) return "max_text_runes must be from 1 to 1000000";
  if (!kind || !only(input, " kind point end button delta_x delta_y text key modifiers ")) return "the input is unknown";
  if (!strncmp(kind, "pointer-", 8) && !point(input, "point")) return "pointer input needs a point";
  if (!strcmp(kind, "pointer-move")) return NULL;
  if (!strcmp(kind, "pointer-click")) {
    yyjson_val *button = yyjson_obj_get(input, "button");
    return !button || yyjson_equals_str(button, "") || one_of(string(button), " left right middle ") ? NULL : "the button is unknown";
  }
  if (!strcmp(kind, "pointer-drag")) return point(input, "end") ? NULL : "a drag needs its end";
  if (!strcmp(kind, "pointer-scroll")) {
    for (int axis = 0; axis < 2; axis++) {
      const char *key = axis ? "delta_y" : "delta_x";
      if (yyjson_obj_get(input, key) && !in_range(input, key, -1000000, 1000000)) return "a scroll delta is out of range";
    }
    return NULL;
  }
  if (!strcmp(kind, "keyboard-text")) {
    const char *s = text(input, "text");
    int64_t runes = 0;
    for (const char *c = s; c && *c; c++) runes += (*c & 0xc0) != 0x80;
    return runes && runes <= yyjson_get_sint(yyjson_obj_get(p, "max_text_runes")) ? NULL : "the text is empty or too long";
  }
  if (!strcmp(kind, "keyboard-key")) {
    yyjson_val *modifiers = yyjson_obj_get(input, "modifiers");
    const char *key = text(input, "key");
    if (!key || !key[strspn(key, " \t\r\n")]) return "the key is empty";
    if (modifiers && !yyjson_is_null(modifiers) &&
        (!yyjson_is_arr(modifiers) || yyjson_arr_size(modifiers) > 4 || !unique(modifiers)))
      return "modifiers must be a list, each once";
    yyjson_arr_foreach(modifiers, i, n, item) if (!one_of(string(item), " command control alt shift ")) return "a modifier is unknown";
    return NULL;
  }
  return "the input kind is unknown";
}

static const char *check_input(yyjson_val *p) {
  return ext_pledge_surface_is_handle(text(p, "capture")) ? check_input_event(p) : "input needs the window's latest capture";
}

/* A window as a list gave it, without the handle a desktop adds. */
static const char *check_target(yyjson_val *p) {
  yyjson_val *target = yyjson_obj_get(p, "target");
  const char *id = text(target, "id");
  if (!yyjson_is_obj(target) || !only(target, " id pid process_start_id bounds on_screen ") || !id || strncmp(id, "window:", 7) || !id[7] ||
      !in_range(target, "pid", 1, INT32_MAX) || !process_start(target, true) || !ext_surface_bounds(yyjson_obj_get(target, "bounds")) ||
      !flag(target, "on_screen"))
    return "the target must be a window's record, with its process and bounds";
  return NULL;
}
static const char *check_target_capture(yyjson_val *p) {
  if (!in_range(p, "max_pixels", 1, 268435456) || !in_range(p, "max_bytes", 1, 1 << 30)) return "a capture limit is out of range";
  return check_target(p);
}
static const char *check_target_input(yyjson_val *p) {
  const char *why = check_target(p);
  return why ? why : check_input_event(p);
}

/* The name of an attribute or an action: no NUL and no Unicode line break. */
static bool ax_name(yyjson_val *object, const char *key) {
  const char *s = text(object, key);
  return s && !strncmp(s, "AX", 2) && strlen(s) <= 128 && !strpbrk(s, "\n\v\f\r") && !strstr(s, "\xc2\x85") &&
         !strstr(s, "\xe2\x80\xa8") && !strstr(s, "\xe2\x80\xa9");
}
static const char *check_ax_value(yyjson_val *v) {
  static const char *const bad = "the value is not one of the contract's";
  const char *kind = text(v, "kind");
  if (!kind) return bad;
  if (!strcmp(kind, "string")) return only(v, " kind value ") && yyjson_is_str(yyjson_obj_get(v, "value")) &&
                                              yyjson_get_len(yyjson_obj_get(v, "value")) <= 1 << 20 ? NULL : bad;
  if (!strcmp(kind, "boolean")) return only(v, " kind value ") && yyjson_is_bool(yyjson_obj_get(v, "value")) ? NULL : bad;
  if (!strcmp(kind, "number")) return only(v, " kind value ") && within(v, "value", -INFINITY, INFINITY) ? NULL : bad;
  if (!strcmp(kind, "point")) return only(v, " kind x y ") && within(v, "x", -1000000, 1000000) && within(v, "y", -1000000, 1000000) ? NULL : bad;
  if (!strcmp(kind, "size"))
    return only(v, " kind width height ") && within(v, "width", 0, 100000) && within(v, "height", 0, 100000) &&
                   yyjson_get_num(yyjson_obj_get(v, "width")) > 0 && yyjson_get_num(yyjson_obj_get(v, "height")) > 0 ? NULL : bad;
  if (!strcmp(kind, "range"))
    return only(v, " kind location length ") && in_range(v, "location", 0, 1000000) && in_range(v, "length", 0, 1000000) &&
                   yyjson_get_sint(yyjson_obj_get(v, "location")) + yyjson_get_sint(yyjson_obj_get(v, "length")) <= 1000000 ? NULL : bad;
  return bad;
}

static const char *check_open(yyjson_val *p) {
  yyjson_val *kinds = yyjson_obj_get(p, "kinds");
  if (yyjson_arr_size(kinds) != 1 || !yyjson_equals_str(yyjson_arr_get(kinds, 0), "video")) return "a desktop offers only video";
  return in_range(p, "durationMs", 1, 300000) ? NULL : "the duration is out of range";
}
static const char *check_discover(yyjson_val *p) {
  if (!in_range(p, "pid", 1, INT32_MAX)) return "the PID is out of range";
  if (!in_range(p, "limit", 1, 256)) return "the limit must be from 1 to 256";
  return flag(p, "include_titles") ? NULL : "include_titles must be a boolean";
}
static const char *check_windows(yyjson_val *p) {
  return in_range(p, "limit", 1, EXT_PLEDGE_SURFACE_MAX_WINDOWS) ? NULL : "the limit must be from 1 to 256";
}
static const char *check_capture(yyjson_val *p) {
  return in_range(p, "max_pixels", 1, 268435456) && in_range(p, "max_bytes", 1, 16777216) ? NULL : "a capture limit is out of range";
}
static const char *check_ax_observe(yyjson_val *p) {
  if (!in_range(p, "max_elements", 1, 512) || !in_range(p, "max_depth", 1, 64)) return "an accessibility limit is out of range";
  return flag(p, "include_text") ? NULL : "include_text must be a boolean";
}
static const char *check_ax_read(yyjson_val *p) {
  if (!ext_pledge_surface_is_handle(text(p, "element"))) return "an element must be a lowercase UUID";
  return ax_name(p, "attribute") ? NULL : "the attribute is not an accessibility name";
}
static const char *check_ax_set(yyjson_val *p) {
  const char *why = check_ax_read(p);
  return why ? why : check_ax_value(yyjson_obj_get(p, "value"));
}
static const char *check_ax_perform(yyjson_val *p) {
  if (!ext_pledge_surface_is_handle(text(p, "element"))) return "an element must be a lowercase UUID";
  return ax_name(p, "action") ? NULL : "the action is not an accessibility name";
}

/* What each operation takes, and the field that says where it goes. */
static const struct rule {
  const char *contract, *operation, *fields, *handle;
  int64_t max_timeout; /* 0 takes no timeout_ms */
  const char *(*check)(yyjson_val *);
} rules[] = {
    {DESKTOP_CONTRACT, "create", " width height scale timeout_ms ", NULL, EXT_PLEDGE_SURFACE_MAX_CREATE_TIMEOUT_MS, check_create},
    {DESKTOP_CONTRACT, "attach", " ", NULL, 0, NULL},
    {DESKTOP_CONTRACT, "describe", " desktop ", "desktop", 0, NULL},
    {DESKTOP_CONTRACT, "launch", " desktop argv environment timeout_ms ", "desktop", EXT_PLEDGE_SURFACE_MAX_TIMEOUT_MS, check_launch},
    {DESKTOP_CONTRACT, "windows", " desktop limit ", "desktop", 0, check_windows},
    {DESKTOP_CONTRACT, "wait", " desktop after events limit timeout_ms ", "desktop", EXT_PLEDGE_SURFACE_MAX_TIMEOUT_MS, check_wait},
    {DESKTOP_CONTRACT, "detach", " desktop ", "desktop", 0, NULL},
    {DESKTOP_CONTRACT, "destroy", " desktop ", "desktop", 0, NULL},
    {SESSION_CONTRACT, "discover", " pid limit include_titles ", NULL, 0, check_discover},
    {SESSION_CONTRACT, "bind", " window ", "window", 0, NULL},
    {SESSION_CONTRACT, "describe", " window ", "window", 0, NULL},
    {SESSION_CONTRACT, "capture", " window max_pixels max_bytes timeout_ms ", "window", EXT_PLEDGE_SURFACE_MAX_TIMEOUT_MS, check_capture},
    {SESSION_CONTRACT, "input", " window capture input max_text_runes timeout_ms ", "window", EXT_PLEDGE_SURFACE_MAX_TIMEOUT_MS, check_input},
    {SESSION_CONTRACT, "ax-observe", " window max_elements max_depth include_text timeout_ms ", "window", EXT_PLEDGE_SURFACE_MAX_TIMEOUT_MS, check_ax_observe},
    {SESSION_CONTRACT, "ax-read", " window element attribute ", "window", 0, check_ax_read},
    {SESSION_CONTRACT, "ax-set", " window element attribute value ", "window", 0, check_ax_set},
    {SESSION_CONTRACT, "ax-perform", " window element action ", "window", 0, check_ax_perform},
    {SESSION_CONTRACT, "activate", " window ", "window", 0, NULL},
    {SESSION_CONTRACT, "close", " window ", "window", 0, NULL},
    {CONTROL_CONTRACT, "capture", " target max_pixels max_bytes timeout_ms ", NULL, 3600000, check_target_capture},
    {CONTROL_CONTRACT, "input", " target input max_text_runes timeout_ms ", NULL, 3600000, check_target_input},
    {MEDIA_CONTRACT, "endpoints", " ", NULL, 0, NULL},
    {MEDIA_CONTRACT, "open", " endpoint kinds durationMs ", "endpoint", 0, check_open},
    {MEDIA_CONTRACT, "read", " session ", "session", 0, NULL},
    {MEDIA_CONTRACT, "stop", " session ", "session", 0, NULL},
};

static int invalid(const char **why, const char *reason) {
  *why = reason;
  return EXT_PLEDGE_SURFACE_INVALID;
}

int ext_surface_request(const char *contract, const char *operation, yyjson_val *p, uint32_t flags,
                          const char **handle, const char **why) {
  const struct rule *rule = NULL;
  *handle = NULL;
  *why = NULL;
  for (size_t i = 0; contract && operation && i < sizeof rules / sizeof *rules; i++)
    if (!strcmp(rules[i].contract, contract) && !strcmp(rules[i].operation, operation)) rule = &rules[i];
  if (!rule) {
    *why = "the operation is unknown";
    return EXT_PLEDGE_SURFACE_UNSUPPORTED;
  }
  bool values = flags & EXT_PLEDGE_SURFACE_FROM_VM_HOST && rule->check == check_launch && yyjson_obj_get(p, "values");
  if (!yyjson_is_obj(p)) return invalid(why, "the request must be an object");
  if (!only(p, values ? " desktop argv environment timeout_ms values " : rule->fields))
    return invalid(why, "the request has a field the contract does not define");
  if (rule->handle && !ext_pledge_surface_is_handle(*handle = text(p, rule->handle))) {
    *handle = NULL;
    return invalid(why, "a handle must be a lowercase UUID");
  }
  if (rule->max_timeout && !in_range(p, "timeout_ms", 1, rule->max_timeout)) return invalid(why, "the timeout is out of range");
  const char *reason = rule->check ? rule->check(p) : NULL;
  if (!reason && values) reason = check_values(yyjson_obj_get(p, "values"));
  return reason ? invalid(why, reason) : EXT_PLEDGE_SURFACE_OK;
}

/* Answers. A field the contract does not define is left alone here: a later guest may add one. */

/* Whether an earlier item of list has the same text under key. */
static bool repeated(yyjson_val *list, size_t index, const char *key) {
  size_t i, n;
  yyjson_val *item, *mine = yyjson_obj_get(yyjson_arr_get(list, index), key);
  yyjson_arr_foreach(list, i, n, item) {
    if (i == index) return false;
    if (yyjson_equals(yyjson_obj_get(item, key), mine)) return true;
  }
  return false;
}

static const char *check_displays(yyjson_val *list) {
  size_t i, n;
  yyjson_val *display;
  int primary = 0;
  if (yyjson_arr_size(list) < 1 || yyjson_arr_size(list) > EXT_PLEDGE_SURFACE_MAX_DISPLAYS) return "a desktop has from 1 to 16 displays";
  yyjson_arr_foreach(list, i, n, display) {
    const char *id = text(display, "id");
    if (!id || !*id || !ext_surface_bounds(yyjson_obj_get(display, "bounds")) || !flag(display, "primary") ||
        (yyjson_obj_get(display, "scale") && !within(display, "scale", 0, INFINITY)))
      return "a display needs an id, bounds and a scale";
    if (repeated(list, i, "id")) return "display ids must be unique";
    primary += yyjson_is_true(yyjson_obj_get(display, "primary"));
  }
  return primary == 1 ? NULL : "a desktop has one primary display";
}

static const char *check_features(yyjson_val *f) {
  static const char *const names[] = {"capture", "pointer", "keyboard", "accessibility"};
  yyjson_val *kinds = yyjson_obj_get(f, "input_kinds"), *item;
  size_t i, n;
  for (i = 0; i < 4; i++)
    if (!one_of(text(f, names[i]), " available denied unsupported ")) return "a feature's status is unknown";
  if (!kinds || yyjson_is_null(kinds)) return NULL;
  if (!yyjson_is_arr(kinds) || yyjson_arr_size(kinds) > 6 || !unique(kinds)) return "input kinds must be a list, each once";
  yyjson_arr_foreach(kinds, i, n, item) {
    bool pointer = one_of(string(item), " pointer-move pointer-click pointer-drag pointer-scroll ");
    if (!pointer && !one_of(string(item), " keyboard-text keyboard-key ")) return "an input kind is unknown";
    if (!strcmp(text(f, pointer ? "pointer" : "keyboard"), "unsupported")) return "an input kind needs its feature";
  }
  return NULL;
}

static const char *check_window_list(yyjson_val *request, yyjson_val *list) {
  size_t i, n;
  yyjson_val *window;
  if (!yyjson_is_arr(list) || (int64_t)yyjson_arr_size(list) > yyjson_get_sint(yyjson_obj_get(request, "limit")))
    return "windows must be a list no longer than the limit";
  yyjson_arr_foreach(list, i, n, window) {
    const char *id = text(window, "id");
    if (!ext_pledge_surface_is_handle(text(window, "window")) || !id || strncmp(id, "window:", 7) || !id[7] ||
        !in_range(window, "pid", 1, INT32_MAX) || !process_start(window, false) || !ext_surface_bounds(yyjson_obj_get(window, "bounds")) ||
        !flag(window, "on_screen"))
      return "a window needs its handle, id, process and bounds";
    if (repeated(list, i, "window") || repeated(list, i, "id")) return "windows must be unique";
  }
  return NULL;
}

static const char *check_event(yyjson_val *request, yyjson_val *event) {
  const char *kind = text(event, "kind");
  yyjson_val *window = yyjson_obj_get(event, "window"), *place = yyjson_obj_get(event, "bounds"),
             *regions = yyjson_obj_get(event, "regions"), *item;
  size_t i, n;
  bool asked = false;
  yyjson_arr_foreach(yyjson_obj_get(request, "events"), i, n, item) asked |= kind && yyjson_equals_str(item, kind);
  if (!asked) return "an event of a kind that was not asked for";
  if (!strcmp(kind, "damage")) {
    if (window || place || yyjson_arr_size(regions) < 1 || yyjson_arr_size(regions) > EXT_PLEDGE_SURFACE_MAX_REGIONS)
      return "damage carries only a list of regions";
    yyjson_arr_foreach(regions, i, n, item) if (!ext_surface_bounds(item)) return "a region must have a size";
    return NULL;
  }
  if (yyjson_arr_size(regions) || !ext_pledge_surface_is_handle(string(window))) return "a window's event names the window and carries no regions";
  if (!strcmp(kind, "window-opened") || !strcmp(kind, "window-moved")) return ext_surface_bounds(place) ? NULL : "the event needs the window's bounds";
  return place ? "the event carries no bounds" : NULL;
}

static const char *check_answer(const char *operation, yyjson_val *request, yyjson_val *r) {
  size_t i, n;
  yyjson_val *item, *list;
  if (!yyjson_is_obj(r)) return "the answer must be an object";
  if (!strcmp(operation, "destroy") || !strcmp(operation, "detach")) return NULL;
  if (!strcmp(operation, "windows")) return check_window_list(request, yyjson_obj_get(r, "windows"));
  if (!strcmp(operation, "launch"))
    return in_range(r, "pid", 1, INT32_MAX) && process_start(r, true) ? NULL : "a launch answers with its process";
  if (!strcmp(operation, "wait")) {
    const char *cursor = text(r, "cursor");
    if (!cursor || !*cursor || strlen(cursor) > EXT_PLEDGE_SURFACE_MAX_CURSOR_BYTES || !flag(r, "dropped")) return "wait answers with a cursor";
    list = yyjson_obj_get(r, "events");
    if (!yyjson_is_arr(list) || (int64_t)yyjson_arr_size(list) > yyjson_get_sint(yyjson_obj_get(request, "limit")))
      return "events must be a list no longer than the limit";
    yyjson_arr_foreach(list, i, n, item) {
      const char *why = check_event(request, item);
      if (why) return why;
    }
    return NULL;
  }
  if (!strcmp(operation, "attach")) {
    if (!ext_pledge_surface_is_handle(text(r, "desktop"))) return "a handle must be a lowercase UUID";
    if (yyjson_obj_get(r, "boundary")) return "nothing separates the user's own desktop, so it has no boundary";
  } else if (!strcmp(operation, "create")) {
    if (!ext_pledge_surface_is_handle(text(r, "desktop"))) return "a handle must be a lowercase UUID";
    if (!one_of(text(r, "boundary"), " in-process process confined runtime container kernel ")) return "the boundary is unknown";
  } else if (!one_of(text(r, "state"), " running ended ")) {
    return "the state is unknown";
  }
  const char *why = check_displays(yyjson_obj_get(r, "displays"));
  return why ? why : check_features(yyjson_obj_get(r, "features"));
}

int ext_surface_response(const char *operation, yyjson_val *request, yyjson_val *response, const char **why) {
  const char *handle;
  int code = ext_surface_request(DESKTOP_CONTRACT, operation, request, EXT_PLEDGE_SURFACE_FROM_VM_HOST, &handle, why);
  if (code) return code;
  const char *reason = check_answer(operation, request, response);
  return reason ? invalid(why, reason) : EXT_PLEDGE_SURFACE_OK;
}

int ext_pledge_surface_check_request(const char *contract, const char *operation, const char *request, size_t len,
                              uint32_t flags, char handle[EXT_PLEDGE_SURFACE_HANDLE_SIZE], const char **why) {
  const char *named, *ignored;
  if (handle) *handle = 0;
  yyjson_doc *doc = request ? yyjson_read(request, len, 0) : NULL;
  int code = ext_surface_request(contract, operation, yyjson_doc_get_root(doc), flags, &named, why ? why : &ignored);
  if (!code && handle && named) memcpy(handle, named, EXT_PLEDGE_SURFACE_HANDLE_SIZE);
  yyjson_doc_free(doc);
  return code;
}

int ext_pledge_surface_check_response(const char *contract, const char *operation, const char *request, size_t request_len,
                               const char *response, size_t response_len, const char **why) {
  const char *ignored;
  if (!why) why = &ignored;
  if (!contract || strcmp(contract, DESKTOP_CONTRACT)) {
    *why = "this contract's answers are not checked here";
    return EXT_PLEDGE_SURFACE_UNSUPPORTED;
  }
  yyjson_doc *asked = request ? yyjson_read(request, request_len, 0) : NULL;
  yyjson_doc *answer = response ? yyjson_read(response, response_len, 0) : NULL;
  int code = ext_surface_response(operation, yyjson_doc_get_root(asked), yyjson_doc_get_root(answer), why);
  yyjson_doc_free(asked);
  yyjson_doc_free(answer);
  return code;
}

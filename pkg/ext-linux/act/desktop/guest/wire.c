#include "guest.h"

#include <stdio.h>
#include <string.h>

bool wire_from_vm_host;
const char *const wire_events[5] = {"window-opened", "window-closed", "window-moved", "window-focused", "damage"};

void handle_write(char out[HANDLE_SIZE], uint64_t prefix, unsigned kind, uint64_t id) {
  snprintf(out, HANDLE_SIZE, "%08x-%04x-%04x-%04x-%012llx", (unsigned)(prefix >> 32), (unsigned)(prefix >> 16) & 0xffff,
           (unsigned)prefix & 0xffff, kind & 0xffff, (unsigned long long)id & 0xffffffffffffull);
}

bool handle_read(const char *text, uint64_t *prefix, unsigned *kind, uint64_t *id) {
  uint64_t half[2] = {0, 0};
  int digits = 0;
  if (!text || strlen(text) != 36) return false;
  for (int i = 0; i < 36; i++) {
    char c = text[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (c != '-') return false;
      continue;
    }
    int value = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
    if (value < 0) return false;
    half[digits / 16] = half[digits / 16] << 4 | (unsigned)value;
    digits++;
  }
  *prefix = half[0];
  *kind = (unsigned)(half[1] >> 48);
  *id = half[1] & 0xffffffffffffull;
  return true;
}

/* A string without a NUL inside, or NULL. */
static const char *text(yyjson_val *object, const char *key) {
  yyjson_val *value = yyjson_obj_get(object, key);
  const char *s = yyjson_get_str(value);
  return s && strlen(s) == yyjson_get_len(value) ? s : NULL;
}

static bool in_range(yyjson_val *object, const char *key, int64_t low, int64_t high) {
  yyjson_val *value = yyjson_obj_get(object, key);
  if (!yyjson_is_int(value) || (yyjson_is_uint(value) && yyjson_get_uint(value) > INT64_MAX)) return false;
  return yyjson_get_sint(value) >= low && yyjson_get_sint(value) <= high;
}

/* Every key is one of names, a list with spaces around each. */
static bool only(yyjson_val *object, const char *names) {
  yyjson_obj_iter iter = yyjson_obj_iter_with(object);
  yyjson_val *key;
  while ((key = yyjson_obj_iter_next(&iter))) {
    char want[64];
    int n = snprintf(want, sizeof want, " %s ", yyjson_get_str(key));
    if (n < 0 || (size_t)n >= sizeof want || !strstr(names, want)) return false;
  }
  return true;
}

static bool named(yyjson_val *object, const char *key, const char **handle) {
  uint64_t prefix, id;
  unsigned kind;
  *handle = text(object, key);
  return handle_read(*handle, &prefix, &kind, &id);
}

static bool env_name(yyjson_val *value) {
  const char *s = yyjson_get_str(value);
  size_t n = yyjson_get_len(value);
  if (!s || !n || n > 256) return false;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if (!(c == '_' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (i && c >= '0' && c <= '9'))) return false;
  }
  return true;
}

/* Strings, each once. */
static bool unique(yyjson_val *list) {
  size_t i, j, n, m;
  yyjson_val *a, *b;
  yyjson_arr_foreach(list, i, n, a) {
    if (!yyjson_is_str(a)) return false;
    yyjson_arr_foreach(list, j, m, b) if (j > i && yyjson_equals(a, b)) return false;
  }
  return true;
}

static const char *check_launch(yyjson_val *p) {
  yyjson_val *argv = yyjson_obj_get(p, "argv"), *names = yyjson_obj_get(p, "environment"), *item;
  size_t i, n;
  if (yyjson_arr_size(argv) < 1 || yyjson_arr_size(argv) > 256) return "launch needs a program and at most 256 arguments";
  yyjson_arr_foreach(argv, i, n, item) {
    const char *s = yyjson_get_str(item);
    if (!s || strlen(s) != yyjson_get_len(item) || strlen(s) > 32768 || (!i && !*s)) return "an argument is empty, too long or not text";
  }
  if (!yyjson_is_arr(names) || yyjson_arr_size(names) > 256 || !unique(names)) return "environment must list at most 256 names, each once";
  yyjson_arr_foreach(names, i, n, item) if (!env_name(item)) return "environment must list names without values";
  return NULL;
}

static const char *check_wait(yyjson_val *p) {
  yyjson_val *kinds = yyjson_obj_get(p, "events"), *item, *after = yyjson_obj_get(p, "after");
  size_t i, n;
  if (after && (!yyjson_is_str(after) || yyjson_get_len(after) > 256)) return "the cursor must be text of at most 256 bytes";
  if (yyjson_arr_size(kinds) < 1 || !unique(kinds)) return "wait needs the event kinds it wants, each once";
  yyjson_arr_foreach(kinds, i, n, item) {
    int k = 0;
    while (k < 5 && !yyjson_equals_str(item, wire_events[k])) k++;
    if (k == 5) return "an event kind is unknown";
  }
  return in_range(p, "limit", 1, 256) ? NULL : "the limit must be from 1 to 256";
}

static bool point(yyjson_val *input, const char *key) {
  yyjson_val *at = yyjson_obj_get(input, key);
  return yyjson_is_obj(at) && only(at, " x y ") && in_range(at, "x", 0, INT32_MAX) && in_range(at, "y", 0, INT32_MAX);
}

static bool one_of(yyjson_val *value, const char *names) {
  char want[32];
  const char *s = yyjson_get_str(value);
  int n = s ? snprintf(want, sizeof want, " %s ", s) : 0;
  return n > 2 && (size_t)n < sizeof want && !strchr(s, ' ') && strstr(names, want);
}

static const char *check_input(yyjson_val *p) {
  yyjson_val *input = yyjson_obj_get(p, "input"), *item;
  const char *kind = text(input, "kind"), *capture;
  size_t i, n;
  if (!named(p, "capture", &capture)) return "input needs the window's latest capture";
  if (!in_range(p, "max_text_runes", 1, 1000000)) return "max_text_runes must be from 1 to 1000000";
  if (!kind || !only(input, " kind point end button delta_x delta_y text key modifiers ")) return "the input is unknown";
  if (!strncmp(kind, "pointer-", 8) && !point(input, "point")) return "pointer input needs a point";
  if (!strcmp(kind, "pointer-move")) return NULL;
  if (!strcmp(kind, "pointer-click")) {
    yyjson_val *button = yyjson_obj_get(input, "button");
    return !button || yyjson_equals_str(button, "") || one_of(button, " left right middle ") ? NULL : "the button is unknown";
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
    if (modifiers && !yyjson_is_null(modifiers) && (!yyjson_is_arr(modifiers) || !unique(modifiers))) return "modifiers must be a list, each once";
    yyjson_arr_foreach(modifiers, i, n, item) if (!one_of(item, " command control alt shift ")) return "a modifier is unknown";
    return NULL;
  }
  return "the input kind is unknown";
}

/* The values of the variables a launch names, which only the provider that booted this VM sends. */
static const char *check_values(yyjson_val *values) {
  yyjson_obj_iter iter = yyjson_obj_iter_with(values);
  yyjson_val *key;
  if (!yyjson_is_obj(values) || yyjson_obj_size(values) > 256) return "values must be an object of at most 256 variables";
  while ((key = yyjson_obj_iter_next(&iter)))
    if (!env_name(key) || !text(values, yyjson_get_str(key))) return "values must give each variable as text";
  return NULL;
}

/* What each operation takes, and the field that names its desktop. */
static const struct {
  const char *contract, *operation, *fields, *handle;
  int64_t max_timeout; /* 0 takes no timeout_ms */
} rules[] = {
    {"ext.system.surface.desktop", "create", " width height scale timeout_ms ", NULL, 600000},
    {"ext.system.surface.desktop", "describe", " desktop ", "desktop", 0},
    {"ext.system.surface.desktop", "launch", " desktop argv environment timeout_ms ", "desktop", 30000},
    {"ext.system.surface.desktop", "windows", " desktop limit ", "desktop", 0},
    {"ext.system.surface.desktop", "wait", " desktop after events limit timeout_ms ", "desktop", 30000},
    {"ext.system.surface.desktop", "destroy", " desktop ", "desktop", 0},
    {"ext.system.surface.session", "discover", " pid limit ", NULL, 0},
    {"ext.system.surface.session", "bind", " window ", "window", 0},
    {"ext.system.surface.session", "describe", " window ", "window", 0},
    {"ext.system.surface.session", "capture", " window max_pixels max_bytes timeout_ms ", "window", 30000},
    {"ext.system.surface.session", "input", " window capture input max_text_runes timeout_ms ", "window", 30000},
    {"ext.system.surface.session", "close", " window ", "window", 0},
    {"ext.system.media", "endpoints", " ", NULL, 0},
    {"ext.system.media", "open", " endpoint kinds durationMs ", "endpoint", 0},
    {"ext.system.media", "read", " session ", "session", 0},
    {"ext.system.media", "stop", " session ", "session", 0},
};

const char *wire_check(const char *contract, const char *operation, yyjson_val *p, const char **handle) {
  *handle = NULL;
  for (size_t i = 0; i < sizeof rules / sizeof *rules; i++) {
    if (strcmp(rules[i].contract, contract) || strcmp(rules[i].operation, operation)) continue;
    yyjson_val *values = wire_from_vm_host && !strcmp(operation, "launch") ? yyjson_obj_get(p, "values") : NULL;
    if (values && check_values(values)) return check_values(values);
    if (!yyjson_is_obj(p) || !only(p, values ? " desktop argv environment timeout_ms values " : rules[i].fields)) return "the request has a field the contract does not define";
    if (rules[i].handle && !named(p, rules[i].handle, handle)) return "a handle must be a lowercase UUID";
    if (rules[i].max_timeout && !in_range(p, "timeout_ms", 1, rules[i].max_timeout)) return "the timeout is out of range";
    if (!strcmp(operation, "create")) {
      double scale = yyjson_get_num(yyjson_obj_get(p, "scale"));
      if (!in_range(p, "width", 1, EXT_DESKTOP_MAX_POINTS) || !in_range(p, "height", 1, EXT_DESKTOP_MAX_POINTS)) return "the size is out of range";
      return scale >= 1 && scale <= EXT_DESKTOP_MAX_SCALE ? NULL : "the scale is out of range";
    }
    if (!strcmp(operation, "launch")) return check_launch(p);
    if (!strcmp(operation, "wait")) return check_wait(p);
    if (!strcmp(operation, "input")) return check_input(p);
    if (!strcmp(operation, "discover") && !in_range(p, "pid", 1, INT32_MAX)) return "the PID is out of range";
    if (!strcmp(operation, "discover") || !strcmp(operation, "windows")) return in_range(p, "limit", 1, 256) ? NULL : "the limit must be from 1 to 256";
    if (!strcmp(operation, "capture"))
      return in_range(p, "max_pixels", 1, 268435456) && in_range(p, "max_bytes", 1, MAX_PNG_BYTES) ? NULL : "a capture limit is out of range";
    if (!strcmp(operation, "open")) {
      yyjson_val *kinds = yyjson_obj_get(p, "kinds");
      if (yyjson_arr_size(kinds) != 1 || !yyjson_equals_str(yyjson_arr_get(kinds, 0), "video")) return "a desktop offers only video";
      return in_range(p, "durationMs", 1, MEDIA_DURATION_MS) ? NULL : "the duration is out of range";
    }
    return NULL;
  }
  return "the operation is unknown";
}

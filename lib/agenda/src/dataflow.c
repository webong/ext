#include "dataflow.h"
#include "ext_agenda.h"

#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_RESOLVED_VALUE_BYTES (8u * 1024u * 1024u)

typedef struct {
  yyjson_val *step;
  const char *pointer;
  size_t pointer_len;
  bool from_output;
  bool required;
} binding;

static bool absent(yyjson_val *value) {
  return !value || yyjson_is_null(value);
}

static bool valid_pointer(const char *text, size_t len) {
  if (len && text[0] != '/') return false;
  for (size_t i = 0; i < len; ++i) {
    if (text[i] == '~' && (++i == len || (text[i] != '0' && text[i] != '1'))) return false;
  }
  return true;
}

static bool read_binding(yyjson_val *value, binding *spec) {
  if (!yyjson_is_obj(value)) return false;
  yyjson_val *source = yyjson_obj_get(value, "source");
  yyjson_val *pointer = yyjson_obj_get(value, "pointer");
  yyjson_val *required = yyjson_obj_get(value, "required");
  yyjson_val *step = yyjson_obj_get(value, "step");
  size_t known_fields = (source != NULL) + (pointer != NULL) + (required != NULL) + (step != NULL);
  if (known_fields != yyjson_obj_size(value)) return false;

  spec->from_output = yyjson_equals_str(source, "output");
  if (spec->from_output) {
    if (!yyjson_is_str(step) || !yyjson_get_len(step)) return false;
    spec->step = step;
  } else {
    if (!yyjson_equals_str(source, "context") || !absent(step)) return false;
    spec->step = NULL;
  }

  spec->pointer = absent(pointer) ? "" : yyjson_get_str(pointer);
  spec->pointer_len = absent(pointer) ? 0 : yyjson_get_len(pointer);
  if (!spec->pointer || !valid_pointer(spec->pointer, spec->pointer_len)) return false;
  if (!absent(required) && !yyjson_is_bool(required)) return false;
  spec->required = absent(required) || yyjson_get_bool(required);
  return true;
}

static bool dependency_contains(yyjson_val *depends_on, yyjson_val *step) {
  yyjson_val *dependency;
  size_t index, count;
  yyjson_arr_foreach(depends_on, index, count, dependency) {
    if (yyjson_equals_strn(dependency, yyjson_get_str(step), yyjson_get_len(step))) return true;
  }
  return false;
}

static int validate_map(yyjson_val *bindings, yyjson_val *depends_on, bool check_dependencies) {
  if (!yyjson_is_obj(bindings)) return EXT_AGENDA_INVALID;
  yyjson_val *key, *value;
  size_t index, count;
  yyjson_obj_foreach(bindings, index, count, key, value) {
    binding spec;
    size_t len = yyjson_get_len(key);
    if (!len || memchr(yyjson_get_str(key), 0, len) || !read_binding(value, &spec)) return EXT_AGENDA_INVALID;
    if (check_dependencies && spec.from_output && !dependency_contains(depends_on, spec.step)) return EXT_AGENDA_INVALID;
  }
  return EXT_AGENDA_OK;
}

int agenda_validate_bindings(yyjson_val *bindings, yyjson_val *depends_on) {
  return absent(bindings) ? EXT_AGENDA_OK : validate_map(bindings, depends_on, true);
}

static bool diagnostic(yyjson_mut_doc *doc, yyjson_mut_val *diagnostics, yyjson_val *key,
                       const binding *spec, const char *outcome) {
  yyjson_mut_val *entry = yyjson_mut_arr_add_obj(doc, diagnostics);
  return entry &&
         yyjson_mut_obj_add_strncpy(doc, entry, "input", yyjson_get_str(key), yyjson_get_len(key)) &&
         yyjson_mut_obj_add_str(doc, entry, "source", spec->from_output ? "output" : "context") &&
         yyjson_mut_obj_add_strncpy(doc, entry, "pointer", spec->pointer, spec->pointer_len) &&
         (!spec->from_output || yyjson_mut_obj_add_strncpy(doc, entry, "step", yyjson_get_str(spec->step), yyjson_get_len(spec->step))) &&
         yyjson_mut_obj_add_bool(doc, entry, "required", spec->required) &&
         yyjson_mut_obj_add_str(doc, entry, "outcome", outcome);
}

int agenda_resolve_bound(yyjson_val *bindings, yyjson_val *context,
                         yyjson_val *(*output_for)(const char *, size_t, void *), void *data,
                         yyjson_mut_doc *doc, yyjson_mut_val *output) {
  int status = absent(bindings) ? EXT_AGENDA_OK : validate_map(bindings, NULL, false);
  if (status) return status;

  yyjson_mut_val *resolved = yyjson_mut_obj(doc);
  yyjson_mut_val *diagnostics = yyjson_mut_obj_add_arr(doc, output, "diagnostics");
  if (!resolved || !diagnostics) return EXT_AGENDA_IO;
  size_t remaining = MAX_RESOLVED_VALUE_BYTES;
  yyjson_val *key, *value;
  size_t index, count;
  yyjson_obj_foreach(bindings, index, count, key, value) {
    binding spec;
    if (!read_binding(value, &spec)) return EXT_AGENDA_INVALID;
    yyjson_val *source = context;
    if (spec.from_output) source = output_for ? output_for(yyjson_get_str(spec.step), yyjson_get_len(spec.step), data) : NULL;
    yyjson_val *found = yyjson_ptr_getn(source, spec.pointer, spec.pointer_len);
    if (!diagnostic(doc, diagnostics, key, &spec, found ? "resolved" : spec.required ? "failed" : "omitted"))
      return EXT_AGENDA_IO;
    if (found) {
      /* Multiple bindings can select the same large subtree. Bound the
       * combined value size before allocating a copy for each binding. */
      size_t bytes;
      char *encoded = yyjson_val_write(found, 0, &bytes);
      if (!encoded) return EXT_AGENDA_IO;
      free(encoded);
      if (bytes > remaining) return EXT_AGENDA_TOO_LARGE;
      remaining -= bytes;
      yyjson_mut_val *name = yyjson_mut_strncpy(doc, yyjson_get_str(key), yyjson_get_len(key));
      if (!yyjson_mut_obj_add(resolved, name, yyjson_val_mut_copy(doc, found))) return EXT_AGENDA_IO;
    } else if (spec.required) {
      yyjson_mut_val *error = yyjson_mut_obj_add_obj(doc, output, "error");
      if (!error || !yyjson_mut_obj_add_str(doc, error, "code", "unresolved_required_input") ||
          !yyjson_mut_obj_add_strncpy(doc, error, "input", yyjson_get_str(key), yyjson_get_len(key)) ||
          !yyjson_mut_obj_add_null(doc, output, "input")) return EXT_AGENDA_IO;
      return EXT_AGENDA_OK;
    }
  }
  return yyjson_mut_obj_add_val(doc, output, "input", resolved) ? EXT_AGENDA_OK : EXT_AGENDA_IO;
}

static yyjson_val *output_lookup(const char *step, size_t len, void *data) {
  return yyjson_obj_getn(data, step, len);
}

int agenda_resolve_inputs(yyjson_val *input, yyjson_mut_doc *doc, yyjson_mut_val *output) {
  yyjson_val *bindings = yyjson_obj_get(input, "bindings");
  yyjson_val *context = yyjson_obj_get(input, "context");
  yyjson_val *outputs = yyjson_obj_get(input, "outputs");
  size_t known_fields = (bindings != NULL) + (context != NULL) + (outputs != NULL);
  if (!yyjson_is_obj(input) || yyjson_obj_size(input) != known_fields || (outputs && !yyjson_is_obj(outputs)))
    return EXT_AGENDA_INVALID;
  return agenda_resolve_bound(bindings, context, output_lookup, outputs, doc, output);
}

static size_t utf8_width(unsigned char c) {
  if (c < 0x80) return 1;
  if (c < 0xE0) return 2;
  return c < 0xF0 ? 3 : 4;
}

/* Match Ext graph's case-folding rules. The optional wildcard used by its
 * secret-key patterns consumes zero or one non-newline Unicode code points. */
static bool match_pattern(const unsigned char *text, size_t len, const char *pattern, bool key) {
  for (; *pattern; ++pattern) {
    if (*pattern == '.' && match_pattern(text, len, pattern + 1, key)) return true;
    if (!len) return false;
    size_t width = utf8_width(*text);
    if (width > len) return false;
    unsigned char folded = *text;
    if (folded >= 'A' && folded <= 'Z') folded += 'a' - 'A';
    if (width == 3 && memcmp(text, "\xE2\x84\xAA", 3) == 0) folded = 'k'; /* Kelvin sign */
    if (key && width == 2 && memcmp(text, "\xC5\xBF", 2) == 0) folded = 's'; /* long s */
    if (!key && width == 2 && memcmp(text, "\xC4\xB0", 2) == 0) folded = 'i'; /* dotted capital I */
    if (*pattern == '.' ? folded == '\n' : folded != (unsigned char)*pattern) return false;
    text += width;
    len -= width;
  }
  return true;
}

static bool secret_key(yyjson_val *key) {
  static const char *const patterns[] = {"secret", "password", "passwd", "token", "credential", "private.key", "api.key"};
  const unsigned char *text = (const unsigned char *)yyjson_get_str(key);
  size_t len = yyjson_get_len(key);
  for (size_t i = 0; i < len; i += utf8_width(text[i])) {
    for (size_t k = 0; k < sizeof patterns / sizeof *patterns; ++k) {
      if (match_pattern(text + i, len - i, patterns[k], true)) return true;
    }
  }
  return false;
}

bool agenda_graph_value(yyjson_val *value) {
  yyjson_val *key, *item;
  size_t index, count;
  switch (yyjson_get_type(value)) {
    case YYJSON_TYPE_OBJ:
      yyjson_obj_foreach(value, index, count, key, item) {
        if (memchr(yyjson_get_str(key), 0, yyjson_get_len(key)) || secret_key(key) || !agenda_graph_value(item)) return false;
      }
      return true;
    case YYJSON_TYPE_ARR:
      yyjson_arr_foreach(value, index, count, item) {
        if (!agenda_graph_value(item)) return false;
      }
      return true;
    case YYJSON_TYPE_STR: {
      const unsigned char *text = (const unsigned char *)yyjson_get_str(value);
      size_t len = yyjson_get_len(value);
      return len <= 4096 && !memchr(text, 0, len) &&
             !match_pattern(text, len, "secret-value:", false) && !match_pattern(text, len, "private-key:", false);
    }
    case YYJSON_TYPE_NUM:
      return isfinite(yyjson_get_num(value));
    case YYJSON_TYPE_NULL:
    case YYJSON_TYPE_BOOL:
      return true;
    default:
      return false;
  }
}

static void hash_tag(ext_hash *hash, uint8_t tag) {
  ext_hash_update(hash, &tag, sizeof tag);
}

static void hash_uint(ext_hash *hash, uint64_t value) {
  uint8_t bytes[8];
  for (size_t i = sizeof bytes; i > 0; --i) {
    bytes[i - 1] = (uint8_t)value;
    value >>= 8;
  }
  ext_hash_update(hash, bytes, sizeof bytes);
}

static int key_order(yyjson_val *a, yyjson_val *b) {
  size_t a_len = yyjson_get_len(a), b_len = yyjson_get_len(b);
  int order = memcmp(yyjson_get_str(a), yyjson_get_str(b), a_len < b_len ? a_len : b_len);
  if (order) return order;
  return (a_len > b_len) - (a_len < b_len);
}

static void hash_object(ext_hash *hash, yyjson_val *value) {
  hash_uint(hash, yyjson_obj_size(value));
  yyjson_val *previous = NULL;
  /* Agenda bounds each object. Selecting its members in key order uses no
   * heap storage, and hashing cannot fail partway on allocation. */
  for (size_t i = 0; i < yyjson_obj_size(value); ++i) {
    yyjson_val *key, *item, *next = NULL, *next_value = NULL;
    size_t index, count;
    yyjson_obj_foreach(value, index, count, key, item) {
      if ((!previous || key_order(key, previous) > 0) && (!next || key_order(key, next) < 0)) {
        next = key;
        next_value = item;
      }
    }
    if (!next) break;
    agenda_hash_json(hash, next);
    agenda_hash_json(hash, next_value);
    previous = next;
  }
}

void agenda_hash_json(ext_hash *hash, yyjson_val *value) {
  yyjson_val *item;
  size_t index, count;
  switch (yyjson_get_type(value)) {
    case YYJSON_TYPE_OBJ:
      hash_tag(hash, 'o');
      hash_object(hash, value);
      break;
    case YYJSON_TYPE_ARR:
      hash_tag(hash, 'a');
      hash_uint(hash, yyjson_arr_size(value));
      yyjson_arr_foreach(value, index, count, item) agenda_hash_json(hash, item);
      break;
    case YYJSON_TYPE_STR:
      hash_tag(hash, 's');
      hash_uint(hash, yyjson_get_len(value));
      ext_hash_update(hash, (const uint8_t *)yyjson_get_str(value), yyjson_get_len(value));
      break;
    case YYJSON_TYPE_NUM: {
      _Static_assert(sizeof(double) == sizeof(uint64_t) && DBL_MANT_DIG == 53 && DBL_MAX_EXP == 1024,
                     "Ext graph numbers require IEEE-754 binary64");
      hash_tag(hash, 'd');
      double number = yyjson_get_num(value);
      uint64_t bits = 0;
      if (number != 0) memcpy(&bits, &number, sizeof bits);
      hash_uint(hash, bits);
      break;
    }
    case YYJSON_TYPE_BOOL:
      hash_tag(hash, yyjson_get_bool(value) ? 't' : 'f');
      break;
    case YYJSON_TYPE_NULL:
      hash_tag(hash, 'n');
      break;
    default:
      hash_tag(hash, 'm');
      break;
  }
}

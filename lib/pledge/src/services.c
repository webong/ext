#define _POSIX_C_SOURCE 200809L
#include "services.h"
#include "endpoint.h"
#include "progress.h"
#include "reverse.h"
#include "wire.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#define get yyjson_obj_get
#define eq yyjson_equals_str
#define absent(v) (!(v) || yyjson_is_null(v))

static ext_pledge_status output(yyjson_val *value, ext_pledge_buffer *out) {
  if (value)
    out->data = (uint8_t *)yyjson_val_write(value, 0, &out->len);
  else {
    out->data = (uint8_t *)strdup("null");
    out->len = 4;
  }
  return out->data ? EXT_PLEDGE_OK : EXT_PLEDGE_NOMEM;
}
static int list(yyjson_val *v, size_t min, size_t max) {
  return yyjson_is_arr(v) && yyjson_arr_size(v) >= min &&
         yyjson_arr_size(v) <= max;
}
static int contains(yyjson_val *array, yyjson_val *item) {
  size_t i, n;
  yyjson_val *v;
  yyjson_arr_foreach(array, i, n, v) if (ext_same(v, item)) return 1;
  return 0;
}
int ext_protocols(yyjson_val *v) {
  if (!list(v, 1, 32))
    return 0;
  size_t i, n, j;
  yyjson_val *p;
  yyjson_arr_foreach(v, i, n, p) {
    if (!ext_text(p, 0, 0))
      return 0;
    for (j = 0; j < i; j++)
      if (ext_same(p, yyjson_arr_get(v, j)))
        return 0;
  }
  return 1;
}
yyjson_val *ext_negotiate(yyjson_val *preferred, yyjson_val *offered) {
  size_t i, n;
  yyjson_val *p;
  yyjson_arr_foreach(preferred, i, n, p) if (contains(offered, p)) return p;
  return NULL;
}
/* Optional empty provider IDs have the same meaning as an omitted selector. */
static yyjson_val *provider_id(yyjson_val *r) {
  yyjson_val *v = get(r, "provider");
  return yyjson_equals_str(v, "") ? NULL : v;
}
static int requirement(yyjson_val *r) {
  return EXT_FIELDS(r, "identity", "provider", "contract", "operation") &&
         (absent(get(r, "identity")) || ext_identity(get(r, "identity"))) &&
         (absent(get(r, "provider")) || ext_text(get(r, "provider"), 0, 1)) &&
         (absent(provider_id(r)) || absent(get(r, "identity"))) &&
         EXT_FIELDS(get(r, "contract"), "name", "version") &&
         ext_ref(get(r, "contract")) && ext_text(get(r, "operation"), 0, 0);
}
static int satisfies(yyjson_val *d, yyjson_val *r) {
  return (absent(get(r, "identity")) ||
          ext_same_identity(get(d, "identity"), get(r, "identity"))) &&
         (absent(provider_id(r)) || ext_same(get(get(d, "identity"), "id"), provider_id(r))) &&
         ext_lookup(d, get(r, "contract"), get(r, "operation")) != NULL;
}
static ext_pledge_status select_descriptor(yyjson_val *ds, yyjson_val *r,
                                    yyjson_val **chosen) {
  if (!yyjson_is_arr(ds) || !requirement(r))
    return EXT_PLEDGE_INVALID;
  size_t i, n, count = 0;
  yyjson_val *d;
  yyjson_arr_foreach(ds, i, n, d) {
    if (!ext_descriptor(d))
      return EXT_PLEDGE_INVALID;
    if (satisfies(d, r)) {
      *chosen = d;
      count++;
    }
  }
  return count == 1 ? EXT_PLEDGE_OK : count ? EXT_PLEDGE_AMBIGUOUS : EXT_PLEDGE_NOT_FOUND;
}
/* Decode one raw number without strtod/locale dependence. */
static int number(yyjson_val *v, double *out) {
  if (!yyjson_is_raw(v))
    return 0;
  yyjson_val parsed;
  if (!yyjson_read_number(yyjson_get_raw(v), &parsed, 0, NULL, NULL))
    return 0;
  *out = yyjson_get_num(&parsed);
  return isfinite(*out);
}
static int limit(yyjson_val *s, const char *name, double *out) {
  yyjson_val *v = get(s, name);
  *out = 0;
  if (absent(v))
    return 1;
  if (!yyjson_is_raw(v))
    return 0;
  const char *p = yyjson_get_raw(v);
  size_t n = yyjson_get_len(v);
  uint64_t value = 0;
  if (n == 2 && p[0] == '-' && p[1] == '0')
    return 1;
  if (!n)
    return 0;
  for (size_t i = 0; i < n; i++) {
    if (p[i] < '0' || p[i] > '9')
      return 0;
    unsigned digit = (unsigned)(p[i] - '0');
    if (value > ((uint64_t)INT64_MAX - digit) / 10)
      return 0;
    value = value * 10 + digit;
  }
  *out = (double)value;
  return 1;
}
static int optional_bool(yyjson_val *v) {
  return absent(v) || yyjson_is_bool(v);
}
int ext_schema_valid(yyjson_val *s, unsigned depth, unsigned *budget) {
  if (depth > 16 || !*budget)
    return 0;
  (*budget)--;
  if (!EXT_FIELDS(s, "type", "properties", "required", "additionalProperties",
                  "items", "enum", "minimum", "maximum", "minLength",
                  "maxLength", "minItems", "maxItems"))
    return 0;
  yyjson_val *type = get(s, "type"), *props = get(s, "properties"),
             *required = get(s, "required"), *items = get(s, "items"),
             *en = get(s, "enum"), *add = get(s, "additionalProperties"),
             *low = get(s, "minimum"), *high = get(s, "maximum");
  if (!optional_bool(add) || (!absent(props) && !yyjson_is_obj(props)) ||
      (!absent(required) && !yyjson_is_arr(required)) ||
      (!absent(en) && !yyjson_is_arr(en)))
    return 0;
  double minlen, maxlen, minitems, maxitems, lo = 0, hi = 0;
  if (!limit(s, "minLength", &minlen) || !limit(s, "maxLength", &maxlen) ||
      !limit(s, "minItems", &minitems) || !limit(s, "maxItems", &maxitems) ||
      (maxlen > 0 && minlen > maxlen) || (maxitems > 0 && minitems > maxitems))
    return 0;
  if ((!absent(low) && !number(low, &lo)) ||
      (!absent(high) && !number(high, &hi)) ||
      (!absent(low) && !absent(high) && lo > hi))
    return 0;
  if (!eq(type, "object") &&
      (yyjson_obj_size(props) || yyjson_arr_size(required) ||
       yyjson_get_bool(add)))
    return 0;
  if (!eq(type, "array") && (!absent(items) || minitems || maxitems))
    return 0;
  if (!eq(type, "string") && (yyjson_arr_size(en) || minlen || maxlen))
    return 0;
  if (!eq(type, "number") && !eq(type, "integer") &&
      (!absent(low) || !absent(high)))
    return 0;
  size_t i, n, j;
  yyjson_val *k, *v;
  if (eq(type, "object")) {
    if (yyjson_obj_size(props) > 256)
      return 0;
    /* yyjson_obj_foreach steps a null object's first pointer even when it then
     * visits nothing, which is undefined; "properties" is optional. */
    if (props)
      yyjson_obj_foreach(props, i, n, k, v) {
        if (!yyjson_get_len(k) || yyjson_get_len(k) > 256 ||
            !ext_schema_valid(v, depth + 1, budget))
          return 0;
      }
    yyjson_arr_foreach(required, i, n, k) {
      if (!yyjson_is_str(k) ||
          !yyjson_obj_getn(props, yyjson_get_str(k), yyjson_get_len(k)))
        return 0;
      for (j = 0; j < i; j++)
        if (ext_same(k, yyjson_arr_get(required, j)))
          return 0;
    }
    return 1;
  }
  if (eq(type, "array"))
    return !absent(items) && ext_schema_valid(items, depth + 1, budget);
  if (eq(type, "string")) {
    if (yyjson_arr_size(en) > 256)
      return 0;
    yyjson_arr_foreach(en, i, n, v) {
      if (!yyjson_is_str(v) || yyjson_get_len(v) > 4096)
        return 0;
      for (j = 0; j < i; j++)
        if (ext_same(v, yyjson_arr_get(en, j)))
          return 0;
    }
    return 1;
  }
  return eq(type, "number") || eq(type, "integer") || eq(type, "boolean") ||
         eq(type, "null");
}
int ext_schema_check(yyjson_val *s, yyjson_val *v) {
  yyjson_val *type = get(s, "type");
  size_t i, n;
  yyjson_val *k, *item;
  double min = 0, max = 0, x;
  if (eq(type, "object")) {
    if (!yyjson_is_obj(v))
      return 0;
    yyjson_val *required = get(s, "required"), *props = get(s, "properties");
    yyjson_arr_foreach(required, i, n,
                       k) if (!yyjson_obj_getn(v, yyjson_get_str(k),
                                               yyjson_get_len(k))) return 0;
    yyjson_obj_foreach(v, i, n, k, item) {
      yyjson_val *field =
          yyjson_obj_getn(props, yyjson_get_str(k), yyjson_get_len(k));
      if (field ? !ext_schema_check(field, item)
                : !yyjson_get_bool(get(s, "additionalProperties")))
        return 0;
    }
    return 1;
  }
  if (eq(type, "array")) {
    if (!yyjson_is_arr(v))
      return 0;
    limit(s, "minItems", &min);
    limit(s, "maxItems", &max);
    if (yyjson_arr_size(v) < min || (max > 0 && yyjson_arr_size(v) > max))
      return 0;
    yyjson_arr_foreach(
        v, i, n, item) if (!ext_schema_check(get(s, "items"), item)) return 0;
    return 1;
  }
  if (eq(type, "string")) {
    if (!yyjson_is_str(v))
      return 0;
    size_t runes = 0;
    const unsigned char *str = (const unsigned char *)yyjson_get_str(v);
    for (i = 0; i < yyjson_get_len(v); i++)
      if ((str[i] & 0xc0) != 0x80)
        runes++;
    limit(s, "minLength", &min);
    limit(s, "maxLength", &max);
    return runes >= min && (!max || runes <= max) &&
           (!yyjson_arr_size(get(s, "enum")) || contains(get(s, "enum"), v));
  }
  if (eq(type, "boolean"))
    return yyjson_is_bool(v);
  if (eq(type, "null"))
    return yyjson_is_null(v);
  if (!number(v, &x) || (eq(type, "integer") && trunc(x) != x))
    return 0;
  yyjson_val *lo = get(s, "minimum"), *hi = get(s, "maximum");
  /* A bound that is not a finite number cannot be satisfied: reject, never compare
   * against an uninitialized value. */
  if (!absent(lo) && (!number(lo, &min) || x < min))
    return 0;
  if (!absent(hi) && (!number(hi, &max) || x > max))
    return 0;
  return 1;
}
/* The sandbox boundary levels (docs/adr-sandboxing.md). A profile may state one;
 * a route's requirements may list the ones a consumer accepts. */
static const char *const boundaries[] = {"in-process", "process", "confined",
                                         "runtime",    "container", "kernel"};
static int boundary(yyjson_val *v) {
  if (!yyjson_is_str(v))
    return 0;
  for (size_t i = 0; i < sizeof(boundaries) / sizeof(boundaries[0]); i++)
    if (yyjson_equals_str(v, boundaries[i]))
      return 1;
  return 0;
}
/* An absent list accepts any boundary; a present one is a list of distinct levels. */
static int boundary_list(yyjson_val *v) {
  if (absent(v))
    return 1;
  if (!yyjson_is_arr(v) ||
      yyjson_arr_size(v) > sizeof(boundaries) / sizeof(boundaries[0]))
    return 0;
  size_t i, n, j, m;
  yyjson_val *b, *earlier;
  yyjson_arr_foreach(v, i, n, b) {
    if (!boundary(b))
      return 0;
    EXT_ARR_BEFORE(v, i, j, m, earlier)
    if (ext_same(b, earlier)) return 0;
  }
  return 1;
}
/* Whether a guest's boundary is one the requirements accept. */
static int boundary_accepted(yyjson_val *guest, yyjson_val *want) {
  yyjson_val *list = get(want, "boundaries"), *have = get(guest, "boundary");
  if (absent(list) || !yyjson_arr_size(list))
    return 1;
  return !absent(have) && contains(list, have);
}
static int profile(yyjson_val *p) {
  if (!EXT_FIELDS(p, "name", "protocols", "concurrent", "cancellation",
                  "processOwner", "nativeStreaming", "nativeCallbacks",
                  "boundary") ||
      !ext_text(get(p, "name"), 0, 0) || !ext_protocols(get(p, "protocols")))
    return 0;
  const char *flags[] = {"concurrent", "nativeStreaming", "nativeCallbacks"};
  for (size_t i = 0; i < 3; i++)
    if (!optional_bool(get(p, flags[i])))
      return 0;
  return (absent(get(p, "cancellation")) ||
          yyjson_is_str(get(p, "cancellation"))) &&
         (absent(get(p, "processOwner")) ||
          yyjson_is_str(get(p, "processOwner"))) &&
         (absent(get(p, "boundary")) || boundary(get(p, "boundary")));
}
static int unique_name(yyjson_val *array, size_t i, yyjson_val *p) {
  size_t j, n;
  yyjson_val *earlier;
  EXT_ARR_BEFORE(array, i, j, n, earlier)
  if (ext_same(get(p, "name"), get(earlier, "name"))) return 0;
  return 1;
}
static ext_pledge_status route_result(yyjson_val *h, yyjson_val *g, yyjson_val *bridge,
                               yyjson_val *protocol, yyjson_val *want,
                               ext_pledge_buffer *out) {
  const char *flags[] = {"concurrent", "nativeStreaming", "nativeCallbacks"};
  int features[3];
  for (size_t i = 0; i < 3; i++) {
    features[i] =
        yyjson_get_bool(get(h, flags[i])) && yyjson_get_bool(get(g, flags[i]));
    if (bridge)
      features[i] = features[i] &&
                    yyjson_get_bool(get(get(bridge, "frontend"), flags[i])) &&
                    yyjson_get_bool(get(get(bridge, "backend"), flags[i]));
    if (yyjson_get_bool(get(want, flags[i])) && !features[i])
      return EXT_PLEDGE_UNSUPPORTED;
  }
  /* A route that meets the transport requirements but not the boundaries is
   * skipped; the caller reports denied when every such route was. */
  if (!boundary_accepted(g, want))
    return EXT_PLEDGE_DENIED;
  yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
  if (!d)
    return EXT_PLEDGE_NOMEM;
  yyjson_mut_val *root = yyjson_mut_obj(d);
  yyjson_mut_doc_set_root(d, root);
  int ok = root != NULL;
  const char *names[] = {"protocol", "host", "guest", "bridge", "boundary"};
  yyjson_val *vals[] = {protocol, h, g, bridge ? get(bridge, "name") : NULL,
                        absent(get(g, "boundary")) ? NULL : get(g, "boundary")};
  for (size_t i = 0; i < 5 && ok; i++)
    if (vals[i]) {
      yyjson_mut_val *copy = yyjson_val_mut_copy(d, vals[i]);
      ok = copy && yyjson_mut_obj_add_val(d, root, names[i], copy);
    }
  for (size_t i = 0; i < 3 && ok; i++)
    ok = yyjson_mut_obj_add_bool(d, root, flags[i], features[i]);
  if (ok)
    out->data = (uint8_t *)yyjson_mut_write(d, 0, &out->len);
  yyjson_mut_doc_free(d);
  return out->data ? EXT_PLEDGE_OK : EXT_PLEDGE_NOMEM;
}
static ext_pledge_status routes(yyjson_val *v, ext_pledge_buffer *out) {
  if (!EXT_FIELDS(v, "hosts", "guests", "bridges", "requirements"))
    return EXT_PLEDGE_INVALID;
  yyjson_val *hosts = get(v, "hosts"), *guests = get(v, "guests"),
             *bridges = get(v, "bridges"), *want = get(v, "requirements");
  if (!list(hosts, 1, 64) || !list(guests, 1, 64) ||
      (!absent(bridges) && !list(bridges, 0, 64)))
    return EXT_PLEDGE_INVALID;
  if (!absent(want) &&
      (!EXT_FIELDS(want, "concurrent", "nativeStreaming", "nativeCallbacks",
                   "boundaries") ||
       !optional_bool(get(want, "concurrent")) ||
       !optional_bool(get(want, "nativeStreaming")) ||
       !optional_bool(get(want, "nativeCallbacks")) ||
       !boundary_list(get(want, "boundaries"))))
    return EXT_PLEDGE_INVALID;
  int denied = 0;
  size_t i, n, j, m, k, z, q, count;
  yyjson_val *h, *g, *b, *p;
  yyjson_arr_foreach(hosts, i, n,
                     h) if (!profile(h) ||
                            !unique_name(hosts, i, h)) return EXT_PLEDGE_INVALID;
  yyjson_arr_foreach(guests, i, n,
                     g) if (!profile(g) ||
                            !unique_name(guests, i, g)) return EXT_PLEDGE_INVALID;
  yyjson_arr_foreach(bridges, i, n,
                     b) if (!EXT_FIELDS(b, "name", "frontend", "backend") ||
                            !ext_text(get(b, "name"), 0, 0) ||
                            !unique_name(bridges, i, b) ||
                            !profile(get(b, "frontend")) ||
                            !profile(get(b, "backend"))) return EXT_PLEDGE_INVALID;
  yyjson_arr_foreach(hosts, i, n, h) {
    yyjson_arr_foreach(guests, j, m, g) {
      if (!ext_same(get(h, "name"), get(g, "name")))
        continue;
      p = ext_negotiate(get(h, "protocols"), get(g, "protocols"));
      if (!p)
        continue;
      ext_pledge_status s = route_result(h, g, NULL, p, want, out);
      if (s == EXT_PLEDGE_DENIED)
        denied = 1;
      else if (s != EXT_PLEDGE_UNSUPPORTED)
        return s;
    }
  }
  yyjson_arr_foreach(hosts, i, n, h) {
    yyjson_arr_foreach(guests, j, m, g) {
      yyjson_arr_foreach(bridges, k, z, b) {
        yyjson_val *front = get(b, "frontend"), *back = get(b, "backend");
        if (!ext_same(get(h, "name"), get(front, "name")) ||
            !ext_same(get(g, "name"), get(back, "name")))
          continue;
        yyjson_arr_foreach(get(h, "protocols"), q, count, p) {
          if (!contains(get(g, "protocols"), p) ||
              !contains(get(front, "protocols"), p) ||
              !contains(get(back, "protocols"), p))
            continue;
          ext_pledge_status s = route_result(h, g, b, p, want, out);
          if (s == EXT_PLEDGE_DENIED)
            denied = 1;
          else if (s != EXT_PLEDGE_UNSUPPORTED)
            return s;
        }
      }
    }
  }
  return denied ? EXT_PLEDGE_DENIED : EXT_PLEDGE_UNSUPPORTED;
}

/* A catalog index is the existing artifact index, usable for any package.
 * It locates pinned archives; validating it grants no execution authority. */
static int catalog_target(yyjson_val *v) {
  if (!yyjson_is_str(v) || yyjson_get_len(v) > 128)
    return 0;
  const char *s = yyjson_get_str(v);
  size_t n = yyjson_get_len(v), slash = 0;
  if (!n || s[0] == '/' || s[n - 1] == '/')
    return 0;
  for (size_t i = 0; i < n; i++) {
    if (s[i] == '/') { slash++; continue; }
    if (!((s[i] >= 'a' && s[i] <= 'z') ||
          (s[i] >= '0' && s[i] <= '9') || s[i] == '_'))
      return 0;
  }
  return slash == 1;
}
static int catalog_valid(yyjson_val *v) {
  int64_t version;
  yyjson_val *packages = get(v, "packages");
  if (!EXT_FIELDS(v, "format_version", "name", "packages") ||
      !ext_int64(get(v, "format_version"), &version) || version != 1 ||
      !ext_text(get(v, "name"), 0, 0) || !yyjson_is_obj(packages) ||
      !yyjson_obj_size(packages) || yyjson_obj_size(packages) > 256)
    return 0;
  size_t i, n;
  yyjson_val *key, *entry;
  yyjson_obj_foreach(packages, i, n, key, entry) {
    if (!catalog_target(key) || !EXT_FIELDS(entry, "url", "sha256"))
      return 0;
    yyjson_val *url = get(entry, "url"), *sha = get(entry, "sha256");
    if (!yyjson_is_str(url) || !yyjson_get_len(url) || yyjson_get_len(url) > 4096 ||
        !yyjson_is_str(sha) || yyjson_get_len(sha) != 64)
      return 0;
    const char *u = yyjson_get_str(url), *h = yyjson_get_str(sha);
    for (size_t j = 0; j < yyjson_get_len(url); j++)
      if ((unsigned char)u[j] <= 32 || (unsigned char)u[j] == 127)
        return 0;
    for (size_t j = 0; j < 64; j++)
      if (!((h[j] >= '0' && h[j] <= '9') || (h[j] >= 'a' && h[j] <= 'f') ||
            (h[j] >= 'A' && h[j] <= 'F')))
        return 0;
  }
  return 1;
}

/* Resource discovery requests describe provider-owned identifiers. Validation
 * neither resolves a provider nor grants authority to invoke it. */
static int resource_opaque(yyjson_val *v, size_t max) {
  if (!yyjson_is_str(v) || !yyjson_get_len(v) || yyjson_get_len(v) > max)
    return 0;
  const unsigned char *s = (const unsigned char *)yyjson_get_str(v);
  for (size_t i = 0; i < yyjson_get_len(v); i++)
    if (s[i] < 32 || s[i] == 127)
      return 0;
  return 1;
}
static int resource_reference(yyjson_val *v) {
  return EXT_FIELDS(v, "provider", "type", "id") &&
         ext_identity(get(v, "provider")) &&
         ext_text(get(v, "type"), 0, 0) &&
         resource_opaque(get(v, "id"), 1024);
}
static ext_pledge_status resource_request_check(yyjson_val *op, yyjson_val *r) {
  if (!yyjson_is_str(op) || !yyjson_is_obj(r))
    return EXT_PLEDGE_INVALID;
  if (eq(op, "list")) {
    int64_t n;
    if (!EXT_FIELDS(r, "type", "limit", "cursor") ||
        (get(r, "type") && !ext_text(get(r, "type"), 0, 0)) ||
        (get(r, "limit") && (!ext_int64(get(r, "limit"), &n) || n < 1 || n > 100)) ||
        (get(r, "cursor") && !resource_opaque(get(r, "cursor"), 4096)))
      return EXT_PLEDGE_INVALID;
  } else if (eq(op, "inspect")) {
    if (!EXT_FIELDS(r, "resource") || !resource_reference(get(r, "resource")))
      return EXT_PLEDGE_INVALID;
  } else {
    return EXT_PLEDGE_UNSUPPORTED;
  }
  return EXT_PLEDGE_OK;
}
static ext_pledge_status resource_request(yyjson_val *v, ext_pledge_buffer *out) {
  if (!EXT_FIELDS(v, "operation", "request"))
    return EXT_PLEDGE_INVALID;
  ext_pledge_status status = resource_request_check(get(v, "operation"), get(v, "request"));
  return status ? status : output(get(v, "request"), out);
}
/* Discovery uses the existing remote error envelope with stable categories.
 * Domain operations keep their own payload contracts; they are not discovery. */
static ext_pledge_status resource_error(yyjson_val *v, ext_pledge_buffer *out) {
  if (!EXT_FIELDS(v, "operation", "request", "error"))
    return EXT_PLEDGE_INVALID;
  ext_pledge_status status = resource_request_check(get(v, "operation"), get(v, "request"));
  if (status)
    return status;
  yyjson_val *error = get(v, "error"), *code = get(error, "code");
  if (!ext_error_valid(error))
    return EXT_PLEDGE_INVALID;
  if (eq(code, "expired")) {
    if (!eq(get(v, "operation"), "list") || !get(get(v, "request"), "cursor"))
      return EXT_PLEDGE_INVALID;
  } else if (!(eq(code, "invalid") || eq(code, "not_found") || eq(code, "denied") ||
               eq(code, "unsupported") || eq(code, "mismatch") || eq(code, "closed") ||
               eq(code, "canceled") || eq(code, "timeout") || eq(code, "capacity") ||
               eq(code, "io") || eq(code, "operation_failed"))) {
    return EXT_PLEDGE_INVALID;
  }
  return output(error, out);
}
static int resource_same(yyjson_val *a, yyjson_val *b) {
  return ext_same_identity(get(a, "provider"), get(b, "provider")) &&
         ext_same(get(a, "type"), get(b, "type")) &&
         ext_same(get(a, "id"), get(b, "id"));
}
static ext_pledge_status resource_operations_check(yyjson_val *ops) {
  if (!list(ops, 0, 64))
    return EXT_PLEDGE_INVALID;
  size_t i, n, j;
  unsigned budget = 1024;
  yyjson_val *entry;
  yyjson_arr_foreach(ops, i, n, entry) {
    yyjson_val *contract = get(entry, "contract");
    if (!EXT_FIELDS(entry, "contract", "operation", "input", "output") ||
        !EXT_FIELDS(contract, "name", "version") || !ext_ref(contract) ||
        !ext_text(get(entry, "operation"), 0, 0) ||
        !ext_schema_valid(get(entry, "input"), 0, &budget) ||
        !ext_schema_valid(get(entry, "output"), 0, &budget))
      return EXT_PLEDGE_INVALID;
    for (j = 0; j < i; j++) {
      yyjson_val *previous = yyjson_arr_get(ops, j);
      if (ext_same_ref(contract, get(previous, "contract")) &&
          ext_same(get(entry, "operation"), get(previous, "operation")))
        return EXT_PLEDGE_INVALID;
    }
  }
  return EXT_PLEDGE_OK;
}
static ext_pledge_status resource_response(yyjson_val *v, ext_pledge_buffer *out) {
  if (!EXT_FIELDS(v, "operation", "request", "provider", "response") ||
      !ext_identity(get(v, "provider")) || !yyjson_is_obj(get(v, "response")))
    return EXT_PLEDGE_INVALID;
  yyjson_val *op = get(v, "operation"), *r = get(v, "request"),
             *response = get(v, "response"), *provider = get(v, "provider");
  ext_pledge_status status = resource_request_check(op, r);
  if (status)
    return status;
  if (eq(op, "list")) {
    int64_t maximum = 100;
    if (get(r, "limit"))
      ext_int64(get(r, "limit"), &maximum);
    yyjson_val *items = get(response, "items"), *next = get(response, "next");
    if (!EXT_FIELDS(response, "items", "next") || !list(items, 0, (size_t)maximum) ||
        (next && (!resource_opaque(next, 4096) || !yyjson_arr_size(items))))
      return EXT_PLEDGE_INVALID;
    if (next && ext_same(next, get(r, "cursor")))
      return EXT_PLEDGE_MISMATCH;
    size_t i, n, j;
    yyjson_val *item;
    yyjson_arr_foreach(items, i, n, item) {
      if (!resource_reference(item))
        return EXT_PLEDGE_INVALID;
      if (!ext_same_identity(get(item, "provider"), provider) ||
          (get(r, "type") && !ext_same(get(item, "type"), get(r, "type"))))
        return EXT_PLEDGE_MISMATCH;
      for (j = 0; j < i; j++)
        if (resource_same(item, yyjson_arr_get(items, j)))
          return EXT_PLEDGE_INVALID;
    }
  } else {
    yyjson_val *resource = get(response, "resource"), *ops = get(response, "operations");
    if (!EXT_FIELDS(response, "resource", "operations") ||
        !resource_reference(resource) || !list(ops, 0, 64))
      return EXT_PLEDGE_INVALID;
    if (!resource_same(resource, get(r, "resource")) ||
        !ext_same_identity(get(resource, "provider"), provider))
      return EXT_PLEDGE_MISMATCH;
    status = resource_operations_check(ops);
    if (status)
      return status;
  }
  return output(response, out);
}

/* Selection is evidence of a declared operation, never an authority decision. */
static ext_pledge_status resource_operation_pick(yyjson_val *v, yyjson_val **chosen) {
  yyjson_val *descriptor = get(v, "descriptor"), *inspection = get(v, "inspection"),
             *r = get(v, "requirement"), *ops = get(inspection, "operations");
  if (!EXT_FIELDS(v, "descriptor", "inspection", "requirement") ||
      !ext_descriptor(descriptor) || !EXT_FIELDS(inspection, "resource", "operations") ||
      !resource_reference(get(inspection, "resource")) ||
      !EXT_FIELDS(r, "resource", "contract", "operation") ||
      !resource_reference(get(r, "resource")) ||
      !EXT_FIELDS(get(r, "contract"), "name", "version") || !ext_ref(get(r, "contract")) ||
      !ext_text(get(r, "operation"), 0, 0))
    return EXT_PLEDGE_INVALID;
  ext_pledge_status status = resource_operations_check(ops);
  if (status)
    return status;
  if (!resource_same(get(inspection, "resource"), get(r, "resource")) ||
      !ext_same_identity(get(get(r, "resource"), "provider"), get(descriptor, "identity")))
    return EXT_PLEDGE_MISMATCH;
  if (!ext_lookup(descriptor, get(r, "contract"), get(r, "operation")))
    return EXT_PLEDGE_NOT_FOUND;
  size_t i, n;
  yyjson_val *entry;
  yyjson_arr_foreach(ops, i, n, entry) {
    if (ext_same_ref(get(entry, "contract"), get(r, "contract")) &&
        ext_same(get(entry, "operation"), get(r, "operation"))) {
      *chosen = entry;
      return EXT_PLEDGE_OK;
    }
  }
  return EXT_PLEDGE_NOT_FOUND;
}

/* Universal capability envelope (ext.io/v1, kind: "request" | "response"):
 * validates the shared 4-verb (observe, prepare, execute, verify) envelope and,
 * when a capability JSON Schema is supplied, validates envelope.data against it. */
static int envelope_text(yyjson_val *v, size_t max_len) {
  if (!yyjson_is_str(v))
    return 0;
  size_t n = yyjson_get_len(v);
  const unsigned char *s = (const unsigned char *)yyjson_get_str(v);
  if (!n || n > max_len)
    return 0;
  for (size_t i = 0; i < n; i++)
    if (s[i] < 32 || s[i] == 127)
      return 0;
  return 1;
}
static int envelope_capability(yyjson_val *v) {
  if (!envelope_text(v, 192))
    return 0;
  const char *s = yyjson_get_str(v);
  size_t n = yyjson_get_len(v);
  const char *slash = memchr(s, '/', n);
  if (!slash || slash == s || slash == s + n - 1)
    return 0;
  size_t name_len = (size_t)(slash - s), ver_len = n - name_len - 1;
  if (name_len > 128 || ver_len > 64)
    return 0;
  for (size_t i = 0; i < name_len; i++) {
    unsigned char c = (unsigned char)s[i];
    int alnum = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    if (!alnum && !(i && (c == '.' || c == '_' || c == '-')))
      return 0;
  }
  for (size_t i = 0; i < ver_len; i++) {
    unsigned char c = (unsigned char)slash[1 + i];
    int alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9');
    if (!alnum && !(i && (c == '.' || c == '_' || c == ':' || c == '+' ||
                          c == '/' || c == '-')))
      return 0;
  }
  return 1;
}
static int envelope_outcome_for_verb(yyjson_val *verb, yyjson_val *outcome) {
  if (!yyjson_is_str(outcome))
    return 0;
  if (yyjson_equals_str(verb, "observe"))
    return yyjson_equals_str(outcome, "ok") ||
           yyjson_equals_str(outcome, "partial") ||
           yyjson_equals_str(outcome, "unsupported") ||
           yyjson_equals_str(outcome, "unavailable") ||
           yyjson_equals_str(outcome, "unknown");
  if (yyjson_equals_str(verb, "prepare"))
    return yyjson_equals_str(outcome, "ok") ||
           yyjson_equals_str(outcome, "unsupported") ||
           yyjson_equals_str(outcome, "unknown");
  if (yyjson_equals_str(verb, "execute"))
    return yyjson_equals_str(outcome, "ok") ||
           yyjson_equals_str(outcome, "applied") ||
           yyjson_equals_str(outcome, "not_applied") ||
           yyjson_equals_str(outcome, "failed") ||
           yyjson_equals_str(outcome, "unknown");
  if (yyjson_equals_str(verb, "verify"))
    return yyjson_equals_str(outcome, "satisfied") ||
           yyjson_equals_str(outcome, "not_satisfied") ||
           yyjson_equals_str(outcome, "pass") ||
           yyjson_equals_str(outcome, "fail") ||
           yyjson_equals_str(outcome, "unsupported") ||
           yyjson_equals_str(outcome, "unknown");
  return 0;
}
static ext_pledge_status envelope_validate_service(yyjson_val *v,
                                                   yyjson_val **result) {
  if (!EXT_FIELDS(v, "kind", "envelope", "schema"))
    return EXT_PLEDGE_INVALID;
  yyjson_val *kind = get(v, "kind"), *env = get(v, "envelope"),
             *schema = get(v, "schema");
  if (!yyjson_is_str(kind) || !yyjson_is_obj(env) ||
      !yyjson_equals_str(get(env, "apiVersion"), "ext.io/v1") ||
      !yyjson_equals(get(env, "kind"), kind))
    return EXT_PLEDGE_INVALID;
  yyjson_val *verb = get(env, "verb");
  if (!yyjson_is_str(verb) ||
      (!yyjson_equals_str(verb, "observe") &&
       !yyjson_equals_str(verb, "prepare") &&
       !yyjson_equals_str(verb, "execute") &&
       !yyjson_equals_str(verb, "verify")))
    return EXT_PLEDGE_INVALID;
  yyjson_val *data = get(env, "data");
  if (data && !yyjson_is_null(data) && !yyjson_is_obj(data))
    return EXT_PLEDGE_INVALID;
  if (yyjson_equals_str(kind, "request")) {
    if (!EXT_FIELDS(env, "apiVersion", "kind", "verb", "capability", "claim", "data") ||
        !envelope_capability(get(env, "capability")))
      return EXT_PLEDGE_INVALID;
    yyjson_val *claim = get(env, "claim");
    int has_claim = claim && !yyjson_is_null(claim);
    if (yyjson_equals_str(verb, "execute")) {
      if (!has_claim || !envelope_text(claim, 1024))
        return EXT_PLEDGE_INVALID;
    } else if (yyjson_equals_str(verb, "observe") ||
               yyjson_equals_str(verb, "prepare")) {
      if (has_claim)
        return EXT_PLEDGE_INVALID;
    } else if (has_claim && !envelope_text(claim, 1024)) {
      return EXT_PLEDGE_INVALID;
    }
  } else if (yyjson_equals_str(kind, "response")) {
    if (!EXT_FIELDS(env, "apiVersion", "kind", "verb", "outcome", "privilege",
                    "coverage", "precondition", "expected", "evidence",
                    "data") ||
        !envelope_outcome_for_verb(verb, get(env, "outcome")))
      return EXT_PLEDGE_INVALID;
    yyjson_val *priv = get(env, "privilege");
    if (priv && !yyjson_is_null(priv)) {
      if (!yyjson_is_str(priv) ||
          (!yyjson_equals_str(priv, "none") &&
           !yyjson_equals_str(priv, "elevated")))
        return EXT_PLEDGE_INVALID;
      if (yyjson_equals_str(priv, "elevated") &&
          (yyjson_equals_str(verb, "observe") ||
           yyjson_equals_str(verb, "verify")))
        return EXT_PLEDGE_INVALID;
    }
    yyjson_val *cov = get(env, "coverage");
    if (cov && !yyjson_is_null(cov)) {
      if (!EXT_FIELDS(cov, "state", "reason") || !yyjson_is_str(get(cov, "state")) ||
          (!yyjson_equals_str(get(cov, "state"), "complete") &&
           !yyjson_equals_str(get(cov, "state"), "partial") &&
           !yyjson_equals_str(get(cov, "state"), "permission-denied") &&
           !yyjson_equals_str(get(cov, "state"), "unsupported") &&
           !yyjson_equals_str(get(cov, "state"), "unavailable")))
        return EXT_PLEDGE_INVALID;
      yyjson_val *reason = get(cov, "reason");
      if (reason && !yyjson_is_null(reason) && !envelope_text(reason, 256))
        return EXT_PLEDGE_INVALID;
    }
    yyjson_val *pre = get(env, "precondition");
    if (pre && !yyjson_is_null(pre) && !envelope_text(pre, 1024))
      return EXT_PLEDGE_INVALID;
    yyjson_val *exp = get(env, "expected");
    if (exp && !yyjson_is_null(exp) && !yyjson_is_obj(exp))
      return EXT_PLEDGE_INVALID;
    yyjson_val *ev = get(env, "evidence");
    if (ev && !yyjson_is_null(ev) && !yyjson_is_obj(ev))
      return EXT_PLEDGE_INVALID;
  } else {
    return EXT_PLEDGE_INVALID;
  }
  if (schema && !yyjson_is_null(schema)) {
    unsigned budget = 1024;
    if (!data || !yyjson_is_obj(data) || !ext_schema_valid(schema, 0, &budget) ||
        !ext_schema_check(schema, data))
      return EXT_PLEDGE_INVALID;
  }
  *result = env;
  return EXT_PLEDGE_OK;
}

/* ---- Mobile handoff envelopes, durable peer bindings, and selection ---- */

#define EXT_HANDOFF_DEFAULT_MAX_BYTES 32768
#define EXT_HANDOFF_MIN_MAX_BYTES 256
#define EXT_HANDOFF_DEFAULT_LIFETIME_MS 60000
#define EXT_HANDOFF_MAX_LIFETIME_MS 300000

static int mp_b64url_val(unsigned char c) {
  if (c >= 'A' && c <= 'Z')
    return c - 'A';
  if (c >= 'a' && c <= 'z')
    return c - 'a' + 26;
  if (c >= '0' && c <= '9')
    return c - '0' + 52;
  if (c == '-')
    return 62;
  if (c == '_')
    return 63;
  return -1;
}

static int mp_b64url_str(yyjson_val *v, size_t min_len, size_t max_len) {
  if (!yyjson_is_str(v))
    return 0;
  size_t n = yyjson_get_len(v);
  if (n < min_len || n > max_len)
    return 0;
  const unsigned char *s = (const unsigned char *)yyjson_get_str(v);
  for (size_t i = 0; i < n; i++)
    if (mp_b64url_val(s[i]) < 0)
      return 0;
  return 1;
}

/* Uncompressed SEC1 P-256 point (65 bytes starting with 0x04) in unpadded
 * base64url is always 87 chars; first two chars encode 0x04 ('B', 'A'..'P'),
 * and the final char has zero padding bits. */
static int mp_p256_pubkey(yyjson_val *v) {
  if (!mp_b64url_str(v, 87, 87))
    return 0;
  const unsigned char *s = (const unsigned char *)yyjson_get_str(v);
  return s[0] == 'B' && s[1] >= 'A' && s[1] <= 'P' &&
         (mp_b64url_val(s[86]) & 3) == 0;
}

static int mp_token(yyjson_val *v, size_t min_len, size_t max_len) {
  if (!yyjson_is_str(v))
    return 0;
  size_t n = yyjson_get_len(v);
  if (n < min_len || n > max_len)
    return 0;
  const unsigned char *s = (const unsigned char *)yyjson_get_str(v);
  for (size_t i = 0; i < n; i++)
    if (s[i] <= 0x20 || s[i] >= 0x7f)
      return 0;
  return 1;
}

static int mp_nonce(yyjson_val *v) {
  return mp_b64url_str(v, 16, 128);
}

static int mp_hex64(yyjson_val *v) {
  if (!yyjson_is_str(v) || yyjson_get_len(v) != 64)
    return 0;
  const char *s = yyjson_get_str(v);
  for (size_t i = 0; i < 64; i++)
    if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
      return 0;
  return 1;
}

/* Strict HTTPS URL for Universal Links / App Links and callbacks: no userinfo,
 * query, fragment, backslash, whitespace or control bytes. Non-HTTPS schemes
 * return EXT_PLEDGE_DENIED; malformed URLs return EXT_PLEDGE_INVALID. */
static ext_pledge_status mp_https_url(yyjson_val *v) {
  if (!yyjson_is_str(v))
    return EXT_PLEDGE_INVALID;
  size_t n = yyjson_get_len(v);
  if (!n || n > 1024)
    return EXT_PLEDGE_INVALID;
  const char *s = yyjson_get_str(v);
  for (size_t i = 0; i < n; i++)
    if ((unsigned char)s[i] <= 0x20 || (unsigned char)s[i] >= 0x7f || s[i] == '\\')
      return EXT_PLEDGE_INVALID;
  const char *sep = NULL;
  for (size_t i = 0; i + 2 < n; i++) {
    if (s[i] == ':' && s[i + 1] == '/' && s[i + 2] == '/') {
      sep = s + i;
      break;
    }
  }
  if (!sep || sep == s)
    return EXT_PLEDGE_INVALID;
  size_t scheme_len = (size_t)(sep - s);
  for (size_t i = 0; i < scheme_len; i++) {
    char c = s[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (i && ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.'))))
      return EXT_PLEDGE_INVALID;
  }
  if (scheme_len != 5 || memcmp(s, "https", 5) != 0)
    return EXT_PLEDGE_DENIED;
  const char *auth = sep + 3;
  size_t rem = n - (size_t)(auth - s);
  size_t auth_len = 0;
  while (auth_len < rem && auth[auth_len] != '/' && auth[auth_len] != '?' &&
         auth[auth_len] != '#')
    auth_len++;
  if (!auth_len)
    return EXT_PLEDGE_INVALID;
  for (size_t i = 0; i < auth_len; i++)
    if (auth[i] == '@')
      return EXT_PLEDGE_INVALID;
  for (size_t i = 0; i < rem; i++)
    if (auth[i] == '?' || auth[i] == '#')
      return EXT_PLEDGE_INVALID;
  /* Validate host and optional port. */
  if (auth[0] == '[') {
    size_t close = 1;
    while (close < auth_len && auth[close] != ']')
      close++;
    if (close <= 1 || close >= auth_len)
      return EXT_PLEDGE_INVALID;
    if (close + 1 < auth_len) {
      if (auth[close + 1] != ':' || close + 2 >= auth_len)
        return EXT_PLEDGE_INVALID;
      const char *p = auth + close + 2;
      size_t pn = auth_len - close - 2;
      if (pn > 5 || p[0] == '0')
        return EXT_PLEDGE_INVALID;
      uint32_t port = 0;
      for (size_t i = 0; i < pn; i++) {
        if (p[i] < '0' || p[i] > '9')
          return EXT_PLEDGE_INVALID;
        port = port * 10 + (uint32_t)(p[i] - '0');
      }
      if (port == 0 || port > 65535)
        return EXT_PLEDGE_INVALID;
    }
  } else {
    size_t colon = auth_len;
    for (size_t i = 0; i < auth_len; i++) {
      if (auth[i] == ':') {
        if (colon != auth_len)
          return EXT_PLEDGE_INVALID;
        colon = i;
      }
    }
    if (colon == 0)
      return EXT_PLEDGE_INVALID;
    if (colon < auth_len) {
      const char *p = auth + colon + 1;
      size_t pn = auth_len - colon - 1;
      if (!pn || pn > 5 || p[0] == '0')
        return EXT_PLEDGE_INVALID;
      uint32_t port = 0;
      for (size_t i = 0; i < pn; i++) {
        if (p[i] < '0' || p[i] > '9')
          return EXT_PLEDGE_INVALID;
        port = port * 10 + (uint32_t)(p[i] - '0');
      }
      if (port == 0 || port > 65535)
        return EXT_PLEDGE_INVALID;
    }
  }
  return EXT_PLEDGE_OK;
}

typedef struct {
  int64_t max_bytes;
  int64_t lifetime_ms;
  int64_t now_seconds;
  int32_t now_nanoseconds;
  int has_now;
} mp_policy;

static int mp_policy_parse(yyjson_val *v, int allow_max_bytes, mp_policy *out) {
  *out = (mp_policy){0};
  out->max_bytes = EXT_HANDOFF_DEFAULT_MAX_BYTES;
  out->lifetime_ms = EXT_HANDOFF_DEFAULT_LIFETIME_MS;
  if (absent(v))
    return 1;
  if (allow_max_bytes) {
    if (!EXT_FIELDS(v, "maxBytes", "maxLifetimeMilliseconds", "now"))
      return 0;
    yyjson_val *mb = get(v, "maxBytes");
    if (!absent(mb)) {
      if (!ext_int64(mb, &out->max_bytes) ||
          out->max_bytes < EXT_HANDOFF_MIN_MAX_BYTES ||
          out->max_bytes > EXT_HANDOFF_DEFAULT_MAX_BYTES)
        return 0;
    }
  } else {
    if (!EXT_FIELDS(v, "maxLifetimeMilliseconds", "now"))
      return 0;
  }
  yyjson_val *lt = get(v, "maxLifetimeMilliseconds");
  if (!absent(lt)) {
    if (!ext_int64(lt, &out->lifetime_ms) || out->lifetime_ms <= 0 ||
        out->lifetime_ms > EXT_HANDOFF_MAX_LIFETIME_MS)
      return 0;
  }
  yyjson_val *now = get(v, "now");
  if (!absent(now)) {
    if (!ext_instant(now, &out->now_seconds, &out->now_nanoseconds))
      return 0;
    out->has_now = 1;
  }
  return 1;
}

static ext_pledge_status mp_check_expiry(yyjson_val *exp_val, const mp_policy *policy) {
  int64_t exp_s = 0;
  int32_t exp_ns = 0;
  if (!ext_instant(exp_val, &exp_s, &exp_ns) || ext_instant_is_zero(exp_s, exp_ns))
    return EXT_PLEDGE_INVALID;
  int64_t now_s = policy->now_seconds;
  int32_t now_ns = policy->now_nanoseconds;
  if (!policy->has_now)
    ext_wall_clock(&now_s, &now_ns);
  if (exp_s < now_s || (exp_s == now_s && exp_ns <= now_ns))
    return EXT_PLEDGE_EXPIRED;
  int64_t limit_s = now_s + policy->lifetime_ms / 1000;
  int32_t limit_ns = now_ns + (int32_t)(policy->lifetime_ms % 1000) * 1000000;
  if (limit_ns >= 1000000000) {
    limit_s++;
    limit_ns -= 1000000000;
  }
  if (exp_s > limit_s || (exp_s == limit_s && exp_ns > limit_ns))
    return EXT_PLEDGE_INVALID;
  return EXT_PLEDGE_OK;
}

static ext_pledge_status mp_handoff_outer_validate(yyjson_val *v,
                                                   ext_pledge_buffer *out) {
  if (!EXT_FIELDS(v, "envelope", "policy"))
    return EXT_PLEDGE_INVALID;
  mp_policy policy;
  if (!mp_policy_parse(get(v, "policy"), 1, &policy))
    return EXT_PLEDGE_INVALID;
  yyjson_val *env = get(v, "envelope");
  if (!EXT_FIELDS(env, "v", "kind", "id", "nonce", "expiresAt", "callback",
                  "senderPub", "epk", "ciphertext", "sig"))
    return EXT_PLEDGE_INVALID;
  int64_t version = 0;
  yyjson_val *kind = get(env, "kind");
  if (!ext_int64(get(env, "v"), &version) || version != 1 ||
      !yyjson_is_str(kind) ||
      (!eq(kind, "request") && !eq(kind, "response") && !eq(kind, "pair")) ||
      !mp_token(get(env, "id"), 1, 128) || !mp_nonce(get(env, "nonce")) ||
      !mp_p256_pubkey(get(env, "senderPub")) ||
      !mp_p256_pubkey(get(env, "epk")) ||
      !mp_b64url_str(get(env, "ciphertext"), 24, 24576) ||
      !mp_b64url_str(get(env, "sig"), 80, 128))
    return EXT_PLEDGE_INVALID;
  yyjson_val *cb = get(env, "callback");
  if (eq(kind, "request") || eq(kind, "pair")) {
    if (absent(cb))
      return EXT_PLEDGE_INVALID;
    ext_pledge_status s = mp_https_url(cb);
    if (s)
      return s;
  } else if (!absent(cb)) {
    ext_pledge_status s = mp_https_url(cb);
    if (s)
      return s;
  }
  size_t encoded_len = 0;
  char *encoded = yyjson_val_write(env, 0, &encoded_len);
  if (!encoded)
    return EXT_PLEDGE_NOMEM;
  free(encoded);
  if ((int64_t)encoded_len > policy.max_bytes)
    return EXT_PLEDGE_INVALID;
  ext_pledge_status s = mp_check_expiry(get(env, "expiresAt"), &policy);
  if (s)
    return s;
  return output(env, out);
}

static int mp_bare_request_valid(yyjson_val *req) {
  if (!EXT_FIELDS(req, "apiVersion", "id", "plugin", "contract", "operation",
                  "surface", "deadline", "payload", "progress"))
    return 0;
  if (!eq(get(req, "apiVersion"), "ext.io.pc/v1") ||
      !mp_token(get(req, "id"), 1, 128) || !ext_identity(get(req, "plugin")) ||
      !EXT_FIELDS(get(req, "contract"), "name", "version") ||
      !ext_ref(get(req, "contract")) || !ext_text(get(req, "operation"), 0, 0) ||
      eq(get(req, "operation"), "session.hello") ||
      !ext_text(get(req, "surface"), 0, 1) ||
      ext_deadline_ms(get(req, "deadline")) <= 0)
    return 0;
  yyjson_val *progress = get(req, "progress");
  if (!absent(progress)) {
    int64_t ev = 0, by = 0;
    if (!EXT_FIELDS(progress, "eventsPerSecond", "bytesPerSecond"))
      return 0;
    if (!absent(get(progress, "eventsPerSecond")) &&
        (!ext_int64(get(progress, "eventsPerSecond"), &ev) || ev < 0))
      return 0;
    if (!absent(get(progress, "bytesPerSecond")) &&
        (!ext_int64(get(progress, "bytesPerSecond"), &by) || by < 0))
      return 0;
  }
  return 1;
}

static ext_pledge_status mp_handoff_request_validate(yyjson_val *v,
                                                     ext_pledge_buffer *out) {
  if (!EXT_FIELDS(v, "descriptor", "request", "policy"))
    return EXT_PLEDGE_INVALID;
  mp_policy policy;
  if (!mp_policy_parse(get(v, "policy"), 0, &policy))
    return EXT_PLEDGE_INVALID;
  yyjson_val *desc = get(v, "descriptor");
  if (!absent(desc) && !ext_descriptor(desc))
    return EXT_PLEDGE_INVALID;
  yyjson_val *req = get(v, "request");
  if (!EXT_FIELDS(req, "version", "id", "nonce", "expiresAt", "caller",
                  "target", "payload"))
    return EXT_PLEDGE_INVALID;
  int64_t version = 0;
  if (!ext_int64(get(req, "version"), &version) || version != 1 ||
      !mp_token(get(req, "id"), 1, 128) || !mp_nonce(get(req, "nonce")))
    return EXT_PLEDGE_INVALID;
  yyjson_val *caller = get(req, "caller"), *target = get(req, "target"),
             *payload = get(req, "payload");
  if (!EXT_FIELDS(caller, "callback", "publicKey") ||
      !mp_p256_pubkey(get(caller, "publicKey")))
    return EXT_PLEDGE_INVALID;
  ext_pledge_status s = mp_https_url(get(caller, "callback"));
  if (s)
    return s;
  if (!EXT_FIELDS(target, "identity", "contract", "operation",
                  "descriptorDigest") ||
      !ext_identity(get(target, "identity")) ||
      !EXT_FIELDS(get(target, "contract"), "name", "version") ||
      !ext_ref(get(target, "contract")) ||
      !ext_text(get(target, "operation"), 0, 0) ||
      (!absent(get(target, "descriptorDigest")) &&
       !mp_hex64(get(target, "descriptorDigest"))))
    return EXT_PLEDGE_INVALID;
  if (!absent(desc)) {
    int64_t deadline = 0;
    s = ext_request(desc, payload, &deadline);
    if (s)
      return s;
  } else if (!mp_bare_request_valid(payload)) {
    return EXT_PLEDGE_INVALID;
  }
  if (!ext_same(get(payload, "id"), get(req, "id")) ||
      !ext_same_identity(get(payload, "plugin"), get(target, "identity")) ||
      !ext_same_ref(get(payload, "contract"), get(target, "contract")) ||
      !ext_same(get(payload, "operation"), get(target, "operation")))
    return EXT_PLEDGE_MISMATCH;
  s = mp_check_expiry(get(req, "expiresAt"), &policy);
  if (s)
    return s;
  return output(req, out);
}

static ext_pledge_status mp_handoff_response_validate(yyjson_val *v,
                                                      ext_pledge_buffer *out) {
  if (!EXT_FIELDS(v, "response", "requestID", "nonce",
                  "expectedDescriptorDigest", "policy"))
    return EXT_PLEDGE_INVALID;
  mp_policy policy;
  if (!mp_policy_parse(get(v, "policy"), 0, &policy))
    return EXT_PLEDGE_INVALID;
  yyjson_val *req_id = get(v, "requestID"), *nonce = get(v, "nonce"),
             *expected_digest = get(v, "expectedDescriptorDigest");
  if (!mp_token(req_id, 1, 128) || !mp_nonce(nonce) ||
      (!absent(expected_digest) && !mp_hex64(expected_digest)))
    return EXT_PLEDGE_INVALID;
  yyjson_val *resp = get(v, "response");
  if (!EXT_FIELDS(resp, "version", "id", "nonce", "expiresAt", "provider",
                  "payload"))
    return EXT_PLEDGE_INVALID;
  int64_t version = 0;
  if (!ext_int64(get(resp, "version"), &version) || version != 1 ||
      !mp_token(get(resp, "id"), 1, 128) || !mp_nonce(get(resp, "nonce")))
    return EXT_PLEDGE_INVALID;
  yyjson_val *provider = get(resp, "provider");
  if (!EXT_FIELDS(provider, "identity", "descriptorDigest") ||
      !ext_identity(get(provider, "identity")) ||
      !mp_hex64(get(provider, "descriptorDigest")))
    return EXT_PLEDGE_INVALID;
  ext_pledge_status s = ext_response(get(resp, "payload"), yyjson_get_str(req_id));
  if (s)
    return s;
  if (!ext_same(get(resp, "id"), req_id) ||
      !ext_same(get(resp, "nonce"), nonce) ||
      (!absent(expected_digest) &&
       !ext_same(get(provider, "descriptorDigest"), expected_digest)))
    return EXT_PLEDGE_MISMATCH;
  s = mp_check_expiry(get(resp, "expiresAt"), &policy);
  if (s)
    return s;
  return output(resp, out);
}

static int mp_java_name(yyjson_val *v) {
  if (!yyjson_is_str(v))
    return 0;
  size_t n = yyjson_get_len(v);
  if (!n || n > 256)
    return 0;
  const char *s = yyjson_get_str(v);
  if (s[0] == '.' || s[n - 1] == '.')
    return 0;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if (c == '.' && i > 0 && s[i - 1] == '.')
      return 0;
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '$'))
      return 0;
  }
  return 1;
}

static int mp_group_id(yyjson_val *v) {
  if (!yyjson_is_str(v))
    return 0;
  size_t n = yyjson_get_len(v);
  if (!n || n > 128)
    return 0;
  const char *s = yyjson_get_str(v);
  if (s[0] == '.' || s[n - 1] == '.')
    return 0;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if (c == '.' && i > 0 && s[i - 1] == '.')
      return 0;
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '.' || c == '-'))
      return 0;
  }
  return 1;
}

static int mp_socket_rel_dir(yyjson_val *v) {
  if (!yyjson_is_str(v))
    return 0;
  size_t n = yyjson_get_len(v);
  if (!n || n > 8)
    return 0;
  const char *s = yyjson_get_str(v);
  if ((n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.'))
    return 0;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
      return 0;
  }
  return 1;
}

static int mp_rel_path(yyjson_val *v, size_t max_len) {
  if (!yyjson_is_str(v))
    return 0;
  size_t n = yyjson_get_len(v);
  if (!n || n > max_len)
    return 0;
  const char *s = yyjson_get_str(v);
  if (s[0] == '/' || s[n - 1] == '/')
    return 0;
  size_t start = 0;
  for (size_t i = 0; i <= n; i++) {
    if (i == n || s[i] == '/') {
      size_t seg = i - start;
      if (!seg || (seg == 1 && s[start] == '.') ||
          (seg == 2 && s[start] == '.' && s[start + 1] == '.'))
        return 0;
      start = i + 1;
    } else if ((unsigned char)s[i] <= 0x20 || (unsigned char)s[i] >= 0x7f ||
               s[i] == '\\' || s[i] == ':') {
      return 0;
    }
  }
  return 1;
}

static int mp_binding_contracts_valid(yyjson_val *cs) {
  if (!list(cs, 1, 32))
    return 0;
  size_t i, n, j, m, k, z;
  yyjson_val *c, *earlier, *o, *sibling;
  yyjson_arr_foreach(cs, i, n, c) {
    if (!EXT_FIELDS(c, "name", "version", "operations") || !ext_ref(c))
      return 0;
    EXT_ARR_BEFORE(cs, i, k, z, earlier)
    if (ext_same_ref(c, earlier)) return 0;
    yyjson_val *ops = get(c, "operations");
    if (!list(ops, 1, 64))
      return 0;
    yyjson_arr_foreach(ops, j, m, o) {
      yyjson_val *name = get(o, "name"), *flag = get(o, "progress"),
                 *priv = get(o, "privilege");
      if (!EXT_FIELDS(o, "name", "surface", "progress", "privilege") ||
          !ext_text(name, 0, 0) || eq(name, "session.hello") ||
          !ext_text(get(o, "surface"), 0, 1) ||
          (!absent(flag) && !yyjson_is_bool(flag)) ||
          (!absent(priv) &&
           (!yyjson_is_str(priv) || (!eq(priv, "") && !eq(priv, "elevated")))))
        return 0;
      EXT_ARR_BEFORE(ops, j, k, z, sibling)
      if (ext_same(name, get(sibling, "name"))) return 0;
    }
  }
  return 1;
}

static ext_pledge_status mp_binding_check(yyjson_val *b) {
  if (!EXT_FIELDS(b, "version", "identity", "descriptorDigest", "contracts",
                  "transport", "introducedBy"))
    return EXT_PLEDGE_INVALID;
  int64_t version = 0;
  if (!ext_int64(get(b, "version"), &version) || version != 1 ||
      !ext_identity(get(b, "identity")) ||
      !mp_hex64(get(b, "descriptorDigest")) ||
      !mp_binding_contracts_valid(get(b, "contracts")) ||
      (!absent(get(b, "introducedBy")) && !ext_identity(get(b, "introducedBy"))))
    return EXT_PLEDGE_INVALID;
  yyjson_val *t = get(b, "transport");
  if (!yyjson_is_obj(t))
    return EXT_PLEDGE_INVALID;
  yyjson_val *kind = get(t, "kind");
  if (!yyjson_is_str(kind))
    return EXT_PLEDGE_INVALID;
  if (eq(kind, "android_binder")) {
    yyjson_val *certs = get(t, "signingCertSha256"), *cert;
    if (!EXT_FIELDS(t, "kind", "packageName", "serviceClass",
                    "signingCertSha256", "supportsFd") ||
        !mp_java_name(get(t, "packageName")) ||
        !mp_java_name(get(t, "serviceClass")) || !list(certs, 1, 8) ||
        !optional_bool(get(t, "supportsFd")))
      return EXT_PLEDGE_INVALID;
    size_t i, n;
    yyjson_arr_foreach(certs, i, n, cert) if (!mp_hex64(cert)) return EXT_PLEDGE_INVALID;
    return EXT_PLEDGE_OK;
  }
  if (eq(kind, "universal_link")) {
    if (!EXT_FIELDS(t, "kind", "url", "publicKey") ||
        !mp_p256_pubkey(get(t, "publicKey")))
      return EXT_PLEDGE_INVALID;
    return mp_https_url(get(t, "url"));
  }
  if (eq(kind, "ios_app_group")) {
    if (!EXT_FIELDS(t, "kind", "groupId", "socketRelDir", "ledgerRelPath") ||
        !mp_group_id(get(t, "groupId")) ||
        (!absent(get(t, "socketRelDir")) &&
         !mp_socket_rel_dir(get(t, "socketRelDir"))) ||
        (!absent(get(t, "ledgerRelPath")) &&
         !mp_rel_path(get(t, "ledgerRelPath"), 64)))
      return EXT_PLEDGE_INVALID;
    return EXT_PLEDGE_OK;
  }
  if (eq(kind, "paired_session")) {
    if (!EXT_FIELDS(t, "kind", "endpoint", "publicKey") ||
        !mp_p256_pubkey(get(t, "publicKey")))
      return EXT_PLEDGE_INVALID;
    return ext_endpoint_check(get(t, "endpoint"));
  }
  if (eq(kind, "wasm_local")) {
    yyjson_val *rt = get(t, "runtime");
    if (!EXT_FIELDS(t, "kind", "packageId", "runtime") ||
        !ext_text(get(t, "packageId"), 0, 0) || !yyjson_is_str(rt) ||
        (!eq(rt, "webview") && !eq(rt, "wamr")))
      return EXT_PLEDGE_INVALID;
    return EXT_PLEDGE_OK;
  }
  return EXT_PLEDGE_INVALID;
}

static int mp_known_transport(yyjson_val *v) {
  return yyjson_is_str(v) &&
         (eq(v, "android_binder") || eq(v, "ios_app_group") ||
          eq(v, "paired_session") || eq(v, "universal_link") ||
          eq(v, "wasm_local"));
}

static int mp_transport_rank(yyjson_val *kind, yyjson_val *preferred) {
  if (!absent(preferred)) {
    size_t i, n;
    yyjson_val *item;
    yyjson_arr_foreach(preferred, i, n, item) if (ext_same(item, kind)) return (int)i;
    return -1;
  }
  static const char *const defaults[] = {"android_binder", "ios_app_group",
                                         "paired_session", "universal_link",
                                         "wasm_local"};
  for (int i = 0; i < 5; i++)
    if (eq(kind, defaults[i]))
      return i;
  return -1;
}

static int mp_binding_matches_req(yyjson_val *b, yyjson_val *r) {
  if (!absent(get(r, "identity")) &&
      !ext_same_identity(get(b, "identity"), get(r, "identity")))
    return 0;
  if (!absent(provider_id(r)) &&
      !ext_same(get(get(b, "identity"), "id"), provider_id(r)))
    return 0;
  return ext_lookup(b, get(r, "contract"), get(r, "operation")) != NULL;
}

static ext_pledge_status mp_select(yyjson_val *v, ext_pledge_buffer *out) {
  if (!EXT_FIELDS(v, "candidates", "requirement", "policy"))
    return EXT_PLEDGE_INVALID;
  yyjson_val *cands = get(v, "candidates"), *req = get(v, "requirement"),
             *policy = get(v, "policy");
  if (!list(cands, 0, 64) || !requirement(req))
    return EXT_PLEDGE_INVALID;
  yyjson_val *preferred = NULL, *allowed_bounds = NULL;
  int allow_fg = 1, require_stream = 0;
  if (!absent(policy)) {
    if (!EXT_FIELDS(policy, "preferredTransports", "allowForegroundSwitch",
                    "requireStreaming", "allowedBoundaries") ||
        !optional_bool(get(policy, "allowForegroundSwitch")) ||
        !optional_bool(get(policy, "requireStreaming")) ||
        !boundary_list(get(policy, "allowedBoundaries")))
      return EXT_PLEDGE_INVALID;
    preferred = get(policy, "preferredTransports");
    if (!absent(preferred)) {
      if (!list(preferred, 0, 5))
        return EXT_PLEDGE_INVALID;
      size_t i, n, j, m;
      yyjson_val *t, *earlier;
      yyjson_arr_foreach(preferred, i, n, t) {
        if (!mp_known_transport(t))
          return EXT_PLEDGE_INVALID;
        EXT_ARR_BEFORE(preferred, i, j, m, earlier)
        if (ext_same(t, earlier)) return EXT_PLEDGE_INVALID;
      }
    }
    if (!absent(get(policy, "allowForegroundSwitch")))
      allow_fg = yyjson_get_bool(get(policy, "allowForegroundSwitch"));
    if (!absent(get(policy, "requireStreaming")))
      require_stream = yyjson_get_bool(get(policy, "requireStreaming"));
    allowed_bounds = get(policy, "allowedBoundaries");
  }
  size_t i, n;
  yyjson_val *c;
  /* Validate every candidate up front so malformed entries always fail invalid. */
  yyjson_arr_foreach(cands, i, n, c) {
    ext_pledge_status s = mp_binding_check(c);
    if (s)
      return s;
  }
  /* A record a directory introduced (introducedBy) never stands in for one the
   * consumer made first-hand (docs/peer-directory.md, step 4). Records are
   * compared per transport kind, since pins are: a record of another kind is
   * another route to the peer, not a rival to it. Among the candidates that meet
   * the requirement, for one identity and one kind:
   * - an introduced record that repeats a first-hand or earlier one (the same
   *   transport) adds nothing and is skipped;
   * - an introduced record whose pins differ from the first-hand one's (another
   *   certificate, key, App Group or package) is a conflict: mismatch, whatever
   *   the policy would choose;
   * - two directories introducing different pins leave the choice to the user:
   *   ambiguous. */
  unsigned char skip[64] = {0};
  int conflict = 0;
  yyjson_arr_foreach(cands, i, n, c) {
    if (absent(get(c, "introducedBy")) || !mp_binding_matches_req(c, req))
      continue;
    size_t j, m;
    yyjson_val *d;
    int first_hand = 0, first_hand_same = 0;
    yyjson_arr_foreach(cands, j, m, d) {
      if (j == i || !mp_binding_matches_req(d, req) ||
          !ext_same_identity(get(c, "identity"), get(d, "identity")) ||
          !ext_same(get(get(c, "transport"), "kind"), get(get(d, "transport"), "kind")))
        continue;
      int same = yyjson_equals(get(c, "transport"), get(d, "transport"));
      if (absent(get(d, "introducedBy"))) {
        first_hand = 1;
        first_hand_same |= same;
      } else if (same) {
        if (j < i)
          skip[i] = 1;
      } else if (!ext_same_identity(get(c, "introducedBy"), get(d, "introducedBy"))) {
        conflict = 1;
      }
    }
    if (first_hand && !first_hand_same)
      return EXT_PLEDGE_MISMATCH;
    if (first_hand_same)
      skip[i] = 1;
  }
  int matched = 0, best_rank = 1000, best_count = 0;
  yyjson_val *best = NULL;
  yyjson_arr_foreach(cands, i, n, c) {
    if (!mp_binding_matches_req(c, req))
      continue;
    matched = 1;
    if (skip[i])
      continue;
    yyjson_val *t = get(c, "transport"), *kind = get(t, "kind");
    int rank = mp_transport_rank(kind, absent(preferred) ? NULL : preferred);
    if (rank < 0)
      continue;
    int streaming = eq(kind, "ios_app_group") || eq(kind, "paired_session") ||
                    (eq(kind, "android_binder") && yyjson_get_bool(get(t, "supportsFd")));
    int fg = eq(kind, "universal_link");
    const char *bound = eq(kind, "wasm_local") ? "runtime" : "process";
    if (!allow_fg && fg)
      continue;
    if (require_stream && !streaming)
      continue;
    if (!absent(allowed_bounds) && yyjson_arr_size(allowed_bounds) > 0) {
      int ok = 0;
      size_t j, m;
      yyjson_val *b;
      yyjson_arr_foreach(allowed_bounds, j, m, b) if (eq(b, bound)) ok = 1;
      if (!ok)
        continue;
    }
    if (rank < best_rank) {
      best_rank = rank;
      best = c;
      best_count = 1;
    } else if (rank == best_rank) {
      best_count++;
    }
  }
  if (!matched)
    return EXT_PLEDGE_NOT_FOUND;
  if (conflict)
    return EXT_PLEDGE_AMBIGUOUS;
  if (!best)
    return EXT_PLEDGE_DENIED;
  if (best_count > 1)
    return EXT_PLEDGE_AMBIGUOUS;
  return output(best, out);
}

/* ext.peer.directory/v1 (docs/peer-directory.md). A `list` request, every field
 * optional: contract, operation (needs contract), identity, transports (1..5
 * distinct kinds) and limit (1..64, default 32). Its 4 KiB bound is on the bytes
 * a directory receives, which the SDK's directory checks (too_large). */
#define PD_DEFAULT_LIMIT 32
#define PD_MAX_LIMIT 64
#define PD_MAX_RECORDS 1024
static int pd_request(yyjson_val *r, int64_t *limit) {
  if (!EXT_FIELDS(r, "contract", "operation", "identity", "transports", "limit"))
    return 0;
  yyjson_val *contract = get(r, "contract"), *op = get(r, "operation"),
             *id = get(r, "identity"), *ts = get(r, "transports"), *l = get(r, "limit");
  if (!absent(contract) && (!EXT_FIELDS(contract, "name", "version") || !ext_ref(contract)))
    return 0;
  if (!absent(op) && (absent(contract) || !ext_text(op, 0, 0)))
    return 0;
  if (!absent(id) && !ext_identity(id))
    return 0;
  if (!absent(ts)) {
    if (!list(ts, 1, 5))
      return 0;
    size_t i, n, j, m;
    yyjson_val *t, *earlier;
    yyjson_arr_foreach(ts, i, n, t) {
      if (!mp_known_transport(t))
        return 0;
      EXT_ARR_BEFORE(ts, i, j, m, earlier)
      if (ext_same(t, earlier)) return 0;
    }
  }
  *limit = PD_DEFAULT_LIMIT;
  if (!absent(l) && (!ext_int64(l, limit) || *limit < 1 || *limit > PD_MAX_LIMIT))
    return 0;
  return 1;
}

/* Whether a valid binding meets a valid request's filter. */
static int pd_matches(yyjson_val *b, yyjson_val *r) {
  yyjson_val *contract = get(r, "contract"), *ts = get(r, "transports");
  if (!absent(get(r, "identity")) &&
      !ext_same_identity(get(b, "identity"), get(r, "identity")))
    return 0;
  if (!absent(ts) && !contains(ts, get(get(b, "transport"), "kind")))
    return 0;
  if (absent(contract))
    return 1;
  if (!absent(get(r, "operation")))
    return ext_lookup(b, contract, get(r, "operation")) != NULL;
  size_t i, n;
  yyjson_val *c;
  yyjson_arr_foreach(get(b, "contracts"), i, n, c) if (ext_same_ref(c, contract)) return 1;
  return 0;
}

static ext_pledge_status pd_request_validate(yyjson_val *v, ext_pledge_buffer *out) {
  int64_t limit;
  if (!pd_request(v, &limit))
    return EXT_PLEDGE_INVALID;
  return output(v, out);
}

/* The directory's side: {directory, request, bindings, maxBytes?}. Answers with
 * the records that meet the filter, up to the limit and, when maxBytes is given
 * (a handoff carries 32 KiB), as many as fit in that many bytes, each one
 * introduced in the directory's own name. A record the directory holds that is
 * not a valid binding is its own fault: invalid. */
static ext_pledge_status pd_answer(yyjson_val *v, ext_pledge_buffer *out) {
  if (!EXT_FIELDS(v, "directory", "request", "bindings", "maxBytes"))
    return EXT_PLEDGE_INVALID;
  yyjson_val *dir = get(v, "directory"), *req = get(v, "request"),
             *records = get(v, "bindings"), *mb = get(v, "maxBytes");
  int64_t limit, max_bytes = 0;
  if (!ext_identity(dir) || !pd_request(req, &limit) || !list(records, 0, PD_MAX_RECORDS))
    return EXT_PLEDGE_INVALID;
  if (!absent(mb) && (!ext_int64(mb, &max_bytes) || max_bytes < 128 ||
                      max_bytes > (int64_t)EXT_PLEDGE_HOST_MAX_FRAME))
    return EXT_PLEDGE_INVALID;
  size_t i, n;
  yyjson_val *b;
  yyjson_arr_foreach(records, i, n, b) {
    ext_pledge_status s = mp_binding_check(b);
    if (s)
      return s;
  }
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *root = doc ? yyjson_mut_obj(doc) : NULL, *arr = doc ? yyjson_mut_arr(doc) : NULL;
  if (!root || !arr) {
    yyjson_mut_doc_free(doc);
    return EXT_PLEDGE_NOMEM;
  }
  /* {"bindings":[],"truncated":false} and a comma between records. */
  size_t used = 34, count = 0;
  int truncated = 0;
  yyjson_arr_foreach(records, i, n, b) {
    if (!pd_matches(b, req))
      continue;
    if ((int64_t)count == limit) {
      truncated = 1;
      break;
    }
    yyjson_mut_val *copy = yyjson_val_mut_copy(doc, b);
    yyjson_mut_val *by = yyjson_val_mut_copy(doc, dir);
    if (!copy || !by) {
      yyjson_mut_doc_free(doc);
      return EXT_PLEDGE_NOMEM;
    }
    yyjson_mut_obj_remove_key(copy, "introducedBy");
    if (!yyjson_mut_obj_add_val(doc, copy, "introducedBy", by)) {
      yyjson_mut_doc_free(doc);
      return EXT_PLEDGE_NOMEM;
    }
    if (max_bytes) {
      size_t len = 0;
      char *text = yyjson_mut_val_write(copy, 0, &len);
      if (!text) {
        yyjson_mut_doc_free(doc);
        return EXT_PLEDGE_NOMEM;
      }
      free(text);
      if ((int64_t)(used + len + (count ? 1 : 0)) > max_bytes) {
        truncated = 1;
        break;
      }
      used += len + (count ? 1 : 0);
    }
    yyjson_mut_arr_append(arr, copy);
    count++;
  }
  yyjson_mut_obj_add_val(doc, root, "bindings", arr);
  yyjson_mut_obj_add_bool(doc, root, "truncated", truncated);
  yyjson_mut_doc_set_root(doc, root);
  out->data = (uint8_t *)yyjson_mut_write(doc, 0, &out->len);
  yyjson_mut_doc_free(doc);
  return out->data ? EXT_PLEDGE_OK : EXT_PLEDGE_NOMEM;
}

/* The consumer's side: {directory, request, result}, where directory is the
 * identity of the consumer's own binding to the directory. Steps 1 to 3 of
 * docs/peer-directory.md, over the whole result: every record a valid binding
 * that carries introducedBy (else invalid), introduced in that directory's name
 * and meeting the filter (else mismatch), no more of them than the limit. */
static ext_pledge_status pd_result_check(yyjson_val *v, ext_pledge_buffer *out) {
  if (!EXT_FIELDS(v, "directory", "request", "result"))
    return EXT_PLEDGE_INVALID;
  yyjson_val *dir = get(v, "directory"), *req = get(v, "request"), *res = get(v, "result");
  int64_t limit;
  if (!ext_identity(dir) || !pd_request(req, &limit) ||
      !EXT_FIELDS(res, "bindings", "truncated") || !yyjson_is_bool(get(res, "truncated")))
    return EXT_PLEDGE_INVALID;
  yyjson_val *records = get(res, "bindings"), *b;
  if (!list(records, 0, (size_t)limit))
    return EXT_PLEDGE_INVALID;
  size_t i, n;
  yyjson_arr_foreach(records, i, n, b) {
    if (mp_binding_check(b) || absent(get(b, "introducedBy")))
      return EXT_PLEDGE_INVALID;
  }
  yyjson_arr_foreach(records, i, n, b) {
    if (!ext_same_identity(get(b, "introducedBy"), dir) || !pd_matches(b, req))
      return EXT_PLEDGE_MISMATCH;
  }
  return output(res, out);
}

static ext_pledge_status dispatch(const char *op, yyjson_val *v, ext_pledge_buffer *out) {
  yyjson_val *result = NULL;
  if (!strncmp(op, "package.", 8) || !strncmp(op, "bundle.", 7))
    return ext_package_service(op, v, out);
  if (!strcmp(op, "resource.operation.select")) {
    ext_pledge_status status = resource_operation_pick(v, &result);
    return status ? status : output(result, out);
  }
  if (!strcmp(op, "resource.call.request.validate")) {
    if (!EXT_FIELDS(v, "resource", "contract", "operation", "input") ||
        !resource_reference(get(v, "resource")) ||
        !EXT_FIELDS(get(v, "contract"), "name", "version") || !ext_ref(get(v, "contract")) ||
        !ext_text(get(v, "operation"), 0, 0) || !get(v, "input"))
      return EXT_PLEDGE_INVALID;
    return output(v, out);
  }
  if (!strcmp(op, "resource.call.validate") || !strcmp(op, "resource.result.validate")) {
    if (!EXT_FIELDS(v, "selection", "payload") || !get(v, "payload"))
      return EXT_PLEDGE_INVALID;
    yyjson_val *selection = get(v, "selection"), *payload = get(v, "payload");
    ext_pledge_status status = resource_operation_pick(selection, &result);
    if (status)
      return status;
    const char *schema = !strcmp(op, "resource.result.validate") ? "output" : "input";
    if (!ext_schema_check(get(result, schema), payload))
      return EXT_PLEDGE_INVALID;
    return output(payload, out);
  }
  if (!strcmp(op, "resource.error.validate"))
    return resource_error(v, out);
  if (!strcmp(op, "resource.response.validate"))
    return resource_response(v, out);
  if (!strcmp(op, "resource.request.validate"))
    return resource_request(v, out);
  if (!strcmp(op, "route.resolve"))
    return routes(v, out);
  if (!strcmp(op, "catalog.validate")) {
    if (!catalog_valid(v))
      return EXT_PLEDGE_INVALID;
    result = v;
  } else if (!strcmp(op, "catalog.select")) {
    if (!EXT_FIELDS(v, "index", "target") || !catalog_valid(get(v, "index")) ||
        !catalog_target(get(v, "target")))
      return EXT_PLEDGE_INVALID;
    result = get(get(get(v, "index"), "packages"), yyjson_get_str(get(v, "target")));
    if (!result)
      return EXT_PLEDGE_NOT_FOUND;
  } else if (!strcmp(op, "descriptor.validate")) {
    if (!ext_descriptor(v))
      return EXT_PLEDGE_INVALID;
    result = v;
  } else if (!strcmp(op, "descriptor.match")) {
    if (!EXT_FIELDS(v, "selected", "actual") ||
        !ext_descriptor(get(v, "selected")) ||
        !ext_descriptor(get(v, "actual")))
      return EXT_PLEDGE_INVALID;
    if (!ext_match(get(v, "selected"), get(v, "actual")))
      return EXT_PLEDGE_MISMATCH;
  } else if (!strcmp(op, "descriptor.select")) {
    if (!EXT_FIELDS(v, "candidates", "requirement"))
      return EXT_PLEDGE_INVALID;
    ext_pledge_status s =
        select_descriptor(get(v, "candidates"), get(v, "requirement"), &result);
    if (s)
      return s;
  } else if (!strcmp(op, "descriptor.requirements")) {
    if (!EXT_FIELDS(v, "descriptor", "requirements") ||
        !ext_descriptor(get(v, "descriptor")) ||
        !yyjson_is_arr(get(v, "requirements")))
      return EXT_PLEDGE_INVALID;
    size_t i, n;
    yyjson_val *r;
    yyjson_arr_foreach(get(v, "requirements"), i, n, r) {
      if (!requirement(r))
        return EXT_PLEDGE_INVALID;
      if (!satisfies(get(v, "descriptor"), r))
        return EXT_PLEDGE_NOT_FOUND;
    }
  } else if (!strcmp(op, "endpoint.check")) {
    /* An endpoint's shape, which no policy changes (endpoint.Decode). */
    ext_pledge_status s = ext_endpoint_check(v);
    if (s)
      return s;
    result = v;
  } else if (!strcmp(op, "endpoint.validate")) {
    /* An endpoint against what a host admits (Endpoint.Validate). */
    ext_endpoint_policy policy;
    if (!EXT_FIELDS(v, "endpoint", "policy") || !get(v, "endpoint") ||
        !ext_endpoint_policy_parse(get(v, "policy"), &policy))
      return EXT_PLEDGE_INVALID;
    ext_pledge_status s = ext_endpoint_validate(get(v, "endpoint"), &policy);
    if (s)
      return s;
    result = get(v, "endpoint");
  } else if (!strcmp(op, "frame.validate")) {
    /* One tagged frame as it travels between a host and a plugin. The Go
     * reference is the frame types' Decode and Validate (reverse.go). */
    yyjson_val *tag = get(v, "frame");
    ext_pledge_status s = EXT_PLEDGE_PROTOCOL;
    if (yyjson_equals_str(tag, "progress")) {
      ext_progress_event event;
      yyjson_val *parent;
      s = ext_progress_frame(v, &event, &parent);
    } else if (yyjson_equals_str(tag, "reverse_request")) {
      ext_reverse_request request;
      s = ext_reverse_request_frame(v, &request);
    }
    if (s)
      return s;
    result = v;
  } else if (!strcmp(op, "protocol.negotiate")) {
    if (!EXT_FIELDS(v, "preferred", "offered") ||
        !ext_protocols(get(v, "preferred")) ||
        !ext_protocols(get(v, "offered")))
      return EXT_PLEDGE_INVALID;
    result = ext_negotiate(get(v, "preferred"), get(v, "offered"));
    if (!result)
      return EXT_PLEDGE_UNSUPPORTED;
  } else if (!strcmp(op, "request.validate")) {
    if (!EXT_FIELDS(v, "descriptor", "request") ||
        !ext_descriptor(get(v, "descriptor")))
      return EXT_PLEDGE_INVALID;
    int64_t deadline;
    ext_pledge_status s =
        ext_request(get(v, "descriptor"), get(v, "request"), &deadline);
    if (s)
      return s;
    result = get(v, "request");
  } else if (!strcmp(op, "response.validate")) {
    if (!EXT_FIELDS(v, "response", "requestID") ||
        !ext_text(get(v, "requestID"), 1, 0))
      return EXT_PLEDGE_INVALID;
    ext_pledge_status s =
        ext_response(get(v, "response"), yyjson_get_str(get(v, "requestID")));
    if (s)
      return s;
    result = get(v, "response");
  } else if (!strcmp(op, "schema.validate")) {
    unsigned budget = 1024;
    if (!ext_schema_valid(v, 0, &budget))
      return EXT_PLEDGE_INVALID;
    result = v;
  } else if (!strcmp(op, "schema.check")) {
    if (!EXT_FIELDS(v, "schema", "value") || !get(v, "value"))
      return EXT_PLEDGE_INVALID;
    unsigned budget = 1024;
    if (!ext_schema_valid(get(v, "schema"), 0, &budget) ||
        !ext_schema_check(get(v, "schema"), get(v, "value")))
      return EXT_PLEDGE_INVALID;
  } else if (!strcmp(op, "envelope.validate")) {
    ext_pledge_status s = envelope_validate_service(v, &result);
    if (s)
      return s;
  } else if (!strcmp(op, "handoff.outer.validate")) {
    return mp_handoff_outer_validate(v, out);
  } else if (!strcmp(op, "handoff.request.validate")) {
    return mp_handoff_request_validate(v, out);
  } else if (!strcmp(op, "handoff.response.validate")) {
    return mp_handoff_response_validate(v, out);
  } else if (!strcmp(op, "mobile.peer.binding.validate")) {
    ext_pledge_status s = mp_binding_check(v);
    if (s)
      return s;
    result = v;
  } else if (!strcmp(op, "mobile.peer.select")) {
    return mp_select(v, out);
  } else if (!strcmp(op, "peer.directory.request.validate")) {
    return pd_request_validate(v, out);
  } else if (!strcmp(op, "peer.directory.answer")) {
    return pd_answer(v, out);
  } else if (!strcmp(op, "peer.directory.result.check")) {
    return pd_result_check(v, out);
  } else
    return EXT_PLEDGE_UNSUPPORTED;
  return output(result, out);
}
ext_pledge_status ext_pledge_services_call(const char *operation, const uint8_t *input,
                           size_t len, ext_pledge_buffer *out) {
  if (!out)
    return EXT_PLEDGE_INVALID;
  *out = (ext_pledge_buffer){0};
  if (!operation)
    return EXT_PLEDGE_INVALID;
  yyjson_doc *doc = ext_parse(input, len);
  if (!doc)
    return EXT_PLEDGE_INVALID;
  ext_pledge_status s = dispatch(operation, yyjson_doc_get_root(doc), out);
  yyjson_doc_free(doc);
  if (s)
    ext_pledge_buffer_free(out);
  return s;
}

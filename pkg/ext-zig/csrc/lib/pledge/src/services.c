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

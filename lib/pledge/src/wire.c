#define _GNU_SOURCE
#include "platform.h"
#include "wire.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int key_compare(const void *a, const void *b) {
  yyjson_val *x = *(yyjson_val *const *)a, *y = *(yyjson_val *const *)b;
  size_t nx = yyjson_get_len(x), ny = yyjson_get_len(y);
  int c = memcmp(yyjson_get_str(x), yyjson_get_str(y), nx < ny ? nx : ny);
  return c ? c : (nx > ny) - (nx < ny);
}
static int unique(yyjson_val *v, unsigned depth) {
  if (depth > 64)
    return 0;
  size_t i, n;
  yyjson_val *k, *child;
  if (yyjson_is_obj(v)) {
    n = yyjson_obj_size(v);
    yyjson_val **keys = n ? malloc(n * sizeof(*keys)) : NULL;
    if (n && !keys)
      return 0;
    yyjson_obj_foreach(v, i, n, k, child) {
      keys[i] = k;
      if (!unique(child, depth + 1)) {
        free(keys);
        return 0;
      }
    }
    if (n > 1)
      qsort(keys, n, sizeof(*keys), key_compare);
    for (i = 1; i < n; i++) {
      if (!key_compare(&keys[i - 1], &keys[i])) {
        free(keys);
        return 0;
      }
    }
    free(keys);
  } else if (yyjson_is_arr(v)) {
    yyjson_arr_foreach(v, i, n, child) if (!unique(child, depth + 1)) return 0;
  }
  return 1;
}
yyjson_doc *ext_parse(const uint8_t *data, size_t len) {
  if (!data || !len || len > EXT_PLEDGE_HOST_MAX_FRAME)
    return NULL;
  /* Bound nesting before parsing/allocating. Full syntax and UTF-8 are checked
   * by yyjson. Retain number ext_text: payload precision must not depend on C
   * types. */
  unsigned depth = 0;
  int string = 0, escape = 0;
  for (size_t i = 0; i < len; i++) {
    uint8_t c = data[i];
    if (string) {
      if (escape)
        escape = 0;
      else if (c == '\\')
        escape = 1;
      else if (c == '"')
        string = 0;
    } else if (c == '"')
      string = 1;
    else if (c == '[' || c == '{') {
      if (++depth > 65)
        return NULL;
    } else if (c == ']' || c == '}') {
      if (!depth)
        return NULL;
      depth--;
    }
  }
  yyjson_doc *d =
      yyjson_read((const char *)data, len, YYJSON_READ_NUMBER_AS_RAW);
  if (d && !unique(yyjson_doc_get_root(d), 0)) {
    yyjson_doc_free(d);
    return NULL;
  }
  return d;
}
ext_pledge_status ext_pledge_host_validate_json(const uint8_t *data, size_t len) {
  yyjson_doc *d = ext_parse(data, len);
  if (!d)
    return EXT_PLEDGE_INVALID;
  yyjson_doc_free(d);
  return EXT_PLEDGE_OK;
}
static yyjson_val *get(yyjson_val *o, const char *k) {
  return yyjson_obj_get(o, k);
}
int ext_fields(yyjson_val *o, const char *const *names, size_t count) {
  if (!yyjson_is_obj(o))
    return 0;
  size_t i, n;
  yyjson_val *k, *v;
  yyjson_obj_foreach(o, i, n, k, v) {
    size_t j;
    for (j = 0; j < count; j++)
      if (yyjson_equals_str(k, names[j]))
        break;
    if (j == count)
      return 0;
  }
  return 1;
}
#define FIELDS(v, ...)                                                         \
  ext_fields(v, (const char *const[]){__VA_ARGS__},                            \
             sizeof((const char *const[]){__VA_ARGS__}) / sizeof(char *))
int ext_text(yyjson_val *v, int revision, int optional) {
  if (!v || yyjson_is_null(v))
    return optional;
  if (!yyjson_is_str(v))
    return 0;
  size_t n = yyjson_get_len(v);
  const unsigned char *s = (const unsigned char *)yyjson_get_str(v);
  if (!n)
    return optional;
  if (n > 256)
    return 0;
  for (size_t i = 0; i < n; i++) {
    int alnum = (s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') ||
                (revision && s[i] >= 'A' && s[i] <= 'Z');
    if (!alnum &&
        !(i && (s[i] == '.' || s[i] == '_' || s[i] == '/' || s[i] == '-' ||
                (revision && (s[i] == ':' || s[i] == '+')))))
      return 0;
  }
  return 1;
}
int ext_same(yyjson_val *a, yyjson_val *b) {
  if (yyjson_is_null(a))
    a = NULL;
  if (yyjson_is_null(b))
    b = NULL;
  if (!a)
    return !b || yyjson_equals_str(b, "");
  if (!b)
    return yyjson_equals_str(a, "");
  return yyjson_is_str(a) && yyjson_is_str(b) &&
         yyjson_get_len(a) == yyjson_get_len(b) &&
         !memcmp(yyjson_get_str(a), yyjson_get_str(b), yyjson_get_len(a));
}
int ext_identity(yyjson_val *v) {
  return FIELDS(v, "id", "revision", "version") &&
         ext_text(get(v, "id"), 0, 0) && ext_text(get(v, "revision"), 1, 0) &&
         ext_text(get(v, "version"), 1, 1);
}
int ext_same_identity(yyjson_val *a, yyjson_val *b) {
  return ext_same(get(a, "id"), get(b, "id")) &&
         ext_same(get(a, "revision"), get(b, "revision")) &&
         ext_same(get(a, "version"), get(b, "version"));
}
int ext_ref(yyjson_val *v) {
  return ext_text(get(v, "name"), 0, 0) && ext_text(get(v, "version"), 1, 0);
}
int ext_same_ref(yyjson_val *a, yyjson_val *b) {
  return ext_same(get(a, "name"), get(b, "name")) &&
         ext_same(get(a, "version"), get(b, "version"));
}
yyjson_val *ext_lookup(yyjson_val *d, yyjson_val *r, yyjson_val *name) {
  size_t i, n, j, m;
  yyjson_val *c, *o;
  yyjson_arr_foreach(get(d, "contracts"), i, n, c) if (ext_same_ref(c, r)) {
    yyjson_arr_foreach(get(c, "operations"), j, m,
                       o) if (ext_same(get(o, "name"), name)) return o;
  }
  return NULL;
}
/* Operations that observe state may never declare "privilege": "elevated". */
static int unprivileged_only_operation(yyjson_val *name) {
  return yyjson_equals_str(name, "inventory") ||
         yyjson_equals_str(name, "observe") ||
         yyjson_equals_str(name, "list") ||
         yyjson_equals_str(name, "programs");
}
static int privilege_valid(yyjson_val *priv, yyjson_val *op_name, int allow_elevated) {
  if (!priv || yyjson_is_null(priv))
    return 1;
  if (!yyjson_is_str(priv))
    return 0;
  if (yyjson_equals_str(priv, ""))
    return 1;
  if (!yyjson_equals_str(priv, "elevated"))
    return 0;
  return allow_elevated && !unprivileged_only_operation(op_name);
}
/* A list of contracts, as in a descriptor's "contracts" and "reverse": distinct
 * name/version references, each with 1..256 operations of distinct names.
 * min and max bound the list length. progress says whether an operation may
 * carry the optional boolean "progress" or "privilege": "elevated": a plugin
 * declares them for operations it serves, never for the host operations it calls. */
static int contracts_valid(yyjson_val *cs, size_t min, size_t max,
                           int progress) {
  yyjson_val *c, *o;
  size_t i, n, j, m;
  if (!yyjson_is_arr(cs) || yyjson_arr_size(cs) < min ||
      yyjson_arr_size(cs) > max)
    return 0;
  yyjson_arr_foreach(cs, i, n, c) {
    if (!FIELDS(c, "name", "version", "operations") || !ext_ref(c))
      return 0;
    size_t k, z;
    yyjson_val *earlier;
    EXT_ARR_BEFORE(cs, i, k, z, earlier) if (ext_same_ref(c, earlier)) return 0;
    yyjson_val *ops = get(c, "operations");
    if (!yyjson_is_arr(ops) || !yyjson_arr_size(ops) ||
        yyjson_arr_size(ops) > 256)
      return 0;
    yyjson_arr_foreach(ops, j, m, o) {
      yyjson_val *flag = get(o, "progress");
      if (flag && yyjson_is_null(flag))
        flag = NULL; /* null decodes as false in Go */
      yyjson_val *name = get(o, "name");
      if (!FIELDS(o, "name", "surface", "progress", "privilege") ||
          !ext_text(name, 0, 0) ||
          yyjson_equals_str(name, "session.hello") ||
          !ext_text(get(o, "surface"), 0, 1) ||
          (flag && !yyjson_is_bool(flag)) ||
          (flag && yyjson_get_bool(flag) && !progress) ||
          !privilege_valid(get(o, "privilege"), name, progress))
        return 0;
      size_t x, y;
      yyjson_val *sibling;
      EXT_ARR_BEFORE(ops, j, x, y, sibling)
      if (ext_same(name, get(sibling, "name"))) return 0;
    }
  }
  return 1;
}
static int descriptor_fields(yyjson_val *d, size_t min_contracts) {
  yyjson_val *contracts = get(d, "contracts");
  if (!ext_identity(get(d, "identity"))) return 0;
  if (!(min_contracts == 0 && !contracts) && !contracts_valid(contracts, min_contracts, 64, 1)) return 0;
  yyjson_val *reverse=get(d,"reverse");
  return !reverse || yyjson_is_null(reverse) || contracts_valid(reverse,0,64,0);
}
int ext_descriptor_fields(yyjson_val *d) { return descriptor_fields(d, 1); }
/* A package manifest describes what a package serves the way a descriptor does,
 * except that a package with no entrypoint starts nothing and so serves nothing:
 * it ships files only, such as a program its launchers put on PATH, and may
 * declare no contracts. A package with an entrypoint still declares 1..64. */
int ext_package_descriptor_fields(yyjson_val *m) {
  yyjson_val *e = get(m, "entrypoints");
  return descriptor_fields(m, yyjson_is_arr(e) && yyjson_arr_size(e) ? 1 : 0);
}
int ext_descriptor(yyjson_val *d) {
  return FIELDS(d,"apiVersion","identity","contracts","reverse") &&
    yyjson_equals_str(get(d,"apiVersion"),"ext.io.pc/v1") && ext_descriptor_fields(d);
}
/* "progress" absent and false are the same declaration. */
static int progress_of(yyjson_val *op) {
  yyjson_val *flag = get(op, "progress");
  return flag && yyjson_is_bool(flag) && yyjson_get_bool(flag);
}
/* "privilege" absent, null, and "" are unprivileged; "elevated" is elevated. */
static int privilege_of(yyjson_val *op) {
  yyjson_val *priv = get(op, "privilege");
  return priv && yyjson_is_str(priv) && yyjson_equals_str(priv, "elevated");
}
/* The two lists declare the same contracts with the same operations, surfaces,
 * progress flags and privilege declarations, in any order. Both are valid lists. */
static int contracts_match(yyjson_val *a, yyjson_val *b) {
  size_t i, n, j, m;
  yyjson_val *c, *o;
  size_t na = (a && yyjson_is_arr(a)) ? yyjson_arr_size(a) : 0;
  size_t nb = (b && yyjson_is_arr(b)) ? yyjson_arr_size(b) : 0;
  if (na != nb)
    return 0;
  if (!na)
    return 1;
  yyjson_arr_foreach(a, i, n, c) {
    yyjson_val *match = NULL;
    size_t k, z;
    yyjson_val *bc;
    yyjson_arr_foreach(b, k, z, bc) if (ext_same_ref(c, bc)) {
      match = bc;
      break;
    }
    if (!match || yyjson_arr_size(get(c, "operations")) !=
                      yyjson_arr_size(get(match, "operations")))
      return 0;
    yyjson_arr_foreach(get(c, "operations"), j, m, o) {
      yyjson_val *other = NULL, *candidate;
      size_t x, y;
      yyjson_arr_foreach(get(match, "operations"), x, y, candidate) if (
          ext_same(get(o, "name"), get(candidate, "name"))) {
        other = candidate;
        break;
      }
      if (!other || !ext_same(get(o, "surface"), get(other, "surface")) ||
          progress_of(o) != progress_of(other) ||
          privilege_of(o) != privilege_of(other))
        return 0;
    }
  }
  return 1;
}
int ext_match(yyjson_val *a, yyjson_val *b) {
  return ext_descriptor(b) &&
         ext_same_identity(get(a, "identity"), get(b, "identity")) &&
         contracts_match(get(a, "contracts"), get(b, "contracts")) &&
         contracts_match(get(a, "reverse"), get(b, "reverse"));
}
yyjson_val **ext_arr_snapshot(yyjson_val *arr) {
  size_t n = yyjson_arr_size(arr), i, max;
  yyjson_val *v, **out = malloc((n ? n : 1) * sizeof(*out));
  if (!out)
    return NULL;
  yyjson_arr_foreach(arr, i, max, v) out[i] = v;
  return out;
}
void ext_wall_clock(int64_t *seconds, int32_t *nanoseconds) {
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  *seconds = (int64_t)ts.tv_sec;
  *nanoseconds = (int32_t)ts.tv_nsec;
}
int64_t ext_wall_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static int digits(const char *s, size_t n) {
  int v = 0;
  for (size_t i = 0; i < n; i++) {
    if (s[i] < '0' || s[i] > '9')
      return -1;
    v = v * 10 + s[i] - '0';
  }
  return v;
}
/* Days from 1970-01-01 to a date of the proleptic Gregorian calendar. This does
 * not use the platform's timegm, which differs in the years it accepts (it fails
 * for year 1, and _mkgmtime stops at 3000). */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d) {
  y -= m <= 2;
  int64_t era = (y >= 0 ? y : y - 399) / 400;
  unsigned yoe = (unsigned)(y - era * 400);
  unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int64_t)doe - 719468;
}
/* An RFC 3339 time as the seconds since the Unix epoch and the nanoseconds of
 * the instant it names (fraction digits past the ninth are dropped, as Go's
 * parser does). Zero when v is not one. */
static int instant(yyjson_val *v, int64_t *seconds, int32_t *nanoseconds) {
  if (!yyjson_is_str(v))
    return 0;
  const char *s = yyjson_get_str(v);
  size_t n = yyjson_get_len(v), p = 19;
  if (n < 20 || s[4] != '-' || s[7] != '-' || s[10] != 'T' || s[13] != ':' ||
      s[16] != ':')
    return 0;
  int y = digits(s, 4), mo = digits(s + 5, 2), d = digits(s + 8, 2),
      h = digits(s + 11, 2), mi = digits(s + 14, 2), se = digits(s + 17, 2);
  static const int days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  if (y < 1 || mo < 1 || mo > 12 || d < 1 ||
      d > days[mo - 1] +
              (mo == 2 && y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) ||
      h < 0 || h > 23 || mi < 0 || mi > 59 || se < 0 || se > 59)
    return 0;
  int32_t fraction = 0;
  if (p < n && s[p] == '.') {
    size_t start = ++p, kept = 0;
    while (p < n && s[p] >= '0' && s[p] <= '9') {
      if (kept < 9) {
        fraction = fraction * 10 + (s[p] - '0');
        kept++;
      }
      p++;
    }
    if (p == start)
      return 0;
    for (; kept < 9; kept++)
      fraction *= 10;
  }
  int offset = 0;
  if (p + 1 == n && s[p] == 'Z') {
  } else if (p + 6 == n && (s[p] == '+' || s[p] == '-') && s[p + 3] == ':') {
    int oh = digits(s + p + 1, 2), om = digits(s + p + 4, 2);
    if (oh < 0 || oh > 23 || om < 0 || om > 59)
      return 0;
    offset = (oh * 60 + om) * 60 * (s[p] == '+' ? 1 : -1);
  } else
    return 0;
  *seconds = days_from_civil(y, (unsigned)mo, (unsigned)d) * 86400 + h * 3600 +
             mi * 60 + se - offset;
  *nanoseconds = fraction;
  return 1;
}
/* Go's zero time, 0001-01-01T00:00:00Z, which a time field left out decodes to. */
#define EXT_ZERO_TIME_SECONDS (-62135596800LL)
int ext_instant(yyjson_val *v, int64_t *seconds, int32_t *nanoseconds) {
  return instant(v, seconds, nanoseconds);
}
int ext_instant_is_zero(int64_t seconds, int32_t nanoseconds) {
  return seconds == EXT_ZERO_TIME_SECONDS && !nanoseconds;
}
static int64_t timestamp(yyjson_val *v) {
  int64_t seconds;
  int32_t nanoseconds;
  /* The zero time is no time at all, whichever way it is spelled. */
  if (!instant(v, &seconds, &nanoseconds) ||
      ext_instant_is_zero(seconds, nanoseconds))
    return -1;
  /* The ABI schedules in milliseconds. Round a wire deadline up so a guest
   * cannot finish early merely because a host supplied nanosecond precision. */
  return seconds * 1000 + nanoseconds / 1000000 + (nanoseconds % 1000000 != 0);
}
/* The optional event rate a host sends for an operation that declares progress:
 * integers, or null. Their range is checked by the side that applies them. */
/* A JSON integer that fits int64, which is what Go decodes into an int. The
 * parser keeps numbers as raw text, so check the digits: an optional minus, then
 * digits only (no fraction or exponent). */
static int int64_parse(yyjson_val *v, int64_t *out) {
  if (!yyjson_is_raw(v))
    return 0;
  const char *s = yyjson_get_raw(v);
  size_t n = yyjson_get_len(v), i = 0;
  int negative = 0;
  if (!s || !n)
    return 0;
  if (s[0] == '-') {
    negative = 1;
    i = 1;
  }
  if (i == n)
    return 0;
  uint64_t limit = (uint64_t)INT64_MAX + (negative ? 1u : 0u), x = 0;
  for (; i < n; i++) {
    if (s[i] < '0' || s[i] > '9' || x > (limit - (uint64_t)(s[i] - '0')) / 10)
      return 0;
    x = x * 10 + (uint64_t)(s[i] - '0');
  }
  /* -2^63 has no positive counterpart in int64_t. */
  *out = negative ? (x == limit ? INT64_MIN : -(int64_t)x) : (int64_t)x;
  return 1;
}
static int int64_value(yyjson_val *v) {
  int64_t ignored;
  return int64_parse(v, &ignored);
}
static int progress_limits_valid(yyjson_val *v) {
  if (!v || yyjson_is_null(v))
    return 1;
  yyjson_val *events, *bytes;
  if (!FIELDS(v, "eventsPerSecond", "bytesPerSecond"))
    return 0;
  events = get(v, "eventsPerSecond");
  bytes = get(v, "bytesPerSecond");
  return (!events || yyjson_is_null(events) || int64_value(events)) &&
         (!bytes || yyjson_is_null(bytes) || int64_value(bytes));
}
/* Reads the event rate of a request that carries one. declared is set when the
 * request has a progress object: that is what makes the call one that may
 * report progress, as in the Go client. A rate that is absent, null or not
 * positive is returned as zero, which means the default. The request is valid
 * (ext_request accepted it). */
void ext_request_progress(yyjson_val *r, int *declared, int64_t *events,
                          int64_t *bytes) {
  yyjson_val *progress = get(r, "progress");
  *declared = progress && !yyjson_is_null(progress);
  *events = *bytes = 0;
  if (!*declared)
    return;
  yyjson_val *e = get(progress, "eventsPerSecond"),
             *b = get(progress, "bytesPerSecond");
  if (e && !yyjson_is_null(e) && !int64_parse(e, events))
    *events = 0;
  if (b && !yyjson_is_null(b) && !int64_parse(b, bytes))
    *bytes = 0;
}
int ext_descriptor_declares_reverse(yyjson_val *d) {
  yyjson_val *reverse = get(d, "reverse");
  return reverse && yyjson_is_arr(reverse) && yyjson_arr_size(reverse);
}
int ext_descriptor_declares_progress(yyjson_val *d) {
  yyjson_val *cs = get(d, "contracts"), *c, *o;
  size_t i, n, j, m;
  yyjson_arr_foreach(cs, i, n, c) {
    yyjson_arr_foreach(get(c, "operations"), j, m, o) if (progress_of(o))
        return 1;
  }
  return 0;
}
ext_pledge_status ext_request(yyjson_val *d, yyjson_val *r, int64_t *deadline) {
  yyjson_val *parent = get(r, "parent");
  if (!FIELDS(r, "apiVersion", "id", "plugin", "contract", "operation",
              "surface", "deadline", "payload", "progress", "parent") ||
      !progress_limits_valid(get(r, "progress")) ||
      (parent && !yyjson_is_null(parent) && !yyjson_is_str(parent)) ||
      !yyjson_equals_str(get(r, "apiVersion"), "ext.io.pc/v1") ||
      !ext_text(get(r, "id"), 1, 0) || !ext_identity(get(r, "plugin")) ||
      !FIELDS(get(r, "contract"), "name", "version") ||
      !ext_ref(get(r, "contract")))
    return EXT_PLEDGE_INVALID;
  *deadline = timestamp(get(r, "deadline"));
  if (*deadline == -1)
    return EXT_PLEDGE_INVALID;
  if (!ext_same_identity(get(d, "identity"), get(r, "plugin")))
    return EXT_PLEDGE_MISMATCH;
  yyjson_val *op = ext_lookup(d, get(r, "contract"), get(r, "operation"));
  if (!op)
    return EXT_PLEDGE_UNSUPPORTED;
  return ext_same(get(op, "surface"), get(r, "surface")) ? EXT_PLEDGE_OK
                                                         : EXT_PLEDGE_MISMATCH;
}
/* A RemoteError as it travels in a response or a reverse response: a code, a
 * message of at most 4096 bytes and an optional retry hint of whole
 * milliseconds from zero to one year, the bounds of plugin.Response.Validate. */
int ext_error_valid(yyjson_val *err) {
  yyjson_val *message = get(err, "message"), *retry = get(err, "retryAfterMilliseconds");
  if (!FIELDS(err, "code", "message", "retryAfterMilliseconds") ||
      !ext_text(get(err, "code"), 0, 0) ||
      (message && !yyjson_is_null(message) && !yyjson_is_str(message)) ||
      yyjson_get_len(message) > 4096)
    return 0;
  if (retry && !yyjson_is_null(retry)) {
    int64_t milliseconds;
    if (!int64_parse(retry, &milliseconds) || milliseconds < 0 ||
        milliseconds > EXT_MAX_RETRY_AFTER_MS)
      return 0;
  }
  return 1;
}
int ext_int64(yyjson_val *v, int64_t *out) { return int64_parse(v, out); }
int64_t ext_deadline_ms(yyjson_val *v) { return timestamp(v); }
yyjson_val *ext_lookup_in(yyjson_val *contracts, yyjson_val *r,
                          yyjson_val *name) {
  size_t i, n, j, m;
  yyjson_val *c, *o;
  yyjson_arr_foreach(contracts, i, n, c) if (ext_same_ref(c, r)) {
    yyjson_arr_foreach(get(c, "operations"), j, m,
                       o) if (ext_same(get(o, "name"), name)) return o;
  }
  return NULL;
}
ext_pledge_status ext_response(yyjson_val *r, const char *id) {
  if (!FIELDS(r, "apiVersion", "id", "payload", "error"))
    return EXT_PLEDGE_INVALID;
  if (!yyjson_equals_str(get(r, "apiVersion"), "ext.io.pc/v1") ||
      !yyjson_equals_str(get(r, "id"), id))
    return EXT_PLEDGE_MISMATCH;
  yyjson_val *err = get(r, "error");
  int has_error = err && !yyjson_is_null(err);
  if (has_error == (get(r, "payload") != NULL))
    return EXT_PLEDGE_INVALID;
  if (has_error && !ext_error_valid(err))
    return EXT_PLEDGE_INVALID;
  return EXT_PLEDGE_OK;
}

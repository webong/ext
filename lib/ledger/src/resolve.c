/* Portable capability claims and resolve profile (docs/adr-resolve.md).
 * Callers run claiming adapters and present bindings; this module owns claim
 * namespaces, validation, coverage-aware claim publication, deterministic
 * selection, live path/program verification, and explanations. It never
 * mutates installer or system state, and resolve never writes to the store. */
#include "resolve.h"
#include "collect.h"
#include "ledger_internal.h"
#include "recorder.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INVALID EXT_LEDGER_INVALID
#define OOM EXT_LEDGER_UNAVAILABLE
#define CAP_NS_PREFIX "ext.capability."
#define INV_NS_PREFIX "ext.inventory."
#define NS_MAX 256

static const char *s(const lj_value *v, const char *k) {
  return rec_field(v, k);
}
static size_t count(const lj_value *v) {
  return v && v->type == LJ_ARRAY ? v->u.array.len : 0;
}
static int array_or_null(const lj_value *v) {
  return !v || v->type == LJ_NULL || v->type == LJ_ARRAY;
}
static int text(const lj_value *v, int required) {
  if (!v || v->type == LJ_NULL)
    return !required;
  if (v->type != LJ_STRING || v->u.string.len > 1024 ||
      strlen(v->u.string.ptr) != v->u.string.len ||
      (required && !v->u.string.len))
    return 0;
  for (size_t i = 0; i < v->u.string.len; i++)
    if ((unsigned char)v->u.string.ptr[i] < 32 || v->u.string.ptr[i] == 127)
      return 0;
  return 1;
}
static int long_text(const lj_value *v, int required) {
  if (!v || v->type == LJ_NULL)
    return !required;
  if (v->type != LJ_STRING || v->u.string.len > 4096 ||
      strlen(v->u.string.ptr) != v->u.string.len ||
      (required && !v->u.string.len))
    return 0;
  for (size_t i = 0; i < v->u.string.len; i++)
    if ((unsigned char)v->u.string.ptr[i] < 32 || v->u.string.ptr[i] == 127)
      return 0;
  return 1;
}
static int fields(const lj_value *v, const char *allowed) {
  if (!v || v->type != LJ_OBJECT)
    return 0;
  for (size_t i = 0; i < v->u.object.len; i++) {
    const lj_str *k = &v->u.object.members[i].key;
    if (k->len > 48 || strlen(k->ptr) != k->len)
      return 0;
    char name[52];
    snprintf(name, sizeof name, "|%s|", k->ptr);
    if (!strstr(allowed, name))
      return 0;
  }
  return 1;
}
static int timestamp(const lj_value *v) {
  ll_time t;
  return v && v->type == LJ_STRING &&
         !ll_time_parse(v->u.string.ptr, v->u.string.len, &t);
}
static int oneof(const char *value, const char *choices) {
  if (strlen(value) > 64)
    return 0;
  char token[68];
  snprintf(token, sizeof token, "|%s|", value);
  return strstr(choices, token) != NULL;
}
static int coverage_valid(const lj_value *v) {
  if (!fields(v, "|state|reason|") || !text(lj_get(v, "state"), 1) ||
      !text(lj_get(v, "reason"), 0))
    return 0;
  const char *state = s(v, "state"), *reason = s(v, "reason");
  if (oneof(state, "|complete|partial|"))
    return !*reason;
  if (!strcmp(state, "permission-denied"))
    return !*reason || !strcmp(reason, "permission");
  if (!strcmp(state, "unsupported"))
    return oneof(reason, "|unsupported|tool_missing|");
  if (!strcmp(state, "unavailable"))
    return !*reason || oneof(reason, "|permission|no_device|tool_missing|");
  return 0;
}
static int is_abs_path(const char *p) {
  if (!p || !*p)
    return 0;
  if (p[0] == '/')
    return 1;
  return strlen(p) >= 3 && (p[0] | 32) >= 'a' && (p[0] | 32) <= 'z' &&
         p[1] == ':' && (p[2] == '/' || p[2] == '\\');
}
static int is_template_or_abs_path(const char *p) {
  if (!p || !*p)
    return 0;
  if (!strncmp(p, "{root}", 6))
    return p[6] == '\0' || p[6] == '/' || p[6] == '\\';
  return is_abs_path(p);
}
static int local_cap_valid(const char *p, size_t n) {
  if (!n || n > 128 || p[0] < 'a' || p[0] > 'z')
    return 0;
  for (size_t i = 1; i < n; i++) {
    char c = p[i];
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
      return 0;
  }
  return 1;
}
static int domain_valid(const char *p, size_t n) {
  if (!n || n > 128)
    return 0;
  size_t labels = 0, i = 0;
  while (i < n) {
    size_t start = i;
    while (i < n && p[i] != '.') {
      char c = p[i];
      if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
        return 0;
      i++;
    }
    size_t len = i - start;
    if (!len || p[start] == '-' || p[start + len - 1] == '-')
      return 0;
    labels++;
    if (i < n) {
      i++;
      if (i == n)
        return 0;
    }
  }
  return labels >= 2;
}
static int capability_valid(const char *cap) {
  if (!cap || !*cap || strlen(cap) > 256)
    return 0;
  const char *slash = strchr(cap, '/');
  if (!slash)
    return local_cap_valid(cap, strlen(cap));
  if (strchr(slash + 1, '/'))
    return 0;
  return domain_valid(cap, (size_t)(slash - cap)) &&
         local_cap_valid(slash + 1, strlen(slash + 1));
}
static int env_name_valid(const char *k, size_t n) {
  if (!n || n > 128 || strlen(k) != n)
    return 0;
  if (!((k[0] >= 'a' && k[0] <= 'z') || (k[0] >= 'A' && k[0] <= 'Z') ||
        k[0] == '_'))
    return 0;
  for (size_t i = 1; i < n; i++) {
    char c = k[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
          (c >= '0' && c <= '9') || c == '_'))
      return 0;
  }
  return 1;
}
static int program_name_valid(const char *k, size_t n) {
  if (!n || n > 256 || strlen(k) != n)
    return 0;
  if (!strcmp(k, ".") || !strcmp(k, ".."))
    return 0;
  for (size_t i = 0; i < n; i++)
    if (k[i] == '/' || k[i] == '\\' || (unsigned char)k[i] < 32 ||
        k[i] == 127)
      return 0;
  return 1;
}

/* Version: 1..32 unsigned decimal components separated by '.', no leading
 * zeroes except '0', optionally followed by '-' and 1..16 dot-separated
 * SemVer prerelease identifiers ([0-9A-Za-z-]+). */
typedef struct {
  const char *ptr;
  size_t len;
  int numeric;
} ver_part;

typedef struct {
  ver_part core[32];
  size_t core_n;
  ver_part pre[16];
  size_t pre_n;
} semver_t;

static int parse_semver_n(const char *v, size_t vlen, semver_t *out) {
  if (!v || !vlen || vlen > 256)
    return 0;
  memset(out, 0, sizeof(*out));
  const char *p = v, *end = v + vlen;
  for (;;) {
    if (out->core_n >= 32)
      return 0;
    const char *start = p;
    while (p < end && *p >= '0' && *p <= '9')
      p++;
    size_t len = (size_t)(p - start);
    if (!len || (len > 1 && start[0] == '0'))
      return 0;
    out->core[out->core_n++] = (ver_part){start, len, 1};
    if (p == end || *p == '-')
      break;
    if (*p != '.')
      return 0;
    p++;
  }
  if (p < end && *p == '-') {
    p++;
    if (p == end)
      return 0;
    for (;;) {
      if (out->pre_n >= 16)
        return 0;
      const char *start = p;
      int all_digits = 1;
      while (p < end && *p != '.') {
        unsigned char ch = (unsigned char)*p;
        int is_digit = (ch >= '0' && ch <= '9');
        int is_alpha = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '-';
        if (!is_digit && !is_alpha)
          return 0;
        if (!is_digit)
          all_digits = 0;
        p++;
      }
      size_t len = (size_t)(p - start);
      if (!len || (all_digits && len > 1 && start[0] == '0'))
        return 0;
      out->pre[out->pre_n++] = (ver_part){start, len, all_digits};
      if (p == end)
        break;
      p++;
    }
  }
  return p == end;
}

static int parse_semver(const char *v, semver_t *out) {
  return v && parse_semver_n(v, strlen(v), out);
}

static int parse_version(const char *v, ver_part parts[32], size_t *out_n) {
  semver_t sv;
  if (!parse_semver(v, &sv))
    return 0;
  if (parts)
    memcpy(parts, sv.core, sv.core_n * sizeof(ver_part));
  if (out_n)
    *out_n = sv.core_n;
  return 1;
}

static int cmp_part(const ver_part *a, const ver_part *b) {
  if (a->len != b->len)
    return a->len < b->len ? -1 : 1;
  int d = memcmp(a->ptr, b->ptr, a->len);
  return d < 0 ? -1 : d > 0 ? 1 : 0;
}

static int cmp_pre_part(const ver_part *a, const ver_part *b) {
  if (a->numeric && b->numeric)
    return cmp_part(a, b);
  if (a->numeric != b->numeric)
    return a->numeric ? -1 : 1; /* numeric < alphanumeric */
  size_t m = a->len < b->len ? a->len : b->len;
  int d = memcmp(a->ptr, b->ptr, m);
  if (d)
    return d < 0 ? -1 : 1;
  return a->len < b->len ? -1 : a->len > b->len ? 1 : 0;
}

static int cmp_semver_core(const semver_t *a, const semver_t *b) {
  static const ver_part zero = {"0", 1, 1};
  size_t n = a->core_n > b->core_n ? a->core_n : b->core_n;
  for (size_t i = 0; i < n; i++) {
    int d = cmp_part(i < a->core_n ? &a->core[i] : &zero,
                     i < b->core_n ? &b->core[i] : &zero);
    if (d)
      return d;
  }
  return 0;
}

static int cmp_semver(const semver_t *a, const semver_t *b) {
  int d = cmp_semver_core(a, b);
  if (d)
    return d;
  if (!a->pre_n && !b->pre_n)
    return 0;
  if (!a->pre_n)
    return 1; /* release > prerelease */
  if (!b->pre_n)
    return -1;
  size_t n = a->pre_n < b->pre_n ? a->pre_n : b->pre_n;
  for (size_t i = 0; i < n; i++) {
    d = cmp_pre_part(&a->pre[i], &b->pre[i]);
    if (d)
      return d;
  }
  return a->pre_n < b->pre_n ? -1 : a->pre_n > b->pre_n ? 1 : 0;
}

static int cmp_version(const char *a, const char *b) {
  semver_t sa, sb;
  if (!parse_semver(a, &sa) || !parse_semver(b, &sb))
    return strcmp(a ? a : "", b ? b : "");
  return cmp_semver(&sa, &sb);
}

/* Comparator operators:
 *   1: '='   2: '>='   3: '>'   4: '<='   5: '<'   6: '^'   7: '~' */
typedef struct {
  int op;
  semver_t ver;
} comparator_t;

typedef struct {
  comparator_t items[8];
  size_t count;
  int allow_prerelease;
} constraint_t;

static int parse_constraint(const char *c, constraint_t *out) {
  memset(out, 0, sizeof(*out));
  if (!c || !*c)
    return 1;
  const char *p = c;
  for (;;) {
    if (out->count >= 8)
      return 0;
    while (*p == ' ')
      p++;
    int op = 0;
    if (p[0] == '>' && p[1] == '=') { op = 2; p += 2; }
    else if (p[0] == '<' && p[1] == '=') { op = 4; p += 2; }
    else if (p[0] == '>') { op = 3; p += 1; }
    else if (p[0] == '<') { op = 5; p += 1; }
    else if (p[0] == '=') { op = 1; p += 1; }
    else if (p[0] == '^') { op = 6; p += 1; }
    else if (p[0] == '~') { op = 7; p += 1; }
    else return 0;
    const char *vstart = p;
    while (*p && *p != ',' && *p != ' ')
      p++;
    size_t vlen = (size_t)(p - vstart);
    comparator_t *comp = &out->items[out->count];
    comp->op = op;
    if (!parse_semver_n(vstart, vlen, &comp->ver))
      return 0;
    if (comp->ver.pre_n > 0)
      out->allow_prerelease = 1;
    out->count++;
    while (*p == ' ')
      p++;
    if (!*p)
      break;
    if (*p != ',')
      return 0;
    p++;
  }
  return out->count > 0;
}

static int part_is_zero(const ver_part *p) {
  return p->len == 1 && p->ptr[0] == '0';
}

/* Returns 1 if cand < upper where upper is base with component `bump_idx` incremented by 1
 * and all subsequent components zeroed (ignoring prerelease, so < upper excludes upper-alpha). */
static int below_bumped(const semver_t *cand, const semver_t *base, size_t bump_idx) {
  static const ver_part zero = {"0", 1, 1};
  for (size_t i = 0; i < bump_idx; i++) {
    int d = cmp_part(i < cand->core_n ? &cand->core[i] : &zero,
                     i < base->core_n ? &base->core[i] : &zero);
    if (d != 0)
      return d < 0;
  }
  /* Compare cand[bump_idx] against base[bump_idx] + 1 using unsigned 64-bit when it fits. */
  const ver_part *cp = bump_idx < cand->core_n ? &cand->core[bump_idx] : &zero;
  const ver_part *bp = bump_idx < base->core_n ? &base->core[bump_idx] : &zero;
  char bumped[260];
  if (bp->len >= sizeof(bumped) - 2)
    return 0;
  memcpy(bumped + 1, bp->ptr, bp->len);
  size_t blen = bp->len;
  int carry = 1;
  for (size_t i = blen; i > 0 && carry; i--) {
    if (bumped[i] < '9') {
      bumped[i]++;
      carry = 0;
    } else {
      bumped[i] = '0';
    }
  }
  const char *bptr = carry ? (bumped[0] = '1', bumped) : (bumped + 1);
  if (carry)
    blen++;
  ver_part upper = {bptr, blen, 1};
  return cmp_part(cp, &upper) < 0;
}

static int comparator_satisfies(const semver_t *cand, const comparator_t *comp) {
  int d = cmp_semver(cand, &comp->ver);
  switch (comp->op) {
  case 1: return d == 0;
  case 2: return d >= 0;
  case 3: return d > 0;
  case 4: return d <= 0;
  case 5: return d < 0;
  case 6: { /* ^: >= base and < next breaking version */
    if (d < 0)
      return 0;
    size_t bump = 0;
    if (comp->ver.core_n >= 1 && part_is_zero(&comp->ver.core[0])) {
      if (comp->ver.core_n >= 2 && part_is_zero(&comp->ver.core[1]))
        bump = comp->ver.core_n >= 3 ? 2 : 1;
      else if (comp->ver.core_n >= 2)
        bump = 1;
    }
    return below_bumped(cand, &comp->ver, bump);
  }
  case 7: { /* ~: >= base and < next minor (or next major if only major given) */
    if (d < 0)
      return 0;
    size_t bump = comp->ver.core_n >= 2 ? 1 : 0;
    return below_bumped(cand, &comp->ver, bump);
  }
  default: return 0;
  }
}

static int version_satisfies(const char *version, const constraint_t *c) {
  semver_t cand;
  if (!parse_semver(version, &cand))
    return 0;
  if (cand.pre_n > 0 && !c->allow_prerelease)
    return 0;
  for (size_t i = 0; i < c->count; i++) {
    if (!comparator_satisfies(&cand, &c->items[i]))
      return 0;
  }
  return 1;
}

int ll_version_satisfies(const char *version, const char *constraint) {
  constraint_t c;
  if (!parse_constraint(constraint, &c))
    return -1;
  return version_satisfies(version, &c);
}

static int binding_valid(const lj_value *b, int allow_template) {
  if (!fields(b, "|env|path|programs|"))
    return 0;
  lj_value *env = lj_get(b, "env");
  if (env && env->type != LJ_NULL) {
    if (env->type != LJ_OBJECT || env->u.object.len > 64)
      return 0;
    for (size_t i = 0; i < env->u.object.len; i++) {
      lj_member *m = &env->u.object.members[i];
      if (!env_name_valid(m->key.ptr, m->key.len) || !long_text(m->value, 1))
        return 0;
    }
  }
  lj_value *path = lj_get(b, "path");
  if (path && path->type != LJ_NULL) {
    if (path->type != LJ_ARRAY || path->u.array.len > 64)
      return 0;
    for (size_t i = 0; i < path->u.array.len; i++) {
      lj_value *item = path->u.array.items[i];
      if (!long_text(item, 1))
        return 0;
      if (allow_template ? !is_template_or_abs_path(item->u.string.ptr)
                         : !is_abs_path(item->u.string.ptr))
        return 0;
    }
  }
  lj_value *programs = lj_get(b, "programs");
  if (programs && programs->type != LJ_NULL) {
    if (programs->type != LJ_OBJECT || programs->u.object.len > 256)
      return 0;
    for (size_t i = 0; i < programs->u.object.len; i++) {
      lj_member *m = &programs->u.object.members[i];
      if (!program_name_valid(m->key.ptr, m->key.len) ||
          !long_text(m->value, 1))
        return 0;
      if (allow_template ? !is_template_or_abs_path(m->value->u.string.ptr)
                         : !is_abs_path(m->value->u.string.ptr))
        return 0;
    }
  }
  return 1;
}

/* ---- claims report validation & publication ---- */

static int claim_key(const char *adapter, const char *id, char out[65]) {
  char data[3072];
  size_t n = 0;
  const char *parts[] = {"claim", adapter, id};
  for (int i = 0; i < 3; i++) {
    size_t len = strlen(parts[i]);
    if (n + len + (i ? 1 : 0) > sizeof data)
      return INVALID;
    if (i)
      data[n++] = 0;
    memcpy(data + n, parts[i], len);
    n += len;
  }
  ll_sha256_hex(data, n, out);
  return 0;
}

static int claims_report_valid(const ext_ledger_context *ctx,
                               const lj_value *r) {
  if (!fields(r, "|version|coverage|observed_at|claims|"))
    return INVALID;
  const lj_value *version = lj_get(r, "version");
  if (!version || version->type != LJ_NUMBER || version->u.number != 1)
    return INVALID;
  if (!coverage_valid(lj_get(r, "coverage")) ||
      !timestamp(lj_get(r, "observed_at")))
    return INVALID;
  lj_value *claims = lj_get(r, "claims");
  if (!array_or_null(claims))
    return INVALID;
  if (count(claims) > 20000)
    return EXT_LEDGER_TOO_LARGE;
  const char *cov_state = s(lj_get(r, "coverage"), "state");
  if (!oneof(cov_state, "|complete|partial|") && count(claims) > 0)
    return INVALID;
  lj_buf raw = {0};
  lj_write(&raw, r);
  size_t bytes = raw.len;
  int oom = raw.oom;
  lj_buf_free(&raw);
  if (oom)
    return OOM;
  if (bytes > 4194304)
    return EXT_LEDGER_TOO_LARGE;
  ll_map seen = {0};
  int rc = 0;
  for (size_t i = 0; i < count(claims); i++) {
    if ((rc = ll_ctx_check(ctx)))
      goto done;
    lj_value *c = claims->u.array.items[i];
    if (!fields(c, "|id|installation|capability|version|reported_version|"
                   "binding|attributes|") ||
        !text(lj_get(c, "id"), 1) || !text(lj_get(c, "installation"), 1) ||
        !text(lj_get(c, "capability"), 1) || !text(lj_get(c, "version"), 1) ||
        !text(lj_get(c, "reported_version"), 0)) {
      rc = INVALID;
      goto done;
    }
    ver_part parts[32];
    if (!capability_valid(s(c, "capability")) ||
        !parse_version(s(c, "version"), parts, NULL) ||
        !binding_valid(lj_get(c, "binding"), 1)) {
      rc = INVALID;
      goto done;
    }
    lj_value *attrs = lj_get(c, "attributes");
    if (attrs && attrs->type != LJ_NULL && attrs->type != LJ_OBJECT) {
      rc = INVALID;
      goto done;
    }
    const char *id = s(c, "id");
    if (ll_map_get(&seen, id, strlen(id))) {
      rc = INVALID;
      goto done;
    }
    if (ll_map_put(&seen, id, strlen(id), c)) {
      rc = OOM;
      goto done;
    }
  }
done:
  ll_map_free(&seen);
  return rc;
}

static int alnum(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
         (c >= 'A' && c <= 'Z');
}
static int plain_name(const char *name) {
  size_t n = strlen(name);
  if (!n || n > 200 || !alnum(name[0]))
    return 0;
  for (size_t i = 0; i < n; i++)
    if (!alnum(name[i]) && name[i] != '.' && name[i] != '-')
      return 0;
  return 1;
}
static void claims_namespace_of(const char *adapter, char out[NS_MAX]) {
  if (plain_name(adapter)) {
    snprintf(out, NS_MAX, CAP_NS_PREFIX "%s", adapter);
    return;
  }
  char digest[65];
  ll_sha256_hex(adapter, strlen(adapter), digest);
  snprintf(out, NS_MAX, CAP_NS_PREFIX "x-%.32s", digest);
}
static lj_value *kind_name(const char *ns, const char *kind) {
  char name[NS_MAX + 32];
  snprintf(name, sizeof name, "%s/%s", ns, kind);
  return rec_str(name);
}
static lj_value *claims_schema_of(const char *ns) {
  lj_value *schema = rec_obj(), *kinds = lj_new(LJ_ARRAY),
           *rels = lj_new(LJ_ARRAY);
  int bad = !schema || !kinds || !rels;
  if (!bad)
    bad = lj_array_push(kinds, kind_name(ns, "claimant")) ||
          lj_array_push(kinds, kind_name(ns, "claim"));
  if (!bad) {
    bad = rec_set(schema, "namespace", rec_str(ns)) |
          rec_set(schema, "version", rec_str("1"));
    bad |= rec_set(schema, "kinds", kinds);
    kinds = NULL;
    bad |= rec_set(schema, "relationships", rels);
    rels = NULL;
  }
  lj_free(kinds);
  lj_free(rels);
  if (bad) {
    lj_free(schema);
    return NULL;
  }
  return schema;
}
static int put_text(lj_value *v, char **out, size_t *len) {
  lj_buf b = {0};
  lj_write(&b, v);
  *out = lj_buf_take(&b, len);
  return *out ? 0 : OOM;
}
static int register_claims_namespace(ext_ledger_store *store,
                                     const ext_ledger_context *ctx,
                                     const char *adapter, char ns[NS_MAX]) {
  claims_namespace_of(adapter, ns);
  lj_value *schema = claims_schema_of(ns);
  if (!schema)
    return OOM;
  char *buf = NULL;
  size_t n = 0;
  int rc = put_text(schema, &buf, &n);
  lj_free(schema);
  if (rc)
    return rc;
  rc = ext_ledger_store_register(store, ctx, buf, n);
  free(buf);
  return rc;
}
static int read_snapshot(ext_ledger_store *store, const ext_ledger_context *ctx,
                         const char *ns, lj_value **snapshot) {
  char *buf = NULL;
  size_t n = 0;
  int rc = ext_ledger_store_snapshot(store, ctx, ns, &buf, &n);
  if (rc)
    return rc;
  *snapshot = lj_parse(buf, n, NULL);
  ext_ledger_free(buf);
  return *snapshot ? 0 : OOM;
}
static int kind_is(const lj_value *v, const char *ns, const char *kind) {
  char full[NS_MAX + 32];
  snprintf(full, sizeof full, "%s/%s", ns, kind);
  return !strcmp(s(v, "kind"), full);
}
static int put_vertex(ll_map *vertices, lj_value *v) {
  if (!v)
    return OOM;
  const char *id = s(v, "id");
  lj_value *old = ll_map_get(vertices, id, strlen(id));
  if (ll_map_put(vertices, id, strlen(id), v)) {
    lj_free(v);
    return OOM;
  }
  lj_free(old);
  return 0;
}
static lj_value *make_vertex(const char *ns, const char *kind, const char *id,
                             lj_value *attrs) {
  lj_value *v = rec_obj();
  if (!v) {
    lj_free(attrs);
    return NULL;
  }
  if (rec_set(v, "id", rec_str(id)) | rec_set(v, "kind", kind_name(ns, kind)) |
      rec_set(v, "attributes", attrs)) {
    lj_free(v);
    return NULL;
  }
  return v;
}
static int cmp_vertex_id(const void *a, const void *b) {
  return strcmp(s(*(lj_value *const *)a, "id"), s(*(lj_value *const *)b, "id"));
}
static int cmp_attr_id(const void *a, const void *b) {
  return strcmp(rec_field(*(lj_value *const *)a, "id"),
                rec_field(*(lj_value *const *)b, "id"));
}

static int claims_plan(const ext_ledger_context *ctx, const lj_value *in,
                       lj_value **out) {
  const char *ns = s(in, "namespace"), *adapter = s(in, "adapter");
  if (!text(lj_get(in, "namespace"), 1) || !text(lj_get(in, "adapter"), 1))
    return INVALID;
  lj_value *prior = lj_get(in, "snapshot"), *r = lj_get(in, "report"),
           *run = lj_get(in, "run");
  if (!prior || prior->type != LJ_OBJECT || strcmp(s(prior, "namespace"), ns) ||
      !array_or_null(lj_get(prior, "vertices")))
    return INVALID;
  const lj_value *revision = lj_get(prior, "revision");
  if (!revision || revision->type != LJ_NUMBER ||
      !isfinite(revision->u.number) || revision->u.number < 0 ||
      floor(revision->u.number) != revision->u.number)
    return INVALID;
  if (!fields(run, "|status|code|at|") || !timestamp(lj_get(run, "at")))
    return INVALID;
  if (r && r->type == LJ_NULL)
    r = NULL;
  if (strcmp(s(run, "status"), r ? "ok" : "failed") ||
      !text(lj_get(run, "code"), 0))
    return INVALID;
  int rc = r ? claims_report_valid(ctx, r) : 0;
  if (rc)
    return rc;

  ll_map vertices = {0};
  lj_value *result = NULL, *rows = NULL, *edges = NULL;
  lj_value *prior_cov = NULL, *prior_obs = NULL;
  const char *cov_state = r ? s(lj_get(r, "coverage"), "state") : "";
  int replace_all = r && !strcmp(cov_state, "complete");

  lj_value *old = lj_get(prior, "vertices");
  for (size_t i = 0; i < count(old); i++) {
    if ((rc = ll_ctx_check(ctx)))
      goto done;
    lj_value *v = old->u.array.items[i];
    if (!text(lj_get(v, "id"), 1) || !text(lj_get(v, "kind"), 1)) {
      rc = INVALID;
      goto done;
    }
    if (kind_is(v, ns, "claimant")) {
      lj_value *a = lj_get(v, "attributes");
      if (a && a->type == LJ_OBJECT) {
        if (lj_get(a, "coverage")) {
          lj_free(prior_cov);
          prior_cov = lj_clone(lj_get(a, "coverage"));
        }
        if (lj_get(a, "observed_at")) {
          lj_free(prior_obs);
          prior_obs = lj_clone(lj_get(a, "observed_at"));
        }
      }
      continue;
    }
    if (replace_all && kind_is(v, ns, "claim"))
      continue;
    lj_value *copy = rec_obj();
    if (!copy) {
      rc = OOM;
      goto done;
    }
    for (size_t j = 0; j < v->u.object.len; j++) {
      lj_member *m = &v->u.object.members[j];
      if (oneof(m->key.ptr, "|namespace|revision|created_at|updated_at|"))
        continue;
      if (rec_set(copy, m->key.ptr, lj_clone(m->value))) {
        lj_free(copy);
        rc = OOM;
        goto done;
      }
    }
    if ((rc = put_vertex(&vertices, copy)))
      goto done;
  }

  /* claimant vertex */
  lj_value *cattrs = rec_obj();
  if (!cattrs) {
    rc = OOM;
    goto done;
  }
  int bad = rec_set(cattrs, "adapter", rec_str(adapter)) |
            rec_set(cattrs, "last_run", lj_clone(run));
  if (r) {
    bad |= rec_set(cattrs, "coverage", lj_clone(lj_get(r, "coverage"))) |
           rec_set(cattrs, "observed_at", lj_clone(lj_get(r, "observed_at")));
  } else {
    if (prior_cov) {
      bad |= rec_set(cattrs, "coverage", prior_cov);
      prior_cov = NULL;
    }
    if (prior_obs) {
      bad |= rec_set(cattrs, "observed_at", prior_obs);
      prior_obs = NULL;
    }
  }
  if (bad) {
    lj_free(cattrs);
    rc = OOM;
    goto done;
  }
  if ((rc = put_vertex(&vertices,
                       make_vertex(ns, "claimant", "claimant", cattrs))))
    goto done;

  /* reported claims (complete or partial only; unsupported keeps prior) */
  if (r && oneof(cov_state, "|complete|partial|")) {
    lj_value *claims = lj_get(r, "claims");
    for (size_t i = 0; i < count(claims); i++) {
      if ((rc = ll_ctx_check(ctx)))
        goto done;
      lj_value *c = claims->u.array.items[i];
      char id[65];
      if ((rc = claim_key(adapter, s(c, "id"), id)))
        goto done;
      lj_value *attrs = lj_clone(c);
      if (!attrs ||
          rec_set(attrs, "adapter", rec_str(adapter)) |
              rec_set(attrs, "coverage", rec_str(cov_state)) |
              rec_set(attrs, "observed_at",
                      lj_clone(lj_get(r, "observed_at")))) {
        lj_free(attrs);
        rc = OOM;
        goto done;
      }
      if ((rc = put_vertex(&vertices, make_vertex(ns, "claim", id, attrs))))
        goto done;
    }
  }

  rows = lj_new(LJ_ARRAY);
  edges = lj_new(LJ_ARRAY);
  result = rec_obj();
  if (!rows || !edges || !result) {
    rc = OOM;
    goto done;
  }
  for (size_t i = 0; i < vertices.cap; i++) {
    if (vertices.slots[i].used == 1) {
      lj_value *copy = lj_clone(vertices.slots[i].value);
      if (!copy || lj_array_push(rows, copy)) {
        lj_free(copy);
        rc = OOM;
        goto done;
      }
    }
  }
  if (count(rows) > 1)
    qsort(rows->u.array.items, count(rows), sizeof(lj_value *), cmp_vertex_id);
  if (rec_set(result, "namespace", rec_str(ns)) |
      rec_set(result, "revision", lj_clone(lj_get(prior, "revision")))) {
    rc = OOM;
    goto done;
  }
  {
    int b = rec_set(result, "vertices", rows);
    rows = NULL;
    b |= rec_set(result, "edges", edges);
    edges = NULL;
    if (b) {
      rc = OOM;
      goto done;
    }
  }
  *out = result;
  result = NULL;
done:
  lj_free(prior_cov);
  lj_free(prior_obs);
  for (size_t i = 0; i < vertices.cap; i++)
    if (vertices.slots[i].used == 1)
      lj_free(vertices.slots[i].value);
  ll_map_free(&vertices);
  lj_free(rows);
  lj_free(edges);
  lj_free(result);
  return rc;
}

static int claims_record(ext_ledger_store *store, const ext_ledger_context *ctx,
                         const lj_value *in, char **out, size_t *len) {
  const char *adapter = s(in, "adapter");
  lj_value *report = lj_get(in, "report"), *run = lj_get(in, "run");
  char ns[NS_MAX];
  if (!text(lj_get(in, "adapter"), 1) || !run || run->type != LJ_OBJECT)
    return INVALID;
  int rc = register_claims_namespace(store, ctx, adapter, ns);
  for (int attempt = 0; !rc; attempt++) {
    lj_value *snapshot = NULL, *request = rec_obj(), *desired = NULL,
             *tx = rec_obj();
    char *body = NULL;
    size_t n = 0;
    if ((rc = read_snapshot(store, ctx, ns, &snapshot)))
      goto next;
    if (!request || !tx ||
        rec_set(request, "namespace", rec_str(ns)) |
            rec_set(request, "adapter", rec_str(adapter)) |
            rec_set(request, "report",
                    report ? lj_clone(report) : lj_new(LJ_NULL)) |
            rec_set(request, "run", lj_clone(run))) {
      rc = OOM;
      goto next;
    }
    if (rec_set(request, "snapshot", snapshot)) {
      rc = OOM;
      goto next;
    }
    snapshot = NULL;
    if ((rc = claims_plan(ctx, request, &desired)))
      goto next;
    if (rec_set(tx, "namespace", lj_clone(lj_get(desired, "namespace"))) |
        rec_set(tx, "expected_revision",
                lj_clone(lj_get(desired, "revision"))) |
        rec_set(tx, "vertices", lj_clone(lj_get(desired, "vertices"))) |
        rec_set(tx, "edges", lj_clone(lj_get(desired, "edges")))) {
      rc = OOM;
      goto next;
    }
    if ((rc = put_text(tx, &body, &n)))
      goto next;
    rc = ext_ledger_store_reconcile(store, ctx, body, n, out, len);
  next:
    free(body);
    lj_free(snapshot);
    lj_free(request);
    lj_free(desired);
    lj_free(tx);
    if (rc != EXT_LEDGER_CHANGED || attempt)
      break;
    rc = 0;
  }
  return rc;
}

static int claims_view(ext_ledger_store *store, const ext_ledger_context *ctx,
                       const lj_value *in, char **out, size_t *len) {
  const char *adapter = s(in, "adapter");
  char ns[NS_MAX];
  if (!text(lj_get(in, "adapter"), 1))
    return INVALID;
  claims_namespace_of(adapter, ns);
  lj_value *snapshot = NULL, *result = rec_obj(), *claims = lj_new(LJ_ARRAY);
  lj_value *last_run = NULL, *cov = NULL, *obs = NULL;
  int scanned = 0;
  int rc = read_snapshot(store, ctx, ns, &snapshot);
  if (rc == EXT_LEDGER_NOT_FOUND) {
    rc = 0;
    snapshot = NULL;
  }
  if (!rc && (!result || !claims))
    rc = OOM;
  lj_value *vertices = snapshot ? lj_get(snapshot, "vertices") : NULL;
  for (size_t i = 0; !rc && i < count(vertices); i++) {
    lj_value *v = vertices->u.array.items[i];
    lj_value *attrs = lj_get(v, "attributes");
    if (kind_is(v, ns, "claimant")) {
      scanned = 1;
      if (attrs && attrs->type == LJ_OBJECT) {
        lj_free(last_run);
        last_run = lj_get(attrs, "last_run")
                       ? lj_clone(lj_get(attrs, "last_run"))
                       : NULL;
        lj_free(cov);
        cov = lj_get(attrs, "coverage") ? lj_clone(lj_get(attrs, "coverage"))
                                        : NULL;
        lj_free(obs);
        obs = lj_get(attrs, "observed_at")
                  ? lj_clone(lj_get(attrs, "observed_at"))
                  : NULL;
      }
      continue;
    }
    if (kind_is(v, ns, "claim")) {
      lj_value *item =
          attrs && attrs->type == LJ_OBJECT ? lj_clone(attrs) : rec_obj();
      if (!item || rec_set(item, "key", lj_clone(lj_get(v, "id"))) ||
          lj_array_push(claims, item)) {
        lj_free(item);
        rc = OOM;
      }
    }
  }
  if (!rc && count(claims) > 1)
    qsort(claims->u.array.items, count(claims), sizeof(lj_value *),
          cmp_attr_id);
  if (!rc) {
    int bad = rec_set(result, "adapter", rec_str(adapter)) |
              rec_set(result, "scanned", rec_bool(scanned));
    if (last_run) {
      bad |= rec_set(result, "last_run", last_run);
      last_run = NULL;
    }
    if (cov) {
      bad |= rec_set(result, "coverage", cov);
      cov = NULL;
    }
    if (obs) {
      bad |= rec_set(result, "observed_at", obs);
      obs = NULL;
    }
    bad |= rec_set(result, "claims", claims);
    claims = NULL;
    if (bad)
      rc = OOM;
  }
  if (!rc)
    rc = put_text(result, out, len);
  lj_free(last_run);
  lj_free(cov);
  lj_free(obs);
  lj_free(snapshot);
  lj_free(result);
  lj_free(claims);
  return rc;
}

/* ---- selection engine (fixture-driven, pure & deterministic) ---- */

static int scope_rank(const char *kind) {
  if (!kind)
    return 4;
  if (!strcmp(kind, "project"))
    return 0;
  if (!strcmp(kind, "environment"))
    return 1;
  if (!strcmp(kind, "user"))
    return 2;
  if (!strcmp(kind, "system"))
    return 3;
  return 4;
}

static size_t installer_rank(const lj_value *preferred, const char *installer) {
  if (!preferred || preferred->type != LJ_ARRAY || !installer)
    return (size_t)-1;
  for (size_t i = 0; i < preferred->u.array.len; i++) {
    const lj_value *item = preferred->u.array.items[i];
    if (item->type == LJ_STRING && !strcmp(item->u.string.ptr, installer))
      return i;
  }
  return (size_t)-1;
}

typedef struct {
  const lj_value *claim;
  const char *id;
  const char *raw_id;
  const char *key;
  const char *installation;
  const char *installer;
  const char *scope;
  const char *scope_kind;
  const char *version;
  const char *coverage;
  const char *observed_at;
  const char *inventory_observed_at;
  int srank;
  size_t irank;
} candidate_t;

static int cmp_candidates(const void *pa, const void *pb) {
  const candidate_t *a = (const candidate_t *)pa;
  const candidate_t *b = (const candidate_t *)pb;
  if (a->srank != b->srank)
    return a->srank < b->srank ? -1 : 1;
  if (a->irank != b->irank)
    return a->irank < b->irank ? -1 : 1;
  int vd = cmp_version(a->version, b->version);
  if (vd != 0)
    return vd > 0 ? -1 : 1; /* higher version wins */
  int id = strcmp(a->installation, b->installation);
  if (id != 0)
    return id < 0 ? -1 : 1;
  return strcmp(a->id, b->id);
}

static const char *deciding_rule(const candidate_t *a, const candidate_t *b) {
  if (a->srank != b->srank)
    return "scope";
  if (a->irank != b->irank)
    return "installer-preference";
  if (cmp_version(a->version, b->version) != 0)
    return "highest-version";
  if (strcmp(a->installation, b->installation) != 0)
    return "installation-id";
  return "claim-id";
}

static lj_value *normalize_binding(const lj_value *b) {
  lj_value *out = rec_obj();
  if (!out)
    return NULL;
  lj_value *env = lj_get(b, "env"), *path = lj_get(b, "path"),
           *programs = lj_get(b, "programs");
  int bad =
      rec_set(out, "env",
              env && env->type == LJ_OBJECT ? lj_clone(env) : rec_obj()) |
      rec_set(out, "path",
              path && path->type == LJ_ARRAY ? lj_clone(path)
                                             : lj_new(LJ_ARRAY)) |
      rec_set(out, "programs",
              programs && programs->type == LJ_OBJECT ? lj_clone(programs)
                                                      : rec_obj());
  if (bad) {
    lj_free(out);
    return NULL;
  }
  return out;
}

static lj_value *candidate_summary(const candidate_t *c) {
  lj_value *o = rec_obj();
  if (!o)
    return NULL;
  int bad = rec_set(o, "id", rec_str(c->id)) |
            rec_set(o, "installation", rec_str(c->installation)) |
            rec_set(o, "installer", rec_str(c->installer)) |
            rec_set(o, "scope_kind", rec_str(c->scope_kind)) |
            rec_set(o, "version", rec_str(c->version)) |
            rec_set(o, "coverage", rec_str(c->coverage));
  if (c->scope && *c->scope)
    bad |= rec_set(o, "scope", rec_str(c->scope));
  if (c->observed_at && *c->observed_at)
    bad |= rec_set(o, "observed_at", rec_str(c->observed_at));
  if (bad) {
    lj_free(o);
    return NULL;
  }
  return o;
}

static int claim_has_programs(const lj_value *binding, const lj_value *progs) {
  if (!progs || progs->type != LJ_ARRAY || !progs->u.array.len)
    return 1;
  lj_value *map = lj_get(binding, "programs");
  if (!map || map->type != LJ_OBJECT)
    return 0;
  for (size_t i = 0; i < progs->u.array.len; i++) {
    const lj_value *name = progs->u.array.items[i];
    if (name->type != LJ_STRING || !name->u.string.len)
      return 0;
    const lj_value *p = lj_get(map, name->u.string.ptr);
    if (!p || p->type != LJ_STRING || !p->u.string.len)
      return 0;
  }
  return 1;
}

static int pin_matches(const candidate_t *c, const char *pin) {
  if (!strcmp(c->id, pin) || !strcmp(c->installation, pin))
    return 1;
  if (c->raw_id && *c->raw_id && !strcmp(c->raw_id, pin))
    return 1;
  if (c->key && *c->key && !strcmp(c->key, pin))
    return 1;
  return 0;
}

static int resolve_select_value(const ext_ledger_context *ctx,
                                const lj_value *in, lj_value **out) {
  lj_value *req = lj_get(in, "requirement");
  lj_value *policy = lj_get(in, "policy");
  lj_value *claims = lj_get(in, "claims");
  if (!req || req->type != LJ_OBJECT ||
      !fields(req, "|capability|constraint|programs|") ||
      !text(lj_get(req, "capability"), 1) ||
      !capability_valid(s(req, "capability")) ||
      !text(lj_get(req, "constraint"), 0) ||
      !array_or_null(lj_get(req, "programs")))
    return INVALID;
  constraint_t constraint;
  if (!parse_constraint(s(req, "constraint"), &constraint))
    return INVALID;
  lj_value *req_progs = lj_get(req, "programs");
  for (size_t i = 0; i < count(req_progs); i++) {
    lj_value *p = req_progs->u.array.items[i];
    if (!p || p->type != LJ_STRING ||
        !program_name_valid(p->u.string.ptr, p->u.string.len))
      return INVALID;
  }
  if (policy && policy->type != LJ_NULL) {
    if (policy->type != LJ_OBJECT ||
        !fields(policy, "|pin|require_pin|installers|") ||
        !text(lj_get(policy, "pin"), 0) ||
        !array_or_null(lj_get(policy, "installers")))
      return INVALID;
    lj_value *rp = lj_get(policy, "require_pin");
    if (rp && rp->type != LJ_NULL && rp->type != LJ_BOOL)
      return INVALID;
    lj_value *insts = lj_get(policy, "installers");
    for (size_t i = 0; i < count(insts); i++)
      if (!text(insts->u.array.items[i], 1))
        return INVALID;
  }
  if (!claims || claims->type != LJ_ARRAY)
    return INVALID;

  const char *req_cap = s(req, "capability");
  const char *pin = policy && policy->type == LJ_OBJECT ? s(policy, "pin") : "";
  int require_pin = 0;
  if (policy && policy->type == LJ_OBJECT) {
    lj_value *rp = lj_get(policy, "require_pin");
    require_pin = rp && rp->type == LJ_BOOL && rp->u.boolean;
  }
  const lj_value *pref_installers =
      policy && policy->type == LJ_OBJECT ? lj_get(policy, "installers") : NULL;

  candidate_t *eligible = NULL;
  size_t neligible = 0, cap_eligible = 0;
  lj_value *excluded = rec_obj(), *result = NULL, *alts = lj_new(LJ_ARRAY),
           *effects = lj_new(LJ_ARRAY);
  int rc = (!excluded || !alts || !effects) ? OOM : 0;

  for (size_t i = 0; !rc && i < count(claims); i++) {
    if ((rc = ll_ctx_check(ctx)))
      break;
    const lj_value *c = claims->u.array.items[i];
    if (!c || c->type != LJ_OBJECT || !text(lj_get(c, "id"), 1) ||
        !text(lj_get(c, "installation"), 1) ||
        !text(lj_get(c, "capability"), 1) || !text(lj_get(c, "version"), 1) ||
        !lj_get(c, "binding") || lj_get(c, "binding")->type != LJ_OBJECT) {
      rc = INVALID;
      break;
    }
    const char *cid = s(c, "id");
    const char *cap = s(c, "capability");
    const lj_value *present = lj_get(c, "installation_present");
    const lj_value *valid = lj_get(c, "paths_valid");
    int is_present = !present || present->type != LJ_BOOL || present->u.boolean;
    int paths_ok = !valid || valid->type != LJ_BOOL || valid->u.boolean;

    const char *reason = NULL;
    if (strcmp(cap, req_cap) != 0)
      reason = "capability-mismatch";
    else if (!is_present)
      reason = "installation-missing";
    else if (!claim_has_programs(lj_get(c, "binding"), req_progs))
      reason = "program-missing";
    else if (!version_satisfies(s(c, "version"), &constraint))
      reason = "version-mismatch";
    else if (!paths_ok)
      reason = "path-missing";

    if (reason) {
      if (rec_set(excluded, cid, rec_str(reason))) {
        rc = OOM;
        break;
      }
      continue;
    }
    if (neligible == cap_eligible) {
      size_t nc = cap_eligible ? cap_eligible * 2 : 8;
      candidate_t *grown = realloc(eligible, nc * sizeof *grown);
      if (!grown) {
        rc = OOM;
        break;
      }
      eligible = grown;
      cap_eligible = nc;
    }
    candidate_t *cand = &eligible[neligible++];
    memset(cand, 0, sizeof *cand);
    cand->claim = c;
    cand->id = cid;
    cand->raw_id = s(c, "raw_id");
    cand->key = s(c, "key");
    cand->installation = s(c, "installation");
    cand->installer = s(c, "installer");
    cand->scope = s(c, "scope");
    cand->scope_kind = s(c, "scope_kind");
    cand->version = s(c, "version");
    cand->coverage = *s(c, "coverage") ? s(c, "coverage") : "complete";
    cand->observed_at = s(c, "observed_at");
    cand->inventory_observed_at = s(c, "inventory_observed_at");
    cand->srank = scope_rank(cand->scope_kind);
    cand->irank = installer_rank(pref_installers, cand->installer);
  }

  if (!rc && neligible > 1)
    qsort(eligible, neligible, sizeof *eligible, cmp_candidates);

  if (!rc) {
    const char *status = "unsatisfied";
    const char *rule = NULL;
    const candidate_t *chosen = NULL;

    if (*pin) {
      for (size_t i = 0; i < neligible; i++) {
        if (pin_matches(&eligible[i], pin)) {
          chosen = &eligible[i];
          status = "resolved";
          rule = "host-pin";
          break;
        }
      }
    } else if (require_pin) {
      if (neligible > 0)
        status = "ambiguous";
      else
        status = "unsatisfied";
    } else if (neligible == 1) {
      chosen = &eligible[0];
      status = "resolved";
      rule = "only-candidate";
    } else if (neligible > 1) {
      chosen = &eligible[0];
      status = "resolved";
      rule = deciding_rule(&eligible[0], &eligible[1]);
    }

    for (size_t i = 0; i < neligible; i++) {
      if (chosen && &eligible[i] == chosen)
        continue;
      lj_value *sum = candidate_summary(&eligible[i]);
      if (!sum || lj_array_push(alts, sum)) {
        lj_free(sum);
        rc = OOM;
        break;
      }
    }

    result = rec_obj();
    if (!result)
      rc = OOM;
    if (!rc) {
      int bad = rec_set(result, "status", rec_str(status)) |
                rec_set(result, "chosen",
                        chosen ? rec_str(chosen->id) : lj_new(LJ_NULL)) |
                rec_set(result, "rule",
                        rule ? rec_str(rule) : lj_new(LJ_NULL));
      bad |= rec_set(result, "effects", effects);
      effects = NULL;
      bad |= rec_set(result, "excluded", excluded);
      excluded = NULL;
      bad |= rec_set(result, "alternatives", alts);
      alts = NULL;
      if (chosen) {
        lj_value *binding = normalize_binding(lj_get(chosen->claim, "binding"));
        lj_value *detail = candidate_summary(chosen);
        lj_value *ev = rec_obj();
        if (!binding || !detail || !ev) {
          lj_free(binding);
          lj_free(detail);
          lj_free(ev);
          bad = 1;
        } else {
          bad |= rec_set(ev, "coverage", rec_str(chosen->coverage));
          if (chosen->inventory_observed_at && *chosen->inventory_observed_at)
            bad |= rec_set(ev, "inventory_observed_at",
                           rec_str(chosen->inventory_observed_at));
          if (chosen->observed_at && *chosen->observed_at)
            bad |= rec_set(ev, "claim_observed_at",
                           rec_str(chosen->observed_at));
          bad |= rec_set(result, "binding", binding) |
                 rec_set(result, "chosen_detail", detail) |
                 rec_set(result, "evidence", ev);
        }
      }
      if (bad)
        rc = OOM;
    }
  }

  free(eligible);
  lj_free(excluded);
  lj_free(alts);
  lj_free(effects);
  if (rc) {
    lj_free(result);
    return rc;
  }
  *out = result;
  return 0;
}

/* ---- store-level inventory extraction & live resolve ---- */

static int expand_root(const char *tpl, const char *root, char *buf,
                       size_t cap) {
  size_t out = 0;
  const char *p = tpl;
  while (*p) {
    if (!strncmp(p, "{root}", 6)) {
      if (!root || !*root)
        return 0;
      size_t rlen = strlen(root);
      if (out + rlen >= cap)
        return 0;
      memcpy(buf + out, root, rlen);
      out += rlen;
      p += 6;
    } else {
      if (out + 1 >= cap)
        return 0;
      buf[out++] = *p++;
    }
  }
  buf[out] = '\0';
  return 1;
}

static int expand_binding(const lj_value *raw, const char *root,
                          lj_value **out) {
  *out = NULL;
  lj_value *res = rec_obj(), *env_out = rec_obj(),
           *path_out = lj_new(LJ_ARRAY), *prog_out = rec_obj();
  if (!res || !env_out || !path_out || !prog_out) {
    lj_free(res);
    lj_free(env_out);
    lj_free(path_out);
    lj_free(prog_out);
    return -1;
  }
  int ok = 1;
  char buf[4097];
  lj_value *env = lj_get(raw, "env");
  if (env && env->type == LJ_OBJECT) {
    for (size_t i = 0; i < env->u.object.len && ok; i++) {
      lj_member *m = &env->u.object.members[i];
      if (m->value->type != LJ_STRING ||
          !expand_root(m->value->u.string.ptr, root, buf, sizeof buf)) {
        ok = 0;
        break;
      }
      if (rec_set(env_out, m->key.ptr, rec_str(buf)))
        ok = -1;
    }
  }
  lj_value *path = lj_get(raw, "path");
  if (ok == 1 && path && path->type == LJ_ARRAY) {
    for (size_t i = 0; i < path->u.array.len && ok == 1; i++) {
      lj_value *item = path->u.array.items[i];
      if (item->type != LJ_STRING ||
          !expand_root(item->u.string.ptr, root, buf, sizeof buf)) {
        ok = 0;
        break;
      }
      if (lj_array_push(path_out, rec_str(buf)))
        ok = -1;
    }
  }
  lj_value *progs = lj_get(raw, "programs");
  if (ok == 1 && progs && progs->type == LJ_OBJECT) {
    for (size_t i = 0; i < progs->u.object.len && ok == 1; i++) {
      lj_member *m = &progs->u.object.members[i];
      if (m->value->type != LJ_STRING ||
          !expand_root(m->value->u.string.ptr, root, buf, sizeof buf)) {
        ok = 0;
        break;
      }
      if (rec_set(prog_out, m->key.ptr, rec_str(buf)))
        ok = -1;
    }
  }
  if (ok != 1 || rec_set(res, "env", env_out) |
                     rec_set(res, "path", path_out) |
                     rec_set(res, "programs", prog_out)) {
    if (ok != 1) {
      lj_free(env_out);
      lj_free(path_out);
      lj_free(prog_out);
    }
    lj_free(res);
    return ok == 0 ? 0 : -1;
  }
  *out = res;
  return 1;
}

static int verify_binding_live(const ext_ledger_context *ctx,
                               const lj_value *binding) {
#ifdef EXT_LEDGER_PORTABLE
  (void)ctx;
  (void)binding;
  return EXT_LEDGER_UNSUPPORTED;
#else
  lj_value *path = lj_get(binding, "path");
  for (size_t i = 0; i < count(path); i++) {
    const lj_value *item = path->u.array.items[i];
    if (item->type != LJ_STRING || !is_abs_path(item->u.string.ptr) ||
        !ll_os_exists(item->u.string.ptr))
      return 0;
  }
  lj_value *env = lj_get(binding, "env");
  if (env && env->type == LJ_OBJECT) {
    for (size_t i = 0; i < env->u.object.len; i++) {
      const lj_value *v = env->u.object.members[i].value;
      if (v->type == LJ_STRING && is_abs_path(v->u.string.ptr)) {
        if (!ll_os_exists(v->u.string.ptr))
          return 0;
      }
    }
  }
  lj_value *progs = lj_get(binding, "programs");
  if (progs && progs->type == LJ_OBJECT) {
    for (size_t i = 0; i < progs->u.object.len; i++) {
      lj_member *m = &progs->u.object.members[i];
      if (m->value->type != LJ_STRING || !is_abs_path(m->value->u.string.ptr))
        return 0;
      lj_value *req = rec_obj(), *inspected = NULL;
      if (!req || rec_set(req, "name", rec_str(m->key.ptr)) |
                      rec_set(req, "path", rec_str(m->value->u.string.ptr))) {
        lj_free(req);
        return -1;
      }
      int rc = ll_inspect_program(ctx, req, &inspected);
      lj_free(req);
      lj_free(inspected);
      if (rc != 0)
        return 0;
    }
  }
  return 1;
#endif
}

/* Collect all inventory installations across every ext.inventory.* namespace.
 * If by_key is non-NULL, maps installation vertex ID -> lj_value* (owned by
 * the returned installations array). */
static int collect_inventory(ext_ledger_store *store,
                             const ext_ledger_context *ctx,
                             lj_value **installations_out,
                             lj_value **installers_out, ll_map *by_key) {
  *installations_out = NULL;
  if (installers_out)
    *installers_out = NULL;
  lj_value *namespaces = NULL;
  int rc = ll_store_namespaces(store, ctx, INV_NS_PREFIX, &namespaces);
  if (rc)
    return rc;
  lj_value *list = lj_new(LJ_ARRAY), *installers = lj_new(LJ_ARRAY);
  if (!list || !installers) {
    lj_free(namespaces);
    lj_free(list);
    lj_free(installers);
    return OOM;
  }
  for (size_t i = 0; !rc && i < count(namespaces); i++) {
    const char *ns = namespaces->u.array.items[i]->u.string.ptr;
    lj_value *snap = NULL;
    rc = read_snapshot(store, ctx, ns, &snap);
    if (rc)
      break;
    lj_value *vertices = lj_get(snap, "vertices");
    const char *installer = ns + strlen(INV_NS_PREFIX);
    ll_map scopes = {0};
    for (size_t j = 0; j < count(vertices); j++) {
      lj_value *v = vertices->u.array.items[j];
      lj_value *a = lj_get(v, "attributes");
      if (kind_is(v, ns, "installer") && *s(a, "installer"))
        installer = s(a, "installer");
      else if (kind_is(v, ns, "scope") && *s(a, "id")) {
        if (ll_map_put(&scopes, s(a, "id"), strlen(s(a, "id")), a)) {
          rc = OOM;
          break;
        }
      }
    }
    if (!rc && lj_array_push(installers, rec_str(installer)))
      rc = OOM;
    for (size_t j = 0; !rc && j < count(vertices); j++) {
      lj_value *v = vertices->u.array.items[j];
      if (!kind_is(v, ns, "installation"))
        continue;
      lj_value *a = lj_get(v, "attributes");
      const char *vid = s(v, "id");
      const char *sc_id = s(a, "scope");
      lj_value *sc = ll_map_get(&scopes, sc_id, strlen(sc_id));
      const char *sc_kind = sc ? s(sc, "kind") : "system";
      const char *sc_loc = sc ? s(sc, "location") : "";
      const char *sc_cov =
          sc && lj_get(sc, "coverage") ? s(lj_get(sc, "coverage"), "state")
                                       : "complete";
      const char *root = "";
      lj_value *extra = lj_get(a, "attributes");
      if (extra && extra->type == LJ_OBJECT) {
        if (*s(extra, "root"))
          root = s(extra, "root");
        else if (*s(extra, "location"))
          root = s(extra, "location");
      }
      if (!*root && *sc_loc)
        root = sc_loc;

      lj_value *row = lj_clone(a);
      if (!row ||
          rec_set(row, "vertex_id", rec_str(vid)) |
              rec_set(row, "installer", rec_str(installer)) |
              rec_set(row, "scope_kind", rec_str(sc_kind)) |
              rec_set(row, "scope_location", rec_str(sc_loc)) |
              rec_set(row, "root", rec_str(root)) |
              rec_set(row, "coverage", rec_str(sc_cov)) ||
          lj_array_push(list, row)) {
        lj_free(row);
        rc = OOM;
        break;
      }
      if (by_key && ll_map_put(by_key, vid, strlen(vid), row)) {
        rc = OOM;
        break;
      }
    }
    ll_map_free(&scopes);
    lj_free(snap);
  }
  lj_free(namespaces);
  if (rc) {
    lj_free(list);
    lj_free(installers);
    return rc;
  }
  *installations_out = list;
  if (installers_out)
    *installers_out = installers;
  else
    lj_free(installers);
  return 0;
}

static int resolve_inventory_op(ext_ledger_store *store,
                                const ext_ledger_context *ctx, char **out,
                                size_t *len) {
  lj_value *installations = NULL;
  int rc = collect_inventory(store, ctx, &installations, NULL, NULL);
  if (rc)
    return rc;
  lj_value *res = rec_obj();
  if (!res || rec_set(res, "version", rec_num(1)) |
                  rec_set(res, "installations", installations)) {
    lj_free(installations);
    lj_free(res);
    return OOM;
  }
  rc = put_text(res, out, len);
  lj_free(res);
  return rc;
}

static int resolve_store_op(ext_ledger_store *store,
                            const ext_ledger_context *ctx, const lj_value *in,
                            char **out, size_t *len) {
  lj_value *req = lj_get(in, "requirement");
  lj_value *policy = lj_get(in, "policy");
  lj_value *verify = lj_get(in, "verify_paths");
  if (!req || req->type != LJ_OBJECT)
    return INVALID;
  if (verify && verify->type != LJ_NULL && verify->type != LJ_BOOL)
    return INVALID;
  int verify_paths = !verify || verify->type != LJ_BOOL || verify->u.boolean;

#ifdef EXT_LEDGER_PORTABLE
  if (verify_paths)
    return EXT_LEDGER_UNSUPPORTED;
#endif

  lj_value *inv_list = NULL, *inv_installers = NULL, *cap_namespaces = NULL;
  ll_map inv_by_id = {0};
  int rc = collect_inventory(store, ctx, &inv_list, &inv_installers, &inv_by_id);
  if (rc)
    return rc;

  lj_value *claims_arr = lj_new(LJ_ARRAY), *claimants = lj_new(LJ_ARRAY);
  if (!claims_arr || !claimants)
    rc = OOM;
  if (!rc)
    rc = ll_store_namespaces(store, ctx, CAP_NS_PREFIX, &cap_namespaces);

  const char *req_cap = s(req, "capability");
  constraint_t constraint = {0};
  lj_value *req_progs = lj_get(req, "programs");
  int req_ok = parse_constraint(s(req, "constraint"), &constraint);

  for (size_t i = 0; !rc && i < count(cap_namespaces); i++) {
    const char *ns = cap_namespaces->u.array.items[i]->u.string.ptr;
    lj_value *snap = NULL;
    rc = read_snapshot(store, ctx, ns, &snap);
    if (rc)
      break;
    lj_value *vertices = lj_get(snap, "vertices");
    const char *adapter = ns + strlen(CAP_NS_PREFIX);
    for (size_t j = 0; j < count(vertices); j++) {
      lj_value *v = vertices->u.array.items[j];
      lj_value *a = lj_get(v, "attributes");
      if (kind_is(v, ns, "claimant") && *s(a, "adapter"))
        adapter = s(a, "adapter");
    }
    if (lj_array_push(claimants, rec_str(adapter))) {
      lj_free(snap);
      rc = OOM;
      break;
    }
    for (size_t j = 0; !rc && j < count(vertices); j++) {
      lj_value *v = vertices->u.array.items[j];
      if (!kind_is(v, ns, "claim"))
        continue;
      lj_value *a = lj_get(v, "attributes");
      const char *raw_id = s(a, "id");
      const char *inst_id = s(a, "installation");
      const char *vkey = s(v, "id");
      lj_value *inst = ll_map_get(&inv_by_id, inst_id, strlen(inst_id));
      int inst_present = inst != NULL;
      const char *root = inst ? s(inst, "root") : "";
      lj_value *expanded = NULL;
      int exp = expand_binding(lj_get(a, "binding"), root, &expanded);
      if (exp < 0) {
        rc = OOM;
        break;
      }
      int paths_ok = exp == 1;
      if (paths_ok && verify_paths && inst_present && req_ok &&
          !strcmp(s(a, "capability"), req_cap) &&
          claim_has_programs(expanded, req_progs) &&
          version_satisfies(s(a, "version"), &constraint)) {
        int vrc = verify_binding_live(ctx, expanded);
        if (vrc < 0) {
          lj_free(expanded);
          rc = OOM;
          break;
        }
        paths_ok = vrc == 1;
      }
      if (!expanded)
        expanded = normalize_binding(lj_get(a, "binding"));
      if (!expanded) {
        rc = OOM;
        break;
      }

      char full_id[2100];
      snprintf(full_id, sizeof full_id, "%s:%s", adapter, raw_id);
      const char *cov = *s(a, "coverage") ? s(a, "coverage") : "complete";
      if (inst && !strcmp(s(inst, "coverage"), "partial"))
        cov = "partial";

      lj_value *entry = rec_obj();
      if (!entry ||
          rec_set(entry, "id", rec_str(full_id)) |
              rec_set(entry, "raw_id", rec_str(raw_id)) |
              rec_set(entry, "key", rec_str(vkey)) |
              rec_set(entry, "installation", rec_str(inst_id)) |
              rec_set(entry, "installer",
                      rec_str(inst ? s(inst, "installer") : "")) |
              rec_set(entry, "scope", rec_str(inst ? s(inst, "scope") : "")) |
              rec_set(entry, "scope_kind",
                      rec_str(inst ? s(inst, "scope_kind") : "system")) |
              rec_set(entry, "capability", rec_str(s(a, "capability"))) |
              rec_set(entry, "version", rec_str(s(a, "version"))) |
              rec_set(entry, "coverage", rec_str(cov)) |
              rec_set(entry, "observed_at", rec_str(s(a, "observed_at"))) |
              rec_set(entry, "inventory_observed_at",
                      rec_str(inst ? s(inst, "observed_at") : "")) |
              rec_set(entry, "installation_present", rec_bool(inst_present)) |
              rec_set(entry, "paths_valid", rec_bool(paths_ok)) |
              rec_set(entry, "binding", expanded) ||
          lj_array_push(claims_arr, entry)) {
        lj_free(expanded);
        lj_free(entry);
        rc = OOM;
        break;
      }
    }
    lj_free(snap);
  }

  lj_value *select_in = NULL, *select_out = NULL;
  if (!rc) {
    select_in = rec_obj();
    if (!select_in ||
        rec_set(select_in, "requirement", lj_clone(req)) |
            rec_set(select_in, "policy",
                    policy && policy->type == LJ_OBJECT ? lj_clone(policy)
                                                        : rec_obj()) |
            rec_set(select_in, "claims", claims_arr)) {
      rc = OOM;
    } else {
      claims_arr = NULL;
      rc = resolve_select_value(ctx, select_in, &select_out);
    }
  }
  if (!rc) {
    lj_value *searched = rec_obj();
    size_t total = count(lj_get(select_in, "claims"));
    if (!searched || rec_set(searched, "installers", inv_installers) |
                         rec_set(searched, "claimants", claimants) |
                         rec_set(searched, "total_claims",
                                 rec_num((double)total)) |
                         rec_set(select_out, "searched", searched)) {
      lj_free(searched);
      rc = OOM;
    } else {
      inv_installers = NULL;
      claimants = NULL;
    }
  }
  if (!rc)
    rc = put_text(select_out, out, len);

  ll_map_free(&inv_by_id);
  lj_free(inv_list);
  lj_free(inv_installers);
  lj_free(cap_namespaces);
  lj_free(claims_arr);
  lj_free(claimants);
  lj_free(select_in);
  lj_free(select_out);
  return rc;
}

/* ---- entrypoints ---- */

int ll_resolve_operation(const ext_ledger_context *ctx, const char *op,
                         const lj_value *in, char **out, size_t *len) {
  int rc = ll_ctx_check(ctx);
  if (rc)
    return rc;
  lj_value *result = NULL;
  if (!strcmp(op, "claims_namespace")) {
    if (!text(lj_get(in, "adapter"), 1))
      return INVALID;
    char ns[NS_MAX];
    claims_namespace_of(s(in, "adapter"), ns);
    result = rec_obj();
    lj_value *schema = claims_schema_of(ns);
    if (!result || !schema ||
        rec_set(result, "namespace", rec_str(ns)) |
            rec_set(result, "schema", schema)) {
      lj_free(schema);
      lj_free(result);
      return OOM;
    }
  } else if (!strcmp(op, "claims_validate")) {
    rc = claims_report_valid(ctx, lj_get(in, "report"));
    if (rc)
      return rc;
    result = rec_obj();
  } else if (!strcmp(op, "claims_plan")) {
    rc = claims_plan(ctx, in, &result);
    if (rc)
      return rc;
  } else if (!strcmp(op, "resolve_select")) {
    rc = resolve_select_value(ctx, in, &result);
    if (rc)
      return rc;
  } else {
    return EXT_LEDGER_UNSUPPORTED;
  }
  if (!result)
    return OOM;
  rc = put_text(result, out, len);
  lj_free(result);
  return rc;
}

int ll_resolve_store_operation(ext_ledger_store *store,
                               const ext_ledger_context *ctx, const char *op,
                               const lj_value *in, char **out, size_t *len) {
  int rc = ll_ctx_check(ctx);
  if (rc)
    return rc;
  if (!strcmp(op, "claims_record"))
    return claims_record(store, ctx, in, out, len);
  if (!strcmp(op, "claims_view"))
    return claims_view(store, ctx, in, out, len);
  if (!strcmp(op, "resolve_inventory"))
    return resolve_inventory_op(store, ctx, out, len);
  if (!strcmp(op, "resolve"))
    return resolve_store_op(store, ctx, in, out, len);
  return EXT_LEDGER_UNSUPPORTED;
}

/* ext.govern ledger namespace: records consumer capability bindings and the
 * rules that govern them, and detects drift against recorded ext.inventory.*
 * and ext.capability.* state and the live filesystem.
 * Engine-owned and product-agnostic (docs/adr-product-direction.md Verb 3).
 *
 * A binding records which claim a consumer uses for a capability. Pinned, it
 * must stay at the version it was bound at; unpinned, it may follow updates
 * that still satisfy its own constraint. A rule applies to a consumer and a
 * capability (either may be "*") and requires a pin, a constraint, or both;
 * govern_bind refuses a binding a rule forbids, and govern_drift reports a
 * recorded binding that a rule, its pin or its constraint no longer allows. */
#include "govern.h"
#include "ledger_internal.h"
#include "recorder.h"
#include "resolve.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INVALID EXT_LEDGER_INVALID
#define OOM EXT_LEDGER_UNAVAILABLE
#define GOV_NS "ext.govern"
#define GOV_KIND_BINDING "ext.govern/binding"
#define GOV_KIND_RULE "ext.govern/rule"
/* Version 1 held bindings only; version 2 (2026-12-28) adds rules. A store
 * registered at version 1 is upgraded in place: binding IDs do not change. */
#define GOV_SCHEMA_VERSION "2"
#define ANY "*"

static const char *s(const lj_value *v, const char *k) { return rec_field(v, k); }

static int text(const lj_value *v, int required, size_t max_len) {
  if (!v || v->type == LJ_NULL)
    return !required;
  if (v->type != LJ_STRING || v->u.string.len > max_len ||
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
    if (k->len > 40 || strlen(k->ptr) != k->len)
      return 0;
    char name[44];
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

static int flag(const lj_value *v) { return v && v->type == LJ_BOOL && v->u.boolean; }

static int optional_bool(const lj_value *v) {
  return !v || v->type == LJ_BOOL || v->type == LJ_NULL;
}

static int put_text(const lj_value *v, char **out, size_t *len) {
  lj_buf b = {0};
  lj_write(&b, v);
  *out = lj_buf_take(&b, len);
  return *out ? 0 : OOM;
}

/* SHA-256 of the parts joined by NUL. A binding's key is (consumer,
 * capability), as it has been since version 1; a rule's is prefixed "rule". */
static void key_of(const char *const *parts, size_t n, char out[65]) {
  lj_buf b = {0};
  for (size_t i = 0; i < n; i++) {
    if (i)
      lj_buf_putc(&b, '\0');
    lj_buf_puts(&b, parts[i]);
  }
  size_t len = 0;
  char *buf = lj_buf_take(&b, &len);
  ll_sha256_hex(buf ? buf : "", buf ? len : 0, out);
  free(buf);
}

static void binding_key(const char *consumer, const char *capability, char out[65]) {
  const char *parts[] = {consumer, capability};
  key_of(parts, 2, out);
}

static void rule_key(const char *consumer, const char *capability, char out[65]) {
  const char *parts[] = {"rule", consumer, capability};
  key_of(parts, 3, out);
}

static lj_value *schema_obj(void) {
  lj_value *schema = rec_obj(), *kinds = lj_new(LJ_ARRAY), *rels = lj_new(LJ_ARRAY);
  int bad = !schema || !kinds || !rels;
  if (!bad) {
    bad = lj_array_push(kinds, rec_str(GOV_KIND_BINDING)) |
          lj_array_push(kinds, rec_str(GOV_KIND_RULE)) |
          rec_set(schema, "namespace", rec_str(GOV_NS)) |
          rec_set(schema, "version", rec_str(GOV_SCHEMA_VERSION)) |
          rec_set(schema, "kinds", kinds) |
          rec_set(schema, "relationships", rels);
    kinds = rels = NULL;
  }
  lj_free(kinds);
  lj_free(rels);
  if (bad) {
    lj_free(schema);
    return NULL;
  }
  return schema;
}

static int register_ns(ext_ledger_store *store, const ext_ledger_context *ctx) {
  lj_value *schema = schema_obj();
  if (!schema)
    return OOM;
  char *body = NULL;
  size_t len = 0;
  int rc = put_text(schema, &body, &len);
  lj_free(schema);
  if (rc)
    return rc;
  rc = ext_ledger_store_register(store, ctx, body, len);
  free(body);
  return rc;
}

static int constraint_ok(const lj_value *c) {
  return !c || c->type == LJ_NULL ||
         (c->type == LJ_STRING && ll_version_satisfies("0.0.0", c->u.string.ptr) >= 0);
}

static int validate_binding(const lj_value *b) {
  if (!fields(b, "|consumer|capability|constraint|claim_id|installation|installer|version|pinned|bound_at|"))
    return INVALID;
  if (!optional_bool(lj_get(b, "pinned")))
    return INVALID;
  if (!text(lj_get(b, "consumer"), 1, 256) ||
      !text(lj_get(b, "capability"), 1, 128) ||
      !text(lj_get(b, "constraint"), 0, 256) ||
      !text(lj_get(b, "claim_id"), 1, 256) ||
      !text(lj_get(b, "installation"), 1, 256) ||
      !text(lj_get(b, "installer"), 1, 128) ||
      !text(lj_get(b, "version"), 1, 256) ||
      !timestamp(lj_get(b, "bound_at")))
    return INVALID;
  /* A binding names one consumer and one capability; "*" is for rules. */
  if (!strcmp(s(b, "consumer"), ANY) || !strcmp(s(b, "capability"), ANY))
    return INVALID;
  /* Its own constraint must parse and hold at the version it was bound at. */
  if (!constraint_ok(lj_get(b, "constraint")) ||
      ll_version_satisfies(s(b, "version"), s(b, "constraint")) != 1)
    return INVALID;
  return ll_check_attributes(b);
}

static int validate_rule(const lj_value *r) {
  if (!fields(r, "|consumer|capability|require_pin|constraint|set_at|"))
    return INVALID;
  if (!optional_bool(lj_get(r, "require_pin")))
    return INVALID;
  if (!text(lj_get(r, "consumer"), 1, 256) ||
      !text(lj_get(r, "capability"), 1, 128) ||
      !text(lj_get(r, "constraint"), 0, 256) ||
      !timestamp(lj_get(r, "set_at")) || !constraint_ok(lj_get(r, "constraint")))
    return INVALID;
  /* A rule that asks for nothing is a mistake, not a no-op. */
  if (!flag(lj_get(r, "require_pin")) && !*s(r, "constraint"))
    return INVALID;
  return 0;
}

int ll_govern_operation(const ext_ledger_context *ctx, const char *operation,
                        const lj_value *input, char **out, size_t *out_len) {
  (void)ctx;
  if (!strcmp(operation, "govern_namespace")) {
    lj_value *res = rec_obj(), *schema = schema_obj();
    if (!res || !schema ||
        rec_set(res, "namespace", rec_str(GOV_NS)) | rec_set(res, "schema", schema)) {
      lj_free(schema);
      lj_free(res);
      return OOM;
    }
    int rc = put_text(res, out, out_len);
    lj_free(res);
    return rc;
  }
  if (!strcmp(operation, "govern_validate_binding") ||
      !strcmp(operation, "govern_validate_rule")) {
    int is_rule = !strcmp(operation, "govern_validate_rule");
    const lj_value *record = lj_get(input, is_rule ? "rule" : "binding");
    int rc = is_rule ? validate_rule(record) : validate_binding(record);
    if (rc)
      return rc;
    return put_text(record, out, out_len);
  }
  return EXT_LEDGER_UNSUPPORTED;
}

/* Commits one vertex (or deletes it when attrs is NULL) in ext.govern. */
static int commit(ext_ledger_store *store, const ext_ledger_context *ctx,
                  const char *kind, const char *key, const char *created_at,
                  const lj_value *attrs, char **out, size_t *out_len) {
  int rc = register_ns(store, ctx);
  if (rc)
    return rc;
  lj_value *tx = rec_obj(), *list = lj_new(LJ_ARRAY), *v = rec_obj();
  int bad = !tx || !list || !v;
  if (!bad && attrs) {
    lj_value *copy = lj_clone(attrs);
    bad = !copy || rec_set(v, "id", rec_str(key)) | rec_set(v, "kind", rec_str(kind)) |
                       rec_set(v, "created_at", rec_str(created_at)) |
                       rec_set(v, "attributes", copy);
  } else if (!bad) {
    bad = rec_set(v, "namespace", rec_str(GOV_NS)) | rec_set(v, "id", rec_str(key));
  }
  if (!bad) {
    bad = lj_array_push(list, v);
    v = NULL;
  }
  if (!bad) {
    bad = rec_set(tx, "namespace", rec_str(GOV_NS)) |
          rec_set(tx, attrs ? "vertices" : "delete_vertices", list);
    list = NULL;
  }
  lj_free(v);
  lj_free(list);
  if (bad) {
    lj_free(tx);
    return OOM;
  }
  char *body = NULL;
  size_t len = 0;
  rc = put_text(tx, &body, &len);
  lj_free(tx);
  if (rc)
    return rc;
  char *apply_out = NULL;
  size_t apply_len = 0;
  rc = ext_ledger_store_apply(store, ctx, body, len, &apply_out, &apply_len);
  free(body);
  if (rc)
    return rc;
  lj_value *res = lj_parse(apply_out, apply_len, NULL);
  ext_ledger_free(apply_out);
  if (!res)
    return OOM;
  if (rec_set(res, "id", rec_str(key))) {
    lj_free(res);
    return OOM;
  }
  rc = put_text(res, out, out_len);
  lj_free(res);
  return rc;
}

static int rule_applies(const lj_value *rule, const char *consumer, const char *capability) {
  const char *rc = s(rule, "consumer"), *rcap = s(rule, "capability");
  return (!strcmp(rc, ANY) || !consumer || !*consumer || !strcmp(rc, consumer)) &&
         (!strcmp(rcap, ANY) || !capability || !*capability || !strcmp(rcap, capability));
}

static int cmp_record(const void *a, const void *b) {
  const lj_value *x = *(lj_value *const *)a, *y = *(lj_value *const *)b;
  int c = strcmp(s(x, "consumer"), s(y, "consumer"));
  return c ? c : strcmp(s(x, "capability"), s(y, "capability"));
}

/* Reads every vertex of kind in ext.govern as its attributes plus "id".
 * Bindings are filtered by exact consumer and capability; rules are kept when
 * they apply to the given consumer and capability. Sorted by both. */
static int read_records(ext_ledger_store *store, const ext_ledger_context *ctx,
                        const char *kind, const char *consumer,
                        const char *capability, lj_value **out_arr) {
  int rc = register_ns(store, ctx);
  if (rc)
    return rc;
  char *snap_text = NULL;
  size_t snap_len = 0;
  rc = ext_ledger_store_snapshot(store, ctx, GOV_NS, &snap_text, &snap_len);
  if (rc)
    return rc;
  lj_value *snap = lj_parse(snap_text, snap_len, NULL);
  ext_ledger_free(snap_text);
  if (!snap)
    return OOM;
  lj_value *arr = lj_new(LJ_ARRAY);
  if (!arr) {
    lj_free(snap);
    return OOM;
  }
  int is_rule = !strcmp(kind, GOV_KIND_RULE);
  lj_value *verts = lj_get(snap, "vertices");
  size_t nv = verts && verts->type == LJ_ARRAY ? verts->u.array.len : 0;
  for (size_t i = 0; i < nv; i++) {
    const lj_value *v = verts->u.array.items[i];
    if (strcmp(s(v, "kind"), kind))
      continue;
    const lj_value *attrs = lj_get(v, "attributes");
    if (!attrs || attrs->type != LJ_OBJECT)
      continue;
    if (is_rule) {
      if (!rule_applies(attrs, consumer, capability))
        continue;
    } else {
      if (consumer && *consumer && strcmp(s(attrs, "consumer"), consumer))
        continue;
      if (capability && *capability && strcmp(s(attrs, "capability"), capability))
        continue;
    }
    lj_value *item = lj_clone(attrs);
    if (!item || rec_set(item, "id", rec_str(s(v, "id"))) || lj_array_push(arr, item)) {
      lj_free(item);
      lj_free(arr);
      lj_free(snap);
      return OOM;
    }
  }
  if (arr->u.array.len > 1)
    qsort(arr->u.array.items, arr->u.array.len, sizeof(lj_value *), cmp_record);
  lj_free(snap);
  *out_arr = arr;
  return 0;
}

/* Appends to violations what the applicable rules forbid for a binding of
 * consumer/capability that is (or is not) pinned and is at version. */
static int rule_violations(const lj_value *rules, const char *consumer,
                           const char *capability, int pinned, const char *version,
                           lj_value *violations) {
  for (size_t i = 0; i < rules->u.array.len; i++) {
    const lj_value *r = rules->u.array.items[i];
    if (!rule_applies(r, consumer, capability))
      continue;
    const char *reasons[2] = {NULL, NULL};
    if (flag(lj_get(r, "require_pin")) && !pinned)
      reasons[0] = "pin-required";
    if (*s(r, "constraint") && ll_version_satisfies(version, s(r, "constraint")) != 1)
      reasons[1] = "rule-constraint-violated";
    for (size_t j = 0; j < 2; j++) {
      if (!reasons[j])
        continue;
      lj_value *v = rec_obj();
      if (!v || rec_set(v, "rule", rec_str(s(r, "id"))) |
                    rec_set(v, "consumer", rec_str(s(r, "consumer"))) |
                    rec_set(v, "capability", rec_str(s(r, "capability"))) |
                    rec_set(v, "reason", rec_str(reasons[j])) ||
          (j == 1 && rec_set(v, "constraint", rec_str(s(r, "constraint")))) ||
          lj_array_push(violations, v)) {
        lj_free(v);
        return OOM;
      }
    }
  }
  return 0;
}

static int bind_op(ext_ledger_store *store, const ext_ledger_context *ctx,
                   const lj_value *in, char **out, size_t *out_len) {
  const lj_value *binding = lj_get(in, "binding");
  int rc = validate_binding(binding);
  if (rc)
    return rc;
  lj_value *rules = NULL, *violations = lj_new(LJ_ARRAY);
  if (!violations)
    return OOM;
  rc = read_records(store, ctx, GOV_KIND_RULE, s(binding, "consumer"),
                    s(binding, "capability"), &rules);
  if (!rc)
    rc = rule_violations(rules, s(binding, "consumer"), s(binding, "capability"),
                         flag(lj_get(binding, "pinned")), s(binding, "version"), violations);
  int denied = !rc && violations->u.array.len > 0;
  lj_free(rules);
  lj_free(violations);
  if (rc)
    return rc;
  if (denied)
    return EXT_LEDGER_DENIED;
  char key[65];
  binding_key(s(binding, "consumer"), s(binding, "capability"), key);
  return commit(store, ctx, GOV_KIND_BINDING, key, s(binding, "bound_at"), binding,
                out, out_len);
}

static int unbind_op(ext_ledger_store *store, const ext_ledger_context *ctx,
                     const lj_value *in, char **out, size_t *out_len) {
  if (!text(lj_get(in, "consumer"), 1, 256) || !text(lj_get(in, "capability"), 1, 128))
    return INVALID;
  char key[65];
  binding_key(s(in, "consumer"), s(in, "capability"), key);
  return commit(store, ctx, GOV_KIND_BINDING, key, NULL, NULL, out, out_len);
}

static int rule_set_op(ext_ledger_store *store, const ext_ledger_context *ctx,
                       const lj_value *in, char **out, size_t *out_len) {
  const lj_value *rule = lj_get(in, "rule");
  int rc = validate_rule(rule);
  if (rc)
    return rc;
  char key[65];
  rule_key(s(rule, "consumer"), s(rule, "capability"), key);
  return commit(store, ctx, GOV_KIND_RULE, key, s(rule, "set_at"), rule, out, out_len);
}

static int rule_unset_op(ext_ledger_store *store, const ext_ledger_context *ctx,
                         const lj_value *in, char **out, size_t *out_len) {
  if (!text(lj_get(in, "consumer"), 1, 256) || !text(lj_get(in, "capability"), 1, 128))
    return INVALID;
  char key[65];
  rule_key(s(in, "consumer"), s(in, "capability"), key);
  return commit(store, ctx, GOV_KIND_RULE, key, NULL, NULL, out, out_len);
}

static int list_op(ext_ledger_store *store, const ext_ledger_context *ctx,
                   const lj_value *in, const char *kind, const char *field,
                   char **out, size_t *out_len) {
  lj_value *arr = NULL;
  int rc = read_records(store, ctx, kind, s(in, "consumer"), s(in, "capability"), &arr);
  if (rc)
    return rc;
  lj_value *res = rec_obj();
  if (!res || rec_set(res, "namespace", rec_str(GOV_NS)) | rec_set(res, field, arr)) {
    lj_free(arr);
    lj_free(res);
    return OOM;
  }
  rc = put_text(res, out, out_len);
  lj_free(res);
  return rc;
}

/* Inventory namespace helper matching inventory.c: ext.inventory.<installer>. */
static void inv_ns_for(const char *installer, char out[256]) {
  snprintf(out, 256, "ext.inventory.%s", installer);
}

/* Looks up installation ID in ext.inventory.<installer>.
 * Returns: 0 = not scanned/no namespace, 1 = missing, 2 = found (writes version). */
static int lookup_installation(ext_ledger_store *store, const ext_ledger_context *ctx,
                               const char *installer, const char *installation_id,
                               char current_version[256]) {
  current_version[0] = 0;
  char ns[256];
  inv_ns_for(installer, ns);
  char *snap_text = NULL;
  size_t snap_len = 0;
  int rc = ext_ledger_store_snapshot(store, ctx, ns, &snap_text, &snap_len);
  if (rc)
    return 0; /* namespace not registered / unscanned */
  lj_value *snap = lj_parse(snap_text, snap_len, NULL);
  ext_ledger_free(snap_text);
  if (!snap)
    return 0;
  lj_value *verts = lj_get(snap, "vertices");
  size_t nv = verts && verts->type == LJ_ARRAY ? verts->u.array.len : 0;
  int scanned = 0, found = 0;
  for (size_t i = 0; i < nv; i++) {
    const lj_value *v = verts->u.array.items[i];
    const char *kind = s(v, "kind");
    if (strstr(kind, "/installer"))
      scanned = 1;
    if (!strstr(kind, "/installation"))
      continue;
    const lj_value *attrs = lj_get(v, "attributes");
    if (!attrs)
      continue;
    /* Match either the vertex key or the installation's own id attribute. */
    if (!strcmp(s(v, "id"), installation_id) || !strcmp(s(attrs, "id"), installation_id)) {
      const char *ver = s(attrs, "version");
      snprintf(current_version, 256, "%s", ver);
      found = 1;
      break;
    }
  }
  lj_free(snap);
  if (found)
    return 2;
  return scanned ? 1 : 0;
}

/* Checks the binding's claim against the live filesystem by resolving its
 * capability pinned to that claim, with path verification. Writes one of
 *   "ok"        the claim resolves and its paths and programs exist;
 *   "missing"   a path or program of the claim is gone (path-missing);
 *   "unclaimed" the claim's adapter has recorded claims, but not this one;
 *   "unchecked" nothing to check against: the adapter has recorded no claims,
 *               or this build of the ledger cannot see the filesystem. */
static int live_paths(ext_ledger_store *store, const ext_ledger_context *ctx,
                      const lj_value *b, const char **paths) {
  *paths = "unchecked";
  const char *claim = s(b, "claim_id");
  const char *colon = strchr(claim, ':');
  if (!colon)
    return 0;
  lj_value *in = rec_obj(), *req = rec_obj(), *pol = rec_obj();
  if (!in || !req || !pol ||
      rec_set(req, "capability", rec_str(s(b, "capability"))) |
          rec_set(pol, "pin", rec_str(claim)) | rec_set(in, "requirement", req) |
          rec_set(in, "policy", pol) | rec_set(in, "verify_paths", rec_bool(1))) {
    lj_free(in);
    return OOM;
  }
  char *text_out = NULL;
  size_t len = 0;
  int rc = ll_resolve_store_operation(store, ctx, "resolve", in, &text_out, &len);
  lj_free(in);
  if (rc == EXT_LEDGER_UNSUPPORTED || rc == INVALID)
    return 0;
  if (rc)
    return rc;
  lj_value *res = lj_parse(text_out, len, NULL);
  ext_ledger_free(text_out);
  if (!res)
    return OOM;
  int claimed = 0;
  const lj_value *claimants = lj_get(lj_get(res, "searched"), "claimants");
  size_t adapter_len = (size_t)(colon - claim);
  for (size_t i = 0; claimants && claimants->type == LJ_ARRAY && i < claimants->u.array.len; i++) {
    const lj_value *a = claimants->u.array.items[i];
    if (a->type == LJ_STRING && a->u.string.len == adapter_len &&
        !strncmp(a->u.string.ptr, claim, adapter_len))
      claimed = 1;
  }
  const char *excluded = s(lj_get(res, "excluded"), claim);
  if (!strcmp(s(res, "status"), "resolved"))
    *paths = "ok";
  else if (!strcmp(excluded, "path-missing") || !strcmp(excluded, "program-missing"))
    *paths = "missing";
  else if (claimed && !*excluded)
    *paths = "unclaimed";
  lj_free(res);
  return 0;
}

static int drift_op(ext_ledger_store *store, const ext_ledger_context *ctx,
                    const lj_value *in, char **out, size_t *out_len) {
  lj_value *bindings = NULL, *rules = NULL;
  int rc = read_records(store, ctx, GOV_KIND_BINDING, s(in, "consumer"),
                        s(in, "capability"), &bindings);
  if (!rc)
    rc = read_records(store, ctx, GOV_KIND_RULE, NULL, NULL, &rules);
  lj_value *items = lj_new(LJ_ARRAY), *res = rec_obj();
  if (rc || !items || !res) {
    lj_free(items);
    lj_free(res);
    lj_free(bindings);
    lj_free(rules);
    return rc ? rc : OOM;
  }
  int64_t n_ok = 0, n_updated = 0, n_drifted = 0, n_missing = 0, n_unscanned = 0;
  for (size_t i = 0; !rc && i < bindings->u.array.len; i++) {
    const lj_value *b = bindings->u.array.items[i];
    const char *installer = s(b, "installer");
    const char *installation = s(b, "installation");
    const char *bound_ver = s(b, "version");
    const char *constraint = s(b, "constraint");
    int pinned = flag(lj_get(b, "pinned"));
    char cur_ver[256];
    int state = lookup_installation(store, ctx, installer, installation, cur_ver);
    lj_value *violations = lj_new(LJ_ARRAY);
    if (!violations) {
      rc = OOM;
      break;
    }

    const char *status = "ok", *reason = "", *paths = "unchecked";
    if (state == 0) {
      status = "unscanned";
      reason = "installer-not-scanned";
    } else if (state == 1) {
      status = "missing";
      reason = "installation-removed";
    } else {
      if (strcmp(cur_ver, bound_ver) != 0) {
        if (pinned) {
          status = "drifted";
          reason = "version-changed";
        } else if (ll_version_satisfies(cur_ver, constraint) != 1) {
          status = "drifted";
          reason = "constraint-violated";
        } else {
          status = "updated";
          reason = "version-changed";
        }
      }
      rc = rule_violations(rules, s(b, "consumer"), s(b, "capability"), pinned, cur_ver,
                           violations);
      if (!rc && violations->u.array.len && strcmp(status, "drifted")) {
        status = "drifted";
        reason = s(violations->u.array.items[0], "reason");
      }
      if (!rc)
        rc = live_paths(store, ctx, b, &paths);
      if (!rc && strcmp(status, "drifted")) {
        if (!strcmp(paths, "missing")) {
          status = "drifted";
          reason = "path-missing";
        } else if (!strcmp(paths, "unclaimed")) {
          status = "drifted";
          reason = "claim-missing";
        }
      }
    }
    if (rc) {
      lj_free(violations);
      break;
    }
    if (!strcmp(status, "ok"))
      n_ok++;
    else if (!strcmp(status, "updated"))
      n_updated++;
    else if (!strcmp(status, "drifted"))
      n_drifted++;
    else if (!strcmp(status, "missing"))
      n_missing++;
    else
      n_unscanned++;

    lj_value *item = rec_obj();
    int bad = !item ||
              rec_set(item, "id", rec_str(s(b, "id"))) |
                  rec_set(item, "consumer", rec_str(s(b, "consumer"))) |
                  rec_set(item, "capability", rec_str(s(b, "capability"))) |
                  rec_set(item, "installer", rec_str(installer)) |
                  rec_set(item, "installation", rec_str(installation)) |
                  rec_set(item, "bound_version", rec_str(bound_ver)) |
                  rec_set(item, "pinned", rec_bool(pinned)) |
                  rec_set(item, "status", rec_str(status)) |
                  rec_set(item, "paths", rec_str(paths));
    if (!bad && *constraint)
      bad = rec_set(item, "constraint", rec_str(constraint));
    if (!bad && *reason)
      bad = rec_set(item, "reason", rec_str(reason));
    if (!bad && cur_ver[0])
      bad = rec_set(item, "current_version", rec_str(cur_ver));
    if (!bad && violations->u.array.len) {
      bad = rec_set(item, "violations", violations);
      violations = NULL;
    }
    lj_free(violations);
    if (bad || lj_array_push(items, item)) {
      lj_free(item);
      rc = OOM;
    }
  }
  if (rc) {
    lj_free(items);
    lj_free(res);
    lj_free(bindings);
    lj_free(rules);
    return rc;
  }
  const char *overall = (n_drifted > 0 || n_missing > 0) ? "drifted" : "ok";
  int bad = rec_set(res, "status", rec_str(overall)) |
            rec_set(res, "total", rec_num((double)bindings->u.array.len)) |
            rec_set(res, "ok", rec_num((double)n_ok)) |
            rec_set(res, "updated", rec_num((double)n_updated)) |
            rec_set(res, "drifted", rec_num((double)n_drifted)) |
            rec_set(res, "missing", rec_num((double)n_missing)) |
            rec_set(res, "unscanned", rec_num((double)n_unscanned)) |
            rec_set(res, "rules", rec_num((double)rules->u.array.len)) |
            rec_set(res, "items", items);
  items = NULL;
  lj_free(bindings);
  lj_free(rules);
  if (bad) {
    lj_free(res);
    return OOM;
  }
  rc = put_text(res, out, out_len);
  lj_free(res);
  return rc;
}

int ll_govern_store_operation(ext_ledger_store *store,
                              const ext_ledger_context *ctx,
                              const char *operation, const lj_value *input,
                              char **out, size_t *out_len) {
  if (!strcmp(operation, "govern_bind"))
    return bind_op(store, ctx, input, out, out_len);
  if (!strcmp(operation, "govern_unbind"))
    return unbind_op(store, ctx, input, out, out_len);
  if (!strcmp(operation, "govern_bindings"))
    return list_op(store, ctx, input, GOV_KIND_BINDING, "bindings", out, out_len);
  if (!strcmp(operation, "govern_rule_set"))
    return rule_set_op(store, ctx, input, out, out_len);
  if (!strcmp(operation, "govern_rule_unset"))
    return rule_unset_op(store, ctx, input, out, out_len);
  if (!strcmp(operation, "govern_rules"))
    return list_op(store, ctx, input, GOV_KIND_RULE, "rules", out, out_len);
  if (!strcmp(operation, "govern_drift"))
    return drift_op(store, ctx, input, out, out_len);
  return EXT_LEDGER_UNSUPPORTED;
}

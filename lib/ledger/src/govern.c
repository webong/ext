/* ext.govern ledger namespace: records consumer capability bindings and
 * detects drift against recorded ext.inventory.* and ext.capability.* state.
 * Engine-owned and product-agnostic (docs/adr-product-direction.md Verb 3). */
#include "govern.h"
#include "ledger_internal.h"
#include "recorder.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INVALID EXT_LEDGER_INVALID
#define OOM EXT_LEDGER_UNAVAILABLE
#define GOV_NS "ext.govern"
#define GOV_KIND_BINDING "ext.govern/binding"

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

static int put_text(const lj_value *v, char **out, size_t *len) {
  lj_buf b = {0};
  lj_write(&b, v);
  *out = lj_buf_take(&b, len);
  return *out ? 0 : OOM;
}

static void binding_key(const char *consumer, const char *capability, char out[65]) {
  char buf[512];
  size_t cl = strlen(consumer), capl = strlen(capability);
  if (cl + 1 + capl > sizeof buf) {
    ll_sha256_hex(consumer, cl, out);
    return;
  }
  memcpy(buf, consumer, cl);
  buf[cl] = 0;
  memcpy(buf + cl + 1, capability, capl);
  ll_sha256_hex(buf, cl + 1 + capl, out);
}

static lj_value *schema_obj(void) {
  lj_value *schema = rec_obj(), *kinds = lj_new(LJ_ARRAY), *rels = lj_new(LJ_ARRAY);
  int bad = !schema || !kinds || !rels;
  if (!bad) {
    bad = lj_array_push(kinds, rec_str(GOV_KIND_BINDING)) |
          rec_set(schema, "namespace", rec_str(GOV_NS)) |
          rec_set(schema, "version", rec_str("1")) |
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

static int validate_binding(const lj_value *b) {
  if (!fields(b, "|consumer|capability|constraint|claim_id|installation|installer|version|pinned|bound_at|"))
    return INVALID;
  const lj_value *pinned = lj_get(b, "pinned");
  if (pinned && pinned->type != LJ_BOOL && pinned->type != LJ_NULL)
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
  return ll_check_attributes(b);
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
  if (!strcmp(operation, "govern_validate_binding")) {
    const lj_value *binding = lj_get(input, "binding");
    int rc = validate_binding(binding);
    if (rc)
      return rc;
    return put_text(binding, out, out_len);
  }
  return EXT_LEDGER_UNSUPPORTED;
}

static int bind_op(ext_ledger_store *store, const ext_ledger_context *ctx,
                   const lj_value *in, char **out, size_t *out_len) {
  const lj_value *binding = lj_get(in, "binding");
  int rc = validate_binding(binding);
  if (rc)
    return rc;
  if ((rc = register_ns(store, ctx)))
    return rc;
  char key[65];
  binding_key(s(binding, "consumer"), s(binding, "capability"), key);
  lj_value *tx = rec_obj(), *verts = lj_new(LJ_ARRAY), *v = rec_obj(),
           *attrs = lj_clone(binding);
  int bad = !tx || !verts || !v || !attrs;
  if (!bad) {
    bad = rec_set(v, "id", rec_str(key)) |
          rec_set(v, "kind", rec_str(GOV_KIND_BINDING)) |
          rec_set(v, "created_at", rec_str(s(binding, "bound_at"))) |
          rec_set(v, "attributes", attrs);
    attrs = NULL;
    if (!bad) {
      bad = lj_array_push(verts, v);
      v = NULL;
    }
    if (!bad) {
      bad = rec_set(tx, "namespace", rec_str(GOV_NS)) |
            rec_set(tx, "vertices", verts);
      verts = NULL;
    }
  }
  lj_free(attrs);
  lj_free(v);
  lj_free(verts);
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

static int unbind_op(ext_ledger_store *store, const ext_ledger_context *ctx,
                     const lj_value *in, char **out, size_t *out_len) {
  if (!text(lj_get(in, "consumer"), 1, 256) || !text(lj_get(in, "capability"), 1, 128))
    return INVALID;
  int rc = register_ns(store, ctx);
  if (rc)
    return rc;
  char key[65];
  binding_key(s(in, "consumer"), s(in, "capability"), key);
  lj_value *tx = rec_obj(), *dels = lj_new(LJ_ARRAY), *ref = rec_obj();
  int bad = !tx || !dels || !ref;
  if (!bad) {
    bad = rec_set(ref, "namespace", rec_str(GOV_NS)) |
          rec_set(ref, "id", rec_str(key));
    if (!bad) {
      bad = lj_array_push(dels, ref);
      ref = NULL;
    }
    if (!bad) {
      bad = rec_set(tx, "namespace", rec_str(GOV_NS)) |
            rec_set(tx, "delete_vertices", dels);
      dels = NULL;
    }
  }
  lj_free(ref);
  lj_free(dels);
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
  rc = ext_ledger_store_apply(store, ctx, body, len, out, out_len);
  free(body);
  return rc;
}

static int cmp_binding(const void *a, const void *b) {
  const lj_value *x = *(lj_value *const *)a, *y = *(lj_value *const *)b;
  int c = strcmp(s(x, "consumer"), s(y, "consumer"));
  return c ? c : strcmp(s(x, "capability"), s(y, "capability"));
}

static int read_bindings(ext_ledger_store *store, const ext_ledger_context *ctx,
                         const char *filter_consumer, const char *filter_cap,
                         lj_value **out_arr) {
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
  lj_value *verts = lj_get(snap, "vertices");
  size_t nv = verts && verts->type == LJ_ARRAY ? verts->u.array.len : 0;
  for (size_t i = 0; i < nv; i++) {
    const lj_value *v = verts->u.array.items[i];
    if (strcmp(s(v, "kind"), GOV_KIND_BINDING))
      continue;
    const lj_value *attrs = lj_get(v, "attributes");
    if (!attrs || attrs->type != LJ_OBJECT)
      continue;
    if (filter_consumer && *filter_consumer && strcmp(s(attrs, "consumer"), filter_consumer))
      continue;
    if (filter_cap && *filter_cap && strcmp(s(attrs, "capability"), filter_cap))
      continue;
    lj_value *item = lj_clone(attrs);
    if (!item || rec_set(item, "id", rec_str(s(v, "id"))) || lj_array_push(arr, item)) {
      lj_free(item);
      lj_free(arr);
      lj_free(snap);
      return OOM;
    }
  }
  if (arr->u.array.len > 1)
    qsort(arr->u.array.items, arr->u.array.len, sizeof(lj_value *), cmp_binding);
  lj_free(snap);
  *out_arr = arr;
  return 0;
}

static int bindings_op(ext_ledger_store *store, const ext_ledger_context *ctx,
                       const lj_value *in, char **out, size_t *out_len) {
  lj_value *arr = NULL;
  int rc = read_bindings(store, ctx, s(in, "consumer"), s(in, "capability"), &arr);
  if (rc)
    return rc;
  lj_value *res = rec_obj();
  if (!res || rec_set(res, "namespace", rec_str(GOV_NS)) | rec_set(res, "bindings", arr)) {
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

static int drift_op(ext_ledger_store *store, const ext_ledger_context *ctx,
                    const lj_value *in, char **out, size_t *out_len) {
  lj_value *bindings = NULL;
  int rc = read_bindings(store, ctx, s(in, "consumer"), s(in, "capability"), &bindings);
  if (rc)
    return rc;
  lj_value *items = lj_new(LJ_ARRAY), *res = rec_obj();
  if (!items || !res) {
    lj_free(items);
    lj_free(res);
    lj_free(bindings);
    return OOM;
  }
  int64_t n_ok = 0, n_drifted = 0, n_missing = 0, n_unscanned = 0;
  for (size_t i = 0; i < bindings->u.array.len; i++) {
    const lj_value *b = bindings->u.array.items[i];
    const char *installer = s(b, "installer");
    const char *installation = s(b, "installation");
    const char *bound_ver = s(b, "version");
    char cur_ver[256];
    int state = lookup_installation(store, ctx, installer, installation, cur_ver);

    const char *status = "ok";
    const char *reason = "";
    if (state == 0) {
      status = "unscanned";
      reason = "installer-not-scanned";
      n_unscanned++;
    } else if (state == 1) {
      status = "missing";
      reason = "installation-removed";
      n_missing++;
    } else if (strcmp(cur_ver, bound_ver) != 0) {
      status = "drifted";
      reason = "version-changed";
      n_drifted++;
    } else {
      n_ok++;
    }

    lj_value *item = rec_obj();
    int bad = !item ||
              rec_set(item, "id", rec_str(s(b, "id"))) |
                  rec_set(item, "consumer", rec_str(s(b, "consumer"))) |
                  rec_set(item, "capability", rec_str(s(b, "capability"))) |
                  rec_set(item, "installer", rec_str(installer)) |
                  rec_set(item, "installation", rec_str(installation)) |
                  rec_set(item, "bound_version", rec_str(bound_ver)) |
                  rec_set(item, "status", rec_str(status));
    if (!bad && *reason)
      bad = rec_set(item, "reason", rec_str(reason));
    if (!bad && cur_ver[0])
      bad = rec_set(item, "current_version", rec_str(cur_ver));
    if (bad || lj_array_push(items, item)) {
      lj_free(item);
      lj_free(items);
      lj_free(res);
      lj_free(bindings);
      return OOM;
    }
  }
  const char *overall = (n_drifted > 0 || n_missing > 0) ? "drifted" : "ok";
  int bad = rec_set(res, "status", rec_str(overall)) |
            rec_set(res, "total", rec_num((double)bindings->u.array.len)) |
            rec_set(res, "ok", rec_num((double)n_ok)) |
            rec_set(res, "drifted", rec_num((double)n_drifted)) |
            rec_set(res, "missing", rec_num((double)n_missing)) |
            rec_set(res, "unscanned", rec_num((double)n_unscanned)) |
            rec_set(res, "items", items);
  items = NULL;
  lj_free(bindings);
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
    return bindings_op(store, ctx, input, out, out_len);
  if (!strcmp(operation, "govern_drift"))
    return drift_op(store, ctx, input, out, out_len);
  return EXT_LEDGER_UNSUPPORTED;
}

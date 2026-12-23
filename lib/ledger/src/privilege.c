/* ext.privilege ledger namespace: records every elevated call before (intent)
 * and after (outcome) the OS escalation prompt. This module validates and
 * persists the audit records; it never grants privilege or invokes the OS. */
#include "privilege.h"
#include "ledger_internal.h"
#include "recorder.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INVALID EXT_LEDGER_INVALID
#define OOM EXT_LEDGER_UNAVAILABLE
#define PRIV_NS "ext.privilege"
#define PRIV_KIND_INTENT "ext.privilege/intent"
#define PRIV_KIND_OUTCOME "ext.privilege/outcome"
#define PRIV_REL_OUTCOME "ext.privilege/has-outcome"

static const char *s(const lj_value *v, const char *k) { return rec_field(v, k); }

static int text(const lj_value *v, int required) {
  if (!v || v->type == LJ_NULL)
    return !required;
  if (v->type != LJ_STRING || v->u.string.len > 1024 ||
      (required && !v->u.string.len))
    return 0;
  for (size_t i = 0; i < v->u.string.len; i++)
    if ((unsigned char)v->u.string.ptr[i] < 32 || v->u.string.ptr[i] == 127)
      return 0;
  return 1;
}

static int hex64(const lj_value *v) {
  if (!v || v->type != LJ_STRING || v->u.string.len != 64)
    return 0;
  for (size_t i = 0; i < 64; i++) {
    char c = v->u.string.ptr[i];
    if (!((c >= 'a' && c <= 'f') || (c >= '0' && c <= '9')))
      return 0;
  }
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

static int oneof(const char *value, const char *choices) {
  if (strlen(value) > 64)
    return 0;
  char token[68];
  snprintf(token, sizeof token, "|%s|", value);
  return strstr(choices, token) != NULL;
}

static int unprivileged_only_op(const char *op) {
  return !strcmp(op, "inventory") || !strcmp(op, "observe") ||
         !strcmp(op, "list") || !strcmp(op, "programs");
}

static int int_val(const lj_value *v, int64_t *out) {
  if (!v || v->type != LJ_NUMBER || !isfinite(v->u.number))
    return 0;
  double d = v->u.number;
  if (floor(d) != d || d < -2147483648.0 || d > 9007199254740991.0)
    return 0;
  *out = (int64_t)d;
  return 1;
}

static int put_text(const lj_value *v, char **out, size_t *len) {
  lj_buf b = {0};
  lj_write(&b, v);
  *out = lj_buf_take(&b, len);
  return *out ? 0 : OOM;
}

static lj_value *schema_obj(void) {
  lj_value *schema = rec_obj(), *kinds = lj_new(LJ_ARRAY),
           *rels = lj_new(LJ_ARRAY), *rel = rec_obj(), *from = lj_new(LJ_ARRAY),
           *to = lj_new(LJ_ARRAY);
  int bad = !schema || !kinds || !rels || !rel || !from || !to;
  if (!bad) {
    bad = lj_array_push(kinds, rec_str(PRIV_KIND_INTENT)) |
          lj_array_push(kinds, rec_str(PRIV_KIND_OUTCOME)) |
          lj_array_push(from, rec_str(PRIV_KIND_INTENT)) |
          lj_array_push(to, rec_str(PRIV_KIND_OUTCOME)) |
          rec_set(rel, "type", rec_str(PRIV_REL_OUTCOME)) |
          rec_set(rel, "from_kinds", from) |
          rec_set(rel, "to_kinds", to);
    from = to = NULL;
    if (!bad) {
      bad = lj_array_push(rels, rel);
      rel = NULL;
    }
    if (!bad) {
      bad = rec_set(schema, "namespace", rec_str(PRIV_NS)) |
            rec_set(schema, "version", rec_str("1")) |
            rec_set(schema, "kinds", kinds) |
            rec_set(schema, "relationships", rels);
      kinds = rels = NULL;
    }
  }
  lj_free(from);
  lj_free(to);
  lj_free(rel);
  lj_free(kinds);
  lj_free(rels);
  if (bad) {
    lj_free(schema);
    return NULL;
  }
  return schema;
}

static int validate_intent(const lj_value *intent) {
  if (!fields(intent,
              "|id|package|digest|operation|arguments_digest|grant|user|product|time|"))
    return INVALID;
  const lj_value *id = lj_get(intent, "id");
  if (!id || id->type != LJ_STRING || !id->u.string.len ||
      id->u.string.len > 128 || ll_check_name(id->u.string.ptr, id->u.string.len))
    return INVALID;
  if (!text(lj_get(intent, "package"), 1) ||
      !hex64(lj_get(intent, "digest")) ||
      !text(lj_get(intent, "operation"), 1) ||
      unprivileged_only_op(s(intent, "operation")) ||
      !hex64(lj_get(intent, "arguments_digest")) ||
      !text(lj_get(intent, "grant"), 1) ||
      !text(lj_get(intent, "user"), 1) ||
      !text(lj_get(intent, "product"), 1) ||
      !timestamp(lj_get(intent, "time")))
    return INVALID;
  return ll_check_attributes(intent);
}

static int validate_outcome(const lj_value *outcome) {
  if (!fields(outcome, "|intent_id|exit_status|duration_ms|result_code|time|"))
    return INVALID;
  const lj_value *iid = lj_get(outcome, "intent_id");
  if (!iid || iid->type != LJ_STRING || !iid->u.string.len ||
      iid->u.string.len > 128 || ll_check_name(iid->u.string.ptr, iid->u.string.len))
    return INVALID;
  int64_t exit_status = 0, duration_ms = 0;
  if (!int_val(lj_get(outcome, "exit_status"), &exit_status) ||
      !int_val(lj_get(outcome, "duration_ms"), &duration_ms) || duration_ms < 0 ||
      !text(lj_get(outcome, "result_code"), 1) ||
      !oneof(s(outcome, "result_code"),
             "|ok|failed|declined|denied|timeout|canceled|unsupported|error|") ||
      !timestamp(lj_get(outcome, "time")))
    return INVALID;
  return ll_check_attributes(outcome);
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

int ll_privilege_operation(const ext_ledger_context *ctx, const char *operation,
                           const lj_value *input, char **out, size_t *out_len) {
  (void)ctx;
  if (!strcmp(operation, "privilege_namespace")) {
    lj_value *res = rec_obj(), *schema = schema_obj();
    if (!res || !schema ||
        rec_set(res, "namespace", rec_str(PRIV_NS)) |
            rec_set(res, "schema", schema)) {
      lj_free(schema);
      lj_free(res);
      return OOM;
    }
    int rc = put_text(res, out, out_len);
    lj_free(res);
    return rc;
  }
  if (!strcmp(operation, "privilege_validate_intent")) {
    const lj_value *intent = lj_get(input, "intent");
    int rc = validate_intent(intent);
    if (rc)
      return rc;
    return put_text(intent, out, out_len);
  }
  if (!strcmp(operation, "privilege_validate_outcome")) {
    const lj_value *outcome = lj_get(input, "outcome");
    int rc = validate_outcome(outcome);
    if (rc)
      return rc;
    return put_text(outcome, out, out_len);
  }
  return EXT_LEDGER_UNSUPPORTED;
}

static int record_intent(ext_ledger_store *store, const ext_ledger_context *ctx,
                         const lj_value *in, char **out, size_t *out_len) {
  const lj_value *intent = lj_get(in, "intent");
  int rc = validate_intent(intent);
  if (rc)
    return rc;
  if ((rc = register_ns(store, ctx)))
    return rc;
  lj_value *tx = rec_obj(), *verts = lj_new(LJ_ARRAY), *v = rec_obj(),
           *attrs = lj_clone(intent);
  int bad = !tx || !verts || !v || !attrs;
  if (!bad) {
    bad = rec_set(v, "id", rec_str(s(intent, "id"))) |
          rec_set(v, "kind", rec_str(PRIV_KIND_INTENT)) |
          rec_set(v, "created_at", rec_str(s(intent, "time"))) |
          rec_set(v, "attributes", attrs);
    attrs = NULL;
    if (!bad) {
      bad = lj_array_push(verts, v);
      v = NULL;
    }
    if (!bad) {
      char ikey[192];
      snprintf(ikey, sizeof ikey, "ext.privilege.intent.%s", s(intent, "id"));
      bad = rec_set(tx, "namespace", rec_str(PRIV_NS)) |
            rec_set(tx, "idempotency_key", rec_str(ikey)) |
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
  rc = ext_ledger_store_apply(store, ctx, body, len, out, out_len);
  free(body);
  return rc;
}

static int record_outcome(ext_ledger_store *store, const ext_ledger_context *ctx,
                          const lj_value *in, char **out, size_t *out_len) {
  const lj_value *outcome = lj_get(in, "outcome");
  int rc = validate_outcome(outcome);
  if (rc)
    return rc;
  if ((rc = register_ns(store, ctx)))
    return rc;
  const char *intent_id = s(outcome, "intent_id");
  /* The intent must already be recorded in ext.privilege. */
  char *existing = NULL;
  size_t existing_len = 0;
  rc = ext_ledger_store_get_vertex(store, ctx, PRIV_NS, intent_id, &existing,
                                   &existing_len);
  ext_ledger_free(existing);
  if (rc)
    return rc;
  char outcome_id[160], edge_id[160], ikey[192];
  snprintf(outcome_id, sizeof outcome_id, "%s.outcome", intent_id);
  snprintf(edge_id, sizeof edge_id, "%s.has-outcome", intent_id);
  snprintf(ikey, sizeof ikey, "ext.privilege.outcome.%s", intent_id);
  lj_value *tx = rec_obj(), *verts = lj_new(LJ_ARRAY), *edges = lj_new(LJ_ARRAY),
           *v = rec_obj(), *e = rec_obj(), *attrs = lj_clone(outcome);
  int bad = !tx || !verts || !edges || !v || !e || !attrs;
  if (!bad) {
    bad = rec_set(v, "id", rec_str(outcome_id)) |
          rec_set(v, "kind", rec_str(PRIV_KIND_OUTCOME)) |
          rec_set(v, "created_at", rec_str(s(outcome, "time"))) |
          rec_set(v, "attributes", attrs);
    attrs = NULL;
    if (!bad) {
      bad = lj_array_push(verts, v);
      v = NULL;
    }
    if (!bad) {
      bad = rec_set(e, "id", rec_str(edge_id)) |
            rec_set(e, "from", rec_str(intent_id)) |
            rec_set(e, "to", rec_str(outcome_id)) |
            rec_set(e, "type", rec_str(PRIV_REL_OUTCOME)) |
            rec_set(e, "created_at", rec_str(s(outcome, "time")));
    }
    if (!bad) {
      bad = lj_array_push(edges, e);
      e = NULL;
    }
    if (!bad) {
      bad = rec_set(tx, "namespace", rec_str(PRIV_NS)) |
            rec_set(tx, "idempotency_key", rec_str(ikey)) |
            rec_set(tx, "vertices", verts) |
            rec_set(tx, "edges", edges);
      verts = edges = NULL;
    }
  }
  lj_free(attrs);
  lj_free(v);
  lj_free(e);
  lj_free(verts);
  lj_free(edges);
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

static int cmp_record(const void *a, const void *b) {
  const lj_value *x = *(lj_value *const *)a, *y = *(lj_value *const *)b;
  return strcmp(s(x, "id"), s(y, "id"));
}

static int view(ext_ledger_store *store, const ext_ledger_context *ctx,
                const lj_value *in, char **out, size_t *out_len) {
  const char *filter_pkg = s(in, "package");
  const char *filter_op = s(in, "operation");
  int rc = register_ns(store, ctx);
  if (rc)
    return rc;
  char *snap_text = NULL;
  size_t snap_len = 0;
  rc = ext_ledger_store_snapshot(store, ctx, PRIV_NS, &snap_text, &snap_len);
  if (rc)
    return rc;
  lj_value *snap = lj_parse(snap_text, snap_len, NULL);
  ext_ledger_free(snap_text);
  if (!snap)
    return OOM;
  lj_value *verts = lj_get(snap, "vertices");
  size_t nv = verts && verts->type == LJ_ARRAY ? verts->u.array.len : 0;
  lj_value *records = lj_new(LJ_ARRAY), *res = rec_obj();
  if (!records || !res) {
    lj_free(records);
    lj_free(res);
    lj_free(snap);
    return OOM;
  }
  for (size_t i = 0; !rc && i < nv; i++) {
    const lj_value *v = verts->u.array.items[i];
    if (strcmp(s(v, "kind"), PRIV_KIND_INTENT))
      continue;
    const lj_value *attrs = lj_get(v, "attributes");
    if (!attrs || attrs->type != LJ_OBJECT)
      continue;
    if (*filter_pkg && strcmp(s(attrs, "package"), filter_pkg))
      continue;
    if (*filter_op && strcmp(s(attrs, "operation"), filter_op))
      continue;
    const char *id = s(v, "id");
    char outcome_id[160];
    snprintf(outcome_id, sizeof outcome_id, "%s.outcome", id);
    const lj_value *outcome_attrs = NULL;
    for (size_t j = 0; j < nv; j++) {
      const lj_value *ov = verts->u.array.items[j];
      if (!strcmp(s(ov, "kind"), PRIV_KIND_OUTCOME) &&
          !strcmp(s(ov, "id"), outcome_id)) {
        outcome_attrs = lj_get(ov, "attributes");
        break;
      }
    }
    lj_value *entry = rec_obj();
    int bad = !entry ||
              rec_set(entry, "id", rec_str(id)) |
                  rec_set(entry, "intent", lj_clone(attrs));
    if (!bad && outcome_attrs)
      bad = rec_set(entry, "outcome", lj_clone(outcome_attrs));
    if (bad || lj_array_push(records, entry)) {
      lj_free(entry);
      rc = OOM;
    }
  }
  if (!rc && records->u.array.len > 1)
    qsort(records->u.array.items, records->u.array.len, sizeof(lj_value *),
          cmp_record);
  if (!rc) {
    if (rec_set(res, "namespace", rec_str(PRIV_NS)) |
        rec_set(res, "records", records))
      rc = OOM;
    else
      records = NULL;
  }
  if (!rc)
    rc = put_text(res, out, out_len);
  lj_free(records);
  lj_free(res);
  lj_free(snap);
  return rc;
}

int ll_privilege_store_operation(ext_ledger_store *store,
                                 const ext_ledger_context *ctx,
                                 const char *operation, const lj_value *input,
                                 char **out, size_t *out_len) {
  if (!strcmp(operation, "privilege_record_intent"))
    return record_intent(store, ctx, input, out, out_len);
  if (!strcmp(operation, "privilege_record_outcome"))
    return record_outcome(store, ctx, input, out, out_len);
  if (!strcmp(operation, "privilege_view"))
    return view(store, ctx, input, out, out_len);
  return EXT_LEDGER_UNSUPPORTED;
}

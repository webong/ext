/* Portable inventory profile. Callers select namespaces, installers and scan
 * policy. This module validates evidence and proposes a snapshot; it never
 * invokes an installer, grants trust, or commits a store transaction. */
#include "inventory.h"
#include "ledger_internal.h"
#include "recorder.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INVALID EXT_LEDGER_INVALID
#define OOM EXT_LEDGER_UNAVAILABLE
static const char *s(const lj_value *v, const char *k) {
  return rec_field(v, k);
}
static size_t count(const lj_value *v) {
  return v && v->type == LJ_ARRAY ? v->u.array.len : 0;
}
static int array(const lj_value *v) {
  return !v || v->type == LJ_NULL || v->type == LJ_ARRAY;
}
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
static int coverage(const lj_value *v) {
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
static int key(const char *kind, const char *installer, const char *scope,
               const char *id, char out[65]) {
  /* Field bounds make the fixed buffer sufficient, including separators. */
  char data[4096];
  size_t n = 0;
  const char *parts[] = {kind, installer, scope, id};
  for (int i = 0; i < (id ? 4 : 3); i++) {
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
static int report_valid(const ext_ledger_context *ctx, const lj_value *r) {
  if (!fields(r, "|version|all_scopes|scopes|installations|instances|"))
    return INVALID;
  const lj_value *version = lj_get(r, "version"),
                 *all = lj_get(r, "all_scopes");
  if (!version || version->type != LJ_NUMBER || version->u.number != 1 ||
      (all && all->type != LJ_BOOL && all->type != LJ_NULL))
    return INVALID;
  lj_value *scopes = lj_get(r, "scopes"),
           *installations = lj_get(r, "installations"),
           *instances = lj_get(r, "instances");
  if (!array(scopes) || !array(installations) || !array(instances) ||
      !count(scopes))
    return INVALID;
  if (count(scopes) > 64 || count(installations) > 20000 ||
      count(instances) > 5000)
    return EXT_LEDGER_TOO_LARGE;
  lj_buf raw = {0};
  lj_write(&raw, r);
  size_t bytes = raw.len;
  int oom = raw.oom;
  lj_buf_free(&raw);
  if (oom)
    return OOM;
  if (bytes > 4194304)
    return EXT_LEDGER_TOO_LARGE;
  ll_map scope_map = {0}, installed = {0}, seen = {0};
  int rc = 0;
#define CHECK(expr)                                                            \
  do {                                                                         \
    if (!(expr)) {                                                             \
      rc = INVALID;                                                            \
      goto done;                                                               \
    }                                                                          \
  } while (0)
#define PUT(map, k, v)                                                         \
  do {                                                                         \
    if (ll_map_put(map, k, strlen(k), (void *)(v))) {                          \
      rc = OOM;                                                                \
      goto done;                                                               \
    }                                                                          \
  } while (0)
  for (size_t i = 0; i < count(scopes); i++) {
    lj_value *v = scopes->u.array.items[i];
    const char *id = s(v, "id");
    CHECK(fields(v, "|id|kind|location|coverage|observed_at|") &&
          text(lj_get(v, "id"), 1) && text(lj_get(v, "location"), 0));
    CHECK(oneof(s(v, "kind"), "|system|user|project|environment|") &&
          coverage(lj_get(v, "coverage")) &&
          timestamp(lj_get(v, "observed_at")));
    CHECK(!ll_map_get(&scope_map, id, strlen(id)));
    PUT(&scope_map, id, v);
  }
  for (int group = 0; group < 2; group++) {
    lj_value *rows = group ? instances : installations;
    for (size_t i = 0; i < count(rows); i++) {
      if ((rc = ll_ctx_check(ctx)))
        goto done;
      lj_value *v = rows->u.array.items[i];
      const char *scope = s(v, "scope"), *id = s(v, "id");
      CHECK(fields(v, group ? "|id|scope|kind|installation|state|attributes|"
                            : "|id|scope|kind|package|version|provenance|"
                              "programs|attributes|"));
      CHECK(text(lj_get(v, "id"), 1) && text(lj_get(v, "scope"), 1) &&
            text(lj_get(v, "kind"), 1));
      lj_value *sc = ll_map_get(&scope_map, scope, strlen(scope));
      CHECK(sc &&
            oneof(s(lj_get(sc, "coverage"), "state"), "|complete|partial|"));
      char k[65];
      if ((rc = key("installation", "", scope, id, k)))
        goto done;
      ll_map *ids = group ? &seen : &installed;
      CHECK(!ll_map_get(ids, k, 64));
      PUT(ids, k, v);
      lj_value *attrs = lj_get(v, "attributes");
      CHECK(!attrs || attrs->type == LJ_OBJECT);
      if (group) {
        CHECK(oneof(s(v, "state"), "|running|paused|stopped|unknown|") &&
              text(lj_get(v, "installation"), 0));
        const char *of = s(v, "installation");
        if (*of) {
          if ((rc = key("installation", "", scope, of, k)))
            goto done;
          CHECK(ll_map_get(&installed, k, 64));
        }
      } else {
        CHECK(text(lj_get(v, "package"), 1) && text(lj_get(v, "version"), 0));
        lj_value *p = lj_get(v, "provenance");
        if (p && p->type != LJ_NULL) {
          CHECK(fields(p, "|source|requested|") &&
                text(lj_get(p, "source"), 0));
          lj_value *requested = lj_get(p, "requested");
          CHECK(!requested || requested->type == LJ_NULL ||
                requested->type == LJ_BOOL);
        }
        lj_value *programs = lj_get(v, "programs");
        CHECK(array(programs));
        if (count(programs) > 256) {
          rc = EXT_LEDGER_TOO_LARGE;
          goto done;
        }
        for (size_t j = 0; j < count(programs); j++) {
          lj_value *p = programs->u.array.items[j];
          CHECK(text(p, 1));
          const char *path = p->u.string.ptr;
          CHECK(path[0] == '/' || (strlen(path) >= 3 && (path[0] | 32) >= 'a' &&
                                   (path[0] | 32) <= 'z' && path[1] == ':' &&
                                   (path[2] == '/' || path[2] == '\\')));
          for (size_t q = 0; q < j; q++)
            CHECK(!lj_equal(p, programs->u.array.items[q]));
        }
      }
    }
  }
done:
  ll_map_free(&scope_map);
  ll_map_free(&installed);
  ll_map_free(&seen);
  return rc;
#undef CHECK
#undef PUT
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
static lj_value *vertex(const char *ns, const char *kind, const char *id,
                        lj_value *attrs) {
  char full[1200];
  snprintf(full, sizeof full, "%s/%s", ns, kind);
  lj_value *v = rec_obj();
  if (!v) {
    lj_free(attrs);
    return NULL;
  }
  int bad = rec_set(v, "id", rec_str(id)) | rec_set(v, "kind", rec_str(full)) |
            rec_set(v, "attributes", attrs);
  if (bad) {
    lj_free(v);
    return NULL;
  }
  return v;
}
static int kind_is(const lj_value *v, const char *ns, const char *kind) {
  char full[1200];
  snprintf(full, sizeof full, "%s/%s", ns, kind);
  return !strcmp(s(v, "kind"), full);
}
static int cmp_vertex(const void *a, const void *b) {
  return strcmp(s(*(lj_value *const *)a, "id"), s(*(lj_value *const *)b, "id"));
}
static int add_edge(lj_value *edges, const char *ns, const char *type,
                    const char *from, const char *to) {
  char id[1200], full[1200];
  snprintf(id, sizeof id, "%s:%s", type, from);
  snprintf(full, sizeof full, "%s/%s", ns, type);
  lj_value *e = rec_obj();
  if (!e)
    return OOM;
  if (rec_set(e, "id", rec_str(id)) | rec_set(e, "from", rec_str(from)) |
      rec_set(e, "to", rec_str(to)) | rec_set(e, "type", rec_str(full))) {
    lj_free(e);
    return OOM;
  }
  if (lj_array_push(edges, e))
    return OOM;
  return 0;
}
static int plan(const ext_ledger_context *ctx, const lj_value *in,
                lj_value **out) {
  const char *ns = s(in, "namespace"), *installer = s(in, "installer");
  if (!text(lj_get(in, "namespace"), 1) || !text(lj_get(in, "installer"), 1))
    return INVALID;
  lj_value *prior = lj_get(in, "snapshot"), *r = lj_get(in, "report"),
           *run = lj_get(in, "run");
  if (!prior || prior->type != LJ_OBJECT || strcmp(s(prior, "namespace"), ns) ||
      !array(lj_get(prior, "vertices")))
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
  int rc = r ? report_valid(ctx, r) : 0;
  if (rc)
    return rc;
  ll_map vertices = {0}, scopes = {0};
  lj_value *result = NULL, *rows = NULL, *edges = NULL;
  if (r) {
    lj_value *ss = lj_get(r, "scopes");
    for (size_t i = 0; i < count(ss); i++) {
      lj_value *v = ss->u.array.items[i];
      const char *id = s(v, "id");
      if (ll_map_put(&scopes, id, strlen(id), v)) {
        rc = OOM;
        goto done;
      }
    }
  }
  lj_value *old = lj_get(prior, "vertices");
  for (size_t i = 0; i < count(old); i++) {
    if ((rc = ll_ctx_check(ctx)))
      goto done;
    lj_value *v = old->u.array.items[i], *attrs = lj_get(v, "attributes");
    if (!text(lj_get(v, "id"), 1) || !text(lj_get(v, "kind"), 1)) {
      rc = INVALID;
      goto done;
    }
    int is_scope = kind_is(v, ns, "scope"),
        is_item = kind_is(v, ns, "installation") || kind_is(v, ns, "instance");
    const char *scope = s(attrs, is_scope ? "id" : "scope");
    lj_value *reported = ll_map_get(&scopes, scope, strlen(scope));
    lj_value *all = lj_get(r, "all_scopes");
    if (r && (is_scope || is_item) && all && all->type == LJ_BOOL &&
        all->u.boolean && !reported)
      continue;
    if (r && is_item && reported &&
        !strcmp(s(lj_get(reported, "coverage"), "state"), "complete"))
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
  lj_value *attrs = rec_obj();
  if (!attrs) {
    rc = OOM;
    goto done;
  }
  if (rec_set(attrs, "installer", rec_str(installer)) |
      rec_set(attrs, "last_run", lj_clone(run))) {
    lj_free(attrs);
    rc = OOM;
    goto done;
  }
  if ((rc = put_vertex(&vertices, vertex(ns, "installer", "installer", attrs))))
    goto done;
  const char *groups[] = {"scopes", "installations", "instances"},
             *kinds[] = {"scope", "installation", "instance"};
  for (int group = 0; r && group < 3; group++) {
    lj_value *items = lj_get(r, groups[group]);
    for (size_t i = 0; i < count(items); i++) {
      if ((rc = ll_ctx_check(ctx)))
        goto done;
      lj_value *v = items->u.array.items[i];
      const char *scope = s(v, group ? "scope" : "id");
      char id[65];
      if ((rc = key(kinds[group], installer, scope, group ? s(v, "id") : NULL,
                    id)))
        goto done;
      attrs = lj_clone(v);
      if (!attrs) {
        rc = OOM;
        goto done;
      }
      if (group) {
        lj_value *sc = ll_map_get(&scopes, scope, strlen(scope));
        if (rec_set(attrs, "observed_at",
                    lj_clone(lj_get(sc, "observed_at")))) {
          lj_free(attrs);
          rc = OOM;
          goto done;
        }
      }
      if ((rc = put_vertex(&vertices, vertex(ns, kinds[group], id, attrs))))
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
  for (size_t i = 0; i < vertices.cap; i++)
    if (vertices.slots[i].used == 1) {
      lj_value *copy = lj_clone(vertices.slots[i].value);
      if (!copy || lj_array_push(rows, copy)) {
        rc = OOM;
        goto done;
      }
    }
  if (count(rows) > 1)
    qsort(rows->u.array.items, count(rows), sizeof(lj_value *), cmp_vertex);
  for (size_t i = 0; i < count(rows); i++) {
    lj_value *v = rows->u.array.items[i];
    int instance = kind_is(v, ns, "instance");
    if (!instance && !kind_is(v, ns, "installation"))
      continue;
    const char *id = s(v, "id");
    attrs = lj_get(v, "attributes");
    char target[65];
    if ((rc = key("scope", installer, s(attrs, "scope"), NULL, target)))
      goto done;
    if (ll_map_get(&vertices, target, 64) &&
        (rc = add_edge(edges, ns, "in-scope", id, target)))
      goto done;
    if (instance && *s(attrs, "installation")) {
      if ((rc = key("installation", installer, s(attrs, "scope"),
                    s(attrs, "installation"), target)))
        goto done;
      if (ll_map_get(&vertices, target, 64) &&
          (rc = add_edge(edges, ns, "instance-of", id, target)))
        goto done;
    }
  }
  if (rec_set(result, "namespace", rec_str(ns)) |
      rec_set(result, "revision", lj_clone(lj_get(prior, "revision")))) {
    rc = OOM;
    goto done;
  }
  {
    int bad = rec_set(result, "vertices", rows);
    rows = NULL;
    bad |= rec_set(result, "edges", edges);
    edges = NULL;
    if (bad) {
      rc = OOM;
      goto done;
    }
  }
  *out = result;
  result = NULL;
done:
  for (size_t i = 0; i < vertices.cap; i++)
    if (vertices.slots[i].used == 1)
      lj_free(vertices.slots[i].value);
  ll_map_free(&vertices);
  ll_map_free(&scopes);
  lj_free(rows);
  lj_free(edges);
  lj_free(result);
  return rc;
}
int ll_inventory_operation(const ext_ledger_context *ctx, const char *op,
                           const lj_value *in, char **out, size_t *len) {
  int rc = ll_ctx_check(ctx);
  if (rc)
    return rc;
  lj_value *result = NULL;
  if (!strcmp(op, "inventory_validate")) {
    rc = report_valid(ctx, lj_get(in, "report"));
    if (rc)
      return rc;
    result = rec_obj();
  } else if (!strcmp(op, "inventory_key")) {
    const char *kind = s(in, "kind");
    if (!oneof(kind, "|scope|installation|instance|") ||
        !text(lj_get(in, "installer"), 1) || !text(lj_get(in, "scope"), 1) ||
        (strcmp(kind, "scope") && !text(lj_get(in, "id"), 1)))
      return INVALID;
    char digest[65];
    rc = key(kind, s(in, "installer"), s(in, "scope"),
             strcmp(kind, "scope") ? s(in, "id") : NULL, digest);
    if (rc)
      return rc;
    result = rec_str(digest);
  } else if (!strcmp(op, "inventory_plan")) {
    rc = plan(ctx, in, &result);
    if (rc)
      return rc;
  } else
    return EXT_LEDGER_UNSUPPORTED;
  if (!result)
    return OOM;
  lj_buf b = {0};
  lj_write(&b, result);
  lj_free(result);
  *out = lj_buf_take(&b, len);
  return *out ? 0 : OOM;
}

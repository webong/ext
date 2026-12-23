/* Plan one bounded write in a namespace migration against a locked state. */
#include "ledger_internal.h"

#include <stdlib.h>
#include <string.h>

static int mapped_kind(const ll_s *old, const ll_s *from, const ll_s *to, char bytes[256], ll_s *kind) {
  if (!ll_qualified(from, old)) return EXT_LEDGER_INVALID;
  size_t suffix = old->n - from->n;
  size_t len = to->n + suffix;
  if (len >= 256) return EXT_LEDGER_INVALID;
  memcpy(bytes, LL_S(*to), to->n);
  memcpy(bytes + to->n, old->p + from->n, suffix);
  bytes[len] = '\0';
  *kind = (ll_s){bytes, len};
  return ll_check_name(bytes, len);
}

static lj_value *reference_to(const lj_value *attrs, const ll_s *name) {
  lj_value *reference = lj_get(attrs, "reference");
  const lj_value *ns = lj_get(reference, "namespace");
  const lj_value *id = lj_get(reference, "id");
  if (!ns || ns->type != LJ_STRING || ns->u.string.len != name->n ||
      memcmp(ns->u.string.ptr, LL_S(*name), name->n) || !id || id->type != LJ_STRING ||
      !id->u.string.len || id->u.string.len > 1024) return NULL;
  return reference;
}

static int move_reference(lj_value *attrs, const ll_s *from, const ll_s *to) {
  lj_value *reference = reference_to(attrs, from);
  if (!reference) return 0;
  return lj_object_set(reference, "namespace", sizeof "namespace" - 1,
                       lj_new_string(LL_S(*to), to->n)) ? EXT_LEDGER_IO : 0;
}

static int same_provenance(const ll_prov *a, const ll_prov *b) {
  if (!ll_s_eq(&a->source, &b->source) || !ll_s_eq(&a->operation, &b->operation)) return 0;
  int zero = ll_time_is_zero(&a->at);
  if (zero != ll_time_is_zero(&b->at)) return 0;
  return zero || (a->at.sec == b->at.sec && a->at.nsec == b->at.nsec);
}

static int check_collision(const ll_record *mapped, const ll_record *existing, const ll_s *from, const ll_s *to) {
  if (!ll_s_eq(&mapped->kind, &existing->kind) || !ll_s_eq(&mapped->from, &existing->from) ||
      !ll_s_eq(&mapped->to, &existing->to) || !lj_equal(mapped->labels, existing->labels) ||
      !same_provenance(&mapped->prov, &existing->prov)) return EXT_LEDGER_EXISTS;
  if (!reference_to(existing->attrs, from))
    return lj_equal(mapped->attrs, existing->attrs) ? 0 : EXT_LEDGER_EXISTS;
  lj_value *attrs = lj_clone(existing->attrs);
  if (!attrs) return EXT_LEDGER_IO;
  int rc = move_reference(attrs, from, to);
  if (!rc && !lj_equal(mapped->attrs, attrs)) rc = EXT_LEDGER_EXISTS;
  lj_free(attrs);
  return rc;
}

static int check_target_kind(const ll_namespace *source, const ll_schema *target, const ll_record *record,
                             const ll_s *kind) {
  if (!record->is_edge) {
    if (!target->nkinds) return 0;
    for (size_t i = 0; i < target->nkinds; i++)
      if (ll_s_eq(kind, &target->kinds[i])) return 0;
    return EXT_LEDGER_INVALID;
  }
  const ll_record *from = ll_map_get(&source->vertices, LL_S(record->from), record->from.n);
  const ll_record *to = ll_map_get(&source->vertices, LL_S(record->to), record->to.n);
  if (!from || !to) return EXT_LEDGER_INVALID;
  if (!target->nrels) return 0;
  char from_bytes[256], to_bytes[256];
  ll_s from_kind, to_kind;
  int rc = mapped_kind(&from->kind, &source->schema.ns, &target->ns, from_bytes, &from_kind);
  if (!rc) rc = mapped_kind(&to->kind, &source->schema.ns, &target->ns, to_bytes, &to_kind);
  if (rc) return rc;
  for (size_t i = 0; i < target->nrels; i++) {
    const ll_rel *rel = &target->rels[i];
    if (ll_s_eq(kind, &rel->type) && (!rel->from.n || ll_s_eq(&rel->from, &from_kind)) &&
        (!rel->to.n || ll_s_eq(&rel->to, &to_kind))) return 0;
  }
  return EXT_LEDGER_INVALID;
}

static int preflight(const ll_namespace *source, const ll_schema *target, const ll_map *records, const ll_map *existing,
                     const ext_ledger_context *ctx, const ext_ledger_store_options *options, size_t *missing) {
  const ll_s *from = &source->schema.ns;
  *missing = 0;
  LL_MAP_EACH(records, slot) {
    int rc = ll_ctx_check(ctx);
    if (rc) return rc;
    const ll_record *record = slot->value;
    char kind[256];
    ll_record projected = *record;
    projected.ns = target->ns;
    rc = mapped_kind(&record->kind, from, &target->ns, kind, &projected.kind);
    if (!rc) rc = check_target_kind(source, target, record, &projected.kind);
    if (rc) return rc;

    lj_value *attrs = NULL;
    if (reference_to(record->attrs, from)) {
      attrs = lj_clone(record->attrs);
      if (!attrs) return EXT_LEDGER_IO;
      projected.attrs = attrs;
      rc = move_reference(attrs, from, &target->ns);
    }
    const ll_record *other = existing ? ll_map_get(existing, LL_S(record->id), record->id.n) : NULL;
    if (!rc && other) {
      rc = check_collision(&projected, other, from, &target->ns);
    } else if (!rc) {
      ll_record *item = &projected;
      ll_tx check = {.ns = target->ns};
      if (record->is_edge) { check.edges = &item; check.nedges = 1; }
      else { check.vertices = &item; check.nvertices = 1; }
      rc = ll_check_tx(&check, options);
      if (!rc) ++*missing;
    }
    lj_free(attrs);
    if (rc) return rc;
  }
  return 0;
}

static int find_references(ll_state *state, const ll_s *from, const ext_ledger_context *ctx,
                           const ll_namespace **owner, int *edges) {
  *owner = NULL;
  LL_MAP_EACH(&state->namespaces, slot) {
    int rc = ll_ctx_check(ctx);
    if (rc) return rc;
    ll_namespace *ns = slot->value;
    if (ll_s_eq(&ns->schema.ns, from) || (*owner && ll_s_cmp(&ns->schema.ns, &(*owner)->schema.ns) >= 0)) continue;
    if ((rc = ll_state_load(state, ns))) return rc;
    const ll_map *maps[] = {&ns->vertices, &ns->edges};
    for (int i = 0; i < 2 && *owner != ns; i++) {
      LL_MAP_EACH(maps[i], record_slot) {
        if ((rc = ll_ctx_check(ctx))) return rc;
        const ll_record *record = record_slot->value;
        if (!reference_to(record->attrs, from)) continue;
        *owner = ns;
        *edges = i;
        break;
      }
    }
  }
  return 0;
}

static int setup_tx(ll_tx *tx, const ll_namespace *ns) {
  tx->has_expected = 1;
  tx->expected = ns->revision;
  return ll_s_set(&tx->ns, LL_S(ns->schema.ns), ns->schema.ns.n);
}

static size_t batch_limit(size_t records, const ext_ledger_store_options *options) {
  uint64_t limit = (uint64_t)options->max_transaction_records;
  return records > limit ? (size_t)limit : records;
}

/* Either copy missing records into the destination, or update one owner in place. */
static int upsert_batch(ll_tx *tx, const ll_namespace *owner, const ll_map *records, const ll_map *existing,
                        size_t limit, int edges, const ll_s *from, const ll_s *to, const ext_ledger_context *ctx) {
  if (!limit) return EXT_LEDGER_TOO_LARGE;
  ll_record ***items = edges ? &tx->edges : &tx->vertices;
  size_t *count = edges ? &tx->nedges : &tx->nvertices;
  int rc = setup_tx(tx, owner);
  if (rc) return rc;
  *items = calloc(limit, sizeof **items);
  if (!*items) return EXT_LEDGER_IO;
  LL_MAP_EACH(records, slot) {
    if ((rc = ll_ctx_check(ctx))) return rc;
    const ll_record *record = slot->value;
    if (existing ? ll_map_get(existing, LL_S(record->id), record->id.n) != NULL : !reference_to(record->attrs, from))
      continue;
    ll_record *copy = ll_record_copy(record);
    if (!copy) return EXT_LEDGER_IO;
    (*items)[(*count)++] = copy;
    copy->revision = 0;
    copy->updated = (ll_time){0};
    if (existing) {
      char bytes[256];
      ll_s kind;
      rc = mapped_kind(&record->kind, from, to, bytes, &kind);
      if (rc) return rc;
      ll_s_free(&copy->ns);
      ll_s_free(&copy->kind);
      rc = ll_s_set(&copy->ns, LL_S(*to), to->n);
      if (!rc) rc = ll_s_set(&copy->kind, kind.p, kind.n);
      if (rc) return rc;
    }
    if ((rc = move_reference(copy->attrs, from, to))) return rc;
    if (*count == limit) break;
  }
  return 0;
}

static int clear_batch(ll_tx *tx, const ll_namespace *source, const ll_map *records, size_t limit, int edges,
                       const ext_ledger_context *ctx) {
  if (!limit) return EXT_LEDGER_TOO_LARGE;
  ll_ref **items = edges ? &tx->delete_edges : &tx->delete_vertices;
  size_t *count = edges ? &tx->ndelete_edges : &tx->ndelete_vertices;
  int rc = setup_tx(tx, source);
  if (rc) return rc;
  *items = calloc(limit, sizeof **items);
  if (!*items) return EXT_LEDGER_IO;
  LL_MAP_EACH(records, slot) {
    if ((rc = ll_ctx_check(ctx))) return rc;
    const ll_record *record = slot->value;
    if ((rc = ll_s_set(&(*items)[*count].id, LL_S(record->id), record->id.n))) return rc;
    if (++*count == limit) break;
  }
  return 0;
}

int ll_plan_namespace_migration(ll_state *state, const ll_s *from, const ll_schema *target,
                                const ext_ledger_context *ctx, const ext_ledger_store_options *options,
                                ll_tx *tx, int *phase) {
  *tx = (ll_tx){0};
  *phase = LL_MIGRATE_DONE;
  int rc = ll_ctx_check(ctx);
  if (rc) return rc;
  if (ll_check_name(LL_S(*from), from->n) || ll_s_eq(from, &target->ns) || ll_schema_validate(target))
    return EXT_LEDGER_INVALID;
  ll_namespace *source, *destination;
  if ((rc = ll_state_records(state, LL_S(*from), from->n, &source)) ||
      (rc = ll_state_records(state, LL_S(target->ns), target->ns.n, &destination)))
    return rc;
  int have_source = source && (source->vertices.len || source->edges.len);
  const ll_namespace *reference_owner = NULL;
  int reference_edges = 0;
  if (!have_source) {
    rc = find_references(state, from, ctx, &reference_owner, &reference_edges);
    if (rc || !reference_owner) return rc;
  }
  if (destination && !ll_schema_same(&destination->schema, target)) return EXT_LEDGER_EXISTS;

  size_t missing_vertices = 0, missing_edges = 0;
  if (have_source) {
    rc = preflight(source, target, &source->vertices, destination ? &destination->vertices : NULL, ctx, options,
                   &missing_vertices);
    if (!rc) rc = preflight(source, target, &source->edges, destination ? &destination->edges : NULL, ctx, options,
                            &missing_edges);
    if (rc) return rc;
  }
  if (!destination) {
    *phase = LL_MIGRATE_REGISTER;
    return 0;
  }
  if (missing_vertices || missing_edges) {
    int edges = !missing_vertices;
    rc = upsert_batch(tx, destination, edges ? &source->edges : &source->vertices,
                      edges ? &destination->edges : &destination->vertices,
                      batch_limit(edges ? missing_edges : missing_vertices, options), edges, from, &target->ns, ctx);
    if (!rc) *phase = LL_MIGRATE_COPY;
  } else {
    if (have_source) rc = find_references(state, from, ctx, &reference_owner, &reference_edges);
    if (!rc && reference_owner) {
      const ll_map *records = reference_edges ? &reference_owner->edges : &reference_owner->vertices;
      rc = upsert_batch(tx, reference_owner, records, NULL, batch_limit(records->len, options), reference_edges,
                        from, &target->ns, ctx);
      if (!rc) *phase = LL_MIGRATE_REFERENCES;
    } else if (!rc && have_source) {
      int edges = source->edges.len != 0;
      const ll_map *records = edges ? &source->edges : &source->vertices;
      rc = clear_batch(tx, source, records, batch_limit(records->len, options), edges, ctx);
      if (!rc) *phase = LL_MIGRATE_CLEAR;
    }
  }
  if (rc) ll_tx_free(tx);
  return rc;
}

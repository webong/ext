/* The public store API: the checks every operation makes in rules.json order,
 * over the in-memory state and the backend that persists it. */
#include "ledger_internal.h"

#include <stdlib.h>
#include <string.h>

#define POLL_MS 150 /* how often a watch on a durable store looks for other writers' commits */

struct ext_ledger_store {
  int refs; /* the handle, and one per open watch */
  ll_mutex *mu;
  ll_cond *cond;
  ext_ledger_store_options options;
  ll_state state;
  ll_backend *backend; /* NULL for the memory store */
  char *dir;           /* writable file store directory, NULL otherwise */
  int closed;
};

struct ext_ledger_store_watch {
  ext_ledger_store *store;
  ll_s ns;
  uint64_t after; /* the cursor of the last change queued */
  int64_t buffer;
  ll_change **queue;
  size_t head, len; /* a ring of buffer entries */
  int ended;
};

const char *ext_ledger_code_name(int code) {
  static const char *const names[] = {"ok",      "invalid",     "not_found",   "changed",  "exists", "denied",  "too_large",
                                      "expired", "unsupported", "unavailable", "busy",     "canceled", "timeout", "io"};
  if (code < 0 || code > EXT_LEDGER_IO) return "io";
  return names[code];
}

void ext_ledger_free(void *p) { free(p); }

int ll_ctx_check(const ext_ledger_context *ctx) {
  if (!ctx) return 0;
  if (ll_flag_load(&ctx->canceled)) return EXT_LEDGER_CANCELED;
  if (ctx->deadline_unix_ms && ll_now_unix_ms() >= ctx->deadline_unix_ms) return EXT_LEDGER_TIMEOUT;
  return 0;
}

static int finish(lj_buf *b, char **out, size_t *out_len) {
  char *p = lj_buf_take(b, out_len);
  if (!p) return EXT_LEDGER_IO;
  *out = p;
  return 0;
}

static int parse(const char *text, size_t len, lj_value **out) {
  int oom = 0;
  *out = text ? lj_parse(text, len, &oom) : NULL;
  if (!*out) return oom ? EXT_LEDGER_IO : EXT_LEDGER_INVALID;
  return 0;
}

/* ---- opening and closing ---- */

static int make_store(const ext_ledger_store_options *options, ext_ledger_store **out) {
  ext_ledger_store *s = calloc(1, sizeof *s);
  if (!s) return EXT_LEDGER_IO;
  s->refs = 1;
  s->mu = ll_mutex_new();
  s->cond = ll_cond_new();
  if (!s->mu || !s->cond) {
    ll_mutex_free(s->mu);
    ll_cond_free(s->cond);
    free(s);
    return EXT_LEDGER_IO;
  }
  s->options = ll_options_defaults(options);
  ll_state_init(&s->state);
  *out = s;
  return 0;
}

static void release(ext_ledger_store *s) {
  /* called with s->mu held; unlocks it */
  int last = --s->refs == 0;
  ll_mutex_unlock(s->mu);
  if (!last) return;
  if (s->backend) s->backend->ops->close(s->backend);
  free(s->dir);
  ll_state_free(&s->state);
  ll_mutex_free(s->mu);
  ll_cond_free(s->cond);
  free(s);
}

const char *ll_store_dir(const ext_ledger_store *store) { return store ? store->dir : NULL; }

int ext_ledger_store_open_memory(const ext_ledger_store_options *options, ext_ledger_store **out) {
  if (!out) return EXT_LEDGER_INVALID;
  *out = NULL;
  return make_store(options, out);
}

static int open_durable(const ext_ledger_context *ctx, const char *path, const ext_ledger_store_options *options, ext_ledger_store **out,
                        int (*opener)(const ext_ledger_context *, const char *, ll_state *, ll_backend **)) {
  if (!out) return EXT_LEDGER_INVALID;
  *out = NULL;
  int rc = ll_ctx_check(ctx);
  if (rc) return rc;
  if (!path || !*path) return EXT_LEDGER_INVALID;
  ext_ledger_store *s;
  if ((rc = make_store(options, &s))) return rc;
  if ((rc = opener(ctx, path, &s->state, &s->backend))) {
    ll_mutex_lock(s->mu);
    release(s);
    return rc;
  }
  *out = s;
  return 0;
}

static int open_writer(const ext_ledger_context *ctx, const char *dir, ll_state *state, ll_backend **out) {
  return ll_dir_open(ctx, dir, 0, state, out);
}

static int open_reader(const ext_ledger_context *ctx, const char *dir, ll_state *state, ll_backend **out) {
  return ll_dir_open(ctx, dir, 1, state, out);
}

int ext_ledger_store_open(const ext_ledger_context *ctx, const char *dir, const ext_ledger_store_options *options, ext_ledger_store **out) {
  int rc = open_durable(ctx, dir, options, out, open_writer);
  if (!rc && *out) {
    size_t n = strlen(dir) + 1;
    (*out)->dir = malloc(n);
    if (!(*out)->dir) {
      ext_ledger_store_close(*out);
      *out = NULL;
      return EXT_LEDGER_IO;
    }
    memcpy((*out)->dir, dir, n);
  }
  return rc;
}

int ext_ledger_store_open_reader(const ext_ledger_context *ctx, const char *dir, const ext_ledger_store_options *options, ext_ledger_store **out) {
  return open_durable(ctx, dir, options, out, open_reader);
}

int ext_ledger_store_open_backend(const ext_ledger_context *ctx, const ext_ledger_backend *backend, const ext_ledger_store_options *options,
                                  ext_ledger_store **out) {
  if (!out) return EXT_LEDGER_INVALID;
  *out = NULL;
  int rc = ll_ctx_check(ctx);
  if (rc) return rc;
  if (!backend) return EXT_LEDGER_INVALID;
  ext_ledger_store *s;
  if ((rc = make_store(options, &s))) return rc;
  if ((rc = ll_objects_open(ctx, backend, &s->state, &s->backend))) {
    ll_mutex_lock(s->mu);
    release(s);
    return rc;
  }
  *out = s;
  return 0;
}

void ext_ledger_store_close(ext_ledger_store *s) {
  if (!s) return;
  ll_mutex_lock(s->mu);
  if (s->closed) { /* closing twice is a no-op */
    ll_mutex_unlock(s->mu);
    return;
  }
  s->closed = 1;
  ll_cond_broadcast(s->cond);
  release(s);
}

/* Takes the mutex, refuses a closed store and catches up with other writers. */
static int begin_read(ext_ledger_store *s, const ext_ledger_context *ctx) {
  int rc = ll_ctx_check(ctx);
  if (rc) return rc;
  ll_mutex_lock(s->mu);
  if (s->closed) {
    ll_mutex_unlock(s->mu);
    return EXT_LEDGER_UNAVAILABLE;
  }
  if (s->backend && (rc = s->backend->ops->refresh(s->backend, &s->state))) {
    ll_mutex_unlock(s->mu);
    return rc;
  }
  return 0;
}

/* ll_state_records for a read, under the mutex begin_read took: when the
 * storage moved on under a namespace not read yet, catches up and looks again. */
static int read_records(ext_ledger_store *s, const char *ns, size_t n, ll_namespace **out) {
  int rc = 0;
  for (int attempt = 0; attempt < LL_WRITE_ATTEMPTS; attempt++) {
    if ((rc = ll_state_records(&s->state, ns, n, out)) != LL_RETRY) return rc;
    if ((rc = s->backend->ops->refresh(s->backend, &s->state))) return rc;
  }
  *out = NULL;
  return EXT_LEDGER_BUSY;
}

int ext_ledger_store_collect(ext_ledger_store *s, const ext_ledger_context *ctx, int64_t grace_ms, char **out, size_t *out_len) {
  if (out) *out = NULL;
  if (!s || grace_ms < 0) return EXT_LEDGER_INVALID;
  int rc = ll_ctx_check(ctx);
  if (rc) return rc;
  uint64_t counts[3] = {0};
  ll_mutex_lock(s->mu);
  if (s->closed) rc = EXT_LEDGER_UNAVAILABLE;
  else if (!s->backend || !s->backend->ops->collect) rc = EXT_LEDGER_UNSUPPORTED;
  else rc = s->backend->ops->collect(s->backend, ctx, grace_ms, counts);
  ll_mutex_unlock(s->mu);
  if (rc || !out) return rc;
  lj_buf b = {0};
  lj_buf_puts(&b, "{\"kept\":");
  lj_write_uint(&b, counts[2]);
  lj_buf_puts(&b, ",\"reachable\":");
  lj_write_uint(&b, counts[0]);
  lj_buf_puts(&b, ",\"removed\":");
  lj_write_uint(&b, counts[1]);
  lj_buf_putc(&b, '}');
  return finish(&b, out, out_len);
}

int ext_ledger_store_head(ext_ledger_store *s, const ext_ledger_context *ctx, char out[65]) {
  if (!s || !out) return EXT_LEDGER_INVALID;
  out[0] = '\0';
  int rc = ll_ctx_check(ctx);
  if (rc) return rc;
  ll_mutex_lock(s->mu);
  if (s->closed) rc = EXT_LEDGER_UNAVAILABLE;
  else if (!s->backend || !s->backend->ops->head) rc = EXT_LEDGER_UNSUPPORTED;
  else rc = s->backend->ops->head(s->backend, ctx, out);
  ll_mutex_unlock(s->mu);
  return rc;
}

int ext_ledger_store_diff(ext_ledger_store *s, const ext_ledger_context *ctx, const char *from, const char *to, const char *ns,
                          char **out, size_t *out_len) {
  if (out) *out = NULL;
  if (!s || !out) return EXT_LEDGER_INVALID;
  int rc = ll_ctx_check(ctx);
  if (rc) return rc;
  lj_buf b = {0};
  ll_mutex_lock(s->mu);
  if (s->closed) rc = EXT_LEDGER_UNAVAILABLE;
  else if (!s->backend || !s->backend->ops->diff) rc = EXT_LEDGER_UNSUPPORTED;
  else rc = s->backend->ops->diff(s->backend, ctx, from, to, ns, &b);
  ll_mutex_unlock(s->mu);
  if (rc) {
    lj_buf_free(&b);
    return rc;
  }
  return finish(&b, out, out_len);
}

int ext_ledger_store_sync(ext_ledger_store *s, const ext_ledger_context *ctx, const ext_ledger_backend *src, char **out, size_t *out_len) {
  if (out) *out = NULL;
  if (!s || !src) return EXT_LEDGER_INVALID;
  int rc = ll_ctx_check(ctx);
  if (rc) return rc;
  uint64_t counts[2] = {0};
  char head[65] = {0};
  int has_head = 0;
  ll_mutex_lock(s->mu);
  if (s->closed) rc = EXT_LEDGER_UNAVAILABLE;
  else if (!s->backend || !s->backend->ops->sync) rc = EXT_LEDGER_UNSUPPORTED;
  else {
    rc = s->backend->ops->sync(s->backend, ctx, src, &s->state, counts, head, &has_head);
    if (!rc && counts[0] > 0) ll_cond_broadcast(s->cond);
  }
  ll_mutex_unlock(s->mu);
  if (rc || !out) return rc;
  lj_buf b = {0};
  lj_buf_puts(&b, "{\"commits\":");
  lj_write_uint(&b, counts[0]);
  lj_buf_puts(&b, ",\"copied\":");
  lj_write_uint(&b, counts[1]);
  if (has_head) {
    lj_buf_puts(&b, ",\"head\":\"");
    lj_buf_put(&b, head, 64);
    lj_buf_putc(&b, '"');
  }
  lj_buf_putc(&b, '}');
  return finish(&b, out, out_len);
}

/* ---- writes ---- */

/* After a write answered LL_RETRY because another writer committed first:
 * whether to run it again, from begin_write, which catches up. Clears *rc then. */
static int again(const ext_ledger_context *ctx, int *rc, int *attempt) {
  if (*rc != LL_RETRY) return 0;
  if (++*attempt >= LL_WRITE_ATTEMPTS) {
    *rc = EXT_LEDGER_BUSY;
    return 0;
  }
  if ((*rc = ll_ctx_check(ctx))) return 0;
  return 1;
}

static int register_locked(ext_ledger_store *s, const ll_schema *schema) {
  int changed;
  int rc = ll_state_check_register(&s->state, schema, &changed);
  if (rc || !changed) return rc;
  rc = ll_state_set_schema(&s->state, schema);
  if (!rc && s->backend) rc = s->backend->ops->write_schema(s->backend, &s->state, schema);
  return rc;
}

int ext_ledger_store_register(ext_ledger_store *s, const ext_ledger_context *ctx, const char *text, size_t len) {
  if (!s) return EXT_LEDGER_INVALID;
  int rc = ll_ctx_check(ctx);
  if (rc) return rc;
  lj_value *v;
  if ((rc = parse(text, len, &v))) return rc;
  ll_schema schema;
  rc = ll_schema_decode(v, &schema);
  lj_free(v);
  if (rc) return rc;
  if ((rc = ll_schema_validate(&schema))) {
    ll_schema_free(&schema);
    return rc;
  }
  ll_schema_normalize(&schema);
  ll_mutex_lock(s->mu);
  int attempt = 0;
  do {
    if (s->closed) rc = EXT_LEDGER_UNAVAILABLE;
    else if (s->backend) rc = s->backend->ops->begin_write(s->backend, ctx, &s->state);
    if (!rc) {
      rc = register_locked(s, &schema);
      if (s->backend) s->backend->ops->end_write(s->backend);
    }
  } while (again(ctx, &rc, &attempt));
  ll_mutex_unlock(s->mu);
  ll_schema_free(&schema);
  return rc;
}

static int write_commit(const ll_s *ns, uint64_t revision, uint64_t cursor, const ll_time *at, int replayed, char **out, size_t *out_len) {
  lj_buf b = {0};
  lj_buf_puts(&b, "{\"committed_at\":");
  ll_time_write(&b, at);
  lj_buf_puts(&b, ",\"cursor\":");
  lj_write_uint(&b, cursor);
  lj_buf_puts(&b, ",\"namespace\":");
  lj_write_string(&b, LL_S(*ns), ns->n);
  if (replayed) lj_buf_puts(&b, ",\"replayed\":true");
  lj_buf_puts(&b, ",\"revision\":");
  lj_write_uint(&b, revision);
  lj_buf_putc(&b, '}');
  return finish(&b, out, out_len);
}

static int fingerprint(const ll_tx *t, char out[65]) {
  lj_buf b = {0};
  ll_tx_write(&b, t);
  if (b.oom) {
    lj_buf_free(&b);
    return EXT_LEDGER_IO;
  }
  ll_sha256_hex(b.ptr, b.len, out);
  lj_buf_free(&b);
  return 0;
}

static int apply_locked(ext_ledger_store *s, const ext_ledger_context *ctx, const ll_tx *t, const char fp[65], char **out, size_t *out_len) {
  ll_namespace *ns = ll_state_ns(&s->state, LL_S(t->ns), t->ns.n);
  if (!ns) return EXT_LEDGER_NOT_FOUND;
  if (t->key.n) {
    const ll_idem *idem = ll_state_idempotent(&s->state, &t->ns, &t->key);
    if (idem) {
      if (strcmp(idem->fingerprint, fp) != 0) return EXT_LEDGER_EXISTS;
      return out ? write_commit(&t->ns, idem->revision, idem->cursor, &idem->committed, 1, out, out_len) : 0;
    }
  }
  if (t->has_expected && t->expected != ns->revision) return EXT_LEDGER_CHANGED;
  ll_time now = ll_time_now();
  ll_change *c;
  int rc = ll_state_prepare(&s->state, ctx, t, now, &c);
  if (rc) return rc;
  c->cursor = s->state.cursor + 1;
  ll_s fps = {(char *)fp, 64};
  if (!t->key.n) fps.n = 0;
  if ((rc = ll_state_apply(&s->state, c, &t->key, &fps, 1))) {
    ll_change_unref(c);
    return rc;
  }
  uint64_t before = s->state.floor;
  uint64_t floor = ll_state_compaction(&s->state, &s->options);
  /* Persist before dropping history, so the backend sees the commit it writes. */
  if (s->backend) {
    const ll_retained *r = ll_state_retained_at(&s->state, ll_state_retained(&s->state) - 1);
    rc = s->backend->ops->write_commit(s->backend, &s->state, r, floor, floor != before);
  }
  if (!rc) {
    ll_state_set_floor(&s->state, floor);
    if (s->backend) s->backend->ops->maintain(s->backend, &s->state);
  }
  if (!rc && out) rc = write_commit(&c->ns, c->revision, c->cursor, &c->committed, 0, out, out_len);
  ll_change_unref(c);
  ll_cond_broadcast(s->cond);
  return rc;
}

int ext_ledger_store_apply(ext_ledger_store *s, const ext_ledger_context *ctx, const char *text, size_t len, char **out, size_t *out_len) {
  if (out) *out = NULL;
  if (!s) return EXT_LEDGER_INVALID;
  int rc = ll_ctx_check(ctx);
  if (rc) return rc;
  lj_value *v;
  if ((rc = parse(text, len, &v))) return rc;
  ll_tx t;
  rc = ll_tx_decode(v, &t);
  lj_free(v);
  if (rc) return rc;
  char fp[65];
  if (!(rc = ll_check_tx(&t, &s->options))) rc = fingerprint(&t, fp);
  if (rc) {
    ll_tx_free(&t);
    return rc;
  }
  ll_mutex_lock(s->mu);
  int attempt = 0;
  do {
    if (s->closed) rc = EXT_LEDGER_UNAVAILABLE;
    else if (s->backend) rc = s->backend->ops->begin_write(s->backend, ctx, &s->state);
    if (!rc) {
      rc = apply_locked(s, ctx, &t, fp, out, out_len);
      if (s->backend) s->backend->ops->end_write(s->backend);
    }
  } while (again(ctx, &rc, &attempt));
  ll_mutex_unlock(s->mu);
  ll_tx_free(&t);
  return rc;
}

int ext_ledger_store_migrate_namespace(ext_ledger_store *s, const ext_ledger_context *ctx, const char *from,
                                       const char *text, size_t len, char **out, size_t *out_len) {
  if (out) *out = NULL;
  if (out_len) *out_len = 0;
  if (!s || !from) return EXT_LEDGER_INVALID;
  int rc = ll_ctx_check(ctx);
  if (rc) return rc;
  ll_s source = {(char *)from, strlen(from)};
  if ((rc = ll_check_name(source.p, source.n))) return rc;
  lj_value *value;
  if ((rc = parse(text, len, &value))) return rc;
  ll_schema target;
  rc = ll_schema_decode(value, &target);
  lj_free(value);
  if (rc) return rc;
  if (ll_s_eq(&source, &target.ns)) rc = EXT_LEDGER_INVALID;
  if (!rc) rc = ll_schema_validate(&target);
  if (!rc) rc = ll_schema_normalize(&target);

  size_t copied_vertices = 0, copied_edges = 0, rewritten_references = 0, removed_vertices = 0, removed_edges = 0;
  if (!rc) {
    ll_mutex_lock(s->mu);
    if (s->closed) rc = EXT_LEDGER_UNAVAILABLE;
    int attempt = 0;
    while (!rc) {
      rc = ll_ctx_check(ctx);
      if (!rc && s->backend) rc = s->backend->ops->begin_write(s->backend, ctx, &s->state);
      if (rc) break;

      ll_tx tx = {0};
      int phase = LL_MIGRATE_DONE;
      rc = ll_plan_namespace_migration(&s->state, &source, &target, ctx, &s->options, &tx, &phase);
      if (!rc && phase == LL_MIGRATE_REGISTER) {
        rc = register_locked(s, &target);
      } else if (!rc && phase != LL_MIGRATE_DONE) {
        rc = ll_check_tx(&tx, &s->options);
        if (!rc) rc = apply_locked(s, ctx, &tx, NULL, NULL, NULL);
        if (!rc && phase == LL_MIGRATE_COPY) {
          copied_vertices += tx.nvertices;
          copied_edges += tx.nedges;
        } else if (!rc && phase == LL_MIGRATE_REFERENCES) {
          rewritten_references += tx.nvertices + tx.nedges;
        } else if (!rc && phase == LL_MIGRATE_CLEAR) {
          removed_vertices += tx.ndelete_vertices;
          removed_edges += tx.ndelete_edges;
        }
      }
      ll_tx_free(&tx);
      if (s->backend) s->backend->ops->end_write(s->backend);
      if (again(ctx, &rc, &attempt)) continue; /* plan the same step again from the caught-up state */
      if (phase == LL_MIGRATE_DONE) break;
    }
    ll_mutex_unlock(s->mu);
  }
  ll_schema_free(&target);
  if (rc || !out) return rc;

  lj_buf result = {0};
  lj_buf_puts(&result, "{\"copied_edges\":");
  lj_write_uint(&result, copied_edges);
  lj_buf_puts(&result, ",\"copied_vertices\":");
  lj_write_uint(&result, copied_vertices);
  lj_buf_puts(&result, ",\"removed_edges\":");
  lj_write_uint(&result, removed_edges);
  lj_buf_puts(&result, ",\"removed_vertices\":");
  lj_write_uint(&result, removed_vertices);
  lj_buf_puts(&result, ",\"rewritten_references\":");
  lj_write_uint(&result, rewritten_references);
  lj_buf_putc(&result, '}');
  return finish(&result, out, out_len);
}

/* Reconciliation is an explicit whole-namespace replacement at a known
 * revision. Build deletions while holding the same write transaction as apply. */
static int reconcile_deletions(const ll_map *existing, ll_record **wanted, size_t count,
                              ll_ref **removed, size_t *nremoved) {
  ll_map keep = {0};
  int rc = 0;
  for (size_t i = 0; !rc && i < count; i++)
    if (ll_map_put(&keep, LL_S(wanted[i]->id), wanted[i]->id.n, wanted[i])) rc = EXT_LEDGER_UNAVAILABLE;
  *removed = calloc(existing->len ? existing->len : 1, sizeof **removed);
  if (!*removed) rc = EXT_LEDGER_UNAVAILABLE;
  if (!rc) LL_MAP_EACH(existing, slot) {
    ll_record *record = slot->value;
    if (ll_map_get(&keep, LL_S(record->id), record->id.n)) continue;
    ll_ref *ref = &(*removed)[(*nremoved)++];
    if (ll_s_set(&ref->id, LL_S(record->id), record->id.n)) { rc = EXT_LEDGER_UNAVAILABLE; break; }
  }
  ll_map_free(&keep);
  return rc;
}
int ext_ledger_store_reconcile(ext_ledger_store *s, const ext_ledger_context *ctx, const char *text, size_t len,
                               char **out, size_t *out_len) {
  if (out) *out = NULL;
  if (!s) return EXT_LEDGER_INVALID;
  int rc = ll_ctx_check(ctx);
  if (rc) return rc;
  lj_value *v;
  if ((rc = parse(text, len, &v))) return rc;
  if (v->type != LJ_OBJECT) { lj_free(v); return EXT_LEDGER_INVALID; }
  for (size_t i = 0; i < v->u.object.len; i++) {
    const char *key = v->u.object.members[i].key.ptr;
    if (strlen(key) != v->u.object.members[i].key.len || (strcmp(key,"namespace") && strcmp(key,"expected_revision") && strcmp(key,"vertices") && strcmp(key,"edges"))) rc = EXT_LEDGER_INVALID;
  }
  lj_value *vertices = lj_get(v,"vertices"), *edges = lj_get(v,"edges");
  if (!vertices || vertices->type != LJ_ARRAY || !edges || edges->type != LJ_ARRAY || !lj_get(v,"expected_revision")) rc = EXT_LEDGER_INVALID;
  ll_tx t = {0};
  if (!rc) rc = ll_tx_decode(v, &t);
  lj_free(v);
  if (!rc && !t.has_expected) rc = EXT_LEDGER_INVALID;
  if (!rc) rc = ll_check_tx(&t, &s->options);
  if (rc) { ll_tx_free(&t); return rc; }
  ll_mutex_lock(s->mu);
  int attempt = 0;
  do {
    if (s->closed) rc = EXT_LEDGER_UNAVAILABLE;
    else if (s->backend) rc = s->backend->ops->begin_write(s->backend, ctx, &s->state);
    if (!rc) {
      /* A retry plans the deletions again from the caught-up state. */
      for (size_t i = 0; i < t.ndelete_vertices; i++) ll_s_free(&t.delete_vertices[i].id);
      for (size_t i = 0; i < t.ndelete_edges; i++) ll_s_free(&t.delete_edges[i].id);
      free(t.delete_vertices);
      free(t.delete_edges);
      t.delete_vertices = t.delete_edges = NULL;
      t.ndelete_vertices = t.ndelete_edges = 0;
      ll_namespace *ns;
      rc = ll_state_records(&s->state, LL_S(t.ns), t.ns.n, &ns);
      if (!rc && !ns) rc = EXT_LEDGER_NOT_FOUND;
      if (!rc && ns->revision != t.expected) rc = EXT_LEDGER_CHANGED;
      if (!rc && ns->vertices.len + ns->edges.len > (size_t)s->options.max_snapshot_records) rc = EXT_LEDGER_TOO_LARGE;
      if (!rc) rc = reconcile_deletions(&ns->vertices,t.vertices,t.nvertices,&t.delete_vertices,&t.ndelete_vertices);
      if (!rc) rc = reconcile_deletions(&ns->edges,t.edges,t.nedges,&t.delete_edges,&t.ndelete_edges);
      char fp[65];
      if (!rc) rc = ll_check_tx(&t,&s->options);
      if (!rc) rc = fingerprint(&t,fp);
      if (!rc) rc = apply_locked(s,ctx,&t,fp,out,out_len);
      if (s->backend) s->backend->ops->end_write(s->backend);
    }
  } while (again(ctx, &rc, &attempt));
  ll_mutex_unlock(s->mu);
  ll_tx_free(&t);
  return rc;
}

int ext_ledger_store_canonical_transaction(const char *text, size_t len, char **canonical, size_t *canonical_len, char fp[65]) {
  lj_value *v;
  int rc = parse(text, len, &v);
  if (rc) return rc;
  ll_tx t;
  rc = ll_tx_decode(v, &t);
  lj_free(v);
  if (rc) return rc;
  lj_buf b = {0};
  ll_tx_write(&b, &t);
  ll_tx_free(&t);
  if (!b.oom && fp) ll_sha256_hex(b.ptr, b.len, fp);
  if (canonical) return finish(&b, canonical, canonical_len);
  rc = b.oom ? EXT_LEDGER_IO : 0;
  lj_buf_free(&b);
  return rc;
}

/* ---- reads ---- */

static int get_record(ext_ledger_store *s, const ext_ledger_context *ctx, const char *ns, const char *id, int edge, char **out, size_t *out_len) {
  if (out) *out = NULL;
  if (!s || !ns || !id || !out) return EXT_LEDGER_INVALID;
  int rc = begin_read(s, ctx);
  if (rc) return rc;
  ll_namespace *n;
  rc = read_records(s, ns, strlen(ns), &n);
  ll_record *r = n ? ll_map_get(edge ? &n->edges : &n->vertices, id, strlen(id)) : NULL;
  if (!r) {
    ll_mutex_unlock(s->mu);
    return rc ? rc : EXT_LEDGER_NOT_FOUND;
  }
  lj_buf b = {0};
  ll_record_write(&b, r);
  ll_mutex_unlock(s->mu);
  return finish(&b, out, out_len);
}

int ext_ledger_store_get_vertex(ext_ledger_store *s, const ext_ledger_context *ctx, const char *ns, const char *id, char **out, size_t *out_len) {
  return get_record(s, ctx, ns, id, 0, out, out_len);
}

int ext_ledger_store_get_edge(ext_ledger_store *s, const ext_ledger_context *ctx, const char *ns, const char *id, char **out, size_t *out_len) {
  return get_record(s, ctx, ns, id, 1, out, out_len);
}

typedef struct {
  ll_s ns, kind, from, to;
  int64_t limit;
} query;

static void query_free(query *q) {
  ll_s_free(&q->ns);
  ll_s_free(&q->kind);
  ll_s_free(&q->from);
  ll_s_free(&q->to);
}

static int decode_query(const char *text, size_t len, int edges, query *q) {
  memset(q, 0, sizeof *q);
  lj_value *v;
  int rc = parse(text, len, &v);
  if (rc) return rc;
  if (v->type != LJ_OBJECT) rc = EXT_LEDGER_INVALID;
  const char *keys[4] = {"namespace", edges ? "type" : "kind", "from", "to"};
  ll_s *fields[4] = {&q->ns, &q->kind, &q->from, &q->to};
  for (int i = 0; !rc && i < (edges ? 4 : 2); i++) {
    const lj_value *f = lj_get(v, keys[i]);
    if (!f || f->type == LJ_NULL) continue;
    if (f->type != LJ_STRING) rc = EXT_LEDGER_INVALID;
    else rc = ll_s_set(fields[i], f->u.string.ptr, f->u.string.len);
  }
  const lj_value *limit = lj_get(v, "limit");
  if (!rc && limit && limit->type != LJ_NULL) {
    if (limit->type != LJ_NUMBER || limit->u.number != (double)(int64_t)limit->u.number) rc = EXT_LEDGER_INVALID;
    else q->limit = (int64_t)limit->u.number;
  }
  lj_free(v);
  if (rc) query_free(q);
  return rc;
}

/* Collects the records of map that keep passes, sorted by ID and cut to limit. */
static int collect(ll_map *m, int (*keep)(const ll_record *, const query *), const query *q, ll_record ***out, size_t *n) {
  *n = 0;
  *out = m->len ? malloc(m->len * sizeof **out) : NULL;
  if (m->len && !*out) return EXT_LEDGER_IO;
  LL_MAP_EACH(m, slot) {
    if (!keep || keep(slot->value, q)) (*out)[(*n)++] = slot->value;
  }
  if (*n) qsort(*out, *n, sizeof **out, ll_record_id_cmp);
  return 0;
}

static void write_record_array(lj_buf *b, ll_record **records, size_t n) {
  lj_buf_putc(b, '[');
  for (size_t i = 0; i < n; i++) {
    if (i) lj_buf_putc(b, ',');
    ll_record_write(b, records[i]);
  }
  lj_buf_putc(b, ']');
}

static int keep_vertex(const ll_record *r, const query *q) { return q->kind.n == 0 || ll_s_eq(&r->kind, &q->kind); }
static int keep_edge(const ll_record *r, const query *q) {
  return (q->kind.n == 0 || ll_s_eq(&r->kind, &q->kind)) && (q->from.n == 0 || ll_s_eq(&r->from, &q->from)) &&
         (q->to.n == 0 || ll_s_eq(&r->to, &q->to));
}

static int query_records(ext_ledger_store *s, const ext_ledger_context *ctx, const char *text, size_t len, int edges, char **out, size_t *out_len) {
  if (out) *out = NULL;
  if (!s || !out) return EXT_LEDGER_INVALID;
  query q;
  int rc = decode_query(text, len, edges, &q);
  if (rc) return rc;
  if ((rc = ll_check_limit(q.limit, &s->options)) || (rc = begin_read(s, ctx))) {
    query_free(&q);
    return rc;
  }
  lj_buf b = {0};
  ll_namespace *n;
  rc = read_records(s, LL_S(q.ns), q.ns.n, &n);
  ll_record **records = NULL;
  size_t count = 0;
  if (n) rc = collect(edges ? &n->edges : &n->vertices, edges ? keep_edge : keep_vertex, &q, &records, &count);
  if ((int64_t)count > q.limit) count = (size_t)q.limit;
  if (!rc) write_record_array(&b, records, count);
  ll_mutex_unlock(s->mu);
  free(records);
  query_free(&q);
  if (rc) {
    lj_buf_free(&b);
    return rc;
  }
  return finish(&b, out, out_len);
}

int ext_ledger_store_query_vertices(ext_ledger_store *s, const ext_ledger_context *ctx, const char *text, size_t len, char **out, size_t *out_len) {
  return query_records(s, ctx, text, len, 0, out, out_len);
}

int ext_ledger_store_query_edges(ext_ledger_store *s, const ext_ledger_context *ctx, const char *text, size_t len, char **out, size_t *out_len) {
  return query_records(s, ctx, text, len, 1, out, out_len);
}

/* ---- peer registrations ---- */

#define PEER_NAMESPACE "ext.peer"
#define PEER_KIND "ext.peer/provider"
#define PEER_CAPACITY 256
#define PEER_MAX_LEASE_MS 60000

static int peer_active(const ll_record *r, int64_t now) {
  const lj_value *expires = lj_get(r->attrs, "expires_at_ms"), *registration = lj_get(r->attrs, "registration");
  const lj_value *digest = lj_get(r->attrs, "binding_digest");
  return expires && expires->type == LJ_NUMBER && expires->u.number > (double)now &&
         expires->u.number <= (double)(now + PEER_MAX_LEASE_MS) && registration && registration->type == LJ_OBJECT &&
         digest && digest->type == LJ_STRING && digest->u.string.len == 64;
}

int ll_peer_list(ext_ledger_store *s, const ext_ledger_context *ctx, char **out, size_t *out_len) {
  int rc = begin_read(s, ctx);
  if (rc) return rc;
  ll_namespace *ns;
  if ((rc = read_records(s, PEER_NAMESPACE, sizeof PEER_NAMESPACE - 1, &ns))) {
    ll_mutex_unlock(s->mu);
    return rc;
  }
  ll_record *records[PEER_CAPACITY];
  size_t count = 0;
  int64_t now = ll_now_unix_ms();
  if (ns) LL_MAP_EACH(&ns->vertices, slot) {
    ll_record *r = slot->value;
    if (!ll_s_eqz(&r->kind, PEER_KIND) || !peer_active(r, now)) continue;
    if (count >= PEER_CAPACITY) {
      ll_mutex_unlock(s->mu);
      return EXT_LEDGER_TOO_LARGE;
    }
    records[count++] = r;
  }
  qsort(records, count, sizeof *records, ll_record_id_cmp);
  lj_buf b = {0};
  write_record_array(&b, records, count);
  ll_mutex_unlock(s->mu);
  return finish(&b, out, out_len);
}

static int update_peer_locked(ext_ledger_store *s, const ext_ledger_context *ctx, ll_s id,
                              const lj_value *registration, int64_t ttl) {
  ll_s kind = {PEER_KIND, sizeof PEER_KIND - 1};
  ll_schema schema = {.ns = {PEER_NAMESPACE, sizeof PEER_NAMESPACE - 1}, .version = {"v1", 2}, .kinds = &kind, .nkinds = 1};
  if (registration) {
    int rc = register_locked(s, &schema);
    if (rc) return rc;
  }
  ll_namespace *ns;
  int rc = ll_state_records(&s->state, LL_S(schema.ns), schema.ns.n, &ns);
  if (rc || !ns) return rc;
  const ll_record *existing = ll_map_get(&ns->vertices, LL_S(id), id.n);
  if (existing && !ll_s_eqz(&existing->kind, PEER_KIND)) return EXT_LEDGER_CHANGED;

  char fp[65] = {0}; /* peer updates carry no idempotency key */
  ll_tx tx = {.ns = schema.ns};
  ll_ref removed[PEER_CAPACITY];
  tx.delete_vertices = removed;
  if (!registration) {
    if (!existing) return 0;
    removed[tx.ndelete_vertices++] = (ll_ref){.id = id};
    return apply_locked(s, ctx, &tx, fp, NULL, NULL);
  }

  if (existing && !lj_equal(lj_get(existing->attrs, "registration"), registration)) return EXT_LEDGER_CHANGED;
  size_t live = 0;
  int64_t now = ll_now_unix_ms();
  LL_MAP_EACH(&ns->vertices, slot) {
    const ll_record *r = slot->value;
    if (r == existing || !ll_s_eqz(&r->kind, PEER_KIND)) continue;
    if (peer_active(r, now)) live++;
    else {
      if (tx.ndelete_vertices >= PEER_CAPACITY) return EXT_LEDGER_TOO_LARGE;
      removed[tx.ndelete_vertices++] = (ll_ref){.id = r->id};
    }
  }
  if (live >= PEER_CAPACITY) return EXT_LEDGER_TOO_LARGE;
  ll_record entry = {.id = id, .kind = kind, .attrs = lj_new(LJ_OBJECT)};
  if (!entry.attrs) return EXT_LEDGER_IO;
  ll_record *record = &entry;
  tx.vertices = &record;
  tx.nvertices = 1;
  lj_buf canonical = {0};
  lj_write(&canonical, registration);
  char digest[65];
  if (!canonical.oom) ll_sha256_hex(canonical.ptr, canonical.len, digest);
  rc = EXT_LEDGER_IO;
  if (!canonical.oom && !lj_object_set(entry.attrs, "registration", 12, lj_clone(registration)) &&
      !lj_object_set(entry.attrs, "expires_at_ms", 13, lj_new_number((double)(now + ttl))) &&
      !lj_object_set(entry.attrs, "binding_digest", 14, lj_new_string(digest, 64))) {
    rc = ll_check_tx(&tx, &s->options);
    if (!rc) rc = apply_locked(s, ctx, &tx, fp, NULL, NULL);
  }
  lj_buf_free(&canonical);
  lj_free(entry.attrs);
  return rc;
}

int ll_peer_update(ext_ledger_store *s, const ext_ledger_context *ctx, const lj_value *name,
                   const lj_value *registration, int64_t ttl) {
  if (!name || name->type != LJ_STRING || ll_check_name(name->u.string.ptr, name->u.string.len) ||
      (registration && (registration->type != LJ_OBJECT || ttl <= 0 || ttl > PEER_MAX_LEASE_MS))) return EXT_LEDGER_INVALID;
  int rc = ll_ctx_check(ctx);
  if (rc) return rc;
  if (registration && (rc = ll_check_attributes(registration))) return rc;
  ll_s id = {name->u.string.ptr, name->u.string.len};
  ll_mutex_lock(s->mu);
  int attempt = 0;
  do {
    if (s->closed) rc = EXT_LEDGER_UNAVAILABLE;
    else if (s->backend) rc = s->backend->ops->begin_write(s->backend, ctx, &s->state);
    if (!rc) {
      rc = update_peer_locked(s, ctx, id, registration, ttl);
      if (s->backend) s->backend->ops->end_write(s->backend);
    }
  } while (again(ctx, &rc, &attempt));
  ll_mutex_unlock(s->mu);
  return rc;
}

/* ---- traversal: breadth first along outgoing edges, edges in ID order ---- */

typedef struct {
  ll_record **vertices, **edges;
  size_t n; /* edges; vertices hold n + 1 */
} step;

static int traverse(ext_ledger_store *s, const ext_ledger_context *ctx, ll_namespace *ns, const char *start, int64_t max_depth, int64_t max_vertices,
                    lj_buf *b) {
  ll_record *first = ns ? ll_map_get(&ns->vertices, start, strlen(start)) : NULL;
  if (!first) return EXT_LEDGER_NOT_FOUND;
  (void)s;
  ll_map visited = {0};
  step *queue = malloc(sizeof *queue);
  size_t head = 0, tail = 0, cap = 1;
  int rc = 0;
  if (!queue || ll_map_put(&visited, start, strlen(start), (void *)1)) rc = EXT_LEDGER_IO;
  if (!rc) {
    queue[0].vertices = malloc(sizeof(ll_record *));
    queue[0].edges = NULL;
    queue[0].n = 0;
    if (!queue[0].vertices) rc = EXT_LEDGER_IO;
    else {
      queue[0].vertices[0] = first;
      tail = 1;
    }
  }
  int wrote = 0;
  lj_buf_putc(b, '[');
  while (!rc && head < tail) {
    if ((rc = ll_ctx_check(ctx))) break;
    step cur = queue[head++];
    if (cur.n > 0) {
      if (wrote++) lj_buf_putc(b, ',');
      lj_buf_puts(b, "{\"edges\":");
      write_record_array(b, cur.edges, cur.n);
      lj_buf_puts(b, ",\"vertices\":");
      write_record_array(b, cur.vertices, cur.n + 1);
      lj_buf_putc(b, '}');
    }
    if ((int64_t)cur.n < max_depth && (int64_t)visited.len < max_vertices) {
      ll_record **out;
      size_t nout;
      if ((rc = ll_state_incident(ns, &cur.vertices[cur.n]->id, 1, &out, &nout))) goto next;
      for (size_t i = 0; i < nout && (int64_t)visited.len < max_vertices; i++) {
        ll_record *e = out[i];
        if (ll_map_get(&visited, LL_S(e->to), e->to.n)) continue;
        ll_record *to = ll_map_get(&ns->vertices, LL_S(e->to), e->to.n);
        if (ll_map_put(&visited, LL_S(e->to), e->to.n, (void *)1)) {
          rc = EXT_LEDGER_IO;
          break;
        }
        if (tail == cap) {
          cap *= 2;
          step *p = realloc(queue, cap * sizeof *p);
          if (!p) {
            rc = EXT_LEDGER_IO;
            break;
          }
          queue = p;
        }
        step nx = {malloc((cur.n + 2) * sizeof(ll_record *)), malloc((cur.n + 1) * sizeof(ll_record *)), cur.n + 1};
        if (!nx.vertices || !nx.edges) {
          free(nx.vertices);
          free(nx.edges);
          rc = EXT_LEDGER_IO;
          break;
        }
        memcpy(nx.vertices, cur.vertices, (cur.n + 1) * sizeof(ll_record *));
        if (cur.n) memcpy(nx.edges, cur.edges, cur.n * sizeof(ll_record *));
        nx.vertices[cur.n + 1] = to;
        nx.edges[cur.n] = e;
        queue[tail++] = nx;
      }
      free(out);
    }
  next:
    free(cur.vertices);
    free(cur.edges);
  }
  lj_buf_putc(b, ']');
  for (size_t i = head; i < tail; i++) {
    free(queue[i].vertices);
    free(queue[i].edges);
  }
  free(queue);
  ll_map_free(&visited);
  return rc;
}

int ext_ledger_store_traverse(ext_ledger_store *s, const ext_ledger_context *ctx, const char *ns, const char *start, int64_t max_depth, int64_t max_vertices,
                        char **out, size_t *out_len) {
  if (out) *out = NULL;
  if (!s || !ns || !start || !out) return EXT_LEDGER_INVALID;
  if (max_depth < 0) return EXT_LEDGER_INVALID;
  int rc = ll_check_limit(max_vertices, &s->options);
  if (rc || (rc = begin_read(s, ctx))) return rc;
  lj_buf b = {0};
  ll_namespace *n;
  rc = read_records(s, ns, strlen(ns), &n);
  if (!rc) rc = traverse(s, ctx, n, start, max_depth, max_vertices, &b);
  ll_mutex_unlock(s->mu);
  if (rc) {
    lj_buf_free(&b);
    return rc;
  }
  return finish(&b, out, out_len);
}

int ext_ledger_store_snapshot(ext_ledger_store *s, const ext_ledger_context *ctx, const char *ns, char **out, size_t *out_len) {
  if (out) *out = NULL;
  if (!s || !ns || !out) return EXT_LEDGER_INVALID;
  int rc = begin_read(s, ctx);
  if (rc) return rc;
  size_t nslen = strlen(ns);
  ll_namespace *n;
  rc = read_records(s, ns, nslen, &n);
  ll_record **vertices = NULL, **edges = NULL;
  size_t nv = 0, ne = 0;
  if (!rc && n && ((int64_t)(n->vertices.len + n->edges.len) > s->options.max_snapshot_records)) rc = EXT_LEDGER_TOO_LARGE;
  if (!rc && n) rc = collect(&n->vertices, NULL, NULL, &vertices, &nv);
  if (!rc && n) rc = collect(&n->edges, NULL, NULL, &edges, &ne);
  lj_buf b = {0};
  if (!rc) {
    lj_buf_puts(&b, "{\"cursor\":");
    lj_write_uint(&b, s->state.cursor);
    lj_buf_puts(&b, ",\"edges\":");
    write_record_array(&b, edges, ne);
    if (s->state.floor) {
      lj_buf_puts(&b, ",\"history_floor\":");
      lj_write_uint(&b, s->state.floor);
    }
    lj_buf_puts(&b, ",\"namespace\":");
    lj_write_string(&b, ns, nslen);
    lj_buf_puts(&b, ",\"revision\":");
    lj_write_uint(&b, n ? n->revision : 0);
    lj_buf_puts(&b, ",\"vertices\":");
    write_record_array(&b, vertices, nv);
    lj_buf_putc(&b, '}');
  }
  ll_mutex_unlock(s->mu);
  free(vertices);
  free(edges);
  if (rc) {
    lj_buf_free(&b);
    return rc;
  }
  return finish(&b, out, out_len);
}

/* The retained changes after `after` in ns ("" for all), at most limit of them. */
static int changes_after(ext_ledger_store *s, const char *ns, size_t nslen, uint64_t after, int64_t limit, ll_change ***out, size_t *n) {
  *out = NULL;
  *n = 0;
  if (after < s->state.floor) return EXT_LEDGER_EXPIRED;
  size_t total = ll_state_retained(&s->state);
  for (size_t i = 0; i < total && (int64_t)*n < limit; i++) {
    ll_change *c = ll_state_retained_at(&s->state, i)->change;
    if (c->cursor <= after || (nslen && !(c->ns.n == nslen && memcmp(c->ns.p, ns, nslen) == 0))) continue;
    if (!*out && !(*out = malloc((size_t)(limit < (int64_t)total ? limit : (int64_t)total) * sizeof **out))) return EXT_LEDGER_IO;
    (*out)[(*n)++] = c;
  }
  return 0;
}

int ext_ledger_store_changes(ext_ledger_store *s, const ext_ledger_context *ctx, const char *ns, uint64_t after, int64_t limit, char **out, size_t *out_len) {
  if (out) *out = NULL;
  if (!s || !out) return EXT_LEDGER_INVALID;
  if (!ns) ns = "";
  int rc = ll_check_limit(limit, &s->options);
  if (rc || (rc = begin_read(s, ctx))) return rc;
  ll_change **changes;
  size_t n;
  lj_buf b = {0};
  rc = changes_after(s, ns, strlen(ns), after, limit, &changes, &n);
  if (!rc) {
    lj_buf_putc(&b, '[');
    for (size_t i = 0; i < n; i++) {
      if (i) lj_buf_putc(&b, ',');
      ll_change_write(&b, changes[i]);
    }
    lj_buf_putc(&b, ']');
  }
  ll_mutex_unlock(s->mu);
  free(changes);
  if (rc) {
    lj_buf_free(&b);
    return rc;
  }
  return finish(&b, out, out_len);
}

/* ---- watches ---- */

/* Queues the changes committed since the watch's cursor. Ends the watch when
 * they overflow its buffer or its cursor fell below the floor. */
static int fill(ext_ledger_store_watch *w) {
  ext_ledger_store *s = w->store;
  if (w->ended) return 0;
  if (s->closed) {
    w->ended = 1;
    return 0;
  }
  int64_t free_slots = w->buffer - (int64_t)w->len;
  ll_change **changes;
  size_t n;
  int rc = changes_after(s, LL_S(w->ns), w->ns.n, w->after, free_slots + 1, &changes, &n);
  if (rc == EXT_LEDGER_EXPIRED) {
    w->ended = 1;
    return 0;
  }
  if (rc) return rc;
  for (size_t i = 0; i < n; i++) {
    if ((int64_t)i == free_slots) { /* the buffer is full */
      w->ended = 1;
      break;
    }
    w->queue[(w->head + w->len) % (size_t)w->buffer] = ll_change_ref(changes[i]);
    w->len++;
    w->after = changes[i]->cursor;
  }
  free(changes);
  return 0;
}

int ext_ledger_store_watch_open(ext_ledger_store *s, const ext_ledger_context *ctx, const char *ns, uint64_t after, int64_t buffer, ext_ledger_store_watch **out) {
  if (out) *out = NULL;
  if (!s || !out) return EXT_LEDGER_INVALID;
  if (!ns) ns = "";
  int rc = ll_check_limit(buffer, &s->options);
  if (rc || (rc = begin_read(s, ctx))) return rc;
  ll_change **backlog;
  size_t n;
  size_t nslen = strlen(ns);
  rc = changes_after(s, ns, nslen, after, buffer + 1, &backlog, &n);
  if (!rc && (int64_t)n > buffer) rc = EXT_LEDGER_TOO_LARGE;
  free(backlog);
  ext_ledger_store_watch *w = NULL;
  if (!rc) {
    w = calloc(1, sizeof *w);
    if (!w || !(w->queue = calloc((size_t)buffer, sizeof *w->queue)) || ll_s_set(&w->ns, ns, nslen)) rc = EXT_LEDGER_IO;
  }
  if (!rc) {
    w->store = s;
    w->after = after;
    w->buffer = buffer;
    rc = fill(w);
  }
  if (rc) {
    if (w) {
      free(w->queue);
      ll_s_free(&w->ns);
      free(w);
    }
    ll_mutex_unlock(s->mu);
    return rc;
  }
  s->refs++;
  ll_mutex_unlock(s->mu);
  *out = w;
  return 0;
}

int ext_ledger_store_watch_next(ext_ledger_store_watch *w, int64_t timeout_ms, char **out, size_t *out_len) {
  if (out) *out = NULL;
  if (!w || !out) return EXT_LEDGER_INVALID;
  ext_ledger_store *s = w->store;
  int64_t deadline = timeout_ms < 0 ? -1 : ll_now_unix_ms() + timeout_ms;
  ll_mutex_lock(s->mu);
  int rc = 0;
  for (;;) {
    if (!w->len && !w->ended && !s->closed && s->backend && (rc = s->backend->ops->refresh(s->backend, &s->state))) break;
    if (!w->len && (rc = fill(w))) break;
    if (w->len) {
      ll_change *c = w->queue[w->head];
      w->queue[w->head] = NULL;
      w->head = (w->head + 1) % (size_t)w->buffer;
      w->len--;
      lj_buf b = {0};
      ll_change_write(&b, c);
      ll_change_unref(c);
      ll_mutex_unlock(s->mu);
      return finish(&b, out, out_len);
    }
    if (w->ended || s->closed) {
      w->ended = 1;
      rc = EXT_LEDGER_UNAVAILABLE;
      break;
    }
    int64_t wait = s->backend ? POLL_MS : -1;
    if (deadline >= 0) {
      int64_t left = deadline - ll_now_unix_ms();
      if (left <= 0) {
        rc = EXT_LEDGER_TIMEOUT;
        break;
      }
      if (wait < 0 || left < wait) wait = left;
    }
    ll_cond_wait(s->cond, s->mu, wait);
  }
  ll_mutex_unlock(s->mu);
  return rc;
}

void ext_ledger_store_watch_close(ext_ledger_store_watch *w) {
  if (!w) return;
  ext_ledger_store *s = w->store;
  ll_mutex_lock(s->mu);
  for (size_t i = 0; i < w->len; i++) ll_change_unref(w->queue[(w->head + i) % (size_t)w->buffer]);
  free(w->queue);
  ll_s_free(&w->ns);
  free(w);
  release(s);
}

static int cmp_lj_str(const void *a, const void *b) {
  return strcmp((*(const lj_value *const *)a)->u.string.ptr,
                (*(const lj_value *const *)b)->u.string.ptr);
}

int ll_store_namespaces(ext_ledger_store *s, const ext_ledger_context *ctx, const char *prefix, lj_value **out) {
  if (!s || !out) return EXT_LEDGER_INVALID;
  *out = NULL;
  int rc = begin_read(s, ctx);
  if (rc) return rc;
  size_t plen = prefix ? strlen(prefix) : 0;
  lj_value *list = lj_new(LJ_ARRAY);
  if (!list) rc = EXT_LEDGER_UNAVAILABLE;
  LL_MAP_EACH(&s->state.namespaces, slot) {
    if (!slot->key.p) continue;
    if (plen && (slot->key.n < plen || memcmp(slot->key.p, prefix, plen))) continue;
    lj_value *name = lj_new_string(slot->key.p, slot->key.n);
    if (!name || lj_array_push(list, name)) {
      lj_free(name);
      rc = EXT_LEDGER_UNAVAILABLE;
      break;
    }
  }
  ll_mutex_unlock(s->mu);
  if (rc) {
    lj_free(list);
    return rc;
  }
  if (list->u.array.len > 1) qsort(list->u.array.items, list->u.array.len, sizeof(lj_value *), cmp_lj_str);
  *out = list;
  return 0;
}

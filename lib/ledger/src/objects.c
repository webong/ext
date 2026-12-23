/* The object backend: lib/ledger/testdata/store/v1/objects.json over an
 * ext_ledger_backend the caller supplies. Records, namespace roots, the map of
 * namespaces, changes and commits are canonical JSON objects named by their
 * SHA-256; the head ref names the last commit, and a write is durable once the
 * head moves to it by compare-and-swap. Opening the store reads the commit
 * chain and each namespace's root and schema; a namespace's maps and records
 * are read the first time something needs them (ll_state_load, or a write to
 * it) and kept, so a commit writes only the nodes it changed. */
#include "ledger_internal.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define OBJECTS_LAYOUT "ext.graph.objects/v1"
#define HEAD "head"

typedef struct {
  char schema[65];
  char vertices_root[65], edges_root[65]; /* the roots of its maps at the head */
  ll_tree *vertices, *edges;              /* NULL until read: ns_maps */
} obj_ns;

typedef struct {
  ll_backend backend;
  ext_ledger_backend be;
  int has_head, has_token, stale, maps_current;
  int missing;         /* get_object found an object absent */
  char head[65];       /* the last commit this handle saw */
  char head_graph[65]; /* that commit's map of namespaces */
  uint64_t token;
  ll_tree *graph;  /* namespace -> namespace root */
  ll_map spaces;   /* namespace -> obj_ns* */
} obj_backend;

static int ob_load(void *arg, ll_state *state, const ll_s *name);

/* ---- hashes and objects ---- */

static void raw_of(const char hex[65], uint8_t raw[EXT_LEDGER_HASH_SIZE]) {
  for (int i = 0; i < EXT_LEDGER_HASH_SIZE; i++) {
    int hi = hex[2 * i] <= '9' ? hex[2 * i] - '0' : hex[2 * i] - 'a' + 10;
    int lo = hex[2 * i + 1] <= '9' ? hex[2 * i + 1] - '0' : hex[2 * i + 1] - 'a' + 10;
    raw[i] = (uint8_t)(hi << 4 | lo);
  }
}

static void hex_of(const uint8_t raw[EXT_LEDGER_HASH_SIZE], char hex[65]) {
  static const char digits[] = "0123456789abcdef";
  for (int i = 0; i < EXT_LEDGER_HASH_SIZE; i++) {
    hex[2 * i] = digits[raw[i] >> 4];
    hex[2 * i + 1] = digits[raw[i] & 15];
  }
  hex[64] = 0;
}

static int put_object(void *arg, const lj_buf *json, char hash[65]) {
  obj_backend *ob = arg;
  if (json->oom) return EXT_LEDGER_IO;
  ll_sha256_hex(json->ptr, json->len, hash);
  uint8_t raw[EXT_LEDGER_HASH_SIZE];
  raw_of(hash, raw);
  return ob->be.put(ob->be.user, raw, (const uint8_t *)json->ptr, json->len);
}

static int get_object(void *arg, const char hash[65], lj_value **out) {
  obj_backend *ob = arg;
  uint8_t raw[EXT_LEDGER_HASH_SIZE];
  raw_of(hash, raw);
  uint8_t *bytes = NULL;
  size_t len = 0;
  int rc = ob->be.get(ob->be.user, raw, &bytes, &len);
  if (rc == EXT_LEDGER_NOT_FOUND) { /* a reachable object is missing: the storage is corrupt, or it was collected (ob_load) */
    ob->missing = 1;
    return EXT_LEDGER_IO;
  }
  if (rc) return rc;
  char check[65];
  ll_sha256_hex(bytes, len, check);
  int oom = 0;
  lj_value *v = memcmp(check, hash, 64) == 0 ? lj_parse((const char *)bytes, len, &oom) : NULL;
  ob->be.release(ob->be.user, bytes);
  if (!v || v->type != LJ_OBJECT) {
    lj_free(v);
    return EXT_LEDGER_IO;
  }
  *out = v;
  return 0;
}

/* A field holding a hash: 0 when there, 1 when absent, EXT_LEDGER_IO when malformed. */
static int hash_field(const lj_value *v, const char *key, char out[65]) {
  const lj_value *f = lj_get(v, key);
  if (!f) return 1;
  if (f->type != LJ_STRING || !ll_tree_is_hash(f->u.string.ptr, f->u.string.len)) return EXT_LEDGER_IO;
  memcpy(out, f->u.string.ptr, 64);
  out[64] = 0;
  return 0;
}

static int uint_field(const lj_value *v, const char *key, uint64_t *out) {
  const lj_value *f = lj_get(v, key);
  if (!f || f->type != LJ_NUMBER || f->u.number < 0 || f->u.number != (double)(uint64_t)f->u.number) return EXT_LEDGER_IO;
  *out = (uint64_t)f->u.number;
  return 0;
}

static ll_s string_field(const lj_value *v, const char *key) {
  const lj_value *f = lj_get(v, key);
  return f && f->type == LJ_STRING ? (ll_s){f->u.string.ptr, f->u.string.len} : (ll_s){0};
}

/* ---- commits ---- */

typedef struct {
  lj_value *v;
  char graph[65], parent[65], change[65], schema[65];
  int has_parent, has_change, has_schema;
  uint64_t cursor, floor;
} commit;

static void commit_free(commit *c) {
  lj_free(c->v);
  c->v = NULL;
}

static int read_commit(obj_backend *ob, const char hash[65], commit *c) {
  memset(c, 0, sizeof *c);
  int rc = get_object(ob, hash, &c->v);
  if (rc) return rc;
  ll_s layout = string_field(c->v, "layout");
  if (!ll_s_eqz(&layout, OBJECTS_LAYOUT)) rc = EXT_LEDGER_UNSUPPORTED;
  if (!rc && hash_field(c->v, "graph", c->graph)) rc = EXT_LEDGER_IO;
  int r = 1;
  if (!rc && (r = hash_field(c->v, "parent", c->parent)) > 1) rc = r;
  c->has_parent = !rc && r == 0;
  if (!rc && (r = hash_field(c->v, "change", c->change)) > 1) rc = r;
  c->has_change = !rc && r == 0;
  if (!rc && (r = hash_field(c->v, "schema", c->schema)) > 1) rc = r;
  c->has_schema = !rc && r == 0;
  if (!rc && c->has_change == c->has_schema) rc = EXT_LEDGER_IO; /* a commit records a change or a registration */
  if (!rc && (uint_field(c->v, "cursor", &c->cursor) || uint_field(c->v, "floor", &c->floor) || c->floor > c->cursor)) rc = EXT_LEDGER_IO;
  if (rc) commit_free(c);
  return rc;
}

static void write_hash(lj_buf *b, const char *key, const char hash[65]) {
  lj_buf_putc(b, '"');
  lj_buf_puts(b, key);
  lj_buf_puts(b, "\":\"");
  lj_buf_put(b, hash, 64);
  lj_buf_putc(b, '"');
}

/* A commit object, its keys in canonical order. change or schema is NULL. */
static void commit_json(lj_buf *b, const char *change, uint64_t cursor, const ll_s *fingerprint, uint64_t floor, const char *graph,
                        const ll_s *key, const char *parent, const char *schema) {
  lj_buf_putc(b, '{');
  if (change) {
    write_hash(b, "change", change);
    lj_buf_putc(b, ',');
  }
  lj_buf_puts(b, "\"cursor\":");
  lj_write_uint(b, cursor);
  if (key && key->n) {
    lj_buf_puts(b, ",\"fingerprint\":");
    lj_write_string(b, LL_S(*fingerprint), fingerprint->n);
  }
  lj_buf_puts(b, ",\"floor\":");
  lj_write_uint(b, floor);
  lj_buf_putc(b, ',');
  write_hash(b, "graph", graph);
  if (key && key->n) {
    lj_buf_puts(b, ",\"idempotency_key\":");
    lj_write_string(b, LL_S(*key), key->n);
  }
  lj_buf_puts(b, ",\"layout\":\"" OBJECTS_LAYOUT "\"");
  if (parent) {
    lj_buf_putc(b, ',');
    write_hash(b, "parent", parent);
  }
  if (schema) {
    lj_buf_putc(b, ',');
    write_hash(b, "schema", schema);
  }
  lj_buf_putc(b, '}');
}

/* ---- the maps ---- */

static void ns_free(obj_ns *ns) {
  if (!ns) return;
  ll_tree_free(ns->vertices);
  ll_tree_free(ns->edges);
  free(ns);
}

static void maps_free(obj_backend *ob) {
  LL_MAP_EACH(&ob->spaces, slot) ns_free(slot->value);
  ll_map_free(&ob->spaces);
  memset(&ob->spaces, 0, sizeof ob->spaces);
  ll_tree_free(ob->graph);
  ob->graph = NULL;
  ob->maps_current = 0;
}

/* Reads a namespace's maps when they have not been read since the head moved. */
static int ns_maps(obj_backend *ob, obj_ns *ns) {
  int rc = 0;
  if (!ns->vertices) rc = ll_tree_read(ns->vertices_root, get_object, ob, &ns->vertices);
  if (!rc && !ns->edges) rc = ll_tree_read(ns->edges_root, get_object, ob, &ns->edges);
  return rc;
}

typedef struct {
  obj_backend *ob;
  ll_state *state; /* NULL: the namespace roots only */
  int edges;
} loader;

static int load_record(void *arg, const ll_s *id, const char hash[65]) {
  loader *l = arg;
  lj_value *v;
  int rc = get_object(l->ob, hash, &v);
  if (rc) return rc;
  ll_record *r;
  rc = ll_record_decode(v, l->edges, &r) ? EXT_LEDGER_IO : 0;
  lj_free(v);
  if (rc) return rc;
  if (!ll_s_eq(&r->id, id)) rc = EXT_LEDGER_IO;
  if (!rc) rc = ll_state_put(l->state, r);
  ll_record_unref(r);
  return rc;
}

/* Reads a namespace's root and, with a state, registers its schema and
 * revision there and leaves its records in storage until they are needed. */
static int load_namespace(void *arg, const ll_s *name, const char hash[65]) {
  loader *l = arg;
  obj_backend *ob = l->ob;
  lj_value *root;
  int rc = get_object(ob, hash, &root);
  if (rc) return rc;
  obj_ns *ns = calloc(1, sizeof *ns);
  uint64_t revision = 0;
  if (!ns) rc = EXT_LEDGER_IO;
  if (!rc && (hash_field(root, "schema", ns->schema) || hash_field(root, "vertices", ns->vertices_root) ||
              hash_field(root, "edges", ns->edges_root) || uint_field(root, "revision", &revision)))
    rc = EXT_LEDGER_IO;
  lj_free(root);
  if (!rc && l->state) {
    lj_value *v;
    ll_schema schema;
    if (!(rc = get_object(ob, ns->schema, &v))) {
      rc = ll_schema_decode(v, &schema) ? EXT_LEDGER_IO : 0;
      lj_free(v);
      if (!rc) { /* decoded: schema is ours to free */
        if (!ll_s_eq(&schema.ns, name)) rc = EXT_LEDGER_IO;
        if (!rc) rc = ll_state_set_schema(l->state, &schema);
        if (!rc) {
          ll_namespace *space = ll_state_ns(l->state, LL_S(*name), name->n);
          space->revision = revision;
          space->loaded = 0;
        }
        ll_schema_free(&schema);
      }
    }
  }
  if (!rc && ll_map_put(&ob->spaces, LL_S(*name), name->n, ns)) rc = EXT_LEDGER_IO;
  if (rc) {
    ns_free(ns);
    return rc;
  }
  return 0;
}

/* Reads the map of namespaces graph and every namespace's root, and with a
 * state the schemas too. Maps and records wait until they are needed. */
static int load_maps(obj_backend *ob, const char graph[65], ll_state *state) {
  maps_free(ob);
  int rc = ll_tree_read(graph, get_object, ob, &ob->graph);
  loader l = {ob, state, 0};
  if (!rc) rc = ll_tree_each(ob->graph, load_namespace, &l);
  if (rc) {
    maps_free(ob);
    return rc;
  }
  memcpy(ob->head_graph, graph, 65);
  ob->maps_current = 1;
  return 0;
}

static int empty_maps(obj_backend *ob) {
  maps_free(ob);
  ob->graph = ll_tree_new();
  if (!ob->graph) return EXT_LEDGER_IO;
  ob->maps_current = 1;
  return 0;
}

static int current_maps(obj_backend *ob) {
  if (ob->maps_current) return 0;
  return ob->has_head ? load_maps(ob, ob->head_graph, NULL) : empty_maps(ob);
}

static int read_head(obj_backend *ob, char hash[65]);

/* The state's loader: reads the records of name at the head this handle saw,
 * which is the state's cursor. A failure leaves the handle to read the whole
 * state again at the next refresh. An object missing after the head moved on
 * was collected, since nothing reaches it any more: the answer is LL_RETRY, and
 * the store reads again at the new head. */
static int ob_load(void *arg, ll_state *state, const ll_s *name) {
  obj_backend *ob = arg;
  ob->missing = 0;
  int rc = current_maps(ob);
  obj_ns *ns = rc ? NULL : ll_map_get(&ob->spaces, LL_S(*name), name->n);
  if (!rc && !ns) rc = EXT_LEDGER_IO; /* registered in the state but not at the head */
  if (!rc) rc = ns_maps(ob, ns);
  /* Its vertices, then its edges, which name them. */
  loader l = {ob, state, 0};
  if (!rc) rc = ll_tree_each(ns->vertices, load_record, &l);
  l.edges = 1;
  if (!rc) rc = ll_tree_each(ns->edges, load_record, &l);
  if (rc) {
    char head[65];
    if (ob->missing && ob->has_head && read_head(ob, head) == 0 && memcmp(head, ob->head, 64) != 0) rc = LL_RETRY;
    ob->stale = 1;
    ob->maps_current = 0;
  }
  return rc;
}

/* ---- reading ---- */

static int read_change(obj_backend *ob, const commit *c, ll_change **out) {
  lj_value *v;
  int rc = get_object(ob, c->change, &v);
  if (rc) return rc;
  rc = ll_change_decode(v, out) ? EXT_LEDGER_IO : 0;
  lj_free(v);
  if (!rc && (*out)->cursor != c->cursor) {
    ll_change_unref(*out);
    rc = EXT_LEDGER_IO;
  }
  return rc;
}

static int apply_commit(obj_backend *ob, ll_state *state, const commit *c, int graph) {
  if (c->has_schema) {
    if (!graph) return 0; /* the registration is in the namespace roots already */
    lj_value *v;
    int rc = get_object(ob, c->schema, &v);
    if (rc) return rc;
    ll_schema schema;
    rc = ll_schema_decode(v, &schema) ? EXT_LEDGER_IO : 0;
    lj_free(v);
    if (rc) return rc;
    rc = ll_state_set_schema(state, &schema);
    ll_schema_free(&schema);
    return rc;
  }
  ll_change *change;
  int rc = read_change(ob, c, &change);
  if (rc) return rc;
  if (graph && change->cursor != state->cursor + 1) rc = EXT_LEDGER_IO; /* cursors increase by one */
  ll_s key = string_field(c->v, "idempotency_key"), fingerprint = string_field(c->v, "fingerprint");
  if (!rc) rc = ll_state_apply(state, change, &key, &fingerprint, graph);
  ll_change_unref(change);
  if (!rc && graph && c->floor > state->floor) ll_state_set_floor(state, c->floor);
  return rc;
}

/* The commits from head back to (not including) stop, newest first, giving up
 * below cursor least; or, when stop is NULL, back to the history floor least.
 * *found reports reaching stop. */
static int walk(obj_backend *ob, commit *head, const char *stop, uint64_t least, commit **out, size_t *n, int *found) {
  *out = NULL;
  *n = 0;
  *found = 0;
  size_t cap = 0;
  commit cur = *head;
  head->v = NULL; /* walk owns it now */
  int rc = 0;
  for (;;) {
    if (stop ? cur.cursor < least : cur.cursor <= least) {
      commit_free(&cur);
      break;
    }
    if (*n == cap) {
      cap = cap ? cap * 2 : 16;
      commit *grown = realloc(*out, cap * sizeof *grown);
      if (!grown) {
        commit_free(&cur);
        rc = EXT_LEDGER_IO;
        break;
      }
      *out = grown;
    }
    (*out)[(*n)++] = cur;
    if (!cur.has_parent) break;
    if (stop && memcmp(cur.parent, stop, 64) == 0) {
      *found = 1;
      break;
    }
    char parent[65];
    memcpy(parent, cur.parent, 65);
    if ((rc = read_commit(ob, parent, &cur))) break;
  }
  if (rc) {
    for (size_t i = 0; i < *n; i++) commit_free(&(*out)[i]);
    free(*out);
    *out = NULL;
    *n = 0;
  }
  return rc;
}

static void commits_free(commit *list, size_t n) {
  for (size_t i = 0; i < n; i++) commit_free(&list[i]);
  free(list);
}

static int read_token(obj_backend *ob, uint64_t *token, int *has) {
  *has = 0;
  if (!ob->be.changed) return 0;
  int rc = ob->be.changed(ob->be.user, token);
  if (!rc) *has = 1;
  return rc;
}

/* The commit the head names; NOT_FOUND for a store with no commit yet. */
static int read_head(obj_backend *ob, char hash[65]) {
  uint8_t raw[EXT_LEDGER_HASH_SIZE];
  int rc = ob->be.ref_read(ob->be.user, HEAD, raw);
  if (!rc) hex_of(raw, hash);
  return rc;
}

/* Reads the whole state at the head into state. */
static int reload(obj_backend *ob, ll_state *state) {
  uint64_t token = 0;
  int has_token, rc = read_token(ob, &token, &has_token);
  char head[65];
  if (!rc) rc = read_head(ob, head);
  if (rc == EXT_LEDGER_NOT_FOUND) {
    if ((rc = empty_maps(ob))) return rc;
    ll_state_free(state);
    ll_state_init(state);
    state->load = ob_load;
    state->load_arg = ob;
    ob->has_head = 0;
    ob->has_token = has_token;
    ob->token = token;
    ob->stale = 0;
    return 0;
  }
  if (rc) return rc;
  commit c;
  if ((rc = read_commit(ob, head, &c))) return rc;
  ll_state fresh;
  ll_state_init(&fresh);
  fresh.load = ob_load;
  fresh.load_arg = ob;
  uint64_t cursor = c.cursor, floor = c.floor;
  char graph[65];
  memcpy(graph, c.graph, 65);
  rc = load_maps(ob, graph, &fresh);
  commit *history = NULL;
  size_t n = 0;
  int found;
  if (!rc) rc = walk(ob, &c, NULL, floor, &history, &n, &found);
  else commit_free(&c);
  for (size_t i = n; !rc && i-- > 0;) rc = apply_commit(ob, &fresh, &history[i], 0);
  commits_free(history, n);
  if (rc) {
    ll_state_free(&fresh);
    ob->maps_current = 0;
    return rc;
  }
  fresh.cursor = cursor;
  fresh.floor = floor;
  ll_state_free(state);
  *state = fresh;
  memcpy(ob->head, head, 65);
  ob->has_head = 1;
  ob->has_token = has_token;
  ob->token = token;
  ob->stale = 0;
  return 0;
}

static int ob_refresh(ll_backend *b, ll_state *state) {
  obj_backend *ob = (obj_backend *)b;
  if (ob->stale) return reload(ob, state);
  uint64_t token;
  int has_token, rc = read_token(ob, &token, &has_token);
  if (rc) return rc;
  if (has_token && ob->has_token && token == ob->token) return 0;
  char head[65];
  rc = read_head(ob, head);
  if (rc == EXT_LEDGER_NOT_FOUND && !ob->has_head) rc = 0;
  else if (rc == EXT_LEDGER_NOT_FOUND) rc = EXT_LEDGER_IO; /* the head went away */
  else if (!rc && !ob->has_head) return reload(ob, state); /* the first commit came from another handle */
  else if (!rc && memcmp(head, ob->head, 64) != 0) {
    /* Replay the commits since the one this handle saw. Start over when they
     * do not lead back to it: a collection removed the commits between, or
     * another handle reset the storage. Reading the whole state again tells
     * a real fault from those. */
    commit c;
    commit *list = NULL;
    size_t n = 0;
    int found = 0;
    if (!(rc = read_commit(ob, head, &c))) rc = walk(ob, &c, ob->head, state->cursor, &list, &n, &found);
    if (rc || !found) {
      commits_free(list, n);
      return reload(ob, state);
    }
    for (size_t i = n; !rc && i-- > 0;) rc = apply_commit(ob, state, &list[i], 1);
    if (!rc && n) memcpy(ob->head_graph, list[0].graph, 65);
    commits_free(list, n);
    if (rc) {
      ob->stale = 1;
      return rc;
    }
    memcpy(ob->head, head, 65);
    ob->has_head = 1;
    ob->maps_current = 0; /* read again before the next write */
  }
  if (rc) return rc;
  ob->has_token = has_token;
  ob->token = token;
  return 0;
}

/* ---- writing ---- */

static int ob_begin_write(ll_backend *b, const ext_ledger_context *ctx, ll_state *state) {
  (void)ctx;
  obj_backend *ob = (obj_backend *)b;
  int rc = ob_refresh(b, state);
  if (!rc) rc = current_maps(ob);
  return rc;
}

static void ob_end_write(ll_backend *b) { (void)b; }

static obj_ns *namespace_of(obj_backend *ob, const ll_s *name, int create) {
  obj_ns *ns = ll_map_get(&ob->spaces, LL_S(*name), name->n);
  if (ns || !create) return ns;
  ns = calloc(1, sizeof *ns);
  if (!ns) return NULL;
  ns->vertices = ll_tree_new();
  ns->edges = ll_tree_new();
  if (!ns->vertices || !ns->edges || ll_map_put(&ob->spaces, LL_S(*name), name->n, ns)) {
    ns_free(ns);
    return NULL;
  }
  return ns;
}

/* Writes a namespace's root and puts it in the map of namespaces. */
static int write_root(obj_backend *ob, const ll_s *name, obj_ns *ns, uint64_t revision) {
  char vertices[65], edges[65], root[65];
  int rc = 0;
  /* Maps not read since the head moved are unchanged: their roots stand. */
  if (ns->vertices) rc = ll_tree_write(ns->vertices, put_object, ob, vertices);
  else memcpy(vertices, ns->vertices_root, 65);
  if (!rc && ns->edges) rc = ll_tree_write(ns->edges, put_object, ob, edges);
  else if (!rc) memcpy(edges, ns->edges_root, 65);
  if (rc) return rc;
  memcpy(ns->vertices_root, vertices, 65);
  memcpy(ns->edges_root, edges, 65);
  lj_buf b = {0};
  lj_buf_putc(&b, '{');
  write_hash(&b, "edges", edges);
  lj_buf_puts(&b, ",\"revision\":");
  lj_write_uint(&b, revision);
  lj_buf_putc(&b, ',');
  write_hash(&b, "schema", ns->schema);
  lj_buf_putc(&b, ',');
  write_hash(&b, "vertices", vertices);
  lj_buf_putc(&b, '}');
  rc = put_object(ob, &b, root);
  lj_buf_free(&b);
  if (!rc) rc = ll_tree_set(ob->graph, name, root);
  return rc;
}

/* Writes the commit and moves the head to it. */
static int advance(obj_backend *ob, const char *change, uint64_t cursor, uint64_t floor, const ll_s *key, const ll_s *fingerprint,
                   const char *schema) {
  char graph[65], hash[65];
  int rc = ll_tree_write(ob->graph, put_object, ob, graph);
  if (rc) return rc;
  lj_buf b = {0};
  commit_json(&b, change, cursor, fingerprint, floor, graph, key, ob->has_head ? ob->head : NULL, schema);
  rc = put_object(ob, &b, hash);
  lj_buf_free(&b);
  if (rc) return rc;
  uint8_t expected[EXT_LEDGER_HASH_SIZE], desired[EXT_LEDGER_HASH_SIZE];
  if (ob->has_head) raw_of(ob->head, expected);
  raw_of(hash, desired);
  rc = ob->be.ref_cas(ob->be.user, HEAD, ob->has_head ? expected : NULL, desired);
  if (rc == EXT_LEDGER_CHANGED) return LL_RETRY;
  if (rc) return rc;
  memcpy(ob->head, hash, 65);
  memcpy(ob->head_graph, graph, 65);
  ob->has_head = 1;
  ob->has_token = 0; /* the token moved with this commit; the next refresh reads the head again */
  return 0;
}

/* A failed write leaves the state and the maps ahead of the storage: read both again. */
static int failed(obj_backend *ob, int rc) {
  if (rc) {
    ob->stale = 1;
    ob->maps_current = 0;
  }
  return rc;
}

static int ob_write_schema(ll_backend *b, ll_state *state, const ll_schema *schema) {
  obj_backend *ob = (obj_backend *)b;
  ll_namespace *space = ll_state_ns(state, LL_S(schema->ns), schema->ns.n);
  obj_ns *ns = namespace_of(ob, &schema->ns, 1);
  if (!space || !ns) return failed(ob, EXT_LEDGER_IO);
  lj_buf json = {0};
  ll_schema_write(&json, schema);
  int rc = put_object(ob, &json, ns->schema);
  lj_buf_free(&json);
  if (!rc) rc = write_root(ob, &schema->ns, ns, space->revision);
  if (!rc) rc = advance(ob, NULL, state->cursor, state->floor, NULL, NULL, ns->schema);
  return failed(ob, rc);
}

static int write_records(obj_backend *ob, ll_tree *tree, ll_record **records, size_t n) {
  for (size_t i = 0; i < n; i++) {
    lj_buf json = {0};
    ll_record_write(&json, records[i]);
    char hash[65];
    int rc = put_object(ob, &json, hash);
    lj_buf_free(&json);
    if (!rc) rc = ll_tree_set(tree, &records[i]->id, hash);
    if (rc) return rc;
  }
  return 0;
}

static int ob_write_commit(ll_backend *b, ll_state *state, const ll_retained *r, uint64_t floor, int moved) {
  (void)state;
  (void)moved; /* every commit records the floor */
  obj_backend *ob = (obj_backend *)b;
  const ll_change *c = r->change;
  obj_ns *ns = namespace_of(ob, &c->ns, 0);
  if (!ns) return failed(ob, EXT_LEDGER_IO);
  int rc = ns_maps(ob, ns);
  for (size_t i = 0; !rc && i < c->ndeleted_edges; i++) rc = ll_tree_del(ns->edges, &c->deleted_edges[i]);
  for (size_t i = 0; !rc && i < c->ndeleted_vertices; i++) rc = ll_tree_del(ns->vertices, &c->deleted_vertices[i]);
  if (!rc) rc = write_records(ob, ns->vertices, c->vertices, c->nvertices);
  if (!rc) rc = write_records(ob, ns->edges, c->edges, c->nedges);
  if (!rc) rc = write_root(ob, &c->ns, ns, c->revision);
  char change[65];
  if (!rc) {
    lj_buf json = {0};
    ll_change_write(&json, c);
    rc = put_object(ob, &json, change);
    lj_buf_free(&json);
  }
  if (!rc) rc = advance(ob, change, c->cursor, floor, &r->key, &r->fingerprint, NULL);
  return failed(ob, rc);
}

static void ob_maintain(ll_backend *b, ll_state *state) {
  (void)b;
  (void)state; /* collection runs when the caller asks: ext_ledger_store_collect */
}

static void ob_close(ll_backend *b) {
  obj_backend *ob = (obj_backend *)b;
  maps_free(ob);
  free(ob);
}

/* ---- collection ---- */

typedef struct {
  obj_backend *ob;
  ll_map marks; /* hex hash -> non-NULL */
  uint64_t reachable;
} marker;

static int mark(void *arg, const char hash[65]) {
  marker *m = arg;
  if (ll_map_get(&m->marks, hash, 64)) return 0;
  if (ll_map_put(&m->marks, hash, 64, (void *)1)) return EXT_LEDGER_IO;
  m->reachable++;
  return 0;
}

static int mark_entry(void *arg, const ll_s *key, const char hash[65]) {
  (void)key;
  return mark(arg, hash);
}

/* Marks the nodes of a map and, with entries set, the objects its entries name. */
static int mark_map(marker *m, const char root[65], int entries, ll_tree **out) {
  ll_tree *t;
  int rc = ll_tree_read(root, get_object, m->ob, &t);
  if (rc) return rc;
  rc = ll_tree_each_node(t, mark, m);
  if (!rc && entries) rc = ll_tree_each(t, mark_entry, m);
  if (rc || !out) ll_tree_free(t);
  else *out = t;
  return rc;
}

static int mark_namespace(void *arg, const ll_s *name, const char hash[65]) {
  (void)name;
  marker *m = arg;
  lj_value *root;
  int rc = mark(m, hash);
  if (!rc) rc = get_object(m->ob, hash, &root);
  if (rc) return rc;
  char schema[65], vertices[65], edges[65];
  if (hash_field(root, "schema", schema) || hash_field(root, "vertices", vertices) || hash_field(root, "edges", edges)) rc = EXT_LEDGER_IO;
  lj_free(root);
  if (!rc) rc = mark(m, schema);
  if (!rc) rc = mark_map(m, vertices, 1, NULL);
  if (!rc) rc = mark_map(m, edges, 1, NULL);
  return rc;
}

/* What the head needs: its state, the commits a reader replays (down to and
 * including the first one at or under the floor, where a reader stops) and
 * the changes and schemas of those above the floor. */
static int mark_head(marker *m, const char head[65]) {
  commit c;
  int rc = read_commit(m->ob, head, &c);
  if (rc) return rc;
  uint64_t floor = c.floor;
  ll_tree *graph = NULL;
  rc = mark_map(m, c.graph, 0, &graph);
  if (!rc) rc = ll_tree_each(graph, mark_namespace, m);
  ll_tree_free(graph);
  char hash[65];
  memcpy(hash, head, 65);
  while (!rc) {
    if ((rc = mark(m, hash))) break;
    if (c.cursor <= floor) break;
    if ((rc = mark(m, c.has_change ? c.change : c.schema))) break;
    if (!c.has_parent) break;
    memcpy(hash, c.parent, 65);
    commit_free(&c);
    rc = read_commit(m->ob, hash, &c);
  }
  commit_free(&c);
  return rc;
}

typedef struct {
  marker *m;
  int64_t before; /* removable when last stored before this */
  uint8_t (*doomed)[EXT_LEDGER_HASH_SIZE];
  size_t n, cap;
  uint64_t kept;
} sweeper;

static int sweep_one(void *arg, const uint8_t hash[EXT_LEDGER_HASH_SIZE], int64_t stored) {
  sweeper *sw = arg;
  char hex[65];
  hex_of(hash, hex);
  if (ll_map_get(&sw->m->marks, hex, 64)) return 0;
  if (stored >= sw->before) {
    sw->kept++;
    return 0;
  }
  if (sw->n == sw->cap) {
    size_t cap = sw->cap ? sw->cap * 2 : 256;
    uint8_t(*grown)[EXT_LEDGER_HASH_SIZE] = realloc(sw->doomed, cap * sizeof *grown);
    if (!grown) return EXT_LEDGER_IO;
    sw->doomed = grown;
    sw->cap = cap;
  }
  memcpy(sw->doomed[sw->n++], hash, EXT_LEDGER_HASH_SIZE);
  return 0;
}

static int ob_collect(ll_backend *b, const ext_ledger_context *ctx, int64_t grace_ms, uint64_t counts[3]) {
  obj_backend *ob = (obj_backend *)b;
  if (ob->be.version < 2) return EXT_LEDGER_UNSUPPORTED;
  /* Anything stored after this instant is kept, as is anything stored within
   * the grace before it: a writer may be about to commit it. */
  int64_t begun = ll_now_unix_ms();
  marker m = {ob, {0}, 0};
  char head[65];
  int rc = read_head(ob, head);
  if (rc == EXT_LEDGER_NOT_FOUND) rc = 0; /* no commit yet: nothing is reachable */
  else if (!rc) rc = mark_head(&m, head);
  if (!rc) rc = ll_ctx_check(ctx);
  sweeper sw = {&m, begun - grace_ms, NULL, 0, 0, 0};
  if (!rc) rc = ob->be.each(ob->be.user, sweep_one, &sw);
  uint64_t removed = 0;
  for (size_t i = 0; !rc && i < sw.n; i++) {
    if ((rc = ll_ctx_check(ctx))) break;
    if (!(rc = ob->be.remove(ob->be.user, sw.doomed[i]))) removed++;
  }
  free(sw.doomed);
  ll_map_free(&m.marks);
  counts[0] = m.reachable;
  counts[1] = removed;
  counts[2] = sw.kept;
  return rc;
}

static const ll_backend_ops object_ops = {ob_refresh, ob_begin_write, ob_end_write, ob_write_schema, ob_write_commit, ob_maintain, ob_close, ob_collect};

int ll_objects_open(const ext_ledger_context *ctx, const ext_ledger_backend *backend, ll_state *state, ll_backend **out) {
  (void)ctx;
  if (!backend || backend->version < 1 || backend->version > EXT_LEDGER_BACKEND_VERSION || !backend->get || !backend->release ||
      !backend->put || !backend->ref_read || !backend->ref_cas)
    return EXT_LEDGER_INVALID;
  if (backend->version >= 2 && (!backend->each || !backend->remove)) return EXT_LEDGER_INVALID;
  obj_backend *ob = calloc(1, sizeof *ob);
  if (!ob) return EXT_LEDGER_IO;
  ob->backend.ops = &object_ops;
  /* A version-1 caller's struct ends before the version-2 members. */
  memcpy(&ob->be, backend, backend->version >= 2 ? sizeof *backend : offsetof(ext_ledger_backend, each));
  int rc = reload(ob, state);
  if (rc) {
    ob_close(&ob->backend);
    return rc;
  }
  *out = &ob->backend;
  return 0;
}

/* ---- the memory backend ---- */

typedef struct {
  int64_t stored; /* Unix milliseconds */
  size_t len;
  char bytes[];
} mem_object;

typedef struct {
  ll_mutex *mu;
  ll_map objects; /* raw hash -> mem_object* */
  ll_map refs;    /* name -> uint8_t[32] */
  uint64_t token;
} memory_backend;

static int mem_get(void *user, const uint8_t hash[EXT_LEDGER_HASH_SIZE], uint8_t **bytes, size_t *len) {
  memory_backend *m = user;
  ll_mutex_lock(m->mu);
  const mem_object *o = ll_map_get(&m->objects, (const char *)hash, EXT_LEDGER_HASH_SIZE);
  int rc = o ? 0 : EXT_LEDGER_NOT_FOUND;
  if (o) {
    *bytes = malloc(o->len ? o->len : 1);
    if (!*bytes) rc = EXT_LEDGER_IO;
    else {
      memcpy(*bytes, o->bytes, o->len);
      *len = o->len;
    }
  }
  ll_mutex_unlock(m->mu);
  return rc;
}

static void mem_release(void *user, uint8_t *bytes) {
  (void)user;
  free(bytes);
}

static int mem_put(void *user, const uint8_t hash[EXT_LEDGER_HASH_SIZE], const uint8_t *bytes, size_t len) {
  memory_backend *m = user;
  int rc = 0;
  int64_t now = ll_now_unix_ms();
  ll_mutex_lock(m->mu);
  mem_object *o = ll_map_get(&m->objects, (const char *)hash, EXT_LEDGER_HASH_SIZE);
  if (o) o->stored = now; /* stored again: collection keeps it */
  else if (!(o = malloc(sizeof *o + (len ? len : 1)))) rc = EXT_LEDGER_IO;
  else {
    o->stored = now;
    o->len = len;
    memcpy(o->bytes, bytes, len);
    if (ll_map_put(&m->objects, (const char *)hash, EXT_LEDGER_HASH_SIZE, o)) {
      free(o);
      rc = EXT_LEDGER_IO;
    }
  }
  ll_mutex_unlock(m->mu);
  return rc;
}

static int mem_each(void *user, int (*fn)(void *arg, const uint8_t hash[EXT_LEDGER_HASH_SIZE], int64_t stored_unix_ms), void *arg) {
  memory_backend *m = user;
  int rc = 0;
  ll_mutex_lock(m->mu);
  LL_MAP_EACH(&m->objects, slot) {
    const mem_object *o = slot->value;
    if ((rc = fn(arg, (const uint8_t *)slot->key.p, o->stored))) break;
  }
  ll_mutex_unlock(m->mu);
  return rc;
}

static int mem_remove(void *user, const uint8_t hash[EXT_LEDGER_HASH_SIZE]) {
  memory_backend *m = user;
  ll_mutex_lock(m->mu);
  free(ll_map_del(&m->objects, (const char *)hash, EXT_LEDGER_HASH_SIZE));
  ll_mutex_unlock(m->mu);
  return 0;
}

static int mem_ref_read(void *user, const char *name, uint8_t out[EXT_LEDGER_HASH_SIZE]) {
  memory_backend *m = user;
  ll_mutex_lock(m->mu);
  const uint8_t *ref = ll_map_get(&m->refs, name, strlen(name));
  if (ref) memcpy(out, ref, EXT_LEDGER_HASH_SIZE);
  ll_mutex_unlock(m->mu);
  return ref ? 0 : EXT_LEDGER_NOT_FOUND;
}

static int mem_ref_cas(void *user, const char *name, const uint8_t *expected, const uint8_t desired[EXT_LEDGER_HASH_SIZE]) {
  memory_backend *m = user;
  size_t n = strlen(name);
  int rc = 0;
  ll_mutex_lock(m->mu);
  uint8_t *ref = ll_map_get(&m->refs, name, n);
  if (expected ? !ref || memcmp(ref, expected, EXT_LEDGER_HASH_SIZE) != 0 : ref != NULL) rc = EXT_LEDGER_CHANGED;
  else if (ref) memcpy(ref, desired, EXT_LEDGER_HASH_SIZE);
  else if (!(ref = malloc(EXT_LEDGER_HASH_SIZE))) rc = EXT_LEDGER_IO;
  else {
    memcpy(ref, desired, EXT_LEDGER_HASH_SIZE);
    if (ll_map_put(&m->refs, name, n, ref)) {
      free(ref);
      rc = EXT_LEDGER_IO;
    }
  }
  if (!rc) m->token++;
  ll_mutex_unlock(m->mu);
  return rc;
}

static int mem_changed(void *user, uint64_t *token) {
  memory_backend *m = user;
  ll_mutex_lock(m->mu);
  *token = m->token;
  ll_mutex_unlock(m->mu);
  return 0;
}

static void mem_close(void *user) {
  memory_backend *m = user;
  if (!m) return;
  LL_MAP_EACH(&m->objects, slot) free(slot->value);
  ll_map_free(&m->objects);
  LL_MAP_EACH(&m->refs, slot) free(slot->value);
  ll_map_free(&m->refs);
  ll_mutex_free(m->mu);
  free(m);
}

int ext_ledger_backend_memory(ext_ledger_backend *out) {
  if (!out) return EXT_LEDGER_INVALID;
  memset(out, 0, sizeof *out);
  memory_backend *m = calloc(1, sizeof *m);
  if (!m) return EXT_LEDGER_IO;
  if (!(m->mu = ll_mutex_new())) {
    free(m);
    return EXT_LEDGER_IO;
  }
  out->version = EXT_LEDGER_BACKEND_VERSION;
  out->user = m;
  out->get = mem_get;
  out->release = mem_release;
  out->put = mem_put;
  out->ref_read = mem_ref_read;
  out->ref_cas = mem_ref_cas;
  out->changed = mem_changed;
  out->close = mem_close;
  out->each = mem_each;
  out->remove = mem_remove;
  return 0;
}

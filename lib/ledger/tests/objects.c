/* The object layout (testdata/store/v1/objects.json) beyond the store cases:
 * the shape of a Merkle map depends only on its entries, stores that share a
 * backend lose no commit when they race, every object read is checked against
 * its hash, a backend that breaks the contract is refused, and a namespace's
 * records are read only when something needs them. The store cases themselves
 * run on this backend in fixtures.c. */
#include "ext_ledger.h"
#include "ledger_internal.h"
#include "testutil.h"

#ifndef _WIN32
#include <pthread.h>
#endif

#define NS "objects.example"

static int failures;
#define CHECK(cond, ...)                                   \
  do {                                                     \
    if (!(cond)) {                                         \
      fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); \
      fprintf(stderr, __VA_ARGS__);                        \
      fprintf(stderr, "\n");                               \
      failures++;                                          \
    }                                                      \
  } while (0)

/* ---- Merkle maps ---- */

static int put_into(void *arg, const lj_buf *json, char hash[65]) {
  ext_ledger_backend *b = arg;
  ll_sha256_hex(json->ptr, json->len, hash);
  uint8_t raw[EXT_LEDGER_HASH_SIZE];
  for (int i = 0; i < EXT_LEDGER_HASH_SIZE; i++) {
    unsigned v;
    sscanf(hash + 2 * i, "%2x", &v);
    raw[i] = (uint8_t)v;
  }
  return b->put(b->user, raw, (const uint8_t *)json->ptr, json->len);
}

static int get_from(void *arg, const char hash[65], lj_value **out) {
  ext_ledger_backend *b = arg;
  uint8_t raw[EXT_LEDGER_HASH_SIZE];
  for (int i = 0; i < EXT_LEDGER_HASH_SIZE; i++) {
    unsigned v;
    sscanf(hash + 2 * i, "%2x", &v);
    raw[i] = (uint8_t)v;
  }
  uint8_t *bytes;
  size_t len;
  int rc = b->get(b->user, raw, &bytes, &len);
  if (rc) return rc;
  *out = lj_parse((const char *)bytes, len, NULL);
  b->release(b->user, bytes);
  return *out ? 0 : EXT_LEDGER_IO;
}

static ll_s key_of(char *buf, size_t size, int i) {
  int n = snprintf(buf, size, "record-%05d", i);
  return (ll_s){buf, (size_t)n};
}

static void value_of(char out[65], int i, int version) {
  char text[64];
  int n = snprintf(text, sizeof text, "%d/%d", i, version);
  ll_sha256_hex(text, (size_t)n, out);
}

static void tree_root(ll_tree *t, ext_ledger_backend *b, char out[65]) {
  int rc = ll_tree_write(t, put_into, b, out);
  CHECK(rc == 0, "write a map: %s", ext_ledger_code_name(rc));
}

/* A map holding keys [0, n) at version 0, built in key order. */
static ll_tree *fresh(int n) {
  ll_tree *t = ll_tree_new();
  char buf[32], v[65];
  for (int i = 0; i < n; i++) {
    ll_s k = key_of(buf, sizeof buf, i);
    value_of(v, i, 0);
    ll_tree_set(t, &k, v);
  }
  return t;
}

static void merkle_maps(void) {
  ext_ledger_backend b;
  CHECK(ext_ledger_backend_memory(&b) == 0, "memory backend");
  enum { N = 3000 }; /* enough to branch twice */
  char buf[32], v[65], want[65], got[65];

  /* Built in another order, through a detour of extra keys, changed values
   * changed back and records deleted: the same entries, the same root. */
  ll_tree *a = fresh(N), *t = ll_tree_new();
  tree_root(a, &b, want);
  CHECK(ll_tree_count(a) == N, "count %zu", ll_tree_count(a));
  for (int i = N + 500; i-- > 0;) {
    ll_s k = key_of(buf, sizeof buf, i);
    value_of(v, i, 1);
    ll_tree_set(t, &k, v);
  }
  tree_root(t, &b, got); /* written midway, so the later writes rewrite stored nodes */
  for (int i = 0; i < N + 500; i++) {
    ll_s k = key_of(buf, sizeof buf, i);
    if (i >= N) {
      ll_tree_del(t, &k);
      continue;
    }
    value_of(v, i, 0);
    ll_tree_set(t, &k, v);
  }
  tree_root(t, &b, got);
  CHECK(strcmp(want, got) == 0, "the same entries make the same root:\n  %s\n  %s", want, got);

  /* Read back, a map answers lookups and keeps its root. */
  ll_tree *r = NULL;
  int rc = ll_tree_read(want, get_from, &b, &r);
  CHECK(rc == 0 && r && ll_tree_count(r) == N, "read a map back: %s", ext_ledger_code_name(rc));
  if (r) {
    ll_s k = key_of(buf, sizeof buf, 1234);
    value_of(v, 1234, 0);
    const char *found = ll_tree_find(r, &k);
    CHECK(found && strcmp(found, v) == 0, "find in a map read back");
    ll_s absent = {"absent", 6};
    CHECK(ll_tree_find(r, &absent) == NULL, "an absent key");
    ll_tree_set(r, &k, v); /* the same value: still the same root */
    tree_root(r, &b, got);
    CHECK(strcmp(want, got) == 0, "an unchanged map keeps its root");
  }

  /* Deleting down past the leaf size collapses the branches. */
  for (int i = 10; i < N; i++) {
    ll_s k = key_of(buf, sizeof buf, i);
    ll_tree_del(t, &k);
  }
  ll_tree *shrunk = fresh(10);
  tree_root(shrunk, &b, want);
  tree_root(t, &b, got);
  CHECK(strcmp(want, got) == 0, "a map deleted down to a leaf matches a fresh one");
  CHECK(ll_tree_count(t) == 10, "count after deletes %zu", ll_tree_count(t));

  /* The empty map, and a map emptied, are one object. */
  ll_tree *e1 = ll_tree_new();
  tree_root(e1, &b, want);
  for (int i = 0; i < 10; i++) {
    ll_s k = key_of(buf, sizeof buf, i);
    ll_tree_del(t, &k);
  }
  tree_root(t, &b, got);
  CHECK(strcmp(want, got) == 0, "an emptied map is the empty map");

  ll_tree_free(a);
  ll_tree_free(t);
  ll_tree_free(r);
  ll_tree_free(shrunk);
  ll_tree_free(e1);
  b.close(b.user);
}

/* ---- stores sharing a backend ---- */

static void reg(ext_ledger_store *s) {
  const char *schema = "{\"kinds\":[\"" NS "/item\"],\"namespace\":\"" NS "\",\"version\":\"1\"}";
  int rc = ext_ledger_store_register(s, NULL, schema, strlen(schema));
  CHECK(rc == 0, "register: %s", ext_ledger_code_name(rc));
}

static int put(ext_ledger_store *s, const char *id, const char *key) {
  char tx[512];
  if (key)
    snprintf(tx, sizeof tx, "{\"idempotency_key\":\"%s\",\"namespace\":\"" NS "\",\"vertices\":[{\"id\":\"%s\",\"kind\":\"" NS "/item\"}]}", key, id);
  else
    snprintf(tx, sizeof tx, "{\"namespace\":\"" NS "\",\"vertices\":[{\"id\":\"%s\",\"kind\":\"" NS "/item\"}]}", id);
  char *out = NULL;
  size_t n;
  int rc = ext_ledger_store_apply(s, NULL, tx, strlen(tx), &out, &n);
  ext_ledger_free(out);
  return rc;
}

static char *snapshot(ext_ledger_store *s) {
  char *out = NULL;
  size_t n;
  int rc = ext_ledger_store_snapshot(s, NULL, NS, &out, &n);
  CHECK(rc == 0, "snapshot: %s", ext_ledger_code_name(rc));
  return out;
}

static size_t vertices_in(const char *snap) {
  lj_value *v = snap ? lj_parse(snap, strlen(snap), NULL) : NULL;
  const lj_value *a = v ? lj_get(v, "vertices") : NULL;
  size_t n = a && a->type == LJ_ARRAY ? a->u.array.len : 0;
  lj_free(v);
  return n;
}

typedef struct {
  ext_ledger_store *s;
  int index, rc;
} writer;

enum { STORES = 4, THREADS = 8, COMMITS = 25 };

#ifdef _WIN32
static DWORD WINAPI write_many(LPVOID arg) {
#else
static void *write_many(void *arg) {
#endif
  writer *w = arg;
  for (int i = 0; i < COMMITS && !w->rc; i++) {
    char id[32];
    snprintf(id, sizeof id, "t%d-%d", w->index, i);
    w->rc = put(w->s, id, NULL);
  }
  return 0;
}

static void sharing(void) {
  ext_ledger_backend b;
  CHECK(ext_ledger_backend_memory(&b) == 0, "memory backend");
  ext_ledger_store *s[STORES];
  for (int i = 0; i < STORES; i++) {
    int rc = ext_ledger_store_open_backend(NULL, &b, NULL, &s[i]);
    CHECK(rc == 0, "open store %d: %s", i, ext_ledger_code_name(rc));
    if (rc) return;
  }
  reg(s[0]);
  reg(s[1]); /* the same registration from another store changes nothing */

  /* Threads on every store at once: each commit lands exactly once. */
  writer ws[THREADS];
#ifdef _WIN32
  HANDLE th[THREADS];
  for (int i = 0; i < THREADS; i++) {
    ws[i] = (writer){s[i % STORES], i, 0};
    th[i] = CreateThread(NULL, 0, write_many, &ws[i], 0, NULL);
  }
  WaitForMultipleObjects(THREADS, th, TRUE, INFINITE);
  for (int i = 0; i < THREADS; i++) CloseHandle(th[i]);
#else
  pthread_t th[THREADS];
  for (int i = 0; i < THREADS; i++) {
    ws[i] = (writer){s[i % STORES], i, 0};
    pthread_create(&th[i], NULL, write_many, &ws[i]);
  }
  for (int i = 0; i < THREADS; i++) pthread_join(th[i], NULL);
#endif
  for (int i = 0; i < THREADS; i++) CHECK(ws[i].rc == 0, "writer %d: %s", i, ext_ledger_code_name(ws[i].rc));

  char *first = snapshot(s[0]);
  CHECK(vertices_in(first) == THREADS * COMMITS, "%zu vertices, want %d", vertices_in(first), THREADS * COMMITS);
  for (int i = 1; i < STORES; i++) {
    char *other = snapshot(s[i]);
    CHECK(first && other && strcmp(first, other) == 0, "store %d sees what store 0 sees", i);
    ext_ledger_free(other);
  }
  char *changes = NULL;
  size_t n;
  int rc = ext_ledger_store_changes(s[2], NULL, NS, 0, 1000, &changes, &n);
  lj_value *list = rc ? NULL : lj_parse(changes, n, NULL);
  CHECK(list && list->type == LJ_ARRAY && list->u.array.len == THREADS * COMMITS, "every commit is in the history");
  for (size_t i = 0; list && i < list->u.array.len; i++) {
    const lj_value *cursor = lj_get(list->u.array.items[i], "cursor");
    CHECK(cursor && cursor->u.number == (double)(i + 1), "cursors increase by one: %zu", i);
  }
  lj_free(list);
  ext_ledger_free(changes);

  /* An idempotency key holds across stores. */
  CHECK(put(s[0], "keyed", "k1") == 0, "keyed apply");
  char tx[] = "{\"idempotency_key\":\"k1\",\"namespace\":\"" NS "\",\"vertices\":[{\"id\":\"keyed\",\"kind\":\"" NS "/item\"}]}";
  char *out = NULL;
  rc = ext_ledger_store_apply(s[3], NULL, tx, strlen(tx), &out, &n);
  CHECK(rc == 0 && out && strstr(out, "\"replayed\":true"), "the key replays on another store: %s %s", ext_ledger_code_name(rc), out ? out : "");
  ext_ledger_free(out);
  CHECK(put(s[1], "other", "k1") == EXT_LEDGER_EXISTS, "the key with another transaction is refused on a third store");

  /* A store opened later reads the same state. */
  ext_ledger_store *late;
  rc = ext_ledger_store_open_backend(NULL, &b, NULL, &late);
  CHECK(rc == 0, "open late: %s", ext_ledger_code_name(rc));
  ext_ledger_free(first);
  first = snapshot(s[0]);
  char *seen = rc ? NULL : snapshot(late);
  CHECK(first && seen && strcmp(first, seen) == 0, "a store opened later sees the same snapshot");
  ext_ledger_free(first);
  ext_ledger_free(seen);
  ext_ledger_store_close(late);

  for (int i = 0; i < STORES; i++) ext_ledger_store_close(s[i]);
  b.close(b.user);
}

/* ---- a backend that lies ---- */

typedef struct {
  ext_ledger_backend inner;
  int corrupt;
} liar;

static int liar_get(void *user, const uint8_t hash[EXT_LEDGER_HASH_SIZE], uint8_t **bytes, size_t *len) {
  liar *l = user;
  int rc = l->inner.get(l->inner.user, hash, bytes, len);
  if (!rc && l->corrupt && *len > 2) (*bytes)[*len - 2] ^= 1;
  return rc;
}
static void liar_release(void *user, uint8_t *bytes) { ((liar *)user)->inner.release(((liar *)user)->inner.user, bytes); }
static int liar_put(void *user, const uint8_t hash[EXT_LEDGER_HASH_SIZE], const uint8_t *bytes, size_t len) {
  liar *l = user;
  return l->inner.put(l->inner.user, hash, bytes, len);
}
static int liar_ref_read(void *user, const char *name, uint8_t out[EXT_LEDGER_HASH_SIZE]) {
  liar *l = user;
  return l->inner.ref_read(l->inner.user, name, out);
}
static int liar_ref_cas(void *user, const char *name, const uint8_t *expected, const uint8_t desired[EXT_LEDGER_HASH_SIZE]) {
  liar *l = user;
  return l->inner.ref_cas(l->inner.user, name, expected, desired);
}

static void checked(void) {
  liar l = {0};
  CHECK(ext_ledger_backend_memory(&l.inner) == 0, "memory backend");
  /* A version-1 backend, without changed: it works, but cannot be collected. */
  ext_ledger_backend b = {.version = 1,
                          .user = &l,
                          .get = liar_get,
                          .release = liar_release,
                          .put = liar_put,
                          .ref_read = liar_ref_read,
                          .ref_cas = liar_ref_cas};
  ext_ledger_store *s;
  int rc = ext_ledger_store_open_backend(NULL, &b, NULL, &s);
  CHECK(rc == 0, "open a version-1 backend without changed: %s", ext_ledger_code_name(rc));
  if (!rc) {
    reg(s);
    CHECK(put(s, "a", NULL) == 0, "apply");
    CHECK(ext_ledger_store_collect(s, NULL, 0, NULL, NULL) == EXT_LEDGER_UNSUPPORTED, "a version-1 backend cannot be collected");
    ext_ledger_store_close(s);
  }
  l.corrupt = 1;
  rc = ext_ledger_store_open_backend(NULL, &b, NULL, &s);
  CHECK(rc == EXT_LEDGER_IO, "an object that does not match its hash is io: %s", ext_ledger_code_name(rc));
  if (!rc) ext_ledger_store_close(s);

  ext_ledger_backend bad = b;
  bad.version = EXT_LEDGER_BACKEND_VERSION + 1;
  CHECK(ext_ledger_store_open_backend(NULL, &bad, NULL, &s) == EXT_LEDGER_INVALID, "an unknown version is invalid");
  bad.version = 2;
  CHECK(ext_ledger_store_open_backend(NULL, &bad, NULL, &s) == EXT_LEDGER_INVALID, "version 2 without each and remove is invalid");
  bad = b;
  bad.ref_cas = NULL;
  CHECK(ext_ledger_store_open_backend(NULL, &bad, NULL, &s) == EXT_LEDGER_INVALID, "a missing function is invalid");
  CHECK(ext_ledger_store_open_backend(NULL, NULL, NULL, &s) == EXT_LEDGER_INVALID, "no backend is invalid");
  l.inner.close(l.inner.user);
}

/* ---- reading namespaces on demand ---- */

typedef struct {
  ext_ledger_backend inner;
  int gets, corrupt;
} counter;

static int counter_get(void *user, const uint8_t hash[EXT_LEDGER_HASH_SIZE], uint8_t **bytes, size_t *len) {
  counter *c = user;
  c->gets++;
  int rc = c->inner.get(c->inner.user, hash, bytes, len);
  if (!rc && c->corrupt && *len > 2) (*bytes)[*len - 2] ^= 1;
  return rc;
}
static void counter_release(void *user, uint8_t *bytes) { ((counter *)user)->inner.release(((counter *)user)->inner.user, bytes); }
static int counter_put(void *user, const uint8_t hash[EXT_LEDGER_HASH_SIZE], const uint8_t *bytes, size_t len) {
  counter *c = user;
  return c->inner.put(c->inner.user, hash, bytes, len);
}
static int counter_ref_read(void *user, const char *name, uint8_t out[EXT_LEDGER_HASH_SIZE]) {
  counter *c = user;
  return c->inner.ref_read(c->inner.user, name, out);
}
static int counter_ref_cas(void *user, const char *name, const uint8_t *expected, const uint8_t desired[EXT_LEDGER_HASH_SIZE]) {
  counter *c = user;
  return c->inner.ref_cas(c->inner.user, name, expected, desired);
}
static int counter_changed(void *user, uint64_t *token) {
  counter *c = user;
  return c->inner.changed(c->inner.user, token);
}

#define SPACE_RECORDS 300

static void reg_space(ext_ledger_store *s, const char *ns, const char *version, int kinds) {
  char schema[512];
  if (kinds > 1)
    snprintf(schema, sizeof schema, "{\"kinds\":[\"%s/item\",\"%s/other\"],\"namespace\":\"%s\",\"version\":\"%s\"}", ns, ns, ns,
             version);
  else
    snprintf(schema, sizeof schema, "{\"kinds\":[\"%s/item\"],\"namespace\":\"%s\",\"version\":\"%s\"}", ns, ns, version);
  int rc = ext_ledger_store_register(s, NULL, schema, strlen(schema));
  CHECK(rc == 0, "register %s: %s", ns, ext_ledger_code_name(rc));
}

/* One commit putting ids prefix0 .. prefix(n-1) into ns. */
static void fill_space(ext_ledger_store *s, const char *ns, const char *prefix, int n) {
  lj_buf b = {0};
  lj_buf_puts(&b, "{\"namespace\":\"");
  lj_buf_puts(&b, ns);
  lj_buf_puts(&b, "\",\"vertices\":[");
  for (int i = 0; i < n; i++) {
    char v[256];
    snprintf(v, sizeof v, "%s{\"id\":\"%s%d\",\"kind\":\"%s/item\"}", i ? "," : "", prefix, i, ns);
    lj_buf_puts(&b, v);
  }
  lj_buf_puts(&b, "]}");
  char *out = NULL;
  size_t len;
  int rc = ext_ledger_store_apply(s, NULL, b.ptr, b.len, &out, &len);
  CHECK(rc == 0, "fill %s: %s", ns, ext_ledger_code_name(rc));
  ext_ledger_free(out);
  lj_buf_free(&b);
}

static int has_vertex(ext_ledger_store *s, const char *ns, const char *id) {
  char *out = NULL;
  size_t n;
  int rc = ext_ledger_store_get_vertex(s, NULL, ns, id, &out, &n);
  ext_ledger_free(out);
  return rc;
}

static void on_demand(void) {
  counter c = {0};
  CHECK(ext_ledger_backend_memory(&c.inner) == 0, "memory backend");
  ext_ledger_backend b = {.version = 1,
                          .user = &c,
                          .get = counter_get,
                          .release = counter_release,
                          .put = counter_put,
                          .ref_read = counter_ref_read,
                          .ref_cas = counter_ref_cas,
                          .changed = counter_changed};
  static const char *spaces[] = {"lazy.a", "lazy.b", "lazy.c"};
  ext_ledger_store *w = NULL, *r = NULL, *r2 = NULL;
  int rc = ext_ledger_store_open_backend(NULL, &b, NULL, &w);
  CHECK(rc == 0, "open the writer: %s", ext_ledger_code_name(rc));
  if (rc) return;
  for (int i = 0; i < 3; i++) {
    reg_space(w, spaces[i], "1", 1);
    fill_space(w, spaces[i], "v", SPACE_RECORDS);
  }

  /* Opening reads the commits, the namespace roots and their schemas, not the records. */
  c.gets = 0;
  rc = ext_ledger_store_open_backend(NULL, &b, NULL, &r);
  CHECK(rc == 0, "open a reader: %s", ext_ledger_code_name(rc));
  if (rc) goto done;
  int opened = c.gets;
  CHECK(opened < 40, "opening read %d objects, more than the commits and roots", opened);

  /* The first read of a namespace reads its records, and only its. */
  c.gets = 0;
  CHECK(has_vertex(r, "lazy.a", "v7") == 0, "a vertex of a namespace read on demand");
  int first = c.gets;
  CHECK(first >= SPACE_RECORDS && first < 2 * SPACE_RECORDS, "reading lazy.a read %d objects", first);
  c.gets = 0;
  CHECK(has_vertex(r, "lazy.a", "v8") == 0 && has_vertex(r, "lazy.a", "absent") == EXT_LEDGER_NOT_FOUND, "lazy.a again");
  CHECK(c.gets == 0, "a namespace read once is kept: %d objects read again", c.gets);

  /* Another handle writes to a namespace this one has read and to one it has not. */
  fill_space(w, "lazy.a", "w", 2);
  fill_space(w, "lazy.c", "w", 2);
  c.gets = 0;
  CHECK(has_vertex(r, "lazy.a", "w1") == 0, "a write to a namespace read already is replayed");
  CHECK(c.gets < 20, "catching up read %d objects", c.gets);
  CHECK(has_vertex(r, "lazy.c", "w1") == 0 && has_vertex(r, "lazy.c", "v299") == 0, "a namespace read after others wrote to it");
  char *snap = NULL;
  size_t n;
  rc = ext_ledger_store_snapshot(r, NULL, "lazy.c", &snap, &n);
  CHECK(rc == 0 && vertices_in(snap) == SPACE_RECORDS + 2, "lazy.c holds every record: %s", ext_ledger_code_name(rc));
  ext_ledger_free(snap);

  /* Registering again, and writing to a namespace not read yet, from a handle that has read none. */
  rc = ext_ledger_store_open_backend(NULL, &b, NULL, &r2);
  CHECK(rc == 0, "open a second reader: %s", ext_ledger_code_name(rc));
  if (rc) goto done;
  c.gets = 0;
  reg_space(r2, "lazy.b", "2", 2);
  CHECK(c.gets < 20, "registering again read %d objects", c.gets);
  fill_space(r2, "lazy.b", "r", 1);
  CHECK(has_vertex(w, "lazy.b", "r0") == 0 && has_vertex(w, "lazy.b", "v0") == 0, "the writer sees the second reader's write");
  CHECK(has_vertex(r2, "lazy.b", "v299") == 0, "the second reader kept lazy.b's records");
  CHECK(has_vertex(r, "lazy.b", "r0") == 0, "the first reader reads lazy.b after it changed");

  /* A namespace that cannot be read fails alone, and the next read starts over. */
  ext_ledger_store_close(r2);
  r2 = NULL;
  rc = ext_ledger_store_open_backend(NULL, &b, NULL, &r2);
  CHECK(rc == 0, "open a third reader: %s", ext_ledger_code_name(rc));
  if (rc) goto done;
  c.corrupt = 1;
  rc = has_vertex(r2, "lazy.c", "v0");
  CHECK(rc == EXT_LEDGER_IO, "a corrupt record is io: %s", ext_ledger_code_name(rc));
  c.corrupt = 0;
  CHECK(has_vertex(r2, "lazy.c", "v0") == 0 && has_vertex(r2, "lazy.a", "w0") == 0, "reads work again once the storage does");

done:
  ext_ledger_store_close(r2);
  ext_ledger_store_close(r);
  ext_ledger_store_close(w);
  c.inner.close(c.inner.user);
}

/* ---- collection ---- */

/* Writes vertex id with attribute n, so its earlier versions become garbage. */
static int put_n(ext_ledger_store *s, const char *id, int n, const char *drop) {
  char tx[512];
  int len = snprintf(tx, sizeof tx, "{\"namespace\":\"" NS "\",\"vertices\":[{\"attributes\":{\"n\":%d},\"id\":\"%s\",\"kind\":\"" NS "/item\"}]", n, id);
  if (drop) len += snprintf(tx + len, sizeof tx - (size_t)len, ",\"delete_vertices\":[{\"id\":\"%s\"}]", drop);
  snprintf(tx + len, sizeof tx - (size_t)len, "}");
  return ext_ledger_store_apply(s, NULL, tx, strlen(tx), NULL, NULL);
}

static int collect(ext_ledger_store *s, int64_t grace, uint64_t *removed, uint64_t *kept) {
  char *out = NULL;
  size_t n;
  int rc = ext_ledger_store_collect(s, NULL, grace, &out, &n);
  lj_value *v = rc ? NULL : lj_parse(out, n, NULL);
  *removed = v ? (uint64_t)lj_get(v, "removed")->u.number : 0;
  *kept = v ? (uint64_t)lj_get(v, "kept")->u.number : 0;
  CHECK(rc || (v && lj_get(v, "reachable")->u.number > 0), "collect answers what it found: %s", out ? out : "");
  lj_free(v);
  ext_ledger_free(out);
  return rc;
}

/* The retained changes after cursor after. */
static char *history(ext_ledger_store *s, uint64_t after) {
  char *out = NULL;
  size_t n;
  int rc = ext_ledger_store_changes(s, NULL, NS, after, 1000, &out, &n);
  CHECK(rc == 0, "changes: %s", ext_ledger_code_name(rc));
  return out;
}

static void same(char *want, char *got, const char *what) {
  CHECK(want && got && strcmp(want, got) == 0, "%s:\n  want %.200s\n  got  %.200s", what, want ? want : "", got ? got : "");
  ext_ledger_free(got);
}

static void collection(void) {
  ext_ledger_backend b;
  CHECK(ext_ledger_backend_memory(&b) == 0, "memory backend");
  ext_ledger_store_options o = {.max_changes = 5}; /* the floor moves, so old commits go too */
  ext_ledger_store *s, *idle;
  int rc = ext_ledger_store_open_backend(NULL, &b, &o, &s);
  CHECK(rc == 0, "open: %s", ext_ledger_code_name(rc));
  if (rc) return;
  reg(s);
  CHECK(put_n(s, "v", 0, NULL) == 0, "first apply");
  rc = ext_ledger_store_open_backend(NULL, &b, &o, &idle); /* sees cursor 1, then nothing until the end */
  CHECK(rc == 0, "open idle: %s", ext_ledger_code_name(rc));
  for (int i = 1; i <= 60; i++) {
    char id[16], drop[16];
    snprintf(id, sizeof id, "x%d", i);
    snprintf(drop, sizeof drop, "x%d", i - 1);
    CHECK(put_n(s, "v", i, i > 1 ? drop : NULL) == 0, "apply %d", i);
    CHECK(put_n(s, id, i, NULL) == 0, "apply %s", id);
  }
  char *snap = snapshot(s);
  const char *at = snap ? strstr(snap, "\"cursor\":") : NULL;
  uint64_t floor = at ? strtoull(at + 9, NULL, 10) - 5 : 0; /* max_changes keeps the last five */
  char *changes = history(s, floor);
  CHECK(changes && strstr(changes, "\"cursor\""), "the retained history is there to compare");

  uint64_t removed, kept;
  CHECK(collect(s, 3600 * 1000, &removed, &kept) == 0 && removed == 0 && kept > 0, "within the grace nothing goes: %llu removed, %llu kept",
        (unsigned long long)removed, (unsigned long long)kept);
  ll_sleep_ms(5); /* an object stored in the millisecond a collection begins counts as within any grace */
  CHECK(collect(s, 0, &removed, &kept) == 0 && removed > 0 && kept == 0, "without a grace the garbage goes: %llu removed, %llu kept",
        (unsigned long long)removed, (unsigned long long)kept);
  CHECK(collect(s, 0, &removed, &kept) == 0 && removed == 0, "a second collection finds nothing: %llu", (unsigned long long)removed);

  /* Nothing a reader needs went: a new store, the writer and a store left behind all read the same. */
  ext_ledger_store *fresh;
  rc = ext_ledger_store_open_backend(NULL, &b, &o, &fresh);
  CHECK(rc == 0, "open after collection: %s", ext_ledger_code_name(rc));
  if (!rc) {
    same(snap, snapshot(fresh), "a new store reads the snapshot");
    same(changes, history(fresh, floor), "a new store reads the retained history");
  }
  same(snap, snapshot(s), "the writer reads the snapshot");
  if (idle) same(snap, snapshot(idle), "a store whose last head was collected catches up");
  CHECK(put_n(s, "v", 100, NULL) == 0, "the writer goes on");
  if (idle) CHECK(put_n(idle, "late", 1, NULL) == 0, "so does the store left behind");
  if (!rc) {
    char *mine = snapshot(s);
    same(mine, snapshot(fresh), "and the new store sees both");
    ext_ledger_free(mine);
    ext_ledger_store_close(fresh);
  }
  ext_ledger_free(snap);
  ext_ledger_free(changes);

  /* Stores without objects do not collect. */
  ext_ledger_store *mem;
  if (!ext_ledger_store_open_memory(NULL, &mem)) {
    CHECK(ext_ledger_store_collect(mem, NULL, 0, NULL, NULL) == EXT_LEDGER_UNSUPPORTED, "a memory store does not collect");
    CHECK(ext_ledger_store_collect(mem, NULL, -1, NULL, NULL) == EXT_LEDGER_INVALID, "a negative grace is invalid");
    ext_ledger_store_close(mem);
  }
  ext_ledger_store_close(idle);
  ext_ledger_store_close(s);
  b.close(b.user);
}

static int stored_at(void *arg, const uint8_t hash[EXT_LEDGER_HASH_SIZE], int64_t stored) {
  (void)hash;
  *(int64_t *)arg = stored;
  return 0;
}

/* Storing an object that is there already marks it as stored now, so a
 * collection racing a writer that reuses an old object keeps it. */
static void stored_again(void) {
  ext_ledger_backend b;
  CHECK(ext_ledger_backend_memory(&b) == 0, "memory backend");
  const uint8_t hash[EXT_LEDGER_HASH_SIZE] = {1};
  int64_t first = 0, second = 0;
  CHECK(b.put(b.user, hash, (const uint8_t *)"x", 1) == 0, "put");
  b.each(b.user, stored_at, &first);
  ll_sleep_ms(20);
  CHECK(b.put(b.user, hash, (const uint8_t *)"x", 1) == 0, "put again");
  b.each(b.user, stored_at, &second);
  CHECK(first > 0 && second > first, "storing again refreshes the time: %lld then %lld", (long long)first, (long long)second);
  CHECK(b.remove(b.user, hash) == 0 && b.remove(b.user, hash) == 0, "remove, and remove what is absent");
  uint8_t *bytes;
  size_t len;
  CHECK(b.get(b.user, hash, &bytes, &len) == EXT_LEDGER_NOT_FOUND, "a removed object is not found");
  b.close(b.user);
}

/* Collection while other stores write: with a grace longer than any write
 * takes, it never removes what a racing writer is about to commit. */
enum { GRACE_MS = 1000, RACERS = 4, RACER_COMMITS = 40 };

typedef struct {
  ext_ledger_store *s;
  int index, rc;
} racer;


#ifdef _WIN32
static DWORD WINAPI race(LPVOID arg) {
#else
static void *race(void *arg) {
#endif
  racer *r = arg;
  for (int i = 0; i < RACER_COMMITS && !r->rc; i++) {
    char id[32];
    snprintf(id, sizeof id, "r%d-%d", r->index, i % 5); /* overwrite, making garbage as it goes */
    r->rc = put_n(r->s, id, i, NULL);
  }
  return 0;
}

static void racing_collection(void) {
  ext_ledger_backend b;
  CHECK(ext_ledger_backend_memory(&b) == 0, "memory backend");
  ext_ledger_store *s[RACERS], *collector;
  for (int i = 0; i < RACERS; i++)
    if (ext_ledger_store_open_backend(NULL, &b, NULL, &s[i])) return;
  if (ext_ledger_store_open_backend(NULL, &b, NULL, &collector)) return;
  reg(s[0]);
  for (int i = 0; i < 40; i++) CHECK(put_n(s[0], "old", i, NULL) == 0, "garbage %d", i);
  ll_sleep_ms(GRACE_MS + 100); /* the garbage is now older than the grace */

  racer rs[RACERS];
#ifdef _WIN32
  HANDLE th[RACERS];
  for (int i = 0; i < RACERS; i++) {
    rs[i] = (racer){s[i], i, 0};
    th[i] = CreateThread(NULL, 0, race, &rs[i], 0, NULL);
  }
#else
  pthread_t th[RACERS];
  for (int i = 0; i < RACERS; i++) {
    rs[i] = (racer){s[i], i, 0};
    pthread_create(&th[i], NULL, race, &rs[i]);
  }
#endif
  uint64_t removed = 0, total = 0, kept;
  int rounds = 0;
  for (; rounds < 20; rounds++) { /* collect over and over while they write */
    if (collect(collector, GRACE_MS, &removed, &kept)) break;
    total += removed;
  }
#ifdef _WIN32
  WaitForMultipleObjects(RACERS, th, TRUE, INFINITE);
  for (int i = 0; i < RACERS; i++) CloseHandle(th[i]);
#else
  for (int i = 0; i < RACERS; i++) pthread_join(th[i], NULL);
#endif
  for (int i = 0; i < RACERS; i++) CHECK(rs[i].rc == 0, "racer %d: %s", i, ext_ledger_code_name(rs[i].rc));
  CHECK(rounds == 20 && total > 0, "the collector removed the old garbage: %llu over %d rounds", (unsigned long long)total, rounds);
  collect(collector, GRACE_MS, &removed, &kept);

  ext_ledger_store *fresh;
  int rc = ext_ledger_store_open_backend(NULL, &b, NULL, &fresh);
  CHECK(rc == 0, "open after racing collection: %s", ext_ledger_code_name(rc));
  if (!rc) {
    char *want = snapshot(s[0]);
    CHECK(vertices_in(want) == 1 + RACERS * 5, "%zu vertices", vertices_in(want));
    same(want, snapshot(fresh), "every commit survived collection");
    char *changes = history(fresh, 0);
    ext_ledger_free(changes);
    ext_ledger_free(want);
    ext_ledger_store_close(fresh);
  }
  for (int i = 0; i < RACERS; i++) ext_ledger_store_close(s[i]);
  ext_ledger_store_close(collector);
  b.close(b.user);
}

/* The vectors of objects.json, computed apart from this implementation. */
typedef struct {
  ext_ledger_backend *b;
  int gets;
} counted_tree_get;

static int counted_get_from(void *arg, const char hash[65], lj_value **out) {
  counted_tree_get *cg = arg;
  cg->gets++;
  return get_from(cg->b, hash, out);
}

typedef struct {
  int added, changed, removed;
} diff_counts;

static int count_diff(void *arg, const ll_s *key, const char *from_hash, const char *to_hash) {
  (void)key;
  diff_counts *dc = arg;
  if (!from_hash && to_hash) dc->added++;
  else if (from_hash && !to_hash) dc->removed++;
  else if (from_hash && to_hash) dc->changed++;
  return 0;
}

static ll_tree *vector_map(int n) {
  ll_tree *t = ll_tree_new();
  for (int k = 0; k < n; k++) {
    char key[32], v[65];
    int kn = snprintf(key, sizeof key, "k%03d", k);
    ll_sha256_hex(key, (size_t)kn, v);
    ll_s ks = {key, (size_t)kn};
    ll_tree_set(t, &ks, v);
  }
  return t;
}

static void vectors(const char *path) {
  size_t len;
  char *text = read_file(path, &len);
  lj_value *doc = text ? lj_parse(text, len, NULL) : NULL;
  free(text);
  const lj_value *maps = lj_get(lj_get(doc, "vectors"), "maps");
  CHECK(maps && maps->type == LJ_ARRAY && maps->u.array.len > 0, "objects.json has map vectors: %s", path);
  ext_ledger_backend b;
  CHECK(ext_ledger_backend_memory(&b) == 0, "memory backend");
  for (size_t i = 0; maps && i < maps->u.array.len; i++) {
    const lj_value *m = maps->u.array.items[i];
    int n = (int)lj_get(m, "entries")->u.number;
    const char *want = lj_get(m, "root")->u.string.ptr;
    ll_tree *t = vector_map(n);
    char got[65];
    tree_root(t, &b, got);
    CHECK(strcmp(want, got) == 0, "the map of %d entries:\n  got  %s\n  want %s", n, got, want);
    ll_tree_free(t);
  }

  /* Diff vectors from objects.json. */
  const lj_value *diffs = lj_get(lj_get(doc, "vectors"), "diffs");
  CHECK(diffs && diffs->type == LJ_ARRAY && diffs->u.array.len > 0, "objects.json has diff vectors");
  for (size_t i = 0; diffs && i < diffs->u.array.len; i++) {
    const lj_value *d = diffs->u.array.items[i];
    const char *name = lj_get(d, "name")->u.string.ptr;
    int fn = (int)lj_get(d, "from_entries")->u.number;
    int tn = (int)lj_get(d, "to_entries")->u.number;
    int want_add = (int)lj_get(d, "added")->u.number;
    int want_chg = (int)lj_get(d, "changed")->u.number;
    int want_rem = (int)lj_get(d, "removed")->u.number;
    ll_tree *ft = vector_map(fn);
    ll_tree *tt = vector_map(tn);
    const lj_value *rem = lj_get(d, "remove");
    for (size_t j = 0; rem && rem->type == LJ_ARRAY && j < rem->u.array.len; j++) {
      const lj_str *s = &rem->u.array.items[j]->u.string;
      ll_s ks = {s->ptr, s->len};
      ll_tree_del(tt, &ks);
    }
    const lj_value *chg = lj_get(d, "change");
    for (size_t j = 0; chg && chg->type == LJ_ARRAY && j < chg->u.array.len; j++) {
      const lj_str *s = &chg->u.array.items[j]->u.string;
      char alt[65], buf[128];
      int n = snprintf(buf, sizeof buf, "changed:%.*s", (int)s->len, s->ptr);
      ll_sha256_hex(buf, (size_t)n, alt);
      ll_s ks = {s->ptr, s->len};
      ll_tree_set(tt, &ks, alt);
    }
    const lj_value *add = lj_get(d, "add");
    for (size_t j = 0; add && add->type == LJ_ARRAY && j < add->u.array.len; j++) {
      const lj_str *s = &add->u.array.items[j]->u.string;
      char val[65];
      ll_sha256_hex(s->ptr, s->len, val);
      ll_s ks = {s->ptr, s->len};
      ll_tree_set(tt, &ks, val);
    }
    char froot[65], troot[65];
    tree_root(ft, &b, froot);
    tree_root(tt, &b, troot);
    counted_tree_get cg = {&b, 0};
    diff_counts dc = {0};
    int rc = ll_tree_diff(froot, troot, counted_get_from, &cg, count_diff, &dc);
    CHECK(rc == 0, "diff vector %s: %s", name, ext_ledger_code_name(rc));
    CHECK(dc.added == want_add && dc.changed == want_chg && dc.removed == want_rem,
          "diff vector %s: got +%d ~%d -%d, want +%d ~%d -%d", name, dc.added, dc.changed, dc.removed, want_add, want_chg, want_rem);
    if (strcmp(name, "equal_branch") == 0) CHECK(cg.gets == 0, "equal_branch read %d nodes, want 0", cg.gets);
    if (strcmp(name, "branch_to_branch") == 0) CHECK(cg.gets < 25, "branch_to_branch read %d nodes for 3 changes in 3000 entries", cg.gets);
    ll_tree_free(ft);
    ll_tree_free(tt);
  }
  b.close(b.user);
  lj_free(doc);
}

/* ---- store diff ---- */

static void store_diff(void) {
  counter c = {0};
  CHECK(ext_ledger_backend_memory(&c.inner) == 0, "memory backend");
  ext_ledger_backend b = {.version = 1,
                          .user = &c,
                          .get = counter_get,
                          .release = counter_release,
                          .put = counter_put,
                          .ref_read = counter_ref_read,
                          .ref_cas = counter_ref_cas,
                          .changed = counter_changed};
  ext_ledger_store *s = NULL;
  CHECK(ext_ledger_store_open_backend(NULL, &b, NULL, &s) == 0, "open store");
  if (!s) return;

  /* Empty store: head is NOT_FOUND, diff(NULL, NULL) is empty. */
  char h0[65], h1[65], h2[65], h3[65];
  CHECK(ext_ledger_store_head(s, NULL, h0) == EXT_LEDGER_NOT_FOUND, "empty store has no head");
  char *out = NULL;
  size_t len = 0;
  CHECK(ext_ledger_store_diff(s, NULL, NULL, NULL, NULL, &out, &len) == 0, "diff empty to empty");
  CHECK(out && strcmp(out, "{\"from_cursor\":0,\"namespaces\":[],\"to_cursor\":0}") == 0, "empty diff: %s", out ? out : "");
  ext_ledger_free(out);

  /* Populate two namespaces, one large (500 records) and one small. */
  reg_space(s, "diff.big", "1", 1);
  fill_space(s, "diff.big", "v", 500);
  reg_space(s, "diff.small", "1", 1);
  fill_space(s, "diff.small", "s", 3);
  CHECK(ext_ledger_store_head(s, NULL, h1) == 0 && ll_tree_is_hash(h1, 64), "head h1");

  /* Equal commit diff reads 0 map nodes (only the 1 commit object). */
  c.gets = 0;
  CHECK(ext_ledger_store_diff(s, NULL, h1, h1, NULL, &out, &len) == 0, "diff h1 to h1");
  CHECK(c.gets == 1, "diff h1..h1 read %d objects, want 1", c.gets);
  CHECK(out && strstr(out, "\"namespaces\":[]"), "same commit diff has no namespaces: %s", out ? out : "");
  ext_ledger_free(out);

  /* Change 1 vertex in diff.big, delete 1 and add 1 + edge in diff.small. */
  const char *tx_big = "{\"namespace\":\"diff.big\",\"vertices\":[{\"attributes\":{\"v\":2},\"id\":\"v42\",\"kind\":\"diff.big/item\"}]}";
  CHECK(ext_ledger_store_apply(s, NULL, tx_big, strlen(tx_big), NULL, NULL) == 0, "update v42");
  CHECK(ext_ledger_store_head(s, NULL, h2) == 0, "head h2");

  /* Diff h1 -> h2: only 1 record changed in 500-record namespace, diff.small untouched. */
  c.gets = 0;
  CHECK(ext_ledger_store_diff(s, NULL, h1, h2, NULL, &out, &len) == 0, "diff h1..h2");
  CHECK(c.gets < 20, "1-record diff in 500-record graph read %d objects", c.gets);
  lj_value *dv = out ? lj_parse(out, len, NULL) : NULL;
  const lj_value *nss = dv ? lj_get(dv, "namespaces") : NULL;
  CHECK(nss && nss->type == LJ_ARRAY && nss->u.array.len == 1, "only 1 namespace changed: %s", out ? out : "");
  if (nss && nss->u.array.len == 1) {
    const lj_value *n0 = nss->u.array.items[0];
    const lj_value *vs = lj_get(n0, "vertices");
    CHECK(strcmp(lj_get(n0, "namespace")->u.string.ptr, "diff.big") == 0, "changed namespace is diff.big");
    CHECK(vs && vs->type == LJ_ARRAY && vs->u.array.len == 1, "1 vertex changed");
    CHECK(strcmp(lj_get(vs->u.array.items[0], "id")->u.string.ptr, "v42") == 0, "changed vertex is v42");
    CHECK(lj_get(n0, "schema") == NULL, "unchanged schema omitted");
  }
  lj_free(dv);
  ext_ledger_free(out);

  /* Schema-only change + deletion + edge in diff.small. */
  reg_space(s, "diff.small", "2", 2);
  const char *tx_small =
      "{\"namespace\":\"diff.small\",\"vertices\":[{\"id\":\"s3\",\"kind\":\"diff.small/other\"}],"
      "\"edges\":[{\"from\":\"s0\",\"id\":\"e1\",\"to\":\"s3\",\"type\":\"diff.small/link\"}],"
      "\"delete_vertices\":[{\"id\":\"s1\"}]}";
  CHECK(ext_ledger_store_apply(s, NULL, tx_small, strlen(tx_small), NULL, NULL) == 0, "update diff.small");
  CHECK(ext_ledger_store_head(s, NULL, h3) == 0, "head h3");

  /* Single-namespace filter diff(h1, NULL, "diff.small") ignores diff.big. */
  CHECK(ext_ledger_store_diff(s, NULL, h1, NULL, "diff.small", &out, &len) == 0, "filtered diff");
  dv = out ? lj_parse(out, len, NULL) : NULL;
  nss = dv ? lj_get(dv, "namespaces") : NULL;
  CHECK(nss && nss->type == LJ_ARRAY && nss->u.array.len == 1, "filtered diff has 1 namespace");
  if (nss && nss->u.array.len == 1) {
    const lj_value *n0 = nss->u.array.items[0];
    CHECK(strcmp(lj_get(n0, "namespace")->u.string.ptr, "diff.small") == 0, "filtered namespace");
    CHECK(lj_get(n0, "schema") != NULL, "updated schema included");
    CHECK(lj_get(n0, "vertices")->u.array.len == 1 && lj_get(n0, "edges")->u.array.len == 1, "added vertex and edge");
    CHECK(lj_get(n0, "deleted_vertices")->u.array.len == 1 &&
              strcmp(lj_get(n0, "deleted_vertices")->u.array.items[0]->u.string.ptr, "s1") == 0,
          "deleted vertex s1");
  }
  lj_free(dv);
  ext_ledger_free(out);

  /* Reverse diff h3 -> h1 works (s3 and e1 appear as deleted, s1 appears as added). */
  CHECK(ext_ledger_store_diff(s, NULL, h3, h1, "diff.small", &out, &len) == 0, "reverse diff");
  CHECK(out && strstr(out, "\"deleted_edges\":[\"e1\"]") && strstr(out, "\"deleted_vertices\":[\"s3\"]"), "reverse diff: %s",
        out ? out : "");
  ext_ledger_free(out);

  /* Error cases: invalid hash, unknown commit, memory store. */
  CHECK(ext_ledger_store_diff(s, NULL, "not-a-hash", NULL, NULL, &out, &len) == EXT_LEDGER_INVALID, "invalid from hash");
  CHECK(ext_ledger_store_diff(s, NULL, NULL, "not-a-hash", NULL, &out, &len) == EXT_LEDGER_INVALID, "invalid to hash");
  const char *absent = "0000000000000000000000000000000000000000000000000000000000000000";
  CHECK(ext_ledger_store_diff(s, NULL, absent, NULL, NULL, &out, &len) == EXT_LEDGER_NOT_FOUND, "missing commit is not_found");

  ext_ledger_store *mem = NULL;
  if (!ext_ledger_store_open_memory(NULL, &mem)) {
    CHECK(ext_ledger_store_head(mem, NULL, h0) == EXT_LEDGER_UNSUPPORTED, "head unsupported on memory store");
    CHECK(ext_ledger_store_diff(mem, NULL, NULL, NULL, NULL, &out, &len) == EXT_LEDGER_UNSUPPORTED, "diff unsupported on memory store");
    ext_ledger_store_close(mem);
  }
  ext_ledger_store_close(s);
  c.inner.close(c.inner.user);
}

/* ---- sync by hash ---- */

static int do_sync(ext_ledger_store *dst, const ext_ledger_backend *src, uint64_t *commits, uint64_t *copied, char head[65]) {
  char *out = NULL;
  size_t n = 0;
  int rc = ext_ledger_store_sync(dst, NULL, src, &out, &n);
  if (commits) *commits = 0;
  if (copied) *copied = 0;
  if (head) head[0] = 0;
  if (!rc && out) {
    lj_value *v = lj_parse(out, n, NULL);
    if (v) {
      if (commits && lj_get(v, "commits")) *commits = (uint64_t)lj_get(v, "commits")->u.number;
      if (copied && lj_get(v, "copied")) *copied = (uint64_t)lj_get(v, "copied")->u.number;
      if (head && lj_get(v, "head")) {
        memcpy(head, lj_get(v, "head")->u.string.ptr, 64);
        head[64] = 0;
      }
      lj_free(v);
    }
  }
  ext_ledger_free(out);
  return rc;
}

static void store_sync(void) {
  counter sc = {0};
  ext_ledger_backend dst_be;
  CHECK(ext_ledger_backend_memory(&sc.inner) == 0, "src memory backend");
  CHECK(ext_ledger_backend_memory(&dst_be) == 0, "dst memory backend");
  ext_ledger_backend src_be = {.version = 1,
                               .user = &sc,
                               .get = counter_get,
                               .release = counter_release,
                               .put = counter_put,
                               .ref_read = counter_ref_read,
                               .ref_cas = counter_ref_cas,
                               .changed = counter_changed};
  ext_ledger_store *src = NULL, *dst = NULL;
  CHECK(ext_ledger_store_open_backend(NULL, &src_be, NULL, &src) == 0, "open src");
  CHECK(ext_ledger_store_open_backend(NULL, &dst_be, NULL, &dst) == 0, "open dst");
  if (!src || !dst) return;

  /* 1. Sync both empty -> ok, 0 commits, 0 copied. */
  uint64_t commits = 99, copied = 99;
  char head[65], src_head[65], dst_head[65];
  CHECK(do_sync(dst, &src_be, &commits, &copied, head) == 0 && commits == 0 && copied == 0 && head[0] == 0,
        "empty sync: commits=%llu copied=%llu", (unsigned long long)commits, (unsigned long long)copied);

  /* 2. Populate src (two namespaces, 500 records each) and sync into empty dst. */
  reg_space(src, "sync.a", "1", 1);
  fill_space(src, "sync.a", "a", 500);
  reg_space(src, "sync.b", "1", 1);
  fill_space(src, "sync.b", "b", 500);
  CHECK(ext_ledger_store_head(src, NULL, src_head) == 0, "src head");

  CHECK(do_sync(dst, &src_be, &commits, &copied, head) == 0, "initial sync");
  CHECK(commits == 4 && copied > 1000 && strcmp(head, src_head) == 0, "initial sync: commits=%llu copied=%llu",
        (unsigned long long)commits, (unsigned long long)copied);
  CHECK(ext_ledger_store_head(dst, NULL, dst_head) == 0 && strcmp(dst_head, src_head) == 0, "dst head matches src");

  char *sa = NULL, *da = NULL;
  size_t sn, dn;
  CHECK(ext_ledger_store_snapshot(src, NULL, "sync.a", &sa, &sn) == 0 && ext_ledger_store_snapshot(dst, NULL, "sync.a", &da, &dn) == 0,
        "snapshots");
  CHECK(sa && da && strcmp(sa, da) == 0, "dst sync.a snapshot matches src");
  ext_ledger_free(sa);
  ext_ledger_free(da);

  /* 3. Sync again when already up to date -> 0 src->get calls, 0 commits, 0 copied. */
  sc.gets = 0;
  CHECK(do_sync(dst, &src_be, &commits, &copied, head) == 0 && commits == 0 && copied == 0 && sc.gets == 0,
        "up-to-date sync: commits=%llu copied=%llu gets=%d", (unsigned long long)commits, (unsigned long long)copied, sc.gets);

  /* 4. Incremental sync: 1 record updated in sync.a; sync.b untouched. */
  const char *tx1 = "{\"namespace\":\"sync.a\",\"vertices\":[{\"attributes\":{\"n\":9},\"id\":\"a12\",\"kind\":\"sync.a/item\"}]}";
  CHECK(ext_ledger_store_apply(src, NULL, tx1, strlen(tx1), NULL, NULL) == 0, "update a12");
  sc.gets = 0;
  CHECK(do_sync(dst, &src_be, &commits, &copied, head) == 0, "incremental sync");
  CHECK(commits == 1 && copied < 20 && sc.gets < 25, "incremental sync copied=%llu gets=%d", (unsigned long long)copied, sc.gets);
  CHECK(has_vertex(dst, "sync.a", "a12") == 0, "dst sees updated a12");

  /* 5. Schema-only commit (same cursor, new head) fast-forwards cleanly. */
  reg_space(src, "sync.a", "2", 2);
  CHECK(do_sync(dst, &src_be, &commits, &copied, head) == 0 && commits == 1, "schema-only sync: commits=%llu",
        (unsigned long long)commits);

  /* 6. Corrupt object from src is rejected with IO and dst's head does not move. */
  CHECK(ext_ledger_store_head(dst, NULL, dst_head) == 0, "dst head before corrupt");
  const char *tx2 = "{\"namespace\":\"sync.a\",\"vertices\":[{\"id\":\"corrupt-test\",\"kind\":\"sync.a/other\"}]}";
  CHECK(ext_ledger_store_apply(src, NULL, tx2, strlen(tx2), NULL, NULL) == 0, "src commit for corrupt test");
  sc.corrupt = 1;
  CHECK(do_sync(dst, &src_be, &commits, &copied, head) == EXT_LEDGER_IO, "corrupt object rejected with io");
  sc.corrupt = 0;
  char after_corrupt[65];
  CHECK(ext_ledger_store_head(dst, NULL, after_corrupt) == 0 && strcmp(after_corrupt, dst_head) == 0, "dst head unchanged on corrupt");
  /* Once src stops lying, sync succeeds. */
  CHECK(do_sync(dst, &src_be, &commits, &copied, head) == 0 && has_vertex(dst, "sync.a", "corrupt-test") == 0, "sync recovers");

  /* 7. Diverged heads: dst writes independently, src writes independently -> CHANGED. */
  const char *tx_dst = "{\"namespace\":\"sync.a\",\"vertices\":[{\"id\":\"dst-only\",\"kind\":\"sync.a/item\"}]}";
  const char *tx_src = "{\"namespace\":\"sync.a\",\"vertices\":[{\"id\":\"src-only\",\"kind\":\"sync.a/item\"}]}";
  CHECK(ext_ledger_store_apply(dst, NULL, tx_dst, strlen(tx_dst), NULL, NULL) == 0, "dst diverge commit");
  CHECK(ext_ledger_store_head(dst, NULL, dst_head) == 0, "dst diverged head");
  /* Also: src is now behind dst -> CHANGED. */
  CHECK(do_sync(dst, &src_be, NULL, NULL, NULL) == EXT_LEDGER_CHANGED, "src behind dst refused with changed");
  CHECK(ext_ledger_store_apply(src, NULL, tx_src, strlen(tx_src), NULL, NULL) == 0, "src diverge commit");
  CHECK(do_sync(dst, &src_be, NULL, NULL, NULL) == EXT_LEDGER_CHANGED, "diverged heads refused with changed");
  CHECK(ext_ledger_store_head(dst, NULL, after_corrupt) == 0 && strcmp(after_corrupt, dst_head) == 0, "dst head untouched after refusal");

  /* 8. Sync from a collected source with moved history floor. */
  ext_ledger_backend csrc_be, cdst_be, stale_be;
  CHECK(ext_ledger_backend_memory(&csrc_be) == 0 && ext_ledger_backend_memory(&cdst_be) == 0 && ext_ledger_backend_memory(&stale_be) == 0,
        "collected sync backends");
  ext_ledger_store_options opts = {.max_changes = 5};
  ext_ledger_store *csrc = NULL, *cdst = NULL, *stale = NULL;
  CHECK(ext_ledger_store_open_backend(NULL, &csrc_be, &opts, &csrc) == 0, "open csrc");
  CHECK(ext_ledger_store_open_backend(NULL, &cdst_be, &opts, &cdst) == 0, "open cdst");
  CHECK(ext_ledger_store_open_backend(NULL, &stale_be, &opts, &stale) == 0, "open stale");
  reg(csrc);
  CHECK(put_n(csrc, "v", 0, NULL) == 0, "csrc commit 1");
  CHECK(do_sync(stale, &csrc_be, NULL, NULL, NULL) == 0, "stale synced at cursor 1");
  for (int i = 1; i <= 20; i++) CHECK(put_n(csrc, "v", i, NULL) == 0, "csrc commit %d", i);
  ll_sleep_ms(5);
  uint64_t rem = 0, kept = 0;
  CHECK(collect(csrc, 0, &rem, &kept) == 0 && rem > 0, "csrc collected old commits");
  /* Empty cdst can sync from collected csrc (gets retained commits + current graph). */
  CHECK(do_sync(cdst, &csrc_be, &commits, &copied, head) == 0 && commits > 0, "sync empty dst from collected src");
  char *csnap = snapshot(csrc);
  same(csnap, snapshot(cdst), "collected sync snapshot matches");
  ext_ledger_free(csnap);
  /* Stale dst whose head was below csrc's collected floor cannot prove ancestry -> CHANGED. */
  CHECK(do_sync(stale, &csrc_be, NULL, NULL, NULL) == EXT_LEDGER_CHANGED, "stale dst below collected floor refused");

  /* 9. Sync while dst collects concurrently within the grace period: nothing synced is lost. */
  ext_ledger_store *collector = NULL;
  CHECK(ext_ledger_store_open_backend(NULL, &cdst_be, &opts, &collector) == 0, "open collector on cdst");
  if (collector) {
    for (int round = 0; round < 5; round++) {
      for (int i = 0; i < 4; i++) CHECK(put_n(csrc, "sync-race", round * 10 + i, NULL) == 0, "csrc race commit");
      CHECK(collect(collector, GRACE_MS, &rem, &kept) == 0, "collect dst during sync");
      CHECK(do_sync(cdst, &csrc_be, &commits, &copied, head) == 0 && commits > 0, "sync while collecting");
      CHECK(collect(collector, GRACE_MS, &rem, &kept) == 0, "collect dst after sync");
    }
    ext_ledger_store *verify = NULL;
    CHECK(ext_ledger_store_open_backend(NULL, &cdst_be, &opts, &verify) == 0, "reopen cdst after sync+collect");
    if (verify) {
      char *want = snapshot(csrc);
      same(want, snapshot(verify), "every synced commit survived collection");
      ext_ledger_free(want);
      ext_ledger_store_close(verify);
    }
    ext_ledger_store_close(collector);
  }

  /* 10. Unsupported on memory store; invalid src. */
  ext_ledger_store *mem = NULL;
  if (!ext_ledger_store_open_memory(NULL, &mem)) {
    CHECK(ext_ledger_store_sync(mem, NULL, &src_be, NULL, NULL) == EXT_LEDGER_UNSUPPORTED, "sync unsupported on memory store");
    ext_ledger_store_close(mem);
  }
  CHECK(ext_ledger_store_sync(dst, NULL, NULL, NULL, NULL) == EXT_LEDGER_INVALID, "null src is invalid");

  ext_ledger_store_close(stale);
  ext_ledger_store_close(cdst);
  ext_ledger_store_close(csrc);
  stale_be.close(stale_be.user);
  cdst_be.close(cdst_be.user);
  csrc_be.close(csrc_be.user);
  ext_ledger_store_close(dst);
  ext_ledger_store_close(src);
  dst_be.close(dst_be.user);
  sc.inner.close(sc.inner.user);
}

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: ledger_objects <lib/ledger/testdata/store/v1/objects.json>\n");
    return 2;
  }
  vectors(argv[1]);
  merkle_maps();
  sharing();
  checked();
  on_demand();
  stored_again();
  collection();
  racing_collection();
  store_diff();
  store_sync();
  if (failures) {
    fprintf(stderr, "%d failures\n", failures);
    return 1;
  }
  printf("ok: map and diff vectors, merkle maps, %d stores sharing a backend, checked objects, namespaces read on demand, collection, collection while writing, diff, sync\n", STORES);
  return 0;
}

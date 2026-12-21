/* The object layout (testdata/store/v1/objects.json) beyond the store cases:
 * the shape of a Merkle map depends only on its entries, stores that share a
 * backend lose no commit when they race, every object read is checked against
 * its hash, and a backend that breaks the contract is refused. The store cases
 * themselves run on this backend in fixtures.c. */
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
  ll_tree *small = fresh(10);
  tree_root(small, &b, want);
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
  ll_tree_free(small);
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
  ext_ledger_backend b = {EXT_LEDGER_BACKEND_VERSION, &l, liar_get, liar_release, liar_put, liar_ref_read, liar_ref_cas, NULL, NULL};
  ext_ledger_store *s;
  int rc = ext_ledger_store_open_backend(NULL, &b, NULL, &s);
  CHECK(rc == 0, "open without changed: %s", ext_ledger_code_name(rc));
  if (!rc) {
    reg(s);
    CHECK(put(s, "a", NULL) == 0, "apply");
    ext_ledger_store_close(s);
  }
  l.corrupt = 1;
  rc = ext_ledger_store_open_backend(NULL, &b, NULL, &s);
  CHECK(rc == EXT_LEDGER_IO, "an object that does not match its hash is io: %s", ext_ledger_code_name(rc));
  if (!rc) ext_ledger_store_close(s);

  ext_ledger_backend bad = b;
  bad.version = 2;
  CHECK(ext_ledger_store_open_backend(NULL, &bad, NULL, &s) == EXT_LEDGER_INVALID, "an unknown version is invalid");
  bad = b;
  bad.ref_cas = NULL;
  CHECK(ext_ledger_store_open_backend(NULL, &bad, NULL, &s) == EXT_LEDGER_INVALID, "a missing function is invalid");
  CHECK(ext_ledger_store_open_backend(NULL, NULL, NULL, &s) == EXT_LEDGER_INVALID, "no backend is invalid");
  l.inner.close(l.inner.user);
}

/* The vectors of objects.json, computed apart from this implementation. */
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
    ll_tree *t = ll_tree_new();
    for (int k = 0; k < n; k++) {
      char key[32], v[65];
      int kn = snprintf(key, sizeof key, "k%03d", k);
      ll_sha256_hex(key, (size_t)kn, v);
      ll_s ks = {key, (size_t)kn};
      ll_tree_set(t, &ks, v);
    }
    char got[65];
    tree_root(t, &b, got);
    CHECK(strcmp(want, got) == 0, "the map of %d entries:\n  got  %s\n  want %s", n, got, want);
    ll_tree_free(t);
  }
  b.close(b.user);
  lj_free(doc);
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
  if (failures) {
    fprintf(stderr, "%d failures\n", failures);
    return 1;
  }
  printf("ok: map vectors, merkle maps, %d stores sharing a backend, checked objects\n", STORES);
  return 0;
}

/* The Merkle map of the object layout (testdata/store/v1/objects.json): a
 * string-keyed map whose every node is an object named by its hash. A node
 * holding at most LL_TREE_LEAF_MAX entries is a leaf; a larger one branches
 * on the next hex digit of the SHA-256 of each key. The shape depends only on
 * the entries, so equal maps have equal root hashes. */
#include "ledger_internal.h"

#include <stdlib.h>
#include <string.h>

#define FANOUT 16
#define DEPTH_MAX 64 /* hex digits of a SHA-256: a node this deep stays a leaf */

struct ll_tree {
  int depth, leaf, dirty;
  size_t count;            /* entries under this node */
  ll_s *keys;              /* a leaf's entries, in byte order of key */
  char (*hashes)[65];
  size_t cap;
  ll_tree *child[FANOUT];  /* a branch's children; NULL where empty */
  char hash[65];           /* valid when not dirty */
};

static ll_tree *node_new(int depth) {
  ll_tree *t = calloc(1, sizeof *t);
  if (!t) return NULL;
  t->depth = depth;
  t->leaf = 1;
  t->dirty = 1;
  return t;
}

ll_tree *ll_tree_new(void) { return node_new(0); }

static void leaf_clear(ll_tree *t) {
  for (size_t i = 0; i < t->count; i++) ll_s_free(&t->keys[i]);
  free(t->keys);
  free(t->hashes);
  t->keys = NULL;
  t->hashes = NULL;
  t->cap = 0;
}

void ll_tree_free(ll_tree *t) {
  if (!t) return;
  if (t->leaf) leaf_clear(t);
  else
    for (int i = 0; i < FANOUT; i++) ll_tree_free(t->child[i]);
  free(t);
}

int ll_tree_is_hash(const char *s, size_t n) {
  if (n != 64) return 0;
  for (size_t i = 0; i < n; i++)
    if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
  return 1;
}

static int nibble(const char digest[65], int depth) {
  char c = digest[depth];
  return c <= '9' ? c - '0' : c - 'a' + 10;
}

/* The position of key in a leaf; 1 when it is there. */
static int leaf_find(const ll_tree *t, const ll_s *key, size_t *pos) {
  size_t lo = 0, hi = t->count;
  while (lo < hi) {
    size_t mid = lo + (hi - lo) / 2;
    int c = ll_s_cmp(&t->keys[mid], key);
    if (c == 0) {
      *pos = mid;
      return 1;
    }
    if (c < 0) lo = mid + 1;
    else hi = mid;
  }
  *pos = lo;
  return 0;
}

static int leaf_reserve(ll_tree *t, size_t n) {
  if (n <= t->cap) return 0;
  size_t cap = t->cap ? t->cap * 2 : 8;
  while (cap < n) cap *= 2;
  ll_s *keys = realloc(t->keys, cap * sizeof *keys);
  if (!keys) return EXT_LEDGER_IO;
  t->keys = keys;
  char(*hashes)[65] = realloc(t->hashes, cap * sizeof *hashes);
  if (!hashes) return EXT_LEDGER_IO;
  t->hashes = hashes;
  t->cap = cap;
  return 0;
}

/* Inserts at pos, taking ownership of key. */
static int leaf_insert(ll_tree *t, size_t pos, ll_s *key, const char hash[65]) {
  if (leaf_reserve(t, t->count + 1)) return EXT_LEDGER_IO;
  memmove(t->keys + pos + 1, t->keys + pos, (t->count - pos) * sizeof *t->keys);
  memmove(t->hashes + pos + 1, t->hashes + pos, (t->count - pos) * sizeof *t->hashes);
  t->keys[pos] = *key;
  memcpy(t->hashes[pos], hash, 65);
  t->count++;
  return 0;
}

/* Moves a leaf's entries, already in key order, into children by the digit at its depth. */
static int split(ll_tree *t) {
  ll_tree *child[FANOUT] = {0};
  int rc = 0;
  for (size_t i = 0; !rc && i < t->count; i++) {
    char digest[65];
    ll_sha256_hex(LL_S(t->keys[i]), t->keys[i].n, digest);
    int d = nibble(digest, t->depth);
    if (!child[d] && !(child[d] = node_new(t->depth + 1))) rc = EXT_LEDGER_IO;
    if (!rc) rc = leaf_reserve(child[d], child[d]->count + 1);
    if (!rc) {
      ll_tree *c = child[d];
      c->keys[c->count] = t->keys[i];
      memcpy(c->hashes[c->count], t->hashes[i], 65);
      c->count++;
      t->keys[i] = (ll_s){0};
    }
  }
  for (int d = 0; !rc && d < FANOUT; d++)
    if (child[d] && child[d]->count > LL_TREE_LEAF_MAX && child[d]->depth < DEPTH_MAX) rc = split(child[d]);
  if (rc) { /* entries already moved are lost: the caller discards the tree */
    for (int d = 0; d < FANOUT; d++) ll_tree_free(child[d]);
    return EXT_LEDGER_IO;
  }
  free(t->keys);
  free(t->hashes);
  t->keys = NULL;
  t->hashes = NULL;
  t->cap = 0;
  t->leaf = 0;
  memcpy(t->child, child, sizeof child);
  return 0;
}

static int set(ll_tree *t, const ll_s *key, const char digest[65], const char hash[65]) {
  t->dirty = 1;
  if (t->leaf) {
    size_t pos;
    if (leaf_find(t, key, &pos)) {
      memcpy(t->hashes[pos], hash, 65);
      return 0;
    }
    ll_s copy;
    if (ll_s_set(&copy, LL_S(*key), key->n)) return EXT_LEDGER_IO;
    if (leaf_insert(t, pos, &copy, hash)) {
      ll_s_free(&copy);
      return EXT_LEDGER_IO;
    }
    if (t->count > LL_TREE_LEAF_MAX && t->depth < DEPTH_MAX) return split(t);
    return 0;
  }
  int d = nibble(digest, t->depth);
  if (!t->child[d] && !(t->child[d] = node_new(t->depth + 1))) return EXT_LEDGER_IO;
  size_t before = t->child[d]->count;
  int rc = set(t->child[d], key, digest, hash);
  t->count += t->child[d]->count - before;
  return rc;
}

int ll_tree_set(ll_tree *t, const ll_s *key, const char hash[65]) {
  char digest[65];
  ll_sha256_hex(LL_S(*key), key->n, digest);
  return set(t, key, digest, hash);
}

typedef struct {
  ll_s key;
  char hash[65];
} entry;

static void collect(ll_tree *t, entry *into, size_t *n) {
  if (t->leaf) {
    for (size_t i = 0; i < t->count; i++) {
      into[*n].key = t->keys[i];
      memcpy(into[*n].hash, t->hashes[i], 65);
      (*n)++;
      t->keys[i] = (ll_s){0};
    }
    t->count = 0;
    return;
  }
  for (int d = 0; d < FANOUT; d++)
    if (t->child[d]) collect(t->child[d], into, n);
}

static int entry_cmp(const void *a, const void *b) { return ll_s_cmp(&((const entry *)a)->key, &((const entry *)b)->key); }

/* Turns a branch holding few enough entries back into a leaf. On failure the
 * branch is left as it was. */
static int collapse(ll_tree *t) {
  size_t want = t->count ? t->count : 1;
  entry *all = malloc(want * sizeof *all);
  ll_s *keys = malloc(want * sizeof *keys);
  char(*hashes)[65] = malloc(want * sizeof *hashes);
  if (!all || !keys || !hashes) {
    free(all);
    free(keys);
    free(hashes);
    return EXT_LEDGER_IO;
  }
  size_t n = 0;
  for (int d = 0; d < FANOUT; d++)
    if (t->child[d]) {
      collect(t->child[d], all, &n);
      ll_tree_free(t->child[d]);
      t->child[d] = NULL;
    }
  qsort(all, n, sizeof *all, entry_cmp);
  for (size_t i = 0; i < n; i++) {
    keys[i] = all[i].key;
    memcpy(hashes[i], all[i].hash, 65);
  }
  free(all);
  t->keys = keys;
  t->hashes = hashes;
  t->cap = want;
  t->count = n;
  t->leaf = 1;
  return 0;
}

/* 1 when key was removed. */
static int del(ll_tree *t, const ll_s *key, const char digest[65], int *rc) {
  if (t->leaf) {
    size_t pos;
    if (!leaf_find(t, key, &pos)) return 0;
    ll_s_free(&t->keys[pos]);
    memmove(t->keys + pos, t->keys + pos + 1, (t->count - pos - 1) * sizeof *t->keys);
    memmove(t->hashes + pos, t->hashes + pos + 1, (t->count - pos - 1) * sizeof *t->hashes);
    t->count--;
    t->dirty = 1;
    return 1;
  }
  int d = nibble(digest, t->depth);
  if (!t->child[d] || !del(t->child[d], key, digest, rc)) return 0;
  t->count--;
  t->dirty = 1;
  if (!t->child[d]->count) {
    ll_tree_free(t->child[d]);
    t->child[d] = NULL;
  }
  if (t->count <= LL_TREE_LEAF_MAX) *rc = collapse(t);
  return 1;
}

int ll_tree_del(ll_tree *t, const ll_s *key) {
  char digest[65];
  ll_sha256_hex(LL_S(*key), key->n, digest);
  int rc = 0;
  del(t, key, digest, &rc);
  return rc;
}

const char *ll_tree_find(const ll_tree *t, const ll_s *key) {
  char digest[65];
  ll_sha256_hex(LL_S(*key), key->n, digest);
  while (!t->leaf) {
    t = t->child[nibble(digest, t->depth)];
    if (!t) return NULL;
  }
  size_t pos;
  return leaf_find(t, key, &pos) ? t->hashes[pos] : NULL;
}

size_t ll_tree_count(const ll_tree *t) { return t->count; }

int ll_tree_write(ll_tree *t, ll_put_fn put, void *arg, char out[65]) {
  if (!t->dirty) {
    memcpy(out, t->hash, 65);
    return 0;
  }
  lj_buf b = {0};
  int rc = 0;
  if (t->leaf) {
    lj_buf_puts(&b, "{\"entries\":[");
    for (size_t i = 0; i < t->count; i++) {
      if (i) lj_buf_putc(&b, ',');
      lj_buf_putc(&b, '[');
      lj_write_string(&b, LL_S(t->keys[i]), t->keys[i].n);
      lj_buf_putc(&b, ',');
      lj_write_string(&b, t->hashes[i], 64);
      lj_buf_putc(&b, ']');
    }
    lj_buf_puts(&b, "]}");
  } else {
    static const char digits[] = "0123456789abcdef";
    lj_buf_puts(&b, "{\"children\":{");
    int first = 1;
    for (int d = 0; !rc && d < FANOUT; d++) {
      if (!t->child[d]) continue;
      char h[65];
      if ((rc = ll_tree_write(t->child[d], put, arg, h))) break;
      if (!first) lj_buf_putc(&b, ',');
      first = 0;
      lj_write_string(&b, &digits[d], 1);
      lj_buf_putc(&b, ':');
      lj_write_string(&b, h, 64);
    }
    lj_buf_puts(&b, "}}");
  }
  if (!rc) rc = b.oom ? EXT_LEDGER_IO : put(arg, &b, t->hash);
  lj_buf_free(&b);
  if (rc) return rc;
  t->dirty = 0;
  memcpy(out, t->hash, 65);
  return 0;
}

static int read_node(const char hash[65], int depth, ll_get_fn get, void *arg, ll_tree **out) {
  lj_value *v;
  int rc = get(arg, hash, &v);
  if (rc) return rc;
  ll_tree *t = node_new(depth);
  if (!t) {
    lj_free(v);
    return EXT_LEDGER_IO;
  }
  const lj_value *entries = lj_get(v, "entries"), *children = lj_get(v, "children");
  if (entries && entries->type == LJ_ARRAY && !children) {
    size_t n = entries->u.array.len;
    if ((n > LL_TREE_LEAF_MAX && depth < DEPTH_MAX) || (n == 0 && depth > 0)) rc = EXT_LEDGER_IO;
    if (!rc) rc = leaf_reserve(t, n ? n : 1);
    for (size_t i = 0; !rc && i < n; i++) {
      const lj_value *e = entries->u.array.items[i];
      if (e->type != LJ_ARRAY || e->u.array.len != 2 || e->u.array.items[0]->type != LJ_STRING || e->u.array.items[1]->type != LJ_STRING ||
          !ll_tree_is_hash(e->u.array.items[1]->u.string.ptr, e->u.array.items[1]->u.string.len)) {
        rc = EXT_LEDGER_IO;
        break;
      }
      const lj_str *k = &e->u.array.items[0]->u.string;
      ll_s key = {k->ptr, k->len};
      if (i && ll_s_cmp(&t->keys[i - 1], &key) >= 0) { /* entries are strictly in key order */
        rc = EXT_LEDGER_IO;
        break;
      }
      if (ll_s_set(&t->keys[i], k->ptr, k->len)) {
        rc = EXT_LEDGER_IO;
        break;
      }
      memcpy(t->hashes[i], e->u.array.items[1]->u.string.ptr, 64);
      t->hashes[i][64] = 0;
      t->count++;
    }
  } else if (children && children->type == LJ_OBJECT && !entries && depth < DEPTH_MAX) {
    t->leaf = 0;
    for (size_t i = 0; !rc && i < children->u.object.len; i++) {
      const lj_member *m = &children->u.object.members[i];
      int d = m->key.len == 1 ? (m->key.ptr[0] >= '0' && m->key.ptr[0] <= '9' ? m->key.ptr[0] - '0' : m->key.ptr[0] >= 'a' && m->key.ptr[0] <= 'f' ? m->key.ptr[0] - 'a' + 10 : -1) : -1;
      if (d < 0 || t->child[d] || m->value->type != LJ_STRING || !ll_tree_is_hash(m->value->u.string.ptr, m->value->u.string.len)) {
        rc = EXT_LEDGER_IO;
        break;
      }
      char h[65];
      memcpy(h, m->value->u.string.ptr, 64);
      h[64] = 0;
      if (!(rc = read_node(h, depth + 1, get, arg, &t->child[d]))) t->count += t->child[d]->count;
    }
    if (!rc && t->count <= LL_TREE_LEAF_MAX) rc = EXT_LEDGER_IO; /* not the canonical shape */
  } else {
    rc = EXT_LEDGER_IO;
  }
  lj_free(v);
  if (rc) {
    ll_tree_free(t);
    return rc;
  }
  memcpy(t->hash, hash, 65);
  t->dirty = 0;
  *out = t;
  return 0;
}

int ll_tree_read(const char hash[65], ll_get_fn get, void *arg, ll_tree **out) { return read_node(hash, 0, get, arg, out); }

int ll_tree_each(const ll_tree *t, int (*fn)(void *arg, const ll_s *key, const char hash[65]), void *arg) {
  if (t->leaf) {
    for (size_t i = 0; i < t->count; i++) {
      int rc = fn(arg, &t->keys[i], t->hashes[i]);
      if (rc) return rc;
    }
    return 0;
  }
  for (int d = 0; d < FANOUT; d++)
    if (t->child[d]) {
      int rc = ll_tree_each(t->child[d], fn, arg);
      if (rc) return rc;
    }
  return 0;
}

int ll_tree_each_node(const ll_tree *t, int (*fn)(void *arg, const char hash[65]), void *arg) {
  if (t->dirty) return EXT_LEDGER_IO; /* only a written or read map names its nodes */
  int rc = fn(arg, t->hash);
  if (rc || t->leaf) return rc;
  for (int d = 0; d < FANOUT; d++)
    if (t->child[d] && (rc = ll_tree_each_node(t->child[d], fn, arg))) return rc;
  return 0;
}

/* ---- on-demand lookup and Merkle diff over stored nodes ---- */

typedef struct {
  int leaf;
  size_t count;
  ll_s *keys;
  char (*hashes)[65];
  char child[FANOUT][65];
  int has_child[FANOUT];
} raw_node;

static void raw_node_free(raw_node *rn) {
  if (!rn) return;
  for (size_t i = 0; i < rn->count; i++) ll_s_free(&rn->keys[i]);
  free(rn->keys);
  free(rn->hashes);
  memset(rn, 0, sizeof *rn);
}

static int parse_raw_node(const char hash[65], int depth, ll_get_fn get, void *arg, raw_node *rn) {
  memset(rn, 0, sizeof *rn);
  lj_value *v;
  int rc = get(arg, hash, &v);
  if (rc) return rc;
  const lj_value *entries = lj_get(v, "entries"), *children = lj_get(v, "children");
  if (entries && entries->type == LJ_ARRAY && !children) {
    rn->leaf = 1;
    size_t n = entries->u.array.len;
    if ((n > LL_TREE_LEAF_MAX && depth < DEPTH_MAX) || (n == 0 && depth > 0)) rc = EXT_LEDGER_IO;
    if (!rc && n) {
      rn->keys = calloc(n, sizeof *rn->keys);
      rn->hashes = malloc(n * sizeof *rn->hashes);
      if (!rn->keys || !rn->hashes) rc = EXT_LEDGER_IO;
    }
    for (size_t i = 0; !rc && i < n; i++) {
      const lj_value *e = entries->u.array.items[i];
      if (e->type != LJ_ARRAY || e->u.array.len != 2 || e->u.array.items[0]->type != LJ_STRING || e->u.array.items[1]->type != LJ_STRING ||
          !ll_tree_is_hash(e->u.array.items[1]->u.string.ptr, e->u.array.items[1]->u.string.len)) {
        rc = EXT_LEDGER_IO;
        break;
      }
      const lj_str *k = &e->u.array.items[0]->u.string;
      ll_s key = {k->ptr, k->len};
      if (i && ll_s_cmp(&rn->keys[i - 1], &key) >= 0) {
        rc = EXT_LEDGER_IO;
        break;
      }
      if (ll_s_set(&rn->keys[i], k->ptr, k->len)) {
        rc = EXT_LEDGER_IO;
        break;
      }
      memcpy(rn->hashes[i], e->u.array.items[1]->u.string.ptr, 64);
      rn->hashes[i][64] = 0;
      rn->count++;
    }
  } else if (children && children->type == LJ_OBJECT && !entries && depth < DEPTH_MAX) {
    rn->leaf = 0;
    size_t nchildren = 0;
    for (size_t i = 0; !rc && i < children->u.object.len; i++) {
      const lj_member *m = &children->u.object.members[i];
      int d = m->key.len == 1 ? (m->key.ptr[0] >= '0' && m->key.ptr[0] <= '9' ? m->key.ptr[0] - '0' : m->key.ptr[0] >= 'a' && m->key.ptr[0] <= 'f' ? m->key.ptr[0] - 'a' + 10 : -1) : -1;
      if (d < 0 || rn->has_child[d] || m->value->type != LJ_STRING || !ll_tree_is_hash(m->value->u.string.ptr, m->value->u.string.len)) {
        rc = EXT_LEDGER_IO;
        break;
      }
      memcpy(rn->child[d], m->value->u.string.ptr, 64);
      rn->child[d][64] = 0;
      rn->has_child[d] = 1;
      nchildren++;
    }
    if (!rc && nchildren == 0) rc = EXT_LEDGER_IO;
  } else {
    rc = EXT_LEDGER_IO;
  }
  lj_free(v);
  if (rc) raw_node_free(rn);
  return rc;
}

int ll_tree_lookup(const char root[65], const ll_s *key, ll_get_fn get, void *arg, char out[65], int *found) {
  *found = 0;
  char digest[65], cur[65];
  ll_sha256_hex(LL_S(*key), key->n, digest);
  memcpy(cur, root, 65);
  for (int depth = 0;; depth++) {
    raw_node rn;
    int rc = parse_raw_node(cur, depth, get, arg, &rn);
    if (rc) return rc;
    if (rn.leaf) {
      size_t lo = 0, hi = rn.count;
      while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = ll_s_cmp(&rn.keys[mid], key);
        if (c == 0) {
          memcpy(out, rn.hashes[mid], 65);
          *found = 1;
          break;
        }
        if (c < 0) lo = mid + 1;
        else hi = mid;
      }
      raw_node_free(&rn);
      return 0;
    }
    int d = nibble(digest, depth);
    if (!rn.has_child[d]) {
      raw_node_free(&rn);
      return 0;
    }
    memcpy(cur, rn.child[d], 65);
    raw_node_free(&rn);
  }
}

static int emit_subtree(const char hash[65], int depth, int is_to, ll_get_fn get, void *arg, ll_diff_fn fn, void *fn_arg) {
  raw_node rn;
  int rc = parse_raw_node(hash, depth, get, arg, &rn);
  if (rc) return rc;
  if (rn.leaf) {
    for (size_t i = 0; !rc && i < rn.count; i++) rc = fn(fn_arg, &rn.keys[i], is_to ? NULL : rn.hashes[i], is_to ? rn.hashes[i] : NULL);
  } else {
    for (int d = 0; !rc && d < FANOUT; d++)
      if (rn.has_child[d]) rc = emit_subtree(rn.child[d], depth + 1, is_to, get, arg, fn, fn_arg);
  }
  raw_node_free(&rn);
  return rc;
}

static int diff_entries(const ll_s *ka, char (*ha)[65], size_t na, const ll_s *kb, char (*hb)[65], size_t nb, ll_diff_fn fn, void *fn_arg) {
  size_t ia = 0, ib = 0;
  int rc = 0;
  while (!rc && ia < na && ib < nb) {
    int c = ll_s_cmp(&ka[ia], &kb[ib]);
    if (c < 0) {
      rc = fn(fn_arg, &ka[ia], ha[ia], NULL);
      ia++;
    } else if (c > 0) {
      rc = fn(fn_arg, &kb[ib], NULL, hb[ib]);
      ib++;
    } else {
      if (memcmp(ha[ia], hb[ib], 64) != 0) rc = fn(fn_arg, &ka[ia], ha[ia], hb[ib]);
      ia++;
      ib++;
    }
  }
  while (!rc && ia < na) {
    rc = fn(fn_arg, &ka[ia], ha[ia], NULL);
    ia++;
  }
  while (!rc && ib < nb) {
    rc = fn(fn_arg, &kb[ib], NULL, hb[ib]);
    ib++;
  }
  return rc;
}

static int diff_entries_vs_node(const ll_s *keys, char (*hashes)[65], size_t n, int entries_are_to, const char node_hash[65], int depth,
                                ll_get_fn get, void *arg, ll_diff_fn fn, void *fn_arg);

static int diff_entries_vs_branch(const ll_s *keys, char (*hashes)[65], size_t n, int entries_are_to, const raw_node *branch, int depth,
                                  ll_get_fn get, void *arg, ll_diff_fn fn, void *fn_arg) {
  /* A leaf partitioned against a branch is at depth < DEPTH_MAX, so n <= LL_TREE_LEAF_MAX. */
  if (n > LL_TREE_LEAF_MAX) return EXT_LEDGER_IO;
  uint8_t digits[LL_TREE_LEAF_MAX];
  for (size_t i = 0; i < n; i++) {
    char digest[65];
    ll_sha256_hex(LL_S(keys[i]), keys[i].n, digest);
    digits[i] = (uint8_t)nibble(digest, depth);
  }
  ll_s bkeys[LL_TREE_LEAF_MAX];
  char bhashes[LL_TREE_LEAF_MAX][65];
  int rc = 0;
  for (int d = 0; !rc && d < FANOUT; d++) {
    size_t bcnt = 0;
    for (size_t i = 0; i < n; i++) {
      if (digits[i] == d) {
        bkeys[bcnt] = keys[i];
        memcpy(bhashes[bcnt], hashes[i], 65);
        bcnt++;
      }
    }
    if (bcnt == 0 && !branch->has_child[d]) continue;
    if (bcnt == 0) {
      rc = emit_subtree(branch->child[d], depth + 1, !entries_are_to, get, arg, fn, fn_arg);
    } else if (!branch->has_child[d]) {
      for (size_t i = 0; !rc && i < bcnt; i++)
        rc = fn(fn_arg, &bkeys[i], entries_are_to ? NULL : bhashes[i], entries_are_to ? bhashes[i] : NULL);
    } else {
      rc = diff_entries_vs_node(bkeys, bhashes, bcnt, entries_are_to, branch->child[d], depth + 1, get, arg, fn, fn_arg);
    }
  }
  return rc;
}

static int diff_entries_vs_node(const ll_s *keys, char (*hashes)[65], size_t n, int entries_are_to, const char node_hash[65], int depth,
                                ll_get_fn get, void *arg, ll_diff_fn fn, void *fn_arg) {
  raw_node rn;
  int rc = parse_raw_node(node_hash, depth, get, arg, &rn);
  if (rc) return rc;
  if (rn.leaf) {
    if (entries_are_to) rc = diff_entries(rn.keys, rn.hashes, rn.count, keys, hashes, n, fn, fn_arg);
    else rc = diff_entries(keys, hashes, n, rn.keys, rn.hashes, rn.count, fn, fn_arg);
  } else {
    rc = diff_entries_vs_branch(keys, hashes, n, entries_are_to, &rn, depth, get, arg, fn, fn_arg);
  }
  raw_node_free(&rn);
  return rc;
}

static int diff_hashes(const char *a, const char *b, int depth, ll_get_fn get, void *arg, ll_diff_fn fn, void *fn_arg) {
  if (!a && !b) return 0;
  if (a && b && memcmp(a, b, 64) == 0) return 0;
  if (!a) return emit_subtree(b, depth, 1, get, arg, fn, fn_arg);
  if (!b) return emit_subtree(a, depth, 0, get, arg, fn, fn_arg);
  raw_node ra, rb;
  int rc = parse_raw_node(a, depth, get, arg, &ra);
  if (rc) return rc;
  rc = parse_raw_node(b, depth, get, arg, &rb);
  if (rc) {
    raw_node_free(&ra);
    return rc;
  }
  if (ra.leaf && rb.leaf) {
    rc = diff_entries(ra.keys, ra.hashes, ra.count, rb.keys, rb.hashes, rb.count, fn, fn_arg);
  } else if (!ra.leaf && !rb.leaf) {
    for (int d = 0; !rc && d < FANOUT; d++)
      rc = diff_hashes(ra.has_child[d] ? ra.child[d] : NULL, rb.has_child[d] ? rb.child[d] : NULL, depth + 1, get, arg, fn, fn_arg);
  } else if (ra.leaf) {
    rc = diff_entries_vs_branch(ra.keys, ra.hashes, ra.count, 0, &rb, depth, get, arg, fn, fn_arg);
  } else {
    rc = diff_entries_vs_branch(rb.keys, rb.hashes, rb.count, 1, &ra, depth, get, arg, fn, fn_arg);
  }
  raw_node_free(&ra);
  raw_node_free(&rb);
  return rc;
}

int ll_tree_diff(const char *from_root, const char *to_root, ll_get_fn get, void *arg, ll_diff_fn fn, void *fn_arg) {
  return diff_hashes(from_root, to_root, 0, get, arg, fn, fn_arg);
}

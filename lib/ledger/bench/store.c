/* Store benchmark: the v1 file backend against the object layout
 * (docs/adr-ledger-object-store.md, step 2).
 *
 * Backends measured:
 *   memory          ext_ledger_store_open_memory: the graph rules alone, nothing persisted
 *   objects/memory  the object layout over ext_ledger_backend_memory: what the layout costs
 *                   in hashing and serialising, without I/O
 *   file            the v1 file backend: one framed log line and one sync per commit
 *   objects/loose   the object layout over a prototype directory backend, one file per
 *                   object, every new object synced before the head moves
 *   objects/pack    the object layout over a prototype append-only pack, the head written
 *                   into the same file: one sync per commit, like file
 *
 * The two directory backends are prototypes for step 3, single-process only: their head
 * lives in this process, so they show what a layout costs, not how one shares a directory.
 *
 * Usage: ledger_bench <scratch directory> [results.jsonl] [repetitions] [backends] [records]
 * backends is a comma-separated list of the names above, all of them when absent or empty;
 * records a comma-separated list of store sizes, 1000,20000 when absent. */
#include "ext_ledger.h"
#include "ledger_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#endif

#define NS "bench.example"

static double now_us(void) {
#ifdef _WIN32
  LARGE_INTEGER f, c;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&c);
  return (double)c.QuadPart * 1e6 / (double)f.QuadPart;
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec / 1e3;
#endif
}

static void die(const char *what, int rc) {
  fprintf(stderr, "ledger_bench: %s: %s\n", what, ext_ledger_code_name(rc));
  exit(1);
}

static void hex_of(const uint8_t raw[EXT_LEDGER_HASH_SIZE], char hex[65]) {
  static const char digits[] = "0123456789abcdef";
  for (int i = 0; i < EXT_LEDGER_HASH_SIZE; i++) {
    hex[2 * i] = digits[raw[i] >> 4];
    hex[2 * i + 1] = digits[raw[i] & 15];
  }
  hex[64] = 0;
}

/* ---- a counting wrapper: what the layout asks a backend to store ---- */

typedef struct {
  ext_ledger_backend inner;
  uint64_t puts, put_bytes;
} counter;

static int c_get(void *u, const uint8_t h[EXT_LEDGER_HASH_SIZE], uint8_t **b, size_t *n) {
  counter *c = u;
  return c->inner.get(c->inner.user, h, b, n);
}
static void c_release(void *u, uint8_t *b) {
  counter *c = u;
  c->inner.release(c->inner.user, b);
}
static int c_put(void *u, const uint8_t h[EXT_LEDGER_HASH_SIZE], const uint8_t *b, size_t n) {
  counter *c = u;
  c->puts++;
  c->put_bytes += n;
  return c->inner.put(c->inner.user, h, b, n);
}
static int c_ref_read(void *u, const char *name, uint8_t out[EXT_LEDGER_HASH_SIZE]) {
  counter *c = u;
  return c->inner.ref_read(c->inner.user, name, out);
}
static int c_ref_cas(void *u, const char *name, const uint8_t *e, const uint8_t d[EXT_LEDGER_HASH_SIZE]) {
  counter *c = u;
  return c->inner.ref_cas(c->inner.user, name, e, d);
}
static int c_changed(void *u, uint64_t *t) {
  counter *c = u;
  return c->inner.changed ? c->inner.changed(c->inner.user, t) : (*t = 0, 0);
}

static ext_ledger_backend counted(counter *c) {
  ext_ledger_backend b = {.version = 1, .user = c, .get = c_get, .release = c_release, .put = c_put, .ref_read = c_ref_read, .ref_cas = c_ref_cas,
                          .changed = c->inner.changed ? c_changed : NULL};
  return b;
}

/* ---- prototype: one file per object ---- */

typedef struct {
  char dir[1024];
  char **pending; /* objects written since the head last moved, to sync before it moves */
  size_t npending, cap;
  uint8_t head[EXT_LEDGER_HASH_SIZE];
  int has_head;
  ll_mutex *mu;
} loose;

static void loose_path(const loose *l, const uint8_t h[EXT_LEDGER_HASH_SIZE], char *out, size_t size) {
  char hex[65];
  hex_of(h, hex);
  snprintf(out, size, "%s/objects/%s", l->dir, hex);
}

static int read_all(const char *path, uint8_t **bytes, size_t *len) {
  ll_file *f;
  int rc = ll_file_open(path, LL_READ, &f);
  if (rc) return rc;
  uint64_t size;
  if ((rc = ll_file_size(f, &size))) {
    ll_file_close(f);
    return rc;
  }
  *bytes = malloc(size ? (size_t)size : 1);
  size_t got = 0;
  rc = *bytes ? ll_file_read_at(f, 0, *bytes, (size_t)size, &got) : EXT_LEDGER_IO;
  ll_file_close(f);
  if (!rc && got != size) rc = EXT_LEDGER_IO;
  if (rc) free(*bytes);
  *len = (size_t)size;
  return rc;
}

static int write_new(const char *path, const void *bytes, size_t len, int sync) {
  char tmp[1200];
  snprintf(tmp, sizeof tmp, "%s.tmp", path);
  ll_file *f;
  int rc = ll_file_open(tmp, LL_WRITE | LL_CREATE | LL_TRUNC, &f);
  if (rc) return rc;
  rc = ll_file_write_at(f, 0, bytes, len);
  if (!rc && sync) rc = ll_file_sync(f);
  ll_file_close(f);
  return rc ? rc : ll_rename(tmp, path);
}

static int l_get(void *u, const uint8_t h[EXT_LEDGER_HASH_SIZE], uint8_t **b, size_t *n) {
  char path[1200];
  loose_path(u, h, path, sizeof path);
  return read_all(path, b, n);
}
static void l_release(void *u, uint8_t *b) {
  (void)u;
  free(b);
}
static int l_put(void *u, const uint8_t h[EXT_LEDGER_HASH_SIZE], const uint8_t *b, size_t n) {
  loose *l = u;
  char path[1200];
  loose_path(l, h, path, sizeof path);
  if (ll_path_kind(path) == 2) return 0;
  int rc = write_new(path, b, n, 0);
  if (rc) return rc;
  ll_mutex_lock(l->mu);
  if (l->npending == l->cap) {
    l->cap = l->cap ? l->cap * 2 : 64;
    l->pending = realloc(l->pending, l->cap * sizeof *l->pending);
  }
  l->pending[l->npending++] = strdup(path);
  ll_mutex_unlock(l->mu);
  return 0;
}
static int l_ref_read(void *u, const char *name, uint8_t out[EXT_LEDGER_HASH_SIZE]) {
  (void)name;
  loose *l = u;
  if (!l->has_head) return EXT_LEDGER_NOT_FOUND;
  memcpy(out, l->head, EXT_LEDGER_HASH_SIZE);
  return 0;
}
static int l_ref_cas(void *u, const char *name, const uint8_t *e, const uint8_t d[EXT_LEDGER_HASH_SIZE]) {
  (void)name;
  loose *l = u;
  ll_mutex_lock(l->mu);
  int rc = 0;
  if (e ? !l->has_head || memcmp(e, l->head, EXT_LEDGER_HASH_SIZE) : l->has_head) rc = EXT_LEDGER_CHANGED;
  for (size_t i = 0; !rc && i < l->npending; i++) { /* every new object reaches the disk before the head names it */
    ll_file *f;
    if (!(rc = ll_file_open(l->pending[i], LL_READ, &f))) {
      rc = ll_file_sync(f);
      ll_file_close(f);
    }
  }
  char objects[1100], head[1100];
  snprintf(objects, sizeof objects, "%s/objects", l->dir);
  snprintf(head, sizeof head, "%s/head", l->dir);
  if (!rc && l->npending) rc = ll_sync_dir(objects);
  if (!rc) rc = write_new(head, d, EXT_LEDGER_HASH_SIZE, 1);
  if (!rc) rc = ll_sync_dir(l->dir);
  if (!rc) {
    memcpy(l->head, d, EXT_LEDGER_HASH_SIZE);
    l->has_head = 1;
    for (size_t i = 0; i < l->npending; i++) free(l->pending[i]);
    l->npending = 0;
  }
  ll_mutex_unlock(l->mu);
  return rc;
}
static void l_close(void *u) {
  loose *l = u;
  for (size_t i = 0; i < l->npending; i++) free(l->pending[i]);
  free(l->pending);
  ll_mutex_free(l->mu);
  free(l);
}

static int loose_open(const char *dir, ext_ledger_backend *out) {
  loose *l = calloc(1, sizeof *l);
  snprintf(l->dir, sizeof l->dir, "%s", dir);
  l->mu = ll_mutex_new();
  char objects[1100], head[1100];
  snprintf(objects, sizeof objects, "%s/objects", dir);
  snprintf(head, sizeof head, "%s/head", dir);
  int rc = ll_mkdir(dir);
  if (!rc) rc = ll_mkdir(objects);
  uint8_t *bytes;
  size_t len;
  if (!rc && read_all(head, &bytes, &len) == 0) {
    if (len == EXT_LEDGER_HASH_SIZE) {
      memcpy(l->head, bytes, len);
      l->has_head = 1;
    }
    free(bytes);
  }
  *out = (ext_ledger_backend){.version = 1, .user = l, .get = l_get, .release = l_release, .put = l_put,
                              .ref_read = l_ref_read, .ref_cas = l_ref_cas, .close = l_close};
  return rc;
}

/* ---- prototype: one append-only pack per store ---- */

typedef struct {
  uint64_t offset;
  uint32_t len;
} pack_entry;

typedef struct {
  ll_file *f;
  uint64_t end;
  ll_map index; /* raw hash -> pack_entry* */
  uint8_t head[EXT_LEDGER_HASH_SIZE];
  int has_head;
  ll_mutex *mu;
} pack;

/* Records: 'O' hash len(4, little-endian) bytes, or 'H' hash. */
static int p_get(void *u, const uint8_t h[EXT_LEDGER_HASH_SIZE], uint8_t **b, size_t *n) {
  pack *p = u;
  ll_mutex_lock(p->mu);
  const pack_entry *e = ll_map_get(&p->index, (const char *)h, EXT_LEDGER_HASH_SIZE);
  int rc = e ? 0 : EXT_LEDGER_NOT_FOUND;
  if (e) {
    *b = malloc(e->len ? e->len : 1);
    size_t got = 0;
    rc = ll_file_read_at(p->f, e->offset, *b, e->len, &got);
    if (!rc && got != e->len) rc = EXT_LEDGER_IO;
    *n = e->len;
    if (rc) free(*b);
  }
  ll_mutex_unlock(p->mu);
  return rc;
}
static int p_put(void *u, const uint8_t h[EXT_LEDGER_HASH_SIZE], const uint8_t *b, size_t n) {
  pack *p = u;
  ll_mutex_lock(p->mu);
  int rc = 0;
  if (!ll_map_get(&p->index, (const char *)h, EXT_LEDGER_HASH_SIZE)) {
    uint8_t header[1 + EXT_LEDGER_HASH_SIZE + 4];
    header[0] = 'O';
    memcpy(header + 1, h, EXT_LEDGER_HASH_SIZE);
    for (int i = 0; i < 4; i++) header[1 + EXT_LEDGER_HASH_SIZE + i] = (uint8_t)(n >> (8 * i));
    rc = ll_file_write_at(p->f, p->end, header, sizeof header);
    if (!rc) rc = ll_file_write_at(p->f, p->end + sizeof header, b, n);
    if (!rc) {
      pack_entry *e = malloc(sizeof *e);
      e->offset = p->end + sizeof header;
      e->len = (uint32_t)n;
      ll_map_put(&p->index, (const char *)h, EXT_LEDGER_HASH_SIZE, e);
      p->end += sizeof header + n;
    }
  }
  ll_mutex_unlock(p->mu);
  return rc;
}
static int p_ref_read(void *u, const char *name, uint8_t out[EXT_LEDGER_HASH_SIZE]) {
  (void)name;
  pack *p = u;
  if (!p->has_head) return EXT_LEDGER_NOT_FOUND;
  memcpy(out, p->head, EXT_LEDGER_HASH_SIZE);
  return 0;
}
static int p_ref_cas(void *u, const char *name, const uint8_t *e, const uint8_t d[EXT_LEDGER_HASH_SIZE]) {
  (void)name;
  pack *p = u;
  ll_mutex_lock(p->mu);
  int rc = 0;
  if (e ? !p->has_head || memcmp(e, p->head, EXT_LEDGER_HASH_SIZE) : p->has_head) rc = EXT_LEDGER_CHANGED;
  uint8_t record[1 + EXT_LEDGER_HASH_SIZE] = {'H'};
  memcpy(record + 1, d, EXT_LEDGER_HASH_SIZE);
  if (!rc) rc = ll_file_write_at(p->f, p->end, record, sizeof record);
  if (!rc) rc = ll_file_sync(p->f); /* the commit's objects and its head in one sync */
  if (!rc) {
    p->end += sizeof record;
    memcpy(p->head, d, EXT_LEDGER_HASH_SIZE);
    p->has_head = 1;
  }
  ll_mutex_unlock(p->mu);
  return rc;
}
static void p_close(void *u) {
  pack *p = u;
  LL_MAP_EACH(&p->index, slot) free(slot->value);
  ll_map_free(&p->index);
  ll_file_close(p->f);
  ll_mutex_free(p->mu);
  free(p);
}

static int pack_open(const char *dir, ext_ledger_backend *out) {
  pack *p = calloc(1, sizeof *p);
  p->mu = ll_mutex_new();
  char path[1100];
  snprintf(path, sizeof path, "%s/pack", dir);
  int rc = ll_mkdir(dir);
  if (!rc) rc = ll_file_open(path, LL_READ | LL_WRITE | LL_CREATE, &p->f);
  uint64_t size = 0;
  if (!rc) rc = ll_file_size(p->f, &size);
  uint8_t *data = NULL;
  size_t got = 0;
  if (!rc && size) {
    data = malloc((size_t)size);
    rc = ll_file_read_at(p->f, 0, data, (size_t)size, &got);
  }
  /* Rebuild the index; a head record after the last one that names it wins. Stop at a torn tail. */
  uint64_t at = 0, good = 0;
  while (!rc && at < got) {
    if (data[at] == 'H' && at + 1 + EXT_LEDGER_HASH_SIZE <= got) {
      memcpy(p->head, data + at + 1, EXT_LEDGER_HASH_SIZE);
      p->has_head = 1;
      at += 1 + EXT_LEDGER_HASH_SIZE;
      good = at;
    } else if (data[at] == 'O' && at + 1 + EXT_LEDGER_HASH_SIZE + 4 <= got) {
      uint32_t n = 0;
      for (int i = 0; i < 4; i++) n |= (uint32_t)data[at + 1 + EXT_LEDGER_HASH_SIZE + i] << (8 * i);
      uint64_t start = at + 1 + EXT_LEDGER_HASH_SIZE + 4;
      if (start + n > got) break;
      pack_entry *e = malloc(sizeof *e);
      e->offset = start;
      e->len = n;
      ll_map_put(&p->index, (const char *)data + at + 1, EXT_LEDGER_HASH_SIZE, e);
      at = start + n;
    } else {
      break;
    }
  }
  free(data);
  p->end = good ? at : 0;
  *out = (ext_ledger_backend){.version = 1, .user = p, .get = p_get, .release = l_release, .put = p_put,
                              .ref_read = p_ref_read, .ref_cas = p_ref_cas, .close = p_close};
  return rc;
}

/* ---- sizes on disk ---- */

static uint64_t disk_bytes(const char *path) {
#ifdef _WIN32
  (void)path;
  return 0;
#else
  struct stat st;
  if (lstat(path, &st)) return 0;
  if (!S_ISDIR(st.st_mode)) return (uint64_t)st.st_size;
  uint64_t total = 0;
  DIR *d = opendir(path);
  struct dirent *e;
  while (d && (e = readdir(d))) {
    if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
    char child[2048];
    snprintf(child, sizeof child, "%s/%s", path, e->d_name);
    total += disk_bytes(child);
  }
  if (d) closedir(d);
  return total;
#endif
}

static void remove_tree(const char *path) {
#ifdef _WIN32
  (void)path;
#else
  struct stat st;
  if (lstat(path, &st)) return;
  if (S_ISDIR(st.st_mode)) {
    DIR *d = opendir(path);
    struct dirent *e;
    while (d && (e = readdir(d))) {
      if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
      char child[2048];
      snprintf(child, sizeof child, "%s/%s", path, e->d_name);
      remove_tree(child);
    }
    if (d) closedir(d);
    rmdir(path);
  } else {
    unlink(path);
  }
#endif
}

/* ---- the runs ---- */

typedef enum { MEMORY, OBJECTS_MEMORY, FILE_V1, OBJECTS_LOOSE, OBJECTS_PACK, KINDS } kind;
static const char *const kind_names[] = {"memory", "objects/memory", "file", "objects/loose", "objects/pack"};
static const int durable[] = {0, 0, 1, 1, 1};

typedef struct {
  kind k;
  char dir[1024];
  ext_ledger_backend raw; /* the storage, for object kinds */
  counter count;
  ext_ledger_backend wrapped;
  ext_ledger_store *s;
} rig;

static void rig_storage(rig *r) {
  int rc = 0;
  if (r->k == OBJECTS_MEMORY) rc = ext_ledger_backend_memory(&r->raw);
  else if (r->k == OBJECTS_LOOSE) rc = loose_open(r->dir, &r->raw);
  else if (r->k == OBJECTS_PACK) rc = pack_open(r->dir, &r->raw);
  if (rc) die("open storage", rc);
  memset(&r->count, 0, sizeof r->count);
  r->count.inner = r->raw;
  r->wrapped = counted(&r->count);
}

static void rig_open(rig *r) {
  int rc;
  if (r->k == MEMORY) rc = ext_ledger_store_open_memory(NULL, &r->s);
  else if (r->k == FILE_V1) rc = ext_ledger_store_open(NULL, r->dir, NULL, &r->s);
  else rc = ext_ledger_store_open_backend(NULL, &r->wrapped, NULL, &r->s);
  if (rc) die("open store", rc);
}

static void rig_close_storage(rig *r) {
  if (r->k == OBJECTS_LOOSE || r->k == OBJECTS_PACK) r->raw.close(r->raw.user);
}

static void apply(ext_ledger_store *s, const char *tx) {
  int rc = ext_ledger_store_apply(s, NULL, tx, strlen(tx), NULL, NULL);
  if (rc) die("apply", rc);
}

/* One transaction upserting count vertices from first on, with attribute n. */
static char *batch(int first, int count, int n) {
  size_t cap = 128 + (size_t)count * 96;
  char *tx = malloc(cap);
  size_t len = (size_t)snprintf(tx, cap, "{\"namespace\":\"" NS "\",\"vertices\":[");
  for (int i = 0; i < count; i++)
    len += (size_t)snprintf(tx + len, cap - len, "%s{\"attributes\":{\"n\":%d},\"id\":\"v%07d\",\"kind\":\"" NS "/item\"}", i ? "," : "", n,
                            first + i);
  snprintf(tx + len, cap - len, "]}");
  return tx;
}

static int dcmp(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return x < y ? -1 : x > y;
}

typedef struct {
  double load_us_per_record, p50_us, p95_us, mean_us, reopen_ms, first_read_ms;
  double disk_bytes_per_commit, puts_per_commit, put_bytes_per_commit;
  uint64_t disk_total;
} result;

static result run(kind k, const char *scratch, int preload, int commits, int rep) {
  rig r = {.k = k};
  snprintf(r.dir, sizeof r.dir, "%s/%s-%d-%d", scratch, k == FILE_V1 ? "file" : k == OBJECTS_LOOSE ? "loose" : k == OBJECTS_PACK ? "pack" : "mem",
           preload, rep);
  remove_tree(r.dir);
  rig_storage(&r);
  rig_open(&r);
  const char *schema = "{\"kinds\":[\"" NS "/item\"],\"namespace\":\"" NS "\",\"version\":\"1\"}";
  int rc = ext_ledger_store_register(r.s, NULL, schema, strlen(schema));
  if (rc) die("register", rc);
  result out = {0};

  /* Preload in transactions of 1000 records. */
  double t0 = now_us();
  for (int i = 0; i < preload; i += 1000) {
    char *tx = batch(i, preload - i < 1000 ? preload - i : 1000, 0);
    apply(r.s, tx);
    free(tx);
  }
  if (preload) out.load_us_per_record = (now_us() - t0) / preload;

  /* Commits of one record each: half new records, half updates of preloaded ones. */
  double *lat = malloc((size_t)commits * sizeof *lat);
  uint64_t disk0 = durable[k] ? disk_bytes(r.dir) : 0, puts0 = r.count.puts, bytes0 = r.count.put_bytes;
  for (int i = 0; i < commits; i++) {
    int id = (i % 2 && preload) ? (i * 7919) % preload : preload + i;
    char *tx = batch(id, 1, i + 1);
    double a = now_us();
    apply(r.s, tx);
    lat[i] = now_us() - a;
    free(tx);
  }
  qsort(lat, (size_t)commits, sizeof *lat, dcmp);
  double sum = 0;
  for (int i = 0; i < commits; i++) sum += lat[i];
  out.mean_us = sum / commits;
  out.p50_us = lat[commits / 2];
  out.p95_us = lat[(int)(commits * 0.95)];
  free(lat);
  if (durable[k]) out.disk_bytes_per_commit = (double)(disk_bytes(r.dir) - disk0) / commits;
  out.puts_per_commit = (double)(r.count.puts - puts0) / commits;
  out.put_bytes_per_commit = (double)(r.count.put_bytes - bytes0) / commits;

  /* Reopen: a new handle reads the state (the object layout leaves each
   * namespace's records in storage until they are needed). Durable stores also
   * reopen their storage. */
  if (k != MEMORY) {
    ext_ledger_store_close(r.s);
    if (k == OBJECTS_LOOSE || k == OBJECTS_PACK) {
      rig_close_storage(&r);
      double a = now_us();
      rig_storage(&r);
      rig_open(&r);
      out.reopen_ms = (now_us() - a) / 1000;
    } else {
      double a = now_us();
      rig_open(&r);
      out.reopen_ms = (now_us() - a) / 1000;
    }
    /* The first read after it: the object layout reads a namespace's records then. */
    char *v = NULL;
    size_t vlen;
    double a = now_us();
    rc = ext_ledger_store_get_vertex(r.s, NULL, NS, "v0000000", &v, &vlen);
    out.first_read_ms = (now_us() - a) / 1000;
    if (rc) die("first read", rc);
    ext_ledger_free(v);
  }
  out.disk_total = durable[k] ? disk_bytes(r.dir) : 0;
  ext_ledger_store_close(r.s);
  rig_close_storage(&r);
  if (k == OBJECTS_MEMORY) r.raw.close(r.raw.user);
  remove_tree(r.dir);
  return out;
}

static double median3(double *v, int n) {
  qsort(v, (size_t)n, sizeof *v, dcmp);
  return v[n / 2];
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: ledger_bench <scratch directory> [results.jsonl] [repetitions] [backends] [records]\n");
    return 2;
  }
  const char *scratch = argv[1];
  printf("Map leaf size %d.\n\n", LL_TREE_LEAF_MAX);
  FILE *jsonl = argc > 2 ? fopen(argv[2], "a") : NULL;
  int reps = argc > 3 ? atoi(argv[3]) : 3;
  if (reps < 1 || reps > 15) reps = 3;
  const char *only = argc > 4 && argv[4][0] ? argv[4] : NULL;
  int sizes[8] = {1000, 20000}, nsizes = 2;
  if (argc > 5) {
    nsizes = 0;
    for (const char *p = argv[5]; *p && nsizes < 8;) {
      sizes[nsizes++] = atoi(p);
      p = strchr(p, ',');
      if (!p) break;
      p++;
    }
  }
  ll_mkdir(scratch);
  printf("| Backend | Records | Load µs/record | Commit p50 µs | p95 µs | Mean µs | Objects/commit | Stored bytes/commit | Disk bytes/commit | Reopen ms | First read ms | Disk MiB |\n");
  printf("| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |\n");
  for (int si = 0; si < nsizes; si++) {
    for (int k = 0; k < KINDS; k++) {
      if (only) {
        char list[256];
        snprintf(list, sizeof list, ",%s,", only);
        char name[64];
        snprintf(name, sizeof name, ",%s,", kind_names[k]);
        if (!strstr(list, name)) continue;
      }
      int commits = k == OBJECTS_LOOSE ? 100 : durable[k] ? 300 : 3000;
      double v[12][15];
      uint64_t disk = 0;
      for (int rep = 0; rep < reps; rep++) {
        result res = run((kind)k, scratch, sizes[si], commits, rep);
        double row[] = {res.load_us_per_record, res.p50_us, res.p95_us, res.mean_us, res.puts_per_commit, res.put_bytes_per_commit,
                        res.disk_bytes_per_commit, res.reopen_ms, res.first_read_ms};
        for (int m = 0; m < 9; m++) v[m][rep] = row[m];
        disk = res.disk_total;
        if (jsonl)
          fprintf(jsonl,
                  "{\"backend\":\"%s\",\"leaf_max\":%d,\"records\":%d,\"commits\":%d,\"rep\":%d,\"load_us_per_record\":%.3f,\"p50_us\":%.1f,\"p95_us\":%.1f,"
                  "\"mean_us\":%.1f,\"objects_per_commit\":%.2f,\"stored_bytes_per_commit\":%.0f,\"disk_bytes_per_commit\":%.0f,"
                  "\"reopen_ms\":%.2f,\"first_read_ms\":%.2f,\"disk_bytes\":%llu}\n",
                  kind_names[k], LL_TREE_LEAF_MAX, sizes[si], commits, rep, res.load_us_per_record, res.p50_us, res.p95_us, res.mean_us, res.puts_per_commit,
                  res.put_bytes_per_commit, res.disk_bytes_per_commit, res.reopen_ms, res.first_read_ms, (unsigned long long)res.disk_total);
      }
      double m[9];
      for (int i = 0; i < 9; i++) m[i] = median3(v[i], reps);
      int objects = k == OBJECTS_MEMORY || k == OBJECTS_LOOSE || k == OBJECTS_PACK;
      char objs[32] = "–", stored[32] = "–", diskpc[32] = "–", reopen[32] = "–", first[32] = "–", total[32] = "–";
      if (objects) {
        snprintf(objs, sizeof objs, "%.1f", m[4]);
        snprintf(stored, sizeof stored, "%.0f", m[5]);
      }
      if (durable[k]) {
        snprintf(diskpc, sizeof diskpc, "%.0f", m[6]);
        snprintf(total, sizeof total, "%.1f", (double)disk / (1 << 20));
      }
      if (k != MEMORY) {
        snprintf(reopen, sizeof reopen, "%.1f", m[7]);
        snprintf(first, sizeof first, "%.1f", m[8]);
      }
      printf("| %s | %d | %.1f | %.0f | %.0f | %.0f | %s | %s | %s | %s | %s | %s |\n", kind_names[k], sizes[si], m[0], m[1], m[2], m[3], objs,
             stored, diskpc, reopen, first, total);
      fflush(stdout);
    }
  }
  if (jsonl) fclose(jsonl);
  return 0;
}

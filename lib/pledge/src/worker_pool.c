#define _GNU_SOURCE
#include "worker_pool.h"
#include "sync.h"
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

/* The most threads one pool may hold. */
#define POOL_MAX_WORKERS 1024
/* How long a thread above the warm minimum waits for work before it exits. */
#define POOL_IDLE_MS 10000

typedef struct work_item {
  ext_work_fn fn;
  void *user;
  struct work_item *next;
} work_item;

enum { SLOT_EMPTY, SLOT_LIVE, SLOT_EXITED };

typedef struct pool_slot {
  pthread_t thread;
  int state;
  struct ext_worker_pool *pool;
  int *freed; /* on the worker's stack: set when a task it runs frees the pool */
} pool_slot;

struct ext_worker_pool {
  pthread_mutex_t mu;
  pthread_cond_t cv;
  pool_slot *slots;
  size_t live;
  size_t min_workers;
  size_t max_workers;
  size_t idle_workers;
  size_t max_queue;
  size_t queued;
  int64_t idle_ms;
  work_item *head;
  work_item *tail;
  int stopping;
};

static size_t default_workers(void) {
  long n = 4;
#if defined(_WIN32)
  SYSTEM_INFO info;
  GetSystemInfo(&info);
  n = (long)info.dwNumberOfProcessors;
#else
  long cpus = sysconf(_SC_NPROCESSORS_ONLN);
  if (cpus > 0)
    n = cpus;
#endif
  if (n < 2)
    n = 2;
  if (n > 8)
    n = 8;
  return (size_t)n;
}

static int is_current(pthread_t t) {
#if defined(_MSC_VER)
  return GetThreadId(t.handle) == GetCurrentThreadId();
#else
  return pthread_equal(t, pthread_self());
#endif
}

static void detach(pthread_t t) {
#if defined(_MSC_VER)
  CloseHandle(t.handle);
#else
  pthread_detach(t);
#endif
}

static void idle_deadline(struct timespec *t, int64_t ms) {
#if defined(_MSC_VER)
  ext_clock_realtime(t);
#else
  clock_gettime(CLOCK_REALTIME, t);
#endif
  int64_t ns = (int64_t)t->tv_nsec + (ms % 1000) * 1000000;
  t->tv_sec += (time_t)(ms / 1000 + ns / 1000000000);
  t->tv_nsec = (long)(ns % 1000000000);
}

/* A worker takes queued work until the pool stops. One above the warm minimum
 * that finds no work for idle_ms marks its slot exited and returns; the next
 * thread started in that slot, or the pool's destruction, joins it. */
static void *pool_worker_main(void *arg) {
  pool_slot *slot = arg;
  ext_worker_pool *pool = slot->pool;
  int freed = 0;
  pthread_mutex_lock(&pool->mu);
  slot->freed = &freed;
  for (;;) {
    pool->idle_workers++;
    int retire = 0;
    if (!pool->head && !pool->stopping) {
      struct timespec until;
      idle_deadline(&until, pool->idle_ms);
      while (!pool->head && !pool->stopping) {
        if (pool->live <= pool->min_workers) {
          pthread_cond_wait(&pool->cv, &pool->mu);
          idle_deadline(&until, pool->idle_ms);
          continue;
        }
        if (pthread_cond_timedwait(&pool->cv, &pool->mu, &until) == ETIMEDOUT &&
            !pool->head && !pool->stopping && pool->live > pool->min_workers) {
          retire = 1;
          break;
        }
      }
    }
    pool->idle_workers--;
    if (retire) {
      pool->live--;
      slot->state = SLOT_EXITED;
      break;
    }
    if (!pool->head)
      break; /* stopping and drained */
    work_item *item = pool->head;
    pool->head = item->next;
    if (!pool->head)
      pool->tail = NULL;
    pool->queued--;
    pthread_mutex_unlock(&pool->mu);

    ext_work_fn fn = item->fn;
    void *user = item->user;
    free(item);
    fn(user);
    /* The task released the last reference to the pool, which was destroyed
     * on this thread: the pool, its slots and lock are gone. */
    if (freed)
      return NULL;

    pthread_mutex_lock(&pool->mu);
  }
  pthread_mutex_unlock(&pool->mu);
  return NULL;
}

/* Starts one more worker in a free slot; the pool's lock is held. */
static int spawn_locked(ext_worker_pool *pool) {
  for (size_t i = 0; i < pool->max_workers; i++) {
    pool_slot *slot = &pool->slots[i];
    if (slot->state == SLOT_LIVE)
      continue;
    if (slot->state == SLOT_EXITED) {
      /* It released the lock on its way out and takes it no more. */
      pthread_join(slot->thread, NULL);
      slot->state = SLOT_EMPTY;
    }
    slot->pool = pool;
    if (pthread_create(&slot->thread, NULL, pool_worker_main, slot))
      return -1;
    slot->state = SLOT_LIVE;
    pool->live++;
    return 0;
  }
  return -1;
}

ext_pledge_status ext_worker_pool_create_elastic(size_t min_workers,
                                                 size_t max_workers,
                                                 size_t max_queue,
                                                 ext_worker_pool **out) {
  if (!out)
    return EXT_PLEDGE_INVALID;
  *out = NULL;
  if (min_workers == 0)
    min_workers = default_workers();
  if (max_workers == 0)
    max_workers = min_workers;
  if (max_workers < min_workers || max_workers > POOL_MAX_WORKERS)
    return EXT_PLEDGE_INVALID;
  if (max_queue == 0)
    max_queue = 1024;

  ext_worker_pool *pool = calloc(1, sizeof *pool);
  if (!pool)
    return EXT_PLEDGE_NOMEM;
  pool->min_workers = min_workers;
  pool->max_workers = max_workers;
  pool->max_queue = max_queue;
  pool->idle_ms = POOL_IDLE_MS;
  pool->slots = calloc(max_workers, sizeof *pool->slots);
  if (!pool->slots) {
    free(pool);
    return EXT_PLEDGE_NOMEM;
  }
  if (pthread_mutex_init(&pool->mu, NULL)) {
    free(pool->slots);
    free(pool);
    return EXT_PLEDGE_IO;
  }
  if (pthread_cond_init(&pool->cv, NULL)) {
    pthread_mutex_destroy(&pool->mu);
    free(pool->slots);
    free(pool);
    return EXT_PLEDGE_IO;
  }
  pthread_mutex_lock(&pool->mu);
  int failed = 0;
  for (size_t i = 0; i < min_workers && !failed; i++)
    failed = spawn_locked(pool);
  pthread_mutex_unlock(&pool->mu);
  if (failed) {
    ext_worker_pool_destroy(pool);
    return EXT_PLEDGE_IO;
  }
  *out = pool;
  return EXT_PLEDGE_OK;
}

ext_pledge_status ext_worker_pool_create(size_t workers, size_t max_queue,
                                         ext_worker_pool **out) {
  return ext_worker_pool_create_elastic(workers, workers, max_queue, out);
}

void ext_worker_pool_set_idle_ms(ext_worker_pool *pool, int64_t ms) {
  if (!pool || ms <= 0)
    return;
  pthread_mutex_lock(&pool->mu);
  pool->idle_ms = ms;
  pthread_cond_broadcast(&pool->cv);
  pthread_mutex_unlock(&pool->mu);
}

ext_pledge_status ext_worker_pool_submit(ext_worker_pool *pool, ext_work_fn fn,
                                         void *user) {
  if (!pool || !fn)
    return EXT_PLEDGE_INVALID;
  work_item *item = malloc(sizeof *item);
  if (!item)
    return EXT_PLEDGE_NOMEM;
  item->fn = fn;
  item->user = user;
  item->next = NULL;

  pthread_mutex_lock(&pool->mu);
  if (pool->stopping) {
    pthread_mutex_unlock(&pool->mu);
    free(item);
    return EXT_PLEDGE_CLOSED;
  }
  if (pool->queued >= pool->max_queue) {
    pthread_mutex_unlock(&pool->mu);
    free(item);
    return EXT_PLEDGE_CAPACITY;
  }
  if (pool->tail)
    pool->tail->next = item;
  else
    pool->head = item;
  pool->tail = item;
  pool->queued++;
  /* Work is often blocking, so every queued item gets a thread of its own up to
   * the ceiling: grow while queued work outnumbers the workers waiting for it. A
   * worker that was signalled but has not woken yet still counts as idle, and so
   * still counts against exactly one queued item. */
  if (pool->queued > pool->idle_workers && pool->live < pool->max_workers)
    (void)spawn_locked(pool);
  pthread_cond_signal(&pool->cv);
  pthread_mutex_unlock(&pool->mu);
  return EXT_PLEDGE_OK;
}

void ext_worker_pool_destroy(ext_worker_pool *pool) {
  if (!pool)
    return;
  pthread_mutex_lock(&pool->mu);
  pool->stopping = 1;
  pthread_cond_broadcast(&pool->cv);
  pthread_mutex_unlock(&pool->mu);

  /* No thread starts or retires once the pool is stopping, so the slots are
   * settled: join every thread that ever ran. A task may drop the last
   * reference to the pool and so destroy it from a worker: that worker cannot
   * join itself, so it is detached and told to return without touching the
   * pool once the task does. */
  for (size_t i = 0; i < pool->max_workers; i++) {
    pool_slot *slot = &pool->slots[i];
    if (slot->state == SLOT_EMPTY)
      continue;
    if (slot->state == SLOT_LIVE && is_current(slot->thread)) {
      *slot->freed = 1;
      detach(slot->thread);
      continue;
    }
    pthread_join(slot->thread, NULL);
  }

  work_item *it = pool->head;
  while (it) {
    work_item *next = it->next;
    free(it);
    it = next;
  }
  pthread_cond_destroy(&pool->cv);
  pthread_mutex_destroy(&pool->mu);
  free(pool->slots);
  free(pool);
}

size_t ext_worker_pool_size(const ext_worker_pool *pool) {
  if (!pool)
    return 0;
  pthread_mutex_lock((pthread_mutex_t *)&pool->mu);
  size_t n = pool->live;
  pthread_mutex_unlock((pthread_mutex_t *)&pool->mu);
  return n;
}

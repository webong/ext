#define _GNU_SOURCE
#include "worker_pool.h"
#include "sync.h"
#include <stdlib.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

typedef struct work_item {
  ext_work_fn fn;
  void *user;
  struct work_item *next;
} work_item;

struct ext_worker_pool {
  pthread_mutex_t mu;
  pthread_cond_t cv;
  pthread_t *threads;
  size_t thread_count;
  size_t max_workers;
  size_t idle_workers;
  size_t max_queue;
  size_t queued;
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

static void *pool_worker_main(void *arg) {
  ext_worker_pool *pool = arg;
  for (;;) {
    pthread_mutex_lock(&pool->mu);
    pool->idle_workers++;
    while (!pool->head && !pool->stopping)
      pthread_cond_wait(&pool->cv, &pool->mu);
    pool->idle_workers--;
    if (!pool->head && pool->stopping) {
      pthread_mutex_unlock(&pool->mu);
      break;
    }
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
  }
  return NULL;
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
  if (max_workers < min_workers || max_workers > 128)
    return EXT_PLEDGE_INVALID;
  if (max_queue == 0)
    max_queue = 1024;

  ext_worker_pool *pool = calloc(1, sizeof *pool);
  if (!pool)
    return EXT_PLEDGE_NOMEM;
  pool->max_workers = max_workers;
  pool->max_queue = max_queue;
  pool->threads = calloc(max_workers, sizeof *pool->threads);
  if (!pool->threads) {
    free(pool);
    return EXT_PLEDGE_NOMEM;
  }
  if (pthread_mutex_init(&pool->mu, NULL)) {
    free(pool->threads);
    free(pool);
    return EXT_PLEDGE_IO;
  }
  if (pthread_cond_init(&pool->cv, NULL)) {
    pthread_mutex_destroy(&pool->mu);
    free(pool->threads);
    free(pool);
    return EXT_PLEDGE_IO;
  }
  for (size_t i = 0; i < min_workers; i++) {
    if (pthread_create(&pool->threads[i], NULL, pool_worker_main, pool)) {
      ext_worker_pool_destroy(pool);
      return EXT_PLEDGE_IO;
    }
    pool->thread_count++;
  }
  *out = pool;
  return EXT_PLEDGE_OK;
}

ext_pledge_status ext_worker_pool_create(size_t workers, size_t max_queue,
                                         ext_worker_pool **out) {
  return ext_worker_pool_create_elastic(workers, workers, max_queue, out);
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
  /* Grow elastically up to max_workers if all current workers are busy. */
  if (pool->idle_workers == 0 && pool->thread_count < pool->max_workers) {
    if (pthread_create(&pool->threads[pool->thread_count], NULL,
                       pool_worker_main, pool) == 0) {
      pool->thread_count++;
    }
  }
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
  size_t count = pool->thread_count;
  pthread_mutex_unlock(&pool->mu);

  for (size_t i = 0; i < count; i++)
    pthread_join(pool->threads[i], NULL);

  work_item *it = pool->head;
  while (it) {
    work_item *next = it->next;
    free(it);
    it = next;
  }
  pthread_cond_destroy(&pool->cv);
  pthread_mutex_destroy(&pool->mu);
  free(pool->threads);
  free(pool);
}

size_t ext_worker_pool_size(const ext_worker_pool *pool) {
  if (!pool)
    return 0;
  pthread_mutex_lock((pthread_mutex_t *)&pool->mu);
  size_t n = pool->thread_count;
  pthread_mutex_unlock((pthread_mutex_t *)&pool->mu);
  return n;
}

#ifndef EXT_WORKER_POOL_H
#define EXT_WORKER_POOL_H
/* Bounded worker thread pool over sync.h (pthreads / Win32 SRWLOCK+CV).
 * Zero third-party dependencies. */
#include "ext_pledge_host.h"
#include <stddef.h>
#include <stdint.h>

typedef struct ext_worker_pool ext_worker_pool;
typedef void (*ext_work_fn)(void *user);

/* Creates a fixed-size pool with workers threads (0 chooses a bounded CPU-based
 * default) and max_queue pending tasks (0 defaults to 1024). */
ext_pledge_status ext_worker_pool_create(size_t workers, size_t max_queue,
                                         ext_worker_pool **out);
/* Creates an elastic pool keeping min_workers warm threads (0 chooses the
 * CPU-based default) and growing up to max_workers (at most 1024) while queued
 * tasks outnumber idle workers, so blocking tasks do not wait behind each other.
 * A thread above min_workers that stays idle for ten seconds exits. */
ext_pledge_status ext_worker_pool_create_elastic(size_t min_workers,
                                                 size_t max_workers,
                                                 size_t max_queue,
                                                 ext_worker_pool **out);
/* Sets how long a thread above the warm minimum waits for work before it exits. */
void ext_worker_pool_set_idle_ms(ext_worker_pool *pool, int64_t ms);
/* Enqueues fn(user) onto the pool. Returns EXT_PLEDGE_CAPACITY when full or
 * EXT_PLEDGE_CLOSED while shutting down. */
ext_pledge_status ext_worker_pool_submit(ext_worker_pool *pool, ext_work_fn fn,
                                         void *user);
/* Stops admitting new tasks, drains already-queued tasks, joins all workers,
 * and frees pool. */
void ext_worker_pool_destroy(ext_worker_pool *pool);
/* Returns the number of worker threads running in the pool. */
size_t ext_worker_pool_size(const ext_worker_pool *pool);

#endif

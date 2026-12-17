#ifndef EXT_WORKER_POOL_H
#define EXT_WORKER_POOL_H
/* Bounded worker thread pool over sync.h (pthreads / Win32 SRWLOCK+CV).
 * Zero third-party dependencies. */
#include "ext_pledge_host.h"
#include <stddef.h>

typedef struct ext_worker_pool ext_worker_pool;
typedef void (*ext_work_fn)(void *user);

/* Creates a fixed-size pool with workers threads (0 chooses a bounded CPU-based
 * default) and max_queue pending tasks (0 defaults to 1024). */
ext_pledge_status ext_worker_pool_create(size_t workers, size_t max_queue,
                                         ext_worker_pool **out);
/* Creates an elastic pool keeping min_workers warm threads and growing on demand
 * up to max_workers when all workers are busy (preventing starvation on blocking
 * tasks). */
ext_pledge_status ext_worker_pool_create_elastic(size_t min_workers,
                                                 size_t max_workers,
                                                 size_t max_queue,
                                                 ext_worker_pool **out);
/* Enqueues fn(user) onto the pool. Returns EXT_PLEDGE_CAPACITY when full or
 * EXT_PLEDGE_CLOSED while shutting down. */
ext_pledge_status ext_worker_pool_submit(ext_worker_pool *pool, ext_work_fn fn,
                                         void *user);
/* Stops admitting new tasks, drains already-queued tasks, joins all workers,
 * and frees pool. */
void ext_worker_pool_destroy(ext_worker_pool *pool);
/* Returns the number of worker threads in the pool. */
size_t ext_worker_pool_size(const ext_worker_pool *pool);

#endif

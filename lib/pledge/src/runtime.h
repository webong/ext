#ifndef EXT_RUNTIME_H
#define EXT_RUNTIME_H
/* Reference-counted shared single-process runtime combining one native OS
 * event loop (ext_reactor) and one bounded worker thread pool (ext_worker_pool).
 * Started lazily on first acquire and torn down cleanly when the last reference
 * is released. */
#include "reactor.h"
#include "worker_pool.h"

typedef struct ext_runtime ext_runtime;

ext_pledge_status ext_runtime_acquire(ext_runtime **out);
void ext_runtime_release(ext_runtime *rt);

ext_reactor *ext_runtime_reactor(ext_runtime *rt);
ext_worker_pool *ext_runtime_workers(ext_runtime *rt);

#endif

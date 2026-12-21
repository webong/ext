#include "runtime.h"
#include "sync.h"
#include <stdlib.h>

struct ext_runtime {
  ext_reactor *reactor;
  ext_worker_pool *workers;
  size_t refs;
};

/* Reverse calls and peer connections block a worker for as long as they last,
 * and each had a thread of its own before the pool: the ceiling only bounds a
 * runaway, and idle threads above the warm minimum exit on their own. */
#define RUNTIME_MAX_WORKERS 512

static pthread_mutex_t runtime_mu = PTHREAD_MUTEX_INITIALIZER;
static ext_runtime *shared_runtime = NULL;

ext_pledge_status ext_runtime_acquire(ext_runtime **out) {
  if (!out)
    return EXT_PLEDGE_INVALID;
  *out = NULL;
  pthread_mutex_lock(&runtime_mu);
  if (shared_runtime) {
    shared_runtime->refs++;
    *out = shared_runtime;
    pthread_mutex_unlock(&runtime_mu);
    return EXT_PLEDGE_OK;
  }
  ext_runtime *rt = calloc(1, sizeof *rt);
  if (!rt) {
    pthread_mutex_unlock(&runtime_mu);
    return EXT_PLEDGE_NOMEM;
  }
  ext_pledge_status s = ext_reactor_create(&rt->reactor);
  if (s == EXT_PLEDGE_OK)
    s = ext_reactor_start(rt->reactor);
  if (s == EXT_PLEDGE_OK)
    s = ext_worker_pool_create_elastic(0, RUNTIME_MAX_WORKERS, 2048, &rt->workers);
  if (s != EXT_PLEDGE_OK) {
    ext_worker_pool_destroy(rt->workers);
    ext_reactor_destroy(rt->reactor);
    free(rt);
    pthread_mutex_unlock(&runtime_mu);
    return s;
  }
  rt->refs = 1;
  shared_runtime = rt;
  *out = rt;
  pthread_mutex_unlock(&runtime_mu);
  return EXT_PLEDGE_OK;
}

void ext_runtime_release(ext_runtime *rt) {
  if (!rt)
    return;
  int destroy = 0;
  pthread_mutex_lock(&runtime_mu);
  if (rt->refs > 0)
    rt->refs--;
  if (rt->refs == 0) {
    if (shared_runtime == rt)
      shared_runtime = NULL;
    destroy = 1;
  }
  pthread_mutex_unlock(&runtime_mu);
  if (destroy) {
    /* Drain workers first so worker callbacks can still post to the reactor. */
    ext_worker_pool_destroy(rt->workers);
    ext_reactor_destroy(rt->reactor);
    free(rt);
  }
}

ext_reactor *ext_runtime_reactor(ext_runtime *rt) {
  return rt ? rt->reactor : NULL;
}

ext_worker_pool *ext_runtime_workers(ext_runtime *rt) {
  return rt ? rt->workers : NULL;
}

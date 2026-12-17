#define _GNU_SOURCE
#include "reactor.h"
#include "runtime.h"
#include "sync.h"
#include "worker_pool.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#define CHECK(cond, ...)                                                       \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                     \
      fprintf(stderr, __VA_ARGS__);                                            \
      fputc('\n', stderr);                                                     \
      exit(1);                                                                 \
    }                                                                          \
  } while (0)

static int64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ---- Test 1: Backend selection, posted tasks, and immediate wakeup ---- */

typedef struct {
  pthread_mutex_t mu;
  pthread_cond_t cv;
  int count;
  int target;
} post_state;

static void on_posted(ext_reactor *r, void *user) {
  (void)r;
  post_state *st = user;
  pthread_mutex_lock(&st->mu);
  st->count++;
  if (st->count >= st->target)
    pthread_cond_broadcast(&st->cv);
  pthread_mutex_unlock(&st->mu);
}

static void test_post_and_wakeup(void) {
  ext_reactor *r = NULL;
  CHECK(ext_reactor_create(&r) == EXT_PLEDGE_OK, "reactor create");
  const char *backend = ext_reactor_backend_name(r);
  CHECK(backend != NULL && strlen(backend) > 0, "backend name");
#if defined(EXT_REACTOR_USE_POLL) && !defined(_WIN32)
  CHECK(!strcmp(backend, "poll"), "expected poll when EXT_REACTOR_USE_POLL is set, got %s", backend);
#elif defined(__APPLE__)
  CHECK(!strcmp(backend, "kqueue"), "expected kqueue on macOS, got %s", backend);
#elif defined(__linux__)
  CHECK(!strcmp(backend, "epoll"), "expected epoll on Linux, got %s", backend);
#elif defined(_WIN32)
  CHECK(!strcmp(backend, "iocp"), "expected iocp on Windows, got %s", backend);
#endif
  CHECK(ext_reactor_start(r) == EXT_PLEDGE_OK, "reactor start");

  post_state st;
  memset(&st, 0, sizeof st);
  pthread_mutex_init(&st.mu, NULL);
  pthread_cond_init(&st.cv, NULL);
  st.target = 64;

  int64_t t0 = now_ms();
  for (int i = 0; i < st.target; i++)
    CHECK(ext_reactor_post(r, on_posted, &st) == EXT_PLEDGE_OK, "post %d", i);

  pthread_mutex_lock(&st.mu);
  while (st.count < st.target)
    pthread_cond_wait(&st.cv, &st.mu);
  pthread_mutex_unlock(&st.mu);
  int64_t elapsed = now_ms() - t0;
  CHECK(elapsed < 1000, "posted tasks took too long: %lld ms", (long long)elapsed);

  pthread_cond_destroy(&st.cv);
  pthread_mutex_destroy(&st.mu);
  ext_reactor_destroy(r);
}

/* ---- Test 2: Monotonic timers + cancellation ---- */

typedef struct {
  pthread_mutex_t mu;
  pthread_cond_t cv;
  int order[4];
  int len;
  int canceled_fired;
} timer_state;

typedef struct {
  timer_state *st;
  int tag;
} timer_arg;

static void on_timer(ext_reactor *r, uint64_t id, void *user) {
  (void)r;
  (void)id;
  timer_arg *a = user;
  pthread_mutex_lock(&a->st->mu);
  if (a->tag == 99) {
    a->st->canceled_fired = 1;
  } else if (a->st->len < 4) {
    a->st->order[a->st->len++] = a->tag;
  }
  pthread_cond_broadcast(&a->st->cv);
  pthread_mutex_unlock(&a->st->mu);
}

static void test_timers(void) {
  ext_reactor *r = NULL;
  CHECK(ext_reactor_create(&r) == EXT_PLEDGE_OK, "reactor create");
  CHECK(ext_reactor_start(r) == EXT_PLEDGE_OK, "reactor start");

  timer_state st;
  memset(&st, 0, sizeof st);
  pthread_mutex_init(&st.mu, NULL);
  pthread_cond_init(&st.cv, NULL);

  timer_arg a1 = {&st, 1}, a2 = {&st, 2}, ac = {&st, 99};
  uint64_t id1 = 0, id2 = 0, idc = 0;
  CHECK(ext_reactor_timer_add(r, 80, on_timer, &a2, &id2) == EXT_PLEDGE_OK, "timer 2");
  CHECK(ext_reactor_timer_add(r, 40, on_timer, &ac, &idc) == EXT_PLEDGE_OK, "timer cancel");
  CHECK(ext_reactor_timer_add(r, 15, on_timer, &a1, &id1) == EXT_PLEDGE_OK, "timer 1");
  CHECK(ext_reactor_timer_cancel(r, idc) == EXT_PLEDGE_OK, "cancel timer");

  pthread_mutex_lock(&st.mu);
  while (st.len < 2)
    pthread_cond_wait(&st.cv, &st.mu);
  pthread_mutex_unlock(&st.mu);

  CHECK(st.order[0] == 1 && st.order[1] == 2, "timer order: %d, %d", st.order[0], st.order[1]);
  CHECK(!st.canceled_fired, "canceled timer fired");

  pthread_cond_destroy(&st.cv);
  pthread_mutex_destroy(&st.mu);
  ext_reactor_destroy(r);
}

/* ---- Test 3: Multi-fd multiplexing + self-delete inside callback (POSIX) ---- */

#if !defined(_WIN32)
typedef struct {
  pthread_mutex_t mu;
  pthread_cond_t cv;
  int received;
  int target;
  int self_deleted;
  uint64_t watch_ids[8];
} mux_state;

typedef struct {
  mux_state *st;
  int idx;
  int self_delete;
} mux_arg;

static void on_socket_readable(ext_reactor *r, ext_reactor_fd fd,
                               uint32_t events, void *user) {
  mux_arg *a = user;
  if (!(events & (EXT_REACTOR_READ | EXT_REACTOR_HUP)))
    return;
  uint8_t buf[64];
  ssize_t n = read((int)fd, buf, sizeof buf);
  if (n > 0) {
    pthread_mutex_lock(&a->st->mu);
    a->st->received += (int)n;
    if (a->self_delete) {
      uint64_t wid = a->st->watch_ids[a->idx];
      pthread_mutex_unlock(&a->st->mu);
      CHECK(ext_reactor_del(r, wid) == EXT_PLEDGE_OK, "self delete in callback");
      pthread_mutex_lock(&a->st->mu);
      a->st->self_deleted = 1;
    }
    if (a->st->received >= a->st->target)
      pthread_cond_broadcast(&a->st->cv);
    pthread_mutex_unlock(&a->st->mu);
  }
}

static void test_multiplexing_and_self_delete(void) {
  ext_reactor *r = NULL;
  CHECK(ext_reactor_create(&r) == EXT_PLEDGE_OK, "reactor create");
  CHECK(ext_reactor_start(r) == EXT_PLEDGE_OK, "reactor start");

  int pairs[8][2];
  mux_state st;
  memset(&st, 0, sizeof st);
  pthread_mutex_init(&st.mu, NULL);
  pthread_cond_init(&st.cv, NULL);
  st.target = 8 * 4;

  mux_arg args[8];
  for (int i = 0; i < 8; i++) {
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, pairs[i]) == 0, "socketpair %d", i);
    fcntl(pairs[i][0], F_SETFL, fcntl(pairs[i][0], F_GETFL) | O_NONBLOCK);
    fcntl(pairs[i][1], F_SETFL, fcntl(pairs[i][1], F_GETFL) | O_NONBLOCK);
    args[i].st = &st;
    args[i].idx = i;
    args[i].self_delete = (i == 0);
    CHECK(ext_reactor_add(r, pairs[i][0], EXT_REACTOR_READ, on_socket_readable,
                          &args[i], &st.watch_ids[i]) == EXT_PLEDGE_OK,
          "add watch %d", i);
  }
  /* Duplicate registration of the same fd must fail cleanly with EXISTS. */
  uint64_t dup_id = 0;
  CHECK(ext_reactor_add(r, pairs[1][0], EXT_REACTOR_READ, on_socket_readable,
                        &args[1], &dup_id) == EXT_PLEDGE_EXISTS,
        "duplicate fd must return EXISTS");

  for (int i = 0; i < 8; i++) {
    const char msg[4] = {'p', 'i', 'n', (char)('0' + i)};
    CHECK(write(pairs[i][1], msg, 4) == 4, "write %d", i);
  }

  pthread_mutex_lock(&st.mu);
  while (st.received < st.target)
    pthread_cond_wait(&st.cv, &st.mu);
  pthread_mutex_unlock(&st.mu);

  CHECK(st.self_deleted == 1, "watch 0 did not self-delete");
  for (int i = 1; i < 8; i++)
    CHECK(ext_reactor_del(r, st.watch_ids[i]) == EXT_PLEDGE_OK, "del watch %d", i);
  for (int i = 0; i < 8; i++) {
    close(pairs[i][0]);
    close(pairs[i][1]);
  }
  pthread_cond_destroy(&st.cv);
  pthread_mutex_destroy(&st.mu);
  ext_reactor_destroy(r);
}
#endif

/* ---- Test 4: Worker pool concurrency, capacity backpressure, and drain ---- */

typedef struct {
  atomic_int done;
  pthread_mutex_t mu;
  pthread_cond_t cv;
  int release;
} pool_state;

static void blocking_job(void *user) {
  pool_state *st = user;
  pthread_mutex_lock(&st->mu);
  while (!st->release)
    pthread_cond_wait(&st->cv, &st->mu);
  pthread_mutex_unlock(&st->mu);
  atomic_fetch_add(&st->done, 1);
}

static void fast_job(void *user) {
  atomic_int *counter = user;
  atomic_fetch_add(counter, 1);
}

static void test_worker_pool(void) {
  ext_worker_pool *pool = NULL;
  CHECK(ext_worker_pool_create(4, 256, &pool) == EXT_PLEDGE_OK, "pool create");
  CHECK(ext_worker_pool_size(pool) == 4, "pool size");

  atomic_int counter = 0;
  for (int i = 0; i < 128; i++)
    CHECK(ext_worker_pool_submit(pool, fast_job, &counter) == EXT_PLEDGE_OK, "submit %d", i);

  ext_worker_pool_destroy(pool);
  CHECK(atomic_load(&counter) == 128, "pool must drain all queued tasks: got %d",
        atomic_load(&counter));

  /* Queue capacity limit test. */
  ext_worker_pool *small = NULL;
  CHECK(ext_worker_pool_create(1, 2, &small) == EXT_PLEDGE_OK, "small pool");
  pool_state st;
  memset(&st, 0, sizeof st);
  pthread_mutex_init(&st.mu, NULL);
  pthread_cond_init(&st.cv, NULL);
  int hit_cap = 0;
  int accepted = 0;
  for (int i = 0; i < 16; i++) {
    ext_pledge_status s = ext_worker_pool_submit(small, blocking_job, &st);
    if (s == EXT_PLEDGE_OK)
      accepted++;
    else if (s == EXT_PLEDGE_CAPACITY)
      hit_cap = 1;
    else
      CHECK(0, "unexpected submit status %d", s);
  }
  CHECK(hit_cap, "expected queue capacity backpressure");
  pthread_mutex_lock(&st.mu);
  st.release = 1;
  pthread_cond_broadcast(&st.cv);
  pthread_mutex_unlock(&st.mu);
  ext_worker_pool_destroy(small);
  CHECK(atomic_load(&st.done) == accepted, "all accepted blocking jobs finished");
  pthread_cond_destroy(&st.cv);
  pthread_mutex_destroy(&st.mu);
}

/* ---- Test 4b: An elastic pool runs a burst of blocking tasks side by side and
 * gives back the threads it grew once they idle ---- */

typedef struct {
  pthread_mutex_t mu;
  pthread_cond_t cv;
  int running;
  int release;
  atomic_int done;
} gate_state;

static void gated_job(void *user) {
  gate_state *g = user;
  pthread_mutex_lock(&g->mu);
  g->running++;
  pthread_cond_broadcast(&g->cv);
  while (!g->release)
    pthread_cond_wait(&g->cv, &g->mu);
  pthread_mutex_unlock(&g->mu);
  atomic_fetch_add(&g->done, 1);
}

static void test_elastic_pool(void) {
  enum { WARM = 2, BURST = 12 };
  ext_worker_pool *pool = NULL;
  CHECK(ext_worker_pool_create_elastic(WARM, 32, 64, &pool) == EXT_PLEDGE_OK, "elastic create");
  ext_worker_pool_set_idle_ms(pool, 50);
  gate_state g;
  memset(&g, 0, sizeof g);
  pthread_mutex_init(&g.mu, NULL);
  pthread_cond_init(&g.cv, NULL);

  /* Submitted back to back, before any warm worker wakes: every task must still
   * get a thread, or the later ones wait behind the blocked earlier ones. */
  for (int i = 0; i < BURST; i++)
    CHECK(ext_worker_pool_submit(pool, gated_job, &g) == EXT_PLEDGE_OK, "burst submit %d", i);
  int64_t until = now_ms() + 2000;
  pthread_mutex_lock(&g.mu);
  while (g.running < BURST && now_ms() < until) {
    pthread_mutex_unlock(&g.mu);
    struct timespec pause = {0, 5 * 1000000};
    nanosleep(&pause, NULL);
    pthread_mutex_lock(&g.mu);
  }
  int running = g.running;
  g.release = 1;
  pthread_cond_broadcast(&g.cv);
  pthread_mutex_unlock(&g.mu);
  CHECK(running == BURST, "all %d blocking tasks run at once, got %d", BURST, running);
  CHECK(ext_worker_pool_size(pool) >= BURST, "pool grew to the burst");

  /* The grown threads exit after idling; the warm ones stay. */
  until = now_ms() + 3000;
  while (ext_worker_pool_size(pool) > WARM && now_ms() < until) {
    struct timespec pause = {0, 10 * 1000000};
    nanosleep(&pause, NULL);
  }
  CHECK(ext_worker_pool_size(pool) == WARM, "idle threads retire to the warm minimum, have %zu",
        ext_worker_pool_size(pool));

  /* Retired slots are reused: a second burst grows again and completes. */
  g.release = 0;
  g.running = 0;
  atomic_store(&g.done, 0);
  for (int i = 0; i < BURST; i++)
    CHECK(ext_worker_pool_submit(pool, gated_job, &g) == EXT_PLEDGE_OK, "second burst %d", i);
  until = now_ms() + 2000;
  pthread_mutex_lock(&g.mu);
  while (g.running < BURST && now_ms() < until) {
    pthread_mutex_unlock(&g.mu);
    struct timespec pause = {0, 5 * 1000000};
    nanosleep(&pause, NULL);
    pthread_mutex_lock(&g.mu);
  }
  running = g.running;
  g.release = 1;
  pthread_cond_broadcast(&g.cv);
  pthread_mutex_unlock(&g.mu);
  CHECK(running == BURST, "second burst runs at once, got %d", running);
  ext_worker_pool_destroy(pool);
  CHECK(atomic_load(&g.done) == BURST, "second burst finished");
  pthread_cond_destroy(&g.cv);
  pthread_mutex_destroy(&g.mu);
}

/* ---- Test 4c: A task may destroy the pool that runs it (it held the last
 * reference), and the other workers are still joined ---- */

typedef struct {
  ext_worker_pool *pool;
  atomic_int destroyed;
} self_destroy_state;

static void destroy_own_pool(void *user) {
  self_destroy_state *st = user;
  ext_worker_pool_destroy(st->pool);
  atomic_store(&st->destroyed, 1);
}

static void test_pool_destroyed_by_its_task(void) {
  self_destroy_state st = {NULL, 0};
  CHECK(ext_worker_pool_create_elastic(3, 8, 16, &st.pool) == EXT_PLEDGE_OK, "pool");
  CHECK(ext_worker_pool_submit(st.pool, destroy_own_pool, &st) == EXT_PLEDGE_OK, "submit");
  int64_t until = now_ms() + 2000;
  while (!atomic_load(&st.destroyed) && now_ms() < until) {
    struct timespec pause = {0, 2 * 1000000};
    nanosleep(&pause, NULL);
  }
  CHECK(atomic_load(&st.destroyed), "the task destroyed its own pool and returned");
}

/* ---- Test 4d: Reasons on one notifier are independent ---- */

static void test_notifier_reasons(void) {
  ext_notifier n;
  CHECK(ext_notifier_init(&n) == EXT_PLEDGE_OK, "notifier init");
#if !defined(_WIN32)
  struct pollfd p = {(int)ext_notifier_fd(&n), POLLIN, 0};
  ext_notifier_set(&n, EXT_NOTIFY_RESULTS, 1);
  ext_notifier_signal(&n);
  ext_notifier_clear(&n); /* events cleared: results still pending */
  CHECK(poll(&p, 1, 0) == 1, "readable while results remain");
  ext_notifier_set(&n, EXT_NOTIFY_RESULTS, 0);
  CHECK(poll(&p, 1, 0) == 0, "quiet once every reason is cleared");
#endif
  ext_notifier_destroy(&n);
}

/* ---- Test 5: Level-triggered notifier + external OS poll integration ---- */

static void test_notifier(void) {
  ext_notifier n;
  CHECK(ext_notifier_init(&n) == EXT_PLEDGE_OK, "notifier init");
  ext_reactor_fd fd = ext_notifier_fd(&n);
  CHECK(fd != EXT_REACTOR_INVALID_FD, "valid notifier fd");

#if !defined(_WIN32)
  struct pollfd p = {(int)fd, POLLIN, 0};
  CHECK(poll(&p, 1, 0) == 0, "notifier initially quiet");
  ext_notifier_signal(&n);
  ext_notifier_signal(&n); /* idempotent */
  CHECK(poll(&p, 1, 50) == 1 && (p.revents & POLLIN), "notifier signaled");
  /* Still readable until cleared (level-triggered). */
  CHECK(poll(&p, 1, 0) == 1, "notifier stays signaled");
  ext_notifier_clear(&n);
  CHECK(poll(&p, 1, 0) == 0, "notifier quiet after clear");
#else
  CHECK(WaitForSingleObject((HANDLE)fd, 0) == WAIT_TIMEOUT, "notifier quiet");
  ext_notifier_signal(&n);
  CHECK(WaitForSingleObject((HANDLE)fd, 50) == WAIT_OBJECT_0, "notifier signaled");
  ext_notifier_clear(&n);
  CHECK(WaitForSingleObject((HANDLE)fd, 0) == WAIT_TIMEOUT, "notifier cleared");
#endif
  ext_notifier_destroy(&n);
}

/* ---- Test 6: Shared runtime acquire/release lifecycle ---- */

static void test_runtime_lifecycle(void) {
  ext_runtime *r1 = NULL, *r2 = NULL;
  CHECK(ext_runtime_acquire(&r1) == EXT_PLEDGE_OK, "acquire 1");
  CHECK(ext_runtime_acquire(&r2) == EXT_PLEDGE_OK, "acquire 2");
  CHECK(r1 == r2, "shared runtime singleton");
  CHECK(ext_runtime_reactor(r1) != NULL && ext_runtime_workers(r1) != NULL, "components");

  atomic_int ran = 0;
  CHECK(ext_worker_pool_submit(ext_runtime_workers(r1), fast_job, &ran) == EXT_PLEDGE_OK,
        "submit to runtime workers");
  ext_runtime_release(r1);
  ext_runtime_release(r2);
  CHECK(atomic_load(&ran) == 1, "runtime drained worker before shutdown");

  /* Re-acquire after full release must start cleanly again. */
  ext_runtime *r3 = NULL;
  CHECK(ext_runtime_acquire(&r3) == EXT_PLEDGE_OK, "acquire 3");
  ext_runtime_release(r3);
}

int main(void) {
  test_post_and_wakeup();
  test_timers();
#if !defined(_WIN32)
  test_multiplexing_and_self_delete();
#endif
  test_worker_pool();
  test_elastic_pool();
  test_pool_destroyed_by_its_task();
  test_notifier_reasons();
  test_notifier();
  test_runtime_lifecycle();
  printf("reactor ok\n");
  return 0;
}

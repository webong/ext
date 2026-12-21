#define _GNU_SOURCE
#include "reactor.h"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#define EXT_REACTOR_IOCP 1
#elif defined(EXT_REACTOR_USE_POLL)
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#define EXT_REACTOR_POLL 1
#elif defined(__linux__)
#include <fcntl.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#define EXT_REACTOR_EPOLL 1
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) ||    \
    defined(__NetBSD__) || defined(__DragonFly__)
#include <fcntl.h>
#include <sys/event.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#define EXT_REACTOR_KQUEUE 1
#else
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#define EXT_REACTOR_POLL 1
#endif

static int64_t reactor_now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

#if defined(_WIN32)
typedef DWORD ext_tid;
static ext_tid current_tid(void) { return GetCurrentThreadId(); }
static int same_tid(ext_tid a, ext_tid b) { return a == b; }
#else
typedef pthread_t ext_tid;
static ext_tid current_tid(void) { return pthread_self(); }
static int same_tid(ext_tid a, ext_tid b) { return pthread_equal(a, b) != 0; }
#endif

/* ---- Cross-platform level-triggered readiness notifier ---- */

#if !defined(_WIN32) && !(defined(__linux__) && !defined(EXT_REACTOR_USE_POLL))
static int set_cloexec_nonblock(int fd) {
  int flags = fcntl(fd, F_GETFD);
  if (flags < 0 || fcntl(fd, F_SETFD, flags | FD_CLOEXEC) < 0)
    return -1;
  flags = fcntl(fd, F_GETFL);
  if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0)
    return -1;
  return 0;
}
#endif

ext_pledge_status ext_notifier_init(ext_notifier *n) {
  if (!n)
    return EXT_PLEDGE_INVALID;
  memset(n, 0, sizeof *n);
  if (pthread_mutex_init(&n->mu, NULL))
    return EXT_PLEDGE_IO;
#if defined(_WIN32)
  n->event = CreateEventW(NULL, TRUE, FALSE, NULL);
  if (!n->event) {
    pthread_mutex_destroy(&n->mu);
    return EXT_PLEDGE_IO;
  }
#elif defined(__linux__) && !defined(EXT_REACTOR_USE_POLL)
  n->efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  if (n->efd < 0) {
    pthread_mutex_destroy(&n->mu);
    return EXT_PLEDGE_IO;
  }
#else
  n->fds[0] = n->fds[1] = -1;
  if (pipe(n->fds) < 0) {
    pthread_mutex_destroy(&n->mu);
    return EXT_PLEDGE_IO;
  }
  if (set_cloexec_nonblock(n->fds[0]) < 0 ||
      set_cloexec_nonblock(n->fds[1]) < 0) {
    close(n->fds[0]);
    close(n->fds[1]);
    n->fds[0] = n->fds[1] = -1;
    pthread_mutex_destroy(&n->mu);
    return EXT_PLEDGE_IO;
  }
#endif
  return EXT_PLEDGE_OK;
}

void ext_notifier_destroy(ext_notifier *n) {
  if (!n)
    return;
#if defined(_WIN32)
  if (n->event) {
    CloseHandle((HANDLE)n->event);
    n->event = NULL;
  }
#elif defined(__linux__) && !defined(EXT_REACTOR_USE_POLL)
  if (n->efd >= 0) {
    close(n->efd);
    n->efd = -1;
  }
#else
  if (n->fds[0] >= 0) {
    close(n->fds[0]);
    n->fds[0] = -1;
  }
  if (n->fds[1] >= 0) {
    close(n->fds[1]);
    n->fds[1] = -1;
  }
#endif
  pthread_mutex_destroy(&n->mu);
}

void ext_notifier_set(ext_notifier *n, unsigned reason, int on) {
  if (!n)
    return;
  pthread_mutex_lock(&n->mu);
  unsigned was = n->signaled;
  unsigned now = on ? was | reason : was & ~reason;
  if (!was && now) {
#if defined(_WIN32)
    if (n->event)
      SetEvent((HANDLE)n->event);
#elif defined(__linux__) && !defined(EXT_REACTOR_USE_POLL)
    if (n->efd >= 0) {
      uint64_t one = 1;
      ssize_t r;
      do {
        r = write(n->efd, &one, sizeof one);
      } while (r < 0 && errno == EINTR);
    }
#else
    if (n->fds[1] >= 0) {
      uint8_t b = 1;
      ssize_t r;
      do {
        r = write(n->fds[1], &b, 1);
      } while (r < 0 && errno == EINTR);
    }
#endif
  } else if (was && !now) {
#if defined(_WIN32)
    if (n->event)
      ResetEvent((HANDLE)n->event);
#elif defined(__linux__) && !defined(EXT_REACTOR_USE_POLL)
    if (n->efd >= 0) {
      uint64_t v = 0;
      while (read(n->efd, &v, sizeof v) > 0) {
      }
    }
#else
    if (n->fds[0] >= 0) {
      uint8_t buf[64];
      while (read(n->fds[0], buf, sizeof buf) > 0) {
      }
    }
#endif
  }
  n->signaled = now;
  pthread_mutex_unlock(&n->mu);
}

void ext_notifier_signal(ext_notifier *n) { ext_notifier_set(n, EXT_NOTIFY_EVENTS, 1); }

void ext_notifier_clear(ext_notifier *n) { ext_notifier_set(n, EXT_NOTIFY_EVENTS, 0); }

ext_reactor_fd ext_notifier_fd(const ext_notifier *n) {
  if (!n)
    return EXT_REACTOR_INVALID_FD;
#if defined(_WIN32)
  return n->event ? (ext_reactor_fd)(uintptr_t)n->event
                  : EXT_REACTOR_INVALID_FD;
#elif defined(__linux__) && !defined(EXT_REACTOR_USE_POLL)
  return n->efd >= 0 ? (ext_reactor_fd)n->efd : EXT_REACTOR_INVALID_FD;
#else
  return n->fds[0] >= 0 ? (ext_reactor_fd)n->fds[0] : EXT_REACTOR_INVALID_FD;
#endif
}

/* ---- Reactor internals ---- */

typedef struct {
  uint64_t id;
  ext_reactor_fd fd;
  uint32_t events;
  ext_reactor_io_fn cb;
  void *user;
  int active;
} watch_entry;

typedef struct {
  uint64_t id;
  int64_t deadline_ms;
  ext_reactor_timer_fn cb;
  void *user;
  int active;
} timer_entry;

typedef struct posted_task {
  ext_reactor_task_fn cb;
  void *user;
  struct posted_task *next;
} posted_task;

typedef struct {
  uint64_t id;
  uint32_t revents;
} ready_item;

#define EXT_KQUEUE_WAKE_IDENT ((uintptr_t)1)
#define EXT_IOCP_WAKE_KEY ((ULONG_PTR)1)
#define EXT_REACTOR_BATCH 64

struct ext_reactor {
  pthread_mutex_t mu;
  pthread_cond_t state_cv;

  watch_entry *watches;
  size_t watch_len;
  size_t watch_cap;
  uint64_t next_watch_id;

  timer_entry *timers;
  size_t timer_len;
  size_t timer_cap;
  uint64_t next_timer_id;

  posted_task *task_head;
  posted_task *task_tail;

  int has_loop_tid;
  ext_tid loop_tid;
  int polling;
  uint64_t dispatching_watch;
  uint64_t dispatching_timer;

  int started;
  int stop;
  pthread_t thread;

#if defined(EXT_REACTOR_KQUEUE)
  int kq;
#elif defined(EXT_REACTOR_EPOLL)
  int epfd;
  int wake_fd;
#elif defined(EXT_REACTOR_IOCP)
  HANDLE iocp;
#elif defined(EXT_REACTOR_POLL)
  int wake_pipe[2];
#endif
};

static void wake_os(ext_reactor *r) {
#if defined(EXT_REACTOR_KQUEUE)
  struct kevent kev;
  EV_SET(&kev, EXT_KQUEUE_WAKE_IDENT, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
  (void)kevent(r->kq, &kev, 1, NULL, 0, NULL);
#elif defined(EXT_REACTOR_EPOLL)
  uint64_t one = 1;
  ssize_t n;
  do {
    n = write(r->wake_fd, &one, sizeof one);
  } while (n < 0 && errno == EINTR);
#elif defined(EXT_REACTOR_IOCP)
  PostQueuedCompletionStatus(r->iocp, 0, EXT_IOCP_WAKE_KEY, NULL);
#elif defined(EXT_REACTOR_POLL)
  uint8_t b = 1;
  ssize_t n;
  do {
    n = write(r->wake_pipe[1], &b, 1);
  } while (n < 0 && errno == EINTR);
#endif
}

static ext_pledge_status os_add_watch(ext_reactor *r, ext_reactor_fd fd,
                                      uint64_t id, uint32_t events) {
#if defined(EXT_REACTOR_KQUEUE)
  struct kevent ch[2];
  int n = 0;
  if (events & EXT_REACTOR_READ) {
    EV_SET(&ch[n], (uintptr_t)fd, EVFILT_READ, EV_ADD | EV_ENABLE, 0, 0,
           (void *)(uintptr_t)id);
    n++;
  }
  if (events & EXT_REACTOR_WRITE) {
    EV_SET(&ch[n], (uintptr_t)fd, EVFILT_WRITE, EV_ADD | EV_ENABLE, 0, 0,
           (void *)(uintptr_t)id);
    n++;
  }
  if (n > 0 && kevent(r->kq, ch, n, NULL, 0, NULL) < 0)
    return EXT_PLEDGE_IO;
  return EXT_PLEDGE_OK;
#elif defined(EXT_REACTOR_EPOLL)
  struct epoll_event ev;
  memset(&ev, 0, sizeof ev);
  if (events & EXT_REACTOR_READ)
    ev.events |= EPOLLIN;
  if (events & EXT_REACTOR_WRITE)
    ev.events |= EPOLLOUT;
#ifdef EPOLLRDHUP
  ev.events |= EPOLLRDHUP;
#endif
  ev.data.u64 = id;
  if (epoll_ctl(r->epfd, EPOLL_CTL_ADD, (int)fd, &ev) < 0)
    return errno == EEXIST ? EXT_PLEDGE_EXISTS : EXT_PLEDGE_IO;
  return EXT_PLEDGE_OK;
#else
  (void)r;
  (void)fd;
  (void)id;
  (void)events;
  return EXT_PLEDGE_OK;
#endif
}

static ext_pledge_status os_mod_watch(ext_reactor *r, ext_reactor_fd fd,
                                      uint64_t id, uint32_t old_events,
                                      uint32_t new_events) {
#if defined(EXT_REACTOR_KQUEUE)
  struct kevent ch[2];
  int n = 0;
  int old_r = (old_events & EXT_REACTOR_READ) != 0;
  int new_r = (new_events & EXT_REACTOR_READ) != 0;
  int old_w = (old_events & EXT_REACTOR_WRITE) != 0;
  int new_w = (new_events & EXT_REACTOR_WRITE) != 0;
  if (old_r != new_r) {
    EV_SET(&ch[n], (uintptr_t)fd, EVFILT_READ,
           new_r ? (EV_ADD | EV_ENABLE) : EV_DELETE, 0, 0,
           (void *)(uintptr_t)id);
    n++;
  }
  if (old_w != new_w) {
    EV_SET(&ch[n], (uintptr_t)fd, EVFILT_WRITE,
           new_w ? (EV_ADD | EV_ENABLE) : EV_DELETE, 0, 0,
           (void *)(uintptr_t)id);
    n++;
  }
  if (n > 0 && kevent(r->kq, ch, n, NULL, 0, NULL) < 0)
    return EXT_PLEDGE_IO;
  return EXT_PLEDGE_OK;
#elif defined(EXT_REACTOR_EPOLL)
  (void)old_events;
  struct epoll_event ev;
  memset(&ev, 0, sizeof ev);
  if (new_events & EXT_REACTOR_READ)
    ev.events |= EPOLLIN;
  if (new_events & EXT_REACTOR_WRITE)
    ev.events |= EPOLLOUT;
#ifdef EPOLLRDHUP
  ev.events |= EPOLLRDHUP;
#endif
  ev.data.u64 = id;
  if (epoll_ctl(r->epfd, EPOLL_CTL_MOD, (int)fd, &ev) < 0)
    return EXT_PLEDGE_IO;
  return EXT_PLEDGE_OK;
#else
  (void)r;
  (void)fd;
  (void)id;
  (void)old_events;
  (void)new_events;
  return EXT_PLEDGE_OK;
#endif
}

static void os_del_watch(ext_reactor *r, ext_reactor_fd fd, uint32_t events) {
#if defined(EXT_REACTOR_KQUEUE)
  struct kevent ch[2];
  int n = 0;
  if (events & EXT_REACTOR_READ) {
    EV_SET(&ch[n], (uintptr_t)fd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
    n++;
  }
  if (events & EXT_REACTOR_WRITE) {
    EV_SET(&ch[n], (uintptr_t)fd, EVFILT_WRITE, EV_DELETE, 0, 0, NULL);
    n++;
  }
  if (n > 0)
    (void)kevent(r->kq, ch, n, NULL, 0, NULL);
#elif defined(EXT_REACTOR_EPOLL)
  (void)events;
  (void)epoll_ctl(r->epfd, EPOLL_CTL_DEL, (int)fd, NULL);
#else
  (void)r;
  (void)fd;
  (void)events;
#endif
}

static watch_entry *find_watch_locked(ext_reactor *r, uint64_t id) {
  for (size_t i = 0; i < r->watch_len; i++) {
    if (r->watches[i].active && r->watches[i].id == id)
      return &r->watches[i];
  }
  return NULL;
}

#if defined(EXT_REACTOR_KQUEUE)
static watch_entry *find_watch_kqueue_locked(ext_reactor *r, ext_reactor_fd fd,
                                             uintptr_t id_tag) {
  for (size_t i = 0; i < r->watch_len; i++) {
    if (r->watches[i].active && r->watches[i].fd == fd &&
        (uintptr_t)r->watches[i].id == id_tag)
      return &r->watches[i];
  }
  return NULL;
}
#endif

static void compact_watches_locked(ext_reactor *r) {
  size_t out = 0;
  for (size_t i = 0; i < r->watch_len; i++) {
    if (r->watches[i].active) {
      if (out != i)
        r->watches[out] = r->watches[i];
      out++;
    }
  }
  r->watch_len = out;
}

static void compact_timers_locked(ext_reactor *r) {
  size_t out = 0;
  for (size_t i = 0; i < r->timer_len; i++) {
    if (r->timers[i].active) {
      if (out != i)
        r->timers[out] = r->timers[i];
      out++;
    }
  }
  r->timer_len = out;
}

static int64_t earliest_timer_locked(const ext_reactor *r) {
  int64_t best = -1;
  for (size_t i = 0; i < r->timer_len; i++) {
    if (!r->timers[i].active)
      continue;
    if (best < 0 || r->timers[i].deadline_ms < best)
      best = r->timers[i].deadline_ms;
  }
  return best;
}

const char *ext_reactor_backend_name(const ext_reactor *r) {
  (void)r;
#if defined(EXT_REACTOR_KQUEUE)
  return "kqueue";
#elif defined(EXT_REACTOR_EPOLL)
  return "epoll";
#elif defined(EXT_REACTOR_IOCP)
  return "iocp";
#else
  return "poll";
#endif
}

ext_pledge_status ext_reactor_create(ext_reactor **out) {
  if (!out)
    return EXT_PLEDGE_INVALID;
  *out = NULL;
  ext_reactor *r = calloc(1, sizeof *r);
  if (!r)
    return EXT_PLEDGE_NOMEM;
  r->next_watch_id = 1;
  r->next_timer_id = 1;
  if (pthread_mutex_init(&r->mu, NULL)) {
    free(r);
    return EXT_PLEDGE_IO;
  }
  if (pthread_cond_init(&r->state_cv, NULL)) {
    pthread_mutex_destroy(&r->mu);
    free(r);
    return EXT_PLEDGE_IO;
  }

#if defined(EXT_REACTOR_KQUEUE)
  r->kq = kqueue();
  if (r->kq < 0 || fcntl(r->kq, F_SETFD, FD_CLOEXEC) < 0) {
    if (r->kq >= 0)
      close(r->kq);
    pthread_cond_destroy(&r->state_cv);
    pthread_mutex_destroy(&r->mu);
    free(r);
    return EXT_PLEDGE_IO;
  }
  struct kevent kev;
  EV_SET(&kev, EXT_KQUEUE_WAKE_IDENT, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0,
         NULL);
  if (kevent(r->kq, &kev, 1, NULL, 0, NULL) < 0) {
    close(r->kq);
    pthread_cond_destroy(&r->state_cv);
    pthread_mutex_destroy(&r->mu);
    free(r);
    return EXT_PLEDGE_IO;
  }
#elif defined(EXT_REACTOR_EPOLL)
  r->epfd = epoll_create1(EPOLL_CLOEXEC);
  r->wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  if (r->epfd < 0 || r->wake_fd < 0) {
    if (r->wake_fd >= 0)
      close(r->wake_fd);
    if (r->epfd >= 0)
      close(r->epfd);
    pthread_cond_destroy(&r->state_cv);
    pthread_mutex_destroy(&r->mu);
    free(r);
    return EXT_PLEDGE_IO;
  }
  struct epoll_event ev;
  memset(&ev, 0, sizeof ev);
  ev.events = EPOLLIN;
  ev.data.u64 = 0; /* 0 = wakeup sentinel; watch IDs start at 1 */
  if (epoll_ctl(r->epfd, EPOLL_CTL_ADD, r->wake_fd, &ev) < 0) {
    close(r->wake_fd);
    close(r->epfd);
    pthread_cond_destroy(&r->state_cv);
    pthread_mutex_destroy(&r->mu);
    free(r);
    return EXT_PLEDGE_IO;
  }
#elif defined(EXT_REACTOR_IOCP)
  r->iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1);
  if (!r->iocp) {
    pthread_cond_destroy(&r->state_cv);
    pthread_mutex_destroy(&r->mu);
    free(r);
    return EXT_PLEDGE_IO;
  }
#elif defined(EXT_REACTOR_POLL)
  r->wake_pipe[0] = r->wake_pipe[1] = -1;
  if (pipe(r->wake_pipe) < 0 || set_cloexec_nonblock(r->wake_pipe[0]) < 0 ||
      set_cloexec_nonblock(r->wake_pipe[1]) < 0) {
    if (r->wake_pipe[0] >= 0)
      close(r->wake_pipe[0]);
    if (r->wake_pipe[1] >= 0)
      close(r->wake_pipe[1]);
    pthread_cond_destroy(&r->state_cv);
    pthread_mutex_destroy(&r->mu);
    free(r);
    return EXT_PLEDGE_IO;
  }
#endif

  *out = r;
  return EXT_PLEDGE_OK;
}

void ext_reactor_destroy(ext_reactor *r) {
  if (!r)
    return;
  ext_reactor_stop(r);

  pthread_mutex_lock(&r->mu);
  posted_task *t = r->task_head;
  r->task_head = r->task_tail = NULL;
  while (t) {
    posted_task *next = t->next;
    free(t);
    t = next;
  }
  free(r->watches);
  r->watches = NULL;
  r->watch_len = r->watch_cap = 0;
  free(r->timers);
  r->timers = NULL;
  r->timer_len = r->timer_cap = 0;
  pthread_mutex_unlock(&r->mu);

#if defined(EXT_REACTOR_KQUEUE)
  if (r->kq >= 0)
    close(r->kq);
#elif defined(EXT_REACTOR_EPOLL)
  if (r->wake_fd >= 0)
    close(r->wake_fd);
  if (r->epfd >= 0)
    close(r->epfd);
#elif defined(EXT_REACTOR_IOCP)
  if (r->iocp)
    CloseHandle(r->iocp);
#elif defined(EXT_REACTOR_POLL)
  if (r->wake_pipe[0] >= 0)
    close(r->wake_pipe[0]);
  if (r->wake_pipe[1] >= 0)
    close(r->wake_pipe[1]);
#endif
  pthread_cond_destroy(&r->state_cv);
  pthread_mutex_destroy(&r->mu);
  free(r);
}

ext_pledge_status ext_reactor_add(ext_reactor *r, ext_reactor_fd fd,
                                  uint32_t events, ext_reactor_io_fn cb,
                                  void *user, uint64_t *id_out) {
  if (!r || fd == EXT_REACTOR_INVALID_FD || !cb ||
      !(events & (EXT_REACTOR_READ | EXT_REACTOR_WRITE)))
    return EXT_PLEDGE_INVALID;

  uint32_t mask = events & (EXT_REACTOR_READ | EXT_REACTOR_WRITE);
  pthread_mutex_lock(&r->mu);
  for (size_t i = 0; i < r->watch_len; i++) {
    if (r->watches[i].active && r->watches[i].fd == fd) {
      pthread_mutex_unlock(&r->mu);
      return EXT_PLEDGE_EXISTS;
    }
  }
  if (r->watch_len == r->watch_cap) {
    size_t cap = r->watch_cap ? r->watch_cap * 2 : 16;
    watch_entry *grown = realloc(r->watches, cap * sizeof *grown);
    if (!grown) {
      pthread_mutex_unlock(&r->mu);
      return EXT_PLEDGE_NOMEM;
    }
    r->watches = grown;
    r->watch_cap = cap;
  }
  uint64_t id = r->next_watch_id++;
  ext_pledge_status s = os_add_watch(r, fd, id, mask);
  if (s != EXT_PLEDGE_OK) {
    pthread_mutex_unlock(&r->mu);
    return s;
  }
  watch_entry *w = &r->watches[r->watch_len++];
  w->id = id;
  w->fd = fd;
  w->events = mask;
  w->cb = cb;
  w->user = user;
  w->active = 1;
  if (id_out)
    *id_out = id;
#if defined(EXT_REACTOR_POLL) || defined(EXT_REACTOR_IOCP)
  wake_os(r);
#endif
  pthread_mutex_unlock(&r->mu);
  return EXT_PLEDGE_OK;
}

ext_pledge_status ext_reactor_mod(ext_reactor *r, uint64_t id,
                                  uint32_t events) {
  if (!r || !id || !(events & (EXT_REACTOR_READ | EXT_REACTOR_WRITE)))
    return EXT_PLEDGE_INVALID;
  uint32_t mask = events & (EXT_REACTOR_READ | EXT_REACTOR_WRITE);
  pthread_mutex_lock(&r->mu);
  watch_entry *w = find_watch_locked(r, id);
  if (!w) {
    pthread_mutex_unlock(&r->mu);
    return EXT_PLEDGE_NOT_FOUND;
  }
  if (w->events != mask) {
    ext_pledge_status s = os_mod_watch(r, w->fd, w->id, w->events, mask);
    if (s != EXT_PLEDGE_OK) {
      pthread_mutex_unlock(&r->mu);
      return s;
    }
    w->events = mask;
#if defined(EXT_REACTOR_POLL) || defined(EXT_REACTOR_IOCP)
    wake_os(r);
#endif
  }
  pthread_mutex_unlock(&r->mu);
  return EXT_PLEDGE_OK;
}

ext_pledge_status ext_reactor_del(ext_reactor *r, uint64_t id) {
  if (!r || !id)
    return EXT_PLEDGE_INVALID;
  pthread_mutex_lock(&r->mu);
  int on_loop = r->has_loop_tid && same_tid(r->loop_tid, current_tid());
  watch_entry *w = find_watch_locked(r, id);
  if (!w) {
    /* Even if the callback self-deleted this watch, wait for it to finish
     * before returning to another thread that is about to close(fd)/free(user). */
    if (!on_loop) {
      while (r->dispatching_watch == id)
        pthread_cond_wait(&r->state_cv, &r->mu);
    }
    pthread_mutex_unlock(&r->mu);
    return EXT_PLEDGE_NOT_FOUND;
  }
  ext_reactor_fd fd = w->fd;
  uint32_t events = w->events;
  w->active = 0;
  os_del_watch(r, fd, events);

  if (!on_loop) {
#if defined(EXT_REACTOR_POLL) || defined(EXT_REACTOR_IOCP)
    while (r->polling || r->dispatching_watch == id) {
      wake_os(r);
      pthread_cond_wait(&r->state_cv, &r->mu);
    }
#else
    while (r->dispatching_watch == id) {
      pthread_cond_wait(&r->state_cv, &r->mu);
    }
#endif
  }
  if (!r->polling && !r->dispatching_watch)
    compact_watches_locked(r);
  pthread_mutex_unlock(&r->mu);
  return EXT_PLEDGE_OK;
}

ext_pledge_status ext_reactor_timer_add(ext_reactor *r, uint64_t delay_ms,
                                        ext_reactor_timer_fn cb, void *user,
                                        uint64_t *id_out) {
  if (!r || !cb)
    return EXT_PLEDGE_INVALID;
  int64_t now = reactor_now_ms();
  int64_t deadline =
      delay_ms > (uint64_t)(INT64_MAX - now) ? INT64_MAX : now + (int64_t)delay_ms;

  pthread_mutex_lock(&r->mu);
  int64_t prev_earliest = earliest_timer_locked(r);
  if (r->timer_len == r->timer_cap) {
    size_t cap = r->timer_cap ? r->timer_cap * 2 : 16;
    timer_entry *grown = realloc(r->timers, cap * sizeof *grown);
    if (!grown) {
      pthread_mutex_unlock(&r->mu);
      return EXT_PLEDGE_NOMEM;
    }
    r->timers = grown;
    r->timer_cap = cap;
  }
  uint64_t id = r->next_timer_id++;
  timer_entry *t = &r->timers[r->timer_len++];
  t->id = id;
  t->deadline_ms = deadline;
  t->cb = cb;
  t->user = user;
  t->active = 1;
  if (id_out)
    *id_out = id;
  if (prev_earliest < 0 || deadline < prev_earliest)
    wake_os(r);
  pthread_mutex_unlock(&r->mu);
  return EXT_PLEDGE_OK;
}

ext_pledge_status ext_reactor_timer_cancel(ext_reactor *r, uint64_t id) {
  if (!r || !id)
    return EXT_PLEDGE_INVALID;
  pthread_mutex_lock(&r->mu);
  int found = 0;
  for (size_t i = 0; i < r->timer_len; i++) {
    if (r->timers[i].active && r->timers[i].id == id) {
      r->timers[i].active = 0;
      found = 1;
      break;
    }
  }
  int on_loop = r->has_loop_tid && same_tid(r->loop_tid, current_tid());
  if (!on_loop) {
    while (r->dispatching_timer == id)
      pthread_cond_wait(&r->state_cv, &r->mu);
  }
  if (!r->dispatching_timer)
    compact_timers_locked(r);
  pthread_mutex_unlock(&r->mu);
  return found ? EXT_PLEDGE_OK : EXT_PLEDGE_NOT_FOUND;
}

ext_pledge_status ext_reactor_post(ext_reactor *r, ext_reactor_task_fn cb,
                                   void *user) {
  if (!r || !cb)
    return EXT_PLEDGE_INVALID;
  posted_task *task = malloc(sizeof *task);
  if (!task)
    return EXT_PLEDGE_NOMEM;
  task->cb = cb;
  task->user = user;
  task->next = NULL;

  pthread_mutex_lock(&r->mu);
  if (r->task_tail)
    r->task_tail->next = task;
  else
    r->task_head = task;
  r->task_tail = task;
  wake_os(r);
  pthread_mutex_unlock(&r->mu);
  return EXT_PLEDGE_OK;
}

void ext_reactor_wake(ext_reactor *r) {
  if (!r)
    return;
  pthread_mutex_lock(&r->mu);
  wake_os(r);
  pthread_mutex_unlock(&r->mu);
}

static void add_ready(ready_item *batch, size_t *count, uint64_t id,
                      uint32_t mask) {
  for (size_t i = 0; i < *count; i++) {
    if (batch[i].id == id) {
      batch[i].revents |= mask;
      return;
    }
  }
  if (*count < EXT_REACTOR_BATCH) {
    batch[*count].id = id;
    batch[*count].revents = mask;
    (*count)++;
  }
}

static int drain_tasks_locked(ext_reactor *r) {
  int count = 0;
  while (r->task_head) {
    posted_task *t = r->task_head;
    r->task_head = t->next;
    if (!r->task_head)
      r->task_tail = NULL;
    ext_reactor_task_fn cb = t->cb;
    void *user = t->user;
    free(t);
    pthread_mutex_unlock(&r->mu);
    cb(r, user);
    count++;
    pthread_mutex_lock(&r->mu);
  }
  return count;
}

static int fire_timers_locked(ext_reactor *r) {
  int count = 0;
  int64_t now = reactor_now_ms();
  for (;;) {
    size_t best_idx = SIZE_MAX;
    int64_t best_deadline = INT64_MAX;
    for (size_t i = 0; i < r->timer_len; i++) {
      if (r->timers[i].active && r->timers[i].deadline_ms <= now &&
          r->timers[i].deadline_ms < best_deadline) {
        best_deadline = r->timers[i].deadline_ms;
        best_idx = i;
      }
    }
    if (best_idx == SIZE_MAX)
      break;
    uint64_t id = r->timers[best_idx].id;
    ext_reactor_timer_fn cb = r->timers[best_idx].cb;
    void *user = r->timers[best_idx].user;
    r->timers[best_idx].active = 0;
    r->dispatching_timer = id;
    pthread_mutex_unlock(&r->mu);
    cb(r, id, user);
    count++;
    pthread_mutex_lock(&r->mu);
    r->dispatching_timer = 0;
    pthread_cond_broadcast(&r->state_cv);
  }
  compact_timers_locked(r);
  return count;
}

int ext_reactor_poll_once(ext_reactor *r, int timeout_ms) {
  if (!r)
    return -1;

  pthread_mutex_lock(&r->mu);
  int had_tid = r->has_loop_tid;
  ext_tid prev_tid = r->loop_tid;
  r->has_loop_tid = 1;
  r->loop_tid = current_tid();

  int dispatched = 0;
  int wait_ms = timeout_ms;
  if (r->stop || r->task_head) {
    wait_ms = 0;
  } else {
    int64_t earliest = earliest_timer_locked(r);
    if (earliest >= 0) {
      int64_t now = reactor_now_ms();
      int64_t diff = earliest - now;
      if (diff <= 0)
        wait_ms = 0;
      else if (wait_ms < 0 || diff < wait_ms)
        wait_ms = diff > INT_MAX ? INT_MAX : (int)diff;
    }
  }

  ready_item ready[EXT_REACTOR_BATCH];
  size_t ready_count = 0;
  int poll_error = 0;

#if defined(EXT_REACTOR_KQUEUE)
  r->polling = 1;
  int kq = r->kq;
  pthread_mutex_unlock(&r->mu);

  struct kevent events[EXT_REACTOR_BATCH];
  struct timespec ts;
  struct timespec *ts_ptr = NULL;
  if (wait_ms >= 0) {
    ts.tv_sec = wait_ms / 1000;
    ts.tv_nsec = (long)(wait_ms % 1000) * 1000000L;
    ts_ptr = &ts;
  }
  int n = kevent(kq, NULL, 0, events, EXT_REACTOR_BATCH, ts_ptr);
  if (n < 0 && errno != EINTR)
    poll_error = 1;

  pthread_mutex_lock(&r->mu);
  r->polling = 0;
  pthread_cond_broadcast(&r->state_cv);
  for (int i = 0; i < n; i++) {
    if (events[i].filter == EVFILT_USER)
      continue;
    watch_entry *w = find_watch_kqueue_locked(
        r, (ext_reactor_fd)events[i].ident, (uintptr_t)events[i].udata);
    if (!w)
      continue;
    uint32_t mask = 0;
    if (events[i].filter == EVFILT_READ)
      mask |= EXT_REACTOR_READ;
    else if (events[i].filter == EVFILT_WRITE)
      mask |= EXT_REACTOR_WRITE;
    if (events[i].flags & EV_EOF)
      mask |= EXT_REACTOR_HUP;
    if (events[i].flags & EV_ERROR)
      mask |= EXT_REACTOR_ERROR;
    if (mask)
      add_ready(ready, &ready_count, w->id, mask);
  }
#elif defined(EXT_REACTOR_EPOLL)
  r->polling = 1;
  int epfd = r->epfd;
  int wake_fd = r->wake_fd;
  pthread_mutex_unlock(&r->mu);

  struct epoll_event events[EXT_REACTOR_BATCH];
  int n = epoll_wait(epfd, events, EXT_REACTOR_BATCH, wait_ms);
  if (n < 0 && errno != EINTR)
    poll_error = 1;
  for (int i = 0; i < n; i++) {
    if (events[i].data.u64 == 0) {
      uint64_t val = 0;
      while (read(wake_fd, &val, sizeof val) > 0) {
      }
    }
  }

  pthread_mutex_lock(&r->mu);
  r->polling = 0;
  pthread_cond_broadcast(&r->state_cv);
  for (int i = 0; i < n; i++) {
    if (events[i].data.u64 == 0)
      continue;
    uint32_t mask = 0;
    if (events[i].events & EPOLLIN)
      mask |= EXT_REACTOR_READ;
    if (events[i].events & EPOLLOUT)
      mask |= EXT_REACTOR_WRITE;
    if (events[i].events & EPOLLERR)
      mask |= EXT_REACTOR_ERROR;
#ifdef EPOLLRDHUP
    if (events[i].events & (EPOLLHUP | EPOLLRDHUP))
      mask |= EXT_REACTOR_HUP;
#else
    if (events[i].events & EPOLLHUP)
      mask |= EXT_REACTOR_HUP;
#endif
    if (mask)
      add_ready(ready, &ready_count, events[i].data.u64, mask);
  }
#elif defined(EXT_REACTOR_IOCP)
  size_t active_count = 0;
  for (size_t i = 0; i < r->watch_len; i++)
    if (r->watches[i].active)
      active_count++;

  if (active_count == 0) {
    r->polling = 1;
    HANDLE iocp = r->iocp;
    pthread_mutex_unlock(&r->mu);

    DWORD bytes = 0;
    ULONG_PTR key = 0;
    OVERLAPPED *ov = NULL;
    DWORD timeout = wait_ms < 0 ? INFINITE : (DWORD)wait_ms;
    (void)GetQueuedCompletionStatus(iocp, &bytes, &key, &ov, timeout);

    pthread_mutex_lock(&r->mu);
    r->polling = 0;
    pthread_cond_broadcast(&r->state_cv);
  } else {
    WSAPOLLFD *pfds = malloc(active_count * sizeof *pfds);
    uint64_t *pids = malloc(active_count * sizeof *pids);
    if (!pfds || !pids) {
      free(pfds);
      free(pids);
      r->has_loop_tid = had_tid;
      r->loop_tid = prev_tid;
      pthread_mutex_unlock(&r->mu);
      return -1;
    }
    size_t k = 0;
    for (size_t i = 0; i < r->watch_len; i++) {
      if (!r->watches[i].active)
        continue;
      pfds[k].fd = (SOCKET)r->watches[i].fd;
      pfds[k].events = 0;
      if (r->watches[i].events & EXT_REACTOR_READ)
        pfds[k].events |= POLLRDNORM;
      if (r->watches[i].events & EXT_REACTOR_WRITE)
        pfds[k].events |= POLLWRNORM;
      pfds[k].revents = 0;
      pids[k] = r->watches[i].id;
      k++;
    }
    r->polling = 1;
    HANDLE iocp = r->iocp;
    pthread_mutex_unlock(&r->mu);

    int slice = (wait_ms < 0 || wait_ms > 10) ? 10 : wait_ms;
    int n = WSAPoll(pfds, (ULONG)k, slice);
    DWORD bytes = 0;
    ULONG_PTR key = 0;
    OVERLAPPED *ov = NULL;
    while (GetQueuedCompletionStatus(iocp, &bytes, &key, &ov, 0)) {
    }

    pthread_mutex_lock(&r->mu);
    r->polling = 0;
    pthread_cond_broadcast(&r->state_cv);
    if (n > 0) {
      for (size_t i = 0; i < k; i++) {
        if (!pfds[i].revents)
          continue;
        uint32_t mask = 0;
        if (pfds[i].revents & POLLRDNORM)
          mask |= EXT_REACTOR_READ;
        if (pfds[i].revents & POLLWRNORM)
          mask |= EXT_REACTOR_WRITE;
        if (pfds[i].revents & (POLLERR | POLLNVAL))
          mask |= EXT_REACTOR_ERROR;
        if (pfds[i].revents & POLLHUP)
          mask |= EXT_REACTOR_HUP;
        if (mask)
          add_ready(ready, &ready_count, pids[i], mask);
      }
    }
    free(pfds);
    free(pids);
  }
#elif defined(EXT_REACTOR_POLL)
  size_t active_count = 0;
  for (size_t i = 0; i < r->watch_len; i++)
    if (r->watches[i].active)
      active_count++;
  struct pollfd *pfds = malloc((active_count + 1) * sizeof *pfds);
  uint64_t *pids = malloc((active_count + 1) * sizeof *pids);
  if (!pfds || !pids) {
    free(pfds);
    free(pids);
    r->has_loop_tid = had_tid;
    r->loop_tid = prev_tid;
    pthread_mutex_unlock(&r->mu);
    return -1;
  }
  pfds[0].fd = r->wake_pipe[0];
  pfds[0].events = POLLIN;
  pfds[0].revents = 0;
  pids[0] = 0;
  size_t k = 1;
  for (size_t i = 0; i < r->watch_len; i++) {
    if (!r->watches[i].active)
      continue;
    pfds[k].fd = (int)r->watches[i].fd;
    pfds[k].events = 0;
    if (r->watches[i].events & EXT_REACTOR_READ)
      pfds[k].events |= POLLIN;
    if (r->watches[i].events & EXT_REACTOR_WRITE)
      pfds[k].events |= POLLOUT;
    pfds[k].revents = 0;
    pids[k] = r->watches[i].id;
    k++;
  }
  r->polling = 1;
  int wake_read = r->wake_pipe[0];
  pthread_mutex_unlock(&r->mu);

  int n = poll(pfds, (nfds_t)k, wait_ms);
  if (n < 0 && errno != EINTR)
    poll_error = 1;
  if (n > 0 && (pfds[0].revents & POLLIN)) {
    uint8_t buf[64];
    while (read(wake_read, buf, sizeof buf) > 0) {
    }
  }

  pthread_mutex_lock(&r->mu);
  r->polling = 0;
  pthread_cond_broadcast(&r->state_cv);
  if (n > 0) {
    for (size_t i = 1; i < k; i++) {
      if (!pfds[i].revents)
        continue;
      uint32_t mask = 0;
      if (pfds[i].revents & POLLIN)
        mask |= EXT_REACTOR_READ;
      if (pfds[i].revents & POLLOUT)
        mask |= EXT_REACTOR_WRITE;
      if (pfds[i].revents & (POLLERR | POLLNVAL))
        mask |= EXT_REACTOR_ERROR;
      if (pfds[i].revents & POLLHUP)
        mask |= EXT_REACTOR_HUP;
      if (mask)
        add_ready(ready, &ready_count, pids[i], mask);
    }
  }
  free(pfds);
  free(pids);
#endif

  /* Dispatch ready I/O watches safely without holding r->mu across callbacks. */
  for (size_t i = 0; i < ready_count; i++) {
    watch_entry *w = find_watch_locked(r, ready[i].id);
    if (!w)
      continue;
    ext_reactor_fd fd = w->fd;
    ext_reactor_io_fn cb = w->cb;
    void *user = w->user;
    uint64_t id = w->id;
    r->dispatching_watch = id;
    pthread_mutex_unlock(&r->mu);
    cb(r, fd, ready[i].revents, user);
    dispatched++;
    pthread_mutex_lock(&r->mu);
    r->dispatching_watch = 0;
    pthread_cond_broadcast(&r->state_cv);
  }
  compact_watches_locked(r);

  dispatched += fire_timers_locked(r);
  dispatched += drain_tasks_locked(r);

  r->has_loop_tid = had_tid;
  r->loop_tid = prev_tid;
  pthread_mutex_unlock(&r->mu);
  return poll_error && dispatched == 0 ? -1 : dispatched;
}

static void *reactor_thread_main(void *arg) {
  ext_reactor *r = arg;
  for (;;) {
    pthread_mutex_lock(&r->mu);
    int stopping = r->stop;
    pthread_mutex_unlock(&r->mu);
    if (stopping)
      break;
    (void)ext_reactor_poll_once(r, -1);
  }
  return NULL;
}

ext_pledge_status ext_reactor_start(ext_reactor *r) {
  if (!r)
    return EXT_PLEDGE_INVALID;
  pthread_mutex_lock(&r->mu);
  if (r->started) {
    pthread_mutex_unlock(&r->mu);
    return EXT_PLEDGE_OK;
  }
  r->stop = 0;
  if (pthread_create(&r->thread, NULL, reactor_thread_main, r)) {
    pthread_mutex_unlock(&r->mu);
    return EXT_PLEDGE_IO;
  }
  r->started = 1;
  pthread_mutex_unlock(&r->mu);
  return EXT_PLEDGE_OK;
}

void ext_reactor_stop(ext_reactor *r) {
  if (!r)
    return;
  pthread_mutex_lock(&r->mu);
  if (!r->started) {
    pthread_mutex_unlock(&r->mu);
    return;
  }
  r->stop = 1;
  wake_os(r);
  pthread_t t = r->thread;
  r->started = 0;
  pthread_mutex_unlock(&r->mu);
  pthread_join(t, NULL);
}

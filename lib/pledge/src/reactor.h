#ifndef EXT_REACTOR_H
#define EXT_REACTOR_H
/* Zero-dependency OS event loop (reactor) and readiness notifier for lib/pledge.
 *
 * Uses native OS event notification directly with no third-party libraries:
 *   - macOS / iOS / BSD: kqueue / kevent (EVFILT_USER wakeup)
 *   - Linux / Android:   epoll_create1 / epoll_wait (eventfd wakeup)
 *   - Windows:           IOCP (CreateIoCompletionPort) + WSAPoll for sockets
 *   - Fallback / tests:  POSIX poll() + non-blocking self-pipe
 */
#include "ext_pledge_host.h"
#include "sync.h"
#include <stddef.h>
#include <stdint.h>

typedef intptr_t ext_reactor_fd;
#ifdef _WIN32
#define EXT_REACTOR_INVALID_FD ((ext_reactor_fd)-1)
#else
#define EXT_REACTOR_INVALID_FD ((ext_reactor_fd)-1)
#endif

enum {
  EXT_REACTOR_READ = 1u << 0,
  EXT_REACTOR_WRITE = 1u << 1,
  EXT_REACTOR_ERROR = 1u << 2,
  EXT_REACTOR_HUP = 1u << 3
};

typedef struct ext_reactor ext_reactor;
typedef void (*ext_reactor_io_fn)(ext_reactor *reactor, ext_reactor_fd fd,
                                  uint32_t events, void *user);
typedef void (*ext_reactor_timer_fn)(ext_reactor *reactor, uint64_t timer_id,
                                     void *user);
typedef void (*ext_reactor_task_fn)(ext_reactor *reactor, void *user);

/* Creates a reactor using the platform's native event backend. */
ext_pledge_status ext_reactor_create(ext_reactor **out);
/* Stops the loop thread if started and releases all resources. */
void ext_reactor_destroy(ext_reactor *r);
/* Returns the active OS backend name: "kqueue", "epoll", "iocp", or "poll". */
const char *ext_reactor_backend_name(const ext_reactor *r);

/* Registers fd for the bitmask events (EXT_REACTOR_READ | EXT_REACTOR_WRITE).
 * Thread-safe; may be called from any thread including inside callbacks. */
ext_pledge_status ext_reactor_add(ext_reactor *r, ext_reactor_fd fd,
                                  uint32_t events, ext_reactor_io_fn cb,
                                  void *user, uint64_t *id_out);
/* Updates the watched event mask for watch id. */
ext_pledge_status ext_reactor_mod(ext_reactor *r, uint64_t id, uint32_t events);
/* Removes watch id. When called from another thread while the watch's callback
 * is running (or on the poll backend while poll() is blocked), waits until the
 * fd is no longer referenced so the caller can safely close it afterward. */
ext_pledge_status ext_reactor_del(ext_reactor *r, uint64_t id);

/* Schedules a one-shot monotonic timer firing after delay_ms milliseconds. */
ext_pledge_status ext_reactor_timer_add(ext_reactor *r, uint64_t delay_ms,
                                        ext_reactor_timer_fn cb, void *user,
                                        uint64_t *id_out);
/* Cancels a pending timer. Waits if its callback is running on another thread. */
ext_pledge_status ext_reactor_timer_cancel(ext_reactor *r, uint64_t id);

/* Enqueues a callback to execute on the reactor thread and wakes it immediately. */
ext_pledge_status ext_reactor_post(ext_reactor *r, ext_reactor_task_fn cb,
                                   void *user);
/* Wakes a sleeping ext_reactor_poll_once() / background loop thread immediately. */
void ext_reactor_wake(ext_reactor *r);

/* Runs one iteration of the reactor, waiting at most timeout_ms milliseconds
 * (negative waits indefinitely until an event, timer, or wakeup).
 * Returns the number of dispatched items (I/O events + timers + tasks), or -1 on error. */
int ext_reactor_poll_once(ext_reactor *r, int timeout_ms);

/* Starts/stops a dedicated background thread driving ext_reactor_poll_once(). */
ext_pledge_status ext_reactor_start(ext_reactor *r);
void ext_reactor_stop(ext_reactor *r);

/* ---- Cross-platform level-triggered readiness notifier ----
 * Exposes a waitable OS descriptor (eventfd on Linux, non-blocking pipe read
 * end on macOS/BSD/POSIX, manual-reset Event HANDLE on Windows) that external
 * event loops (libuv, epoll, kqueue, poll, WaitForSingleObject) can watch. */
typedef struct ext_notifier {
  pthread_mutex_t mu;
  unsigned signaled; /* the reasons it is readable, one bit each */
#if defined(_WIN32)
  void *event; /* HANDLE */
#elif defined(__linux__) && !defined(EXT_REACTOR_USE_POLL)
  int efd;
#else
  int fds[2];
#endif
} ext_notifier;

ext_pledge_status ext_notifier_init(ext_notifier *n);
void ext_notifier_destroy(ext_notifier *n);
/* The descriptor is readable while any reason bit is set. Independent sources
 * (an object's event queue and its completed submissions) each own a bit. */
enum { EXT_NOTIFY_EVENTS = 1u << 0, EXT_NOTIFY_RESULTS = 1u << 1 };
void ext_notifier_set(ext_notifier *n, unsigned reason, int on);
/* signal and clear set and clear EXT_NOTIFY_EVENTS. */
void ext_notifier_signal(ext_notifier *n);
void ext_notifier_clear(ext_notifier *n);
ext_reactor_fd ext_notifier_fd(const ext_notifier *n);

#endif

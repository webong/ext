/* A lock and a clock. */
#ifndef EXT_SURFACE_OS_H
#define EXT_SURFACE_OS_H
#include <stdint.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef SRWLOCK surface_lock;
static inline int surface_lock_init(surface_lock *l) { InitializeSRWLock(l); return 0; }
static inline void surface_lock_free(surface_lock *l) { (void)l; }
static inline void surface_enter(surface_lock *l) { AcquireSRWLockExclusive(l); }
static inline void surface_leave(surface_lock *l) { ReleaseSRWLockExclusive(l); }
static inline int64_t surface_now_ms(void) { return (int64_t)GetTickCount64(); }
#else
#include <pthread.h>
#include <time.h>
typedef pthread_mutex_t surface_lock;
static inline int surface_lock_init(surface_lock *l) { return pthread_mutex_init(l, NULL); }
static inline void surface_lock_free(surface_lock *l) { pthread_mutex_destroy(l); }
static inline void surface_enter(surface_lock *l) { pthread_mutex_lock(l); }
static inline void surface_leave(surface_lock *l) { pthread_mutex_unlock(l); }
static inline int64_t surface_now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
#endif
#endif

/* Functions the host profile needs that ccgo's libc does not define or does not do as the engine
   expects. See compat.h. */
#include <errno.h>
#include <pthread.h>
#include <time.h>

/* A timed wait that takes a deadline on the real-time clock or on the monotonic one. The engine's
   monotonic deadlines count from boot, a few billion seconds at most; a real-time deadline is
   past 10^9 seconds since 1970 since 2001. */
int ext_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *t) {
  struct timespec real = *t;
  if (t->tv_sec < 1000000000) {
    struct timespec mono, now;
    clock_gettime(CLOCK_MONOTONIC, &mono);
    clock_gettime(CLOCK_REALTIME, &now);
    long long ns = ((long long)t->tv_sec - mono.tv_sec) * 1000000000LL + ((long long)t->tv_nsec - mono.tv_nsec);
    if (ns < 0)
      ns = 0;
    long long total = (long long)now.tv_nsec + ns;
    real.tv_sec = now.tv_sec + (time_t)(total / 1000000000LL);
    real.tv_nsec = (long)(total % 1000000000LL);
  }
  return (pthread_cond_timedwait)(c, m, &real);
}

#ifdef __APPLE__
int pthread_condattr_init(pthread_condattr_t *a) { (void)a; return 0; }
int pthread_condattr_destroy(pthread_condattr_t *a) { (void)a; return 0; }
/* macOS waits for a duration: add it to the real-time clock. */
int pthread_cond_timedwait_relative_np(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *rel) {
  struct timespec abs;
  clock_gettime(CLOCK_REALTIME, &abs);
  abs.tv_sec += rel->tv_sec;
  abs.tv_nsec += rel->tv_nsec;
  if (abs.tv_nsec >= 1000000000L) {
    abs.tv_sec++;
    abs.tv_nsec -= 1000000000L;
  }
  return (pthread_cond_timedwait)(c, m, &abs);
}
#endif

/* The library interface's sources use these; ccgo's libc lacks them on some platforms. Peers are
   not served by the translation: getpeereid refuses, so a peer connection is refused too. */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

char *strtok_r(char *s, const char *delim, char **save) {
  if (!s)
    s = *save;
  if (!s)
    return NULL;
  s += strspn(s, delim);
  if (!*s) {
    *save = NULL;
    return NULL;
  }
  char *end = s + strcspn(s, delim);
  if (*end)
    *end++ = 0;
  else
    end = NULL;
  *save = end;
  return s;
}

char *mkdtemp(char *template) {
  size_t n = strlen(template);
  if (n < 6 || strcmp(template + n - 6, "XXXXXX")) {
    errno = EINVAL;
    return NULL;
  }
  static const char letters[] = "abcdefghijklmnopqrstuvwxyz0123456789";
  for (int attempt = 0; attempt < 100; attempt++) {
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    unsigned long long v = (unsigned long long)now.tv_nsec * 2654435761ULL + (unsigned long long)getpid() * 40503ULL + (unsigned long long)attempt * 97ULL;
    for (int i = 0; i < 6; i++) {
      template[n - 6 + i] = letters[v % 36];
      v /= 36;
    }
    if (mkdir(template, 0700) == 0)
      return template;
    if (errno != EEXIST)
      return NULL;
  }
  errno = EEXIST;
  return NULL;
}

int getpeereid(int fd, uid_t *uid, gid_t *gid) {
  (void)fd;
  (void)uid;
  (void)gid;
  errno = ENOSYS;
  return -1;
}

#ifdef __APPLE__
#include <dirent.h>
/* ccgo's libc keeps a directory's descriptor after a 4096-byte buffer (darwinDir in its
   libc_darwin.go, at the libc version the generator pins). */
int dirfd(DIR *d) { return *(int *)((char *)d + 4096); }
#endif

#ifdef __APPLE__
#include <fcntl.h>
#include <stdarg.h>
#undef fcntl
int ext_fcntl(int fd, int cmd, ...) {
  if (cmd == F_GETFL)
    return fcntl(fd, cmd);
  /* The libc cannot read descriptor flags. FD_CLOEXEC is the only one, and the engine reads them
     only to add it (reactor.c), so an open descriptor reports none: F_GETFL tells whether it is
     open, with EBADF when it is not. */
  if (cmd == F_GETFD)
    return fcntl(fd, F_GETFL) < 0 ? -1 : 0;
  va_list ap;
  va_start(ap, cmd);
  int arg = va_arg(ap, int);
  va_end(ap);
  if (cmd != F_DUPFD && cmd != F_DUPFD_CLOEXEC)
    return fcntl(fd, cmd, arg);
  /* The lowest free descriptor at or above arg: dup until one is, closing the ones below. */
  int below[64], n = 0, out = -1;
  for (;;) {
    out = dup(fd);
    if (out < 0 || out >= arg || n == 64)
      break;
    below[n++] = out;
  }
  for (int i = 0; i < n; i++)
    if (below[i] != out)
      close(below[i]);
  if (out >= 0 && out < arg) {
    close(out);
    errno = EMFILE;
    return -1;
  }
  if (out >= 0 && cmd == F_DUPFD_CLOEXEC && fcntl(out, F_SETFD, FD_CLOEXEC) < 0) {
    close(out);
    return -1;
  }
  return out;
}
#endif

#define _GNU_SOURCE
#include "channel.h"
#include "command_socket.h"
#include "confine.h"
#include "egress.h"
#include "runtime.h"
#include "session_posix.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/ioctl.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

/* A child's working directory needs posix_spawn_file_actions_addchdir_np: macOS
 * has it, iOS and the other Apple device SDKs mark it unavailable (apps cannot
 * start processes there anyway), and glibc has it from 2.29. Without it a
 * launch that names a directory is EXT_PLEDGE_UNSUPPORTED. */
#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#define EXT_HAVE_SPAWN_CHDIR 1
#endif
#elif defined(__GLIBC__) &&                                                    \
    (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 29))
#define EXT_HAVE_SPAWN_CHDIR 1
#endif

struct ext_channel {
  pid_t pid;
  ext_command_socket *command;
  int observed, exit_code, group;
  int session; /* it leads a session of its own, with a terminal */
  int life_fd;
  int tty_fd;
  pid_t tty_previous;
  pid_t guardian;
  int fd, stderr_fd;
  struct ext_egress *egress; /* of a confined child whose grant names hosts */
  pthread_mutex_t mu; /* guards the retained stderr and watch id */
  ext_runtime *runtime;
  uint64_t stderr_watch;
  size_t stderr_limit, stderr_len;
  uint8_t *stderr_data;
};

/* Drains any available bytes from the nonblocking stderr pipe into c->stderr_data,
 * discarding bytes beyond stderr_limit. Returns 1 on EOF or fatal error. */
static int drain_stderr(ext_channel *c) {
  uint8_t chunk[1024];
  for (;;) {
    ssize_t n = read(c->stderr_fd, chunk, sizeof(chunk));
    if (n < 0 && errno == EINTR)
      continue;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
      return 0;
    if (n <= 0)
      return 1;
    pthread_mutex_lock(&c->mu);
    size_t room = c->stderr_limit - c->stderr_len;
    size_t keep = (size_t)n < room ? (size_t)n : room;
    if (keep) {
      memcpy(c->stderr_data + c->stderr_len, chunk, keep);
      c->stderr_len += keep;
    }
    pthread_mutex_unlock(&c->mu);
  }
}

/* Reactor callback for child stderr: runs on the shared OS event loop with zero
 * per-channel polling threads. */
static void on_stderr_readable(ext_reactor *r, ext_reactor_fd fd,
                               uint32_t events, void *user) {
  (void)fd;
  ext_channel *c = user;
  if (drain_stderr(c) || (events & (EXT_REACTOR_HUP | EXT_REACTOR_ERROR))) {
    pthread_mutex_lock(&c->mu);
    uint64_t wid = c->stderr_watch;
    pthread_mutex_unlock(&c->mu);
    if (wid)
      ext_reactor_del(r, wid);
  }
}

/* Keeps a descriptor above stderr, even when the embedding app closed its
 * standard descriptors, and marks it close-on-exec. Returns -1 on failure. */
static int keep_high(int fd) {
  if (fd <= 2 && fd >= 0) {
    int next = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    close(fd);
    fd = next;
  }
  if (fd < 0 || fcntl(fd, F_SETFD, FD_CLOEXEC) < 0) {
    if (fd >= 0)
      close(fd);
    return -1;
  }
  return fd;
}

int ext_path_is_absolute(const char *path) { return path && path[0] == '/'; }

/* The graph's owner may itself be a command guest killed by its parent.
 * A private EOF guard keeps that from orphaning an ordinary command group.
 * After fork this child uses only async-signal-safe operations and never enters
 * the host runtime. It closes inherited streams and broker sockets and never
 * touches inherited runtime or library locks.
 * The leader is not reaped until the guard has stopped, preventing PID reuse.
 */
static int guard_group(ext_channel *c) {
  int life[2];
  if (pipe(life))
    return -1;
  if (fcntl(life[0], F_SETFD, FD_CLOEXEC) < 0 ||
      fcntl(life[1], F_SETFD, FD_CLOEXEC) < 0) {
    close(life[0]);
    close(life[1]);
    return -1;
  }
  long limit = sysconf(_SC_OPEN_MAX);
  if (limit < 0) {
    close(life[0]);
    close(life[1]);
    return -1;
  }
  pid_t owner = getpid(), pid = c->pid;
  pid_t guardian = fork();
  if (!guardian) {
    if (setpgid(0, 0) < 0)
      _exit(1);
    if (dup2(life[0], 3) < 0)
      _exit(1);
    close(0);
    close(1);
    close(2);
#if defined(__linux__) && defined(SYS_close_range)
    if (syscall(SYS_close_range, 4u, ~0u, 0u) < 0)
#endif
      for (int fd = 4; fd < limit; fd++)
        close(fd);

    char byte;
    /* Do not wait on a descriptor inherited by an unrelated concurrent fork. */
    struct pollfd input = {3, POLLIN | POLLHUP, 0};
    while (getppid() == owner) {
      int ready = poll(&input, 1, 100);
      if (ready > 0) {
        ssize_t n = read(3, &byte, 1);
        if (n == 0)
          break;
        if (n < 0 && errno != EINTR)
          break;
      } else if (ready < 0 && errno != EINTR)
        break;
    }
    kill(-pid, SIGKILL);
    close(3);
    _exit(0);
  }
  close(life[0]);
  if (guardian < 0) {
    close(life[1]);
    return -1;
  }
  if (setpgid(guardian, guardian) < 0) {
    kill(guardian, SIGKILL);
    while (waitpid(guardian, NULL, 0) < 0 && errno == EINTR) {
    }
    close(life[1]);
    return -1;
  }
  c->guardian = guardian;
  c->life_fd = life[1];
  return 0;
}

/* Foreground ownership follows nested command graphs. Block SIGTTOU only on
 * this thread while restoring a terminal from a background process group. */
static int terminal_group(int fd, pid_t group) {
  sigset_t block, prior;
  sigemptyset(&block);
  sigaddset(&block, SIGTTOU);
  if (pthread_sigmask(SIG_BLOCK, &block, &prior))
    return -1;
  int result = tcsetpgrp(fd, group);
  pthread_sigmask(SIG_SETMASK, &prior, NULL);
  return result;
}

static int terminal_acquire(ext_channel *c, const ext_launch *launch) {
  if (!launch->command || launch->terminal)
    return 0;
  int input = (int)launch->standard[0];
  pid_t foreground = tcgetpgrp(input);
  /* Pipes, non-controlling terminals and background launches need no handoff. */
  if (foreground < 0 || foreground != getpgrp())
    return 0;
  int fd = fcntl(input, F_DUPFD_CLOEXEC, 65);
  if (fd < 0)
    return -1;
  if (terminal_group(fd, c->pid)) {
    close(fd);
    return -1;
  }
  c->tty_fd = fd;
  c->tty_previous = foreground;
  /* The child may have read before the handoff and stopped on SIGTTIN. */
  kill(-c->pid, SIGCONT);
  return 0;
}

#if defined(EXT_CONFINE_SEATBELT) || defined(EXT_CONFINE_LANDLOCK)
/* A child that does something between being forked and becoming the program: it is confined (confine.h),
 * or takes a terminal, or both. */
typedef struct {
  const ext_launch *launch;
  char *const *environment;
  const ext_confinement *confinement;
  ext_pledge_status refused; /* why the driver would not make the confinement ready, before any child */
  int error_fd, report_fd;
  int gate[2]; /* for a grant of named hosts: the child waits at [1] until the proxy serves */
  ext_egress *egress;
  const posix_spawnattr_t *attributes;
#if defined(EXT_CONFINE_SEATBELT)
  posix_spawn_file_actions_t actions; /* posix_spawn itself replaces the child */
#endif
  int from[65], to[65]; /* the descriptors it is given; it closes the rest */
  size_t moves;
  long limit;
} early_child;

static int write_all(int fd, const char *data, size_t length) {
  while (length) {
    ssize_t n = write(fd, data, length);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      return n < 0 ? errno : EIO;
    data += n;
    length -= (size_t)n;
  }
  return 0;
}
/* {"report":...}, the line cto exec's callers read. Sent from the child, once it is confined and before
 * the program can write anything. */
static int send_report(const early_child *k) {
  if (!k->launch->sandbox || k->report_fd < 0)
    return 0;
  const ext_sandbox *s = k->launch->sandbox;
  int error = write_all(k->report_fd, "{\"report\":", 10);
  if (!error)
    error = write_all(k->report_fd, s->report, s->report_len);
  return error ? error : write_all(k->report_fd, "}\n", 2);
}

#ifdef MSG_NOSIGNAL
#define GATE_FLAGS MSG_NOSIGNAL
#else
#define GATE_FLAGS 0
#endif
/* A session has no terminal when it is made, and its leader takes one. */
static int take_terminal(const early_child *k) {
  return setsid() < 0 || ioctl(k->from[0], TIOCSCTTY, 0) ? errno : 0;
}
static int confine_child(const early_child *k) {
  if (!k->launch->sandbox)
    return 0;
  int error = k->launch->sandbox->driver->apply(k->confinement, k->gate[1]);
  char open;
  ssize_t n = 1;
  if (!error && k->gate[1] >= 0)
    while ((n = read(k->gate[1], &open, 1)) < 0 && errno == EINTR) {
    }
  return error ? error : n == 1 ? 0 : EIO;
}
/* The parent's half: takes the listener and starts the proxy, then lets the child go on. When it cannot,
 * the gate closes and the child gives up. */
static void open_gate(early_child *k) {
  const ext_sandbox *s = k->launch->sandbox;
  close(k->gate[1]);
  k->gate[1] = -1;
  int listener = s->driver->listener((ext_confinement *)k->confinement, k->gate[0]);
  char open = 1;
  if (listener >= 0 && !ext_egress_open(yyjson_obj_get(yyjson_obj_get(s->grant, "network"), "hosts"), listener, &k->egress))
    while (send(k->gate[0], &open, 1, GATE_FLAGS) < 0 && errno == EINTR) {
    }
  close(k->gate[0]);
  k->gate[0] = -1;
}

#if defined(EXT_CONFINE_SEATBELT)
/* Its own actions: replacing a process, posix_spawn closes what is close-on-exec before it runs them, so
 * they may name only what become clears that from. */
static int plan_child(early_child *k) {
  const ext_launch *launch = k->launch;
  int error = posix_spawn_file_actions_init(&k->actions);
  if (error)
    return error;
  for (size_t i = 0; i < k->moves && !error; i++)
    error = posix_spawn_file_actions_adddup2(&k->actions, k->from[i], k->to[i]);
  for (size_t i = 0; i < k->moves && !error; i++)
    if (!i || k->from[i] != k->from[i - 1])
      error = posix_spawn_file_actions_addclose(&k->actions, k->from[i]);
  if (!error && !launch->command && !launch->capture_stderr && fcntl(STDERR_FILENO, F_GETFD) >= 0)
    error = posix_spawn_file_actions_addinherit_np(&k->actions, STDERR_FILENO);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
  if (!error && launch->directory)
    error = posix_spawn_file_actions_addchdir_np(&k->actions, launch->directory);
#pragma GCC diagnostic pop
  if (error)
    posix_spawn_file_actions_destroy(&k->actions);
  return error;
}
static void drop_plan(early_child *k) { posix_spawn_file_actions_destroy(&k->actions); }
static int become(const early_child *k) {
  int error = k->launch->terminal ? take_terminal(k) : 0;
  if (!error)
    error = confine_child(k);
  if (!error)
    error = send_report(k);
  for (size_t i = 0; i < k->moves && !error; i++)
    if (fcntl(k->from[i], F_SETFD, 0))
      error = errno;
  /* The attributes make this an exec: it returns only when it fails. */
  return error ? error
               : posix_spawn(NULL, k->launch->path, &k->actions, k->attributes,
                             k->launch->arguments, k->environment);
}
#else
static int plan_child(early_child *k) {
  (void)k;
  return 0;
}
static void drop_plan(early_child *k) { (void)k; }
static void close_between(unsigned first, unsigned last, long limit) {
  if (first > last)
    return;
#if defined(__linux__) && defined(SYS_close_range)
  if (!syscall(SYS_close_range, first, last, 0u))
    return;
#endif
  for (long fd = first; fd < limit && fd <= (long)last; fd++)
    close((int)fd);
}
/* As posix_spawn would do it, with the confinement before the program. Descriptors first, so the
 * confinement cannot be reached through one, and system calls only. */
static int become(const early_child *k) {
  const ext_launch *launch = k->launch;
  sigset_t none;
  sigemptyset(&none);
  int error = launch->terminal ? take_terminal(k) : setpgid(0, 0) ? errno : 0;
  if (error)
    return error;
  for (int signal = 1; signal < NSIG; signal++) {
    struct sigaction now;
    if (!sigaction(signal, NULL, &now) && (signal == SIGPIPE || launch->terminal || now.sa_handler != SIG_IGN)) {
      struct sigaction plain;
      memset(&plain, 0, sizeof plain);
      plain.sa_handler = SIG_DFL;
      sigaction(signal, &plain, NULL);
    }
  }
  for (size_t i = 0; i < k->moves; i++)
    if (dup2(k->from[i], k->to[i]) < 0)
      return errno;
  if ((error = confine_child(k)))
    return error;
  if (launch->directory && chdir(launch->directory))
    return errno;
  for (int fd = 3; fd < 65; fd++) {
    int given = 0;
    for (size_t i = 0; i < k->moves; i++)
      given |= k->to[i] == fd;
    if (!given)
      close(fd);
  }
  if ((error = send_report(k)))
    return error;
  close_between(65, (unsigned)k->error_fd - 1, k->limit);
  close_between((unsigned)k->error_fd + 1, ~0u, k->limit);
  if (sigprocmask(SIG_SETMASK, &none, NULL))
    return errno;
  execve(launch->path, launch->arguments, k->environment);
  return errno;
}
#endif

/* Close-on-exec from the start where the OS can: a copy of the writing end in some other process would
 * keep the parent waiting. */
static int private_pipe(int ends[2]) {
#if defined(__linux__)
  return pipe2(ends, O_CLOEXEC);
#else
  return pipe(ends);
#endif
}
static int high_copy(int fd) { return fcntl(fd, F_DUPFD_CLOEXEC, 65); }
/* The gate, out of the way as the pipe is. */
static int open_pair(int ends[2]) {
  int pair[2], error = 0;
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair))
    return errno;
  for (int i = 0; i < 2; i++) {
    if ((ends[i] = high_copy(pair[i])) < 0)
      error = errno;
    close(pair[i]);
  }
#ifdef SO_NOSIGPIPE
  int yes = 1;
  if (!error && setsockopt(ends[0], SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof yes))
    error = errno;
#endif
  return error;
}
/* Forks the child and waits until it is the program, or has said why it is not: an errno. */
static int start_early(early_child *k, pid_t *pid) {
  const ext_sandbox *s = k->launch->sandbox;
  ext_confinement *confinement = NULL;
  int ends[2], error = 0, high;
  if ((error = plan_child(k)))
    return error;
  if (s && (k->refused = s->driver->open(s, &confinement))) {
    drop_plan(k);
    return EPERM;
  }
  k->confinement = confinement;
  k->gate[0] = k->gate[1] = -1;
  k->report_fd = !s || s->report_fd < 0 ? -1 : high_copy(s->report_fd);
  k->limit = sysconf(_SC_OPEN_MAX);
  if ((s && s->report_fd >= 0 && k->report_fd < 0) || k->limit < 0 || private_pipe(ends)) {
    error = errno ? errno : EIO;
    goto done;
  }
  for (int i = 0; i < 2; i++) { /* out of the way of the descriptors the child is given */
    high = high_copy(ends[i]);
    error = high < 0 ? errno : error;
    close(ends[i]);
    ends[i] = high;
  }
  k->error_fd = ends[1];
  if (!error && s && s->by_host)
    error = open_pair(k->gate);
  if (!error) {
    sigset_t all, before;
    sigfillset(&all);
    /* No handler of the host's may run in the child. */
    pthread_sigmask(SIG_SETMASK, &all, &before);
    pid_t child = fork();
    if (!child) {
      error = become(k);
      if (!error)
        error = EIO;
      ssize_t told = write(k->error_fd, &error, sizeof error);
      _exit(told == (ssize_t)sizeof error ? 126 : 127);
    }
    error = child < 0 ? errno : 0;
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    close(ends[1]);
    ends[1] = -1;
    if (!error && k->gate[0] >= 0)
      open_gate(k);
    if (!error) {
      int why = 0;
      ssize_t n;
      while ((n = read(ends[0], &why, sizeof why)) < 0 && errno == EINTR) {
      }
      if (n) { /* it said why, or the pipe broke: either way it is not the program */
        error = n == (ssize_t)sizeof why && why ? why : EIO;
        kill(child, SIGKILL);
        while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {
        }
      } else
        *pid = child;
    }
  }
  for (int i = 0; i < 2; i++) {
    if (ends[i] >= 0)
      close(ends[i]);
    if (k->gate[i] >= 0)
      close(k->gate[i]);
  }
  if (error) {
    ext_egress_close(k->egress);
    k->egress = NULL;
  }
done:
  if (k->report_fd >= 0)
    close(k->report_fd);
  if (s)
    s->driver->close(confinement);
  drop_plan(k);
  return error;
}
#else
typedef struct {
  const ext_launch *launch;
  char *const *environment;
  const posix_spawnattr_t *attributes;
  ext_pledge_status refused;
  struct ext_egress *egress;
  int from[65], to[65];
  size_t moves;
} early_child;
static int start_early(early_child *k, pid_t *pid) {
  (void)pid;
  k->refused = EXT_PLEDGE_UNSUPPORTED;
  return ENOTSUP;
}
#endif

ext_pledge_status ext_channel_open(const ext_launch *launch,
                                   ext_channel **out) {
  struct stat st;
  if (launch->sandbox && !launch->command && !launch->own_group)
    return EXT_PLEDGE_UNSUPPORTED;
  if (stat(launch->path, &st))
    return EXT_PLEDGE_IO;
  if (!S_ISREG(st.st_mode))
    return EXT_PLEDGE_INVALID;
#ifndef EXT_HAVE_SPAWN_CHDIR
  if (launch->directory && !launch->sandbox && !launch->terminal) /* such a child changes it itself */
    return EXT_PLEDGE_UNSUPPORTED;
#endif
  ext_channel *c = calloc(1, sizeof(*c));
  if (!c)
    return EXT_PLEDGE_NOMEM;
  c->fd = c->stderr_fd = c->life_fd = c->tty_fd = -1;
  if (pthread_mutex_init(&c->mu, NULL)) {
    free(c);
    return EXT_PLEDGE_IO;
  }
  if (launch->capture_stderr) {
    c->stderr_limit = launch->stderr_limit;
    c->stderr_data = malloc(c->stderr_limit ? c->stderr_limit : 1);
    if (!c->stderr_data) {
      pthread_mutex_destroy(&c->mu);
      free(c);
      return EXT_PLEDGE_NOMEM;
    }
  }
  ext_pledge_status refused = EXT_PLEDGE_IO;
  c->group = launch->command != 0 || launch->own_group;
  c->session = launch->terminal != 0;
  if (launch->command == 1 &&
      ext_command_socket_open(launch->environment, &c->command))
    goto fail;
  int fds[2], errfds[2] = {-1, -1};
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds))
    goto fail;
  if ((fds[0] = keep_high(fds[0])) < 0 || (fds[1] = keep_high(fds[1])) < 0) {
    if (fds[0] >= 0)
      close(fds[0]);
    if (fds[1] >= 0)
      close(fds[1]);
    goto fail;
  }
  if (launch->map_extra) {
    for (size_t i = 0; i < 2; i++) {
      int high = fcntl(fds[i], F_DUPFD_CLOEXEC, 65);
      if (high < 0) {
        close(fds[0]);
        close(fds[1]);
        goto fail;
      }
      close(fds[i]);
      fds[i] = high;
    }
  }
#ifdef SO_NOSIGPIPE
  int yes = 1;
  if (setsockopt(fds[0], SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes))) {
    close(fds[0]);
    close(fds[1]);
    goto fail;
  }
#endif
  if (launch->capture_stderr) {
    int bad = pipe(errfds);
    if (!bad && ((errfds[0] = keep_high(errfds[0])) < 0 ||
                 (errfds[1] = keep_high(errfds[1])) < 0))
      bad = 1;
    if (bad) {
      for (int i = 0; i < 2; i++)
        if (errfds[i] >= 0)
          close(errfds[i]);
      close(fds[0]);
      close(fds[1]);
      goto fail;
    }
  }
  posix_spawn_file_actions_t actions;
  int err = posix_spawn_file_actions_init(&actions);
  if (err) {
    close(fds[0]);
    close(fds[1]);
    for (int i = 0; i < 2; i++)
      if (errfds[i] >= 0)
        close(errfds[i]);
    goto fail;
  }
  int copies[65];
  size_t copy_count = 0;
  early_child child;
  memset(&child, 0, sizeof child);
  child.launch = launch;
  if (launch->command) {
    for (size_t i = 0; i < 3 + launch->extra_count && !err; i++) {
      int source = i < 3 ? (int)(launch->terminal ? launch->terminal : launch->standard[i]) : launch->extra_fds[i - 3];
      int target = i < 3 ? (int)i : launch->map_extra ? (int)i : source;
      int duplicate = fcntl(source, F_DUPFD_CLOEXEC, 65);
      if (duplicate < 0) {
        err = errno;
        break;
      }
      copies[copy_count++] = duplicate;
      child.from[child.moves] = duplicate;
      child.to[child.moves++] = target;
      err = posix_spawn_file_actions_adddup2(&actions, duplicate, target);
      if (!err)
        err = posix_spawn_file_actions_addclose(&actions, duplicate);
    }
  } else if (!(err = posix_spawn_file_actions_adddup2(&actions, fds[1],
                                                      STDIN_FILENO)))
    err = posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
  if (!launch->command) {
    child.from[0] = child.from[1] = fds[1];
    child.to[1] = STDOUT_FILENO;
    child.moves = 2;
    if (launch->capture_stderr) {
      child.from[2] = errfds[1];
      child.to[2] = STDERR_FILENO;
      child.moves = 3;
    }
  }
  if (!err)
    err = posix_spawn_file_actions_addclose(&actions, fds[0]);
  if (!err)
    err = posix_spawn_file_actions_addclose(&actions, fds[1]);
  if (!err && launch->capture_stderr) {
    err = posix_spawn_file_actions_adddup2(&actions, errfds[1], STDERR_FILENO);
    if (!err)
      err = posix_spawn_file_actions_addclose(&actions, errfds[0]);
    if (!err)
      err = posix_spawn_file_actions_addclose(&actions, errfds[1]);
  }
#if defined(__APPLE__) && TARGET_OS_OSX
  /* POSIX_SPAWN_CLOEXEC_DEFAULT closes every descriptor no action names, so a
   * grouped guest whose stderr is not captured keeps the one it inherits. */
  if (!err && launch->own_group && !launch->command &&
      !launch->capture_stderr && fcntl(STDERR_FILENO, F_GETFD) >= 0)
    err = posix_spawn_file_actions_addinherit_np(&actions, STDERR_FILENO);
#endif
#ifdef EXT_HAVE_SPAWN_CHDIR
  /* Newer macOS SDKs deprecate the _np name in favor of one older systems lack.
   */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
  if (!err && launch->directory && !launch->terminal)
    err = posix_spawn_file_actions_addchdir_np(&actions, launch->directory);
#pragma GCC diagnostic pop
#endif
  if (launch->command) {
#ifndef __APPLE__
    for (int fd = 3; fd < 65 && !err; fd++) {
      int keep = 0;
      for (size_t i = 0; i < launch->extra_count; i++)
        if ((launch->map_extra ? (int)i + 3 : launch->extra_fds[i]) == fd)
          keep = 1;
      if (!keep && fd != fds[0] && fd != fds[1] && fd != errfds[0] &&
          fd != errfds[1] && fcntl(fd, F_GETFD) >= 0)
        err = posix_spawn_file_actions_addclose(&actions, fd);
    }
#if defined(__GLIBC__) &&                                                      \
    (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 34))
    if (!err)
      err = posix_spawn_file_actions_addclosefrom_np(&actions, 65);
#else
    long limit = sysconf(_SC_OPEN_MAX);
    if (limit < 0)
      err = ENOTSUP;
    for (int fd = 65; fd < limit && !err; fd++) {
      int already =
          fd == fds[0] || fd == fds[1] || fd == errfds[0] || fd == errfds[1];
      for (size_t i = 0; i < copy_count; i++)
        if (copies[i] == fd)
          already = 1;
      if (!already && fcntl(fd, F_GETFD) >= 0)
        err = posix_spawn_file_actions_addclose(&actions, fd);
    }
#endif
#endif
  }
  posix_spawnattr_t attributes;
  int initialized = posix_spawnattr_init(&attributes) == 0;
  if (!initialized && !err)
    err = ENOMEM;
  if (initialized && (launch->command || launch->own_group) && !err) {
    sigset_t defaults, mask;
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    /* What this process ignores is its own affair: a terminal's keys are signals. */
    static const int keys[] = {SIGHUP, SIGINT, SIGQUIT, SIGTSTP, SIGTTIN, SIGTTOU, SIGCONT, SIGWINCH, SIGCHLD, SIGTERM};
    for (size_t i = 0; launch->terminal && i < sizeof keys / sizeof *keys; i++)
      sigaddset(&defaults, keys[i]);
    sigemptyset(&mask);
    err = posix_spawnattr_setsigdefault(&attributes, &defaults);
    if (!err)
      err = posix_spawnattr_setsigmask(&attributes, &mask);
    if (!err)
      err = posix_spawnattr_setpgroup(&attributes, 0);
    if (!err)
      err = posix_spawnattr_setflags(
          &attributes, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK |
                           (launch->terminal ? 0 : POSIX_SPAWN_SETPGROUP)
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
                           | POSIX_SPAWN_CLOEXEC_DEFAULT
#endif
#ifdef POSIX_SPAWN_SETEXEC
                           | (launch->sandbox || launch->terminal ? POSIX_SPAWN_SETEXEC : 0)
#endif
      );
  }
  child.environment = c->command ? ext_command_socket_environment(c->command)
                                 : launch->environment;
  child.attributes = &attributes;
  if (!err)
    err = launch->sandbox || launch->terminal ? start_early(&child, &c->pid)
                          : posix_spawn(&c->pid, launch->path, &actions, &attributes,
                                        launch->arguments, child.environment);
  if (initialized)
    posix_spawnattr_destroy(&attributes);
  for (size_t i = 0; i < copy_count; i++)
    close(copies[i]);
  posix_spawn_file_actions_destroy(&actions);
  close(fds[1]);
  if (errfds[1] >= 0)
    close(errfds[1]);
  if (err) {
    close(fds[0]);
    if (errfds[0] >= 0)
      close(errfds[0]);
    if (child.refused)
      refused = child.refused;
    goto fail;
  }
  c->fd = fds[0];
  c->egress = child.egress;
  if (launch->capture_stderr) {
    c->stderr_fd = errfds[0];
    if (fcntl(c->stderr_fd, F_SETFL, fcntl(c->stderr_fd, F_GETFL) | O_NONBLOCK) < 0 ||
        ext_runtime_acquire(&c->runtime) != EXT_PLEDGE_OK ||
        ext_reactor_add(ext_runtime_reactor(c->runtime), c->stderr_fd,
                        EXT_REACTOR_READ, on_stderr_readable, c,
                        &c->stderr_watch) != EXT_PLEDGE_OK) {
      ext_channel_destroy(c);
      return EXT_PLEDGE_IO;
    }
  }
  if (fcntl(c->fd, F_SETFL, fcntl(c->fd, F_GETFL) | O_NONBLOCK) < 0) {
    ext_channel_destroy(c);
    return EXT_PLEDGE_IO;
  }
  if (launch->command == 2 && !launch->external_liveness && guard_group(c)) {
    ext_channel_destroy(c);
    return EXT_PLEDGE_IO;
  }
  if (terminal_acquire(c, launch)) {
    ext_channel_destroy(c);
    return EXT_PLEDGE_IO;
  }
  *out = c;
  return EXT_PLEDGE_OK;
fail:
  ext_command_socket_destroy(c->command);
  free(c->stderr_data);
  pthread_mutex_destroy(&c->mu);
  free(c);
  return refused;
}

ext_pledge_status ext_channel_adopt(intptr_t socket, ext_channel **out) {
  ext_channel *c = calloc(1, sizeof(*c));
  if (!c)
    return EXT_PLEDGE_NOMEM;
  c->fd = c->stderr_fd = c->life_fd = c->tty_fd = -1;
  if (pthread_mutex_init(&c->mu, NULL)) {
    free(c);
    return EXT_PLEDGE_IO;
  }
  ext_pledge_status s = ext_command_socket_adopt(socket, &c->command);
  if (s) {
    ext_channel_destroy(c);
    return s;
  }
  *out = c;
  return EXT_PLEDGE_OK;
}

void ext_channel_disown(ext_channel *c) {
  ext_command_socket_disown(c->command);
}

ext_pledge_status ext_channel_wait(ext_channel *c, int write, int timeout_ms) {
  if (c->command)
    return ext_command_socket_wait(c->command, write, timeout_ms);
  short events = write ? POLLOUT : POLLIN;
  struct pollfd p = {c->fd, events, 0};
  int r = poll(&p, 1, timeout_ms);
  if (r < 0 && errno == EINTR)
    return EXT_PLEDGE_TIMEOUT;
  if (r < 0)
    return EXT_PLEDGE_IO;
  if (!r)
    return EXT_PLEDGE_TIMEOUT;
  return (p.revents & events) ? EXT_PLEDGE_OK : EXT_PLEDGE_IO;
}

ptrdiff_t ext_channel_read(ext_channel *c, uint8_t *buffer, size_t length) {
  if (c->command)
    return ext_command_socket_read(c->command, buffer, length);
  ssize_t r = recv(c->fd, buffer, length, 0);
  if (r < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
    return 0;
  return r <= 0 ? -1 : (ptrdiff_t)r;
}

ptrdiff_t ext_channel_write(ext_channel *c, const uint8_t *buffer,
                            size_t length) {
  if (c->command)
    return ext_command_socket_write(c->command, buffer, length);
#ifdef MSG_NOSIGNAL
  ssize_t r = send(c->fd, buffer, length, MSG_NOSIGNAL);
#else
  ssize_t r = send(c->fd, buffer, length, 0);
#endif
  if (r < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
    return 0;
  return r <= 0 ? -1 : (ptrdiff_t)r;
}

void ext_channel_close_input(ext_channel *c) {
  if (c->fd >= 0 && !c->command)
    shutdown(c->fd, SHUT_WR);
}

void ext_channel_kill(ext_channel *c) {
  if (c->fd >= 0)
    shutdown(c->fd, SHUT_RDWR);
  ext_command_socket_kill(c->command);
  pthread_mutex_lock(&c->mu);
  /* A command guest may own nested graphs and snapshot scopes. Give its
   * interrupt handler a bounded opportunity to join them before forced kill. */
  if (c->pid > 0 && c->command && !c->observed) {
    kill(c->pid, SIGINT);
    for (int i = 0; i < 100; i++) {
      siginfo_t info;
      memset(&info, 0, sizeof info);
      if (!waitid(P_PID, (id_t)c->pid, &info, WEXITED | WNOHANG | WNOWAIT) &&
          info.si_pid == c->pid)
        break;
      struct timespec pause = {0, 10000000};
      nanosleep(&pause, NULL);
    }
  }
  if (c->pid > 0 && c->session)
    ext_session_kill(c->pid);
  if (c->pid > 0 && c->group)
    kill(-c->pid, SIGKILL);
  if (c->pid > 0 && !c->observed)
    kill(c->pid, SIGKILL);
  pthread_mutex_unlock(&c->mu);
}

void ext_channel_wait_exit(ext_channel *c) {
  siginfo_t info;
  if (c->pid <= 0)
    return;
  while (waitid(P_PID, (id_t)c->pid, &info, WEXITED | WNOWAIT) < 0 && errno == EINTR) {
  }
}

void ext_channel_destroy(ext_channel *c) {
  if (!c)
    return;
  ext_channel_kill(c);
  if (c->tty_fd >= 0) {
    if (tcgetpgrp(c->tty_fd) == c->pid)
      terminal_group(c->tty_fd, c->tty_previous);
    close(c->tty_fd);
    c->tty_fd = -1;
  }
  if (c->life_fd >= 0) {
    close(c->life_fd);
    c->life_fd = -1;
  }
  if (c->guardian > 0) {
    while (waitpid(c->guardian, NULL, 0) < 0 && errno == EINTR) {
    }
  }
  if (c->pid > 0) {
    int status;
    while (waitpid(c->pid, &status, 0) < 0 && errno == EINTR) {
    }
  }
  if (c->fd >= 0)
    close(c->fd);
  if (c->runtime) {
    pthread_mutex_lock(&c->mu);
    uint64_t wid = c->stderr_watch;
    c->stderr_watch = 0;
    pthread_mutex_unlock(&c->mu);
    if (wid)
      ext_reactor_del(ext_runtime_reactor(c->runtime), wid);
    ext_runtime_release(c->runtime);
    c->runtime = NULL;
  }
  if (c->stderr_fd >= 0) {
    (void)drain_stderr(c);
    close(c->stderr_fd);
  }
#if defined(EXT_CONFINE_SEATBELT) || defined(EXT_CONFINE_LANDLOCK)
  ext_egress_close(c->egress);
#endif
  ext_command_socket_destroy(c->command);
  free(c->stderr_data);
  pthread_mutex_destroy(&c->mu);
  free(c);
}

size_t ext_channel_stderr(ext_channel *c, uint8_t *buffer, size_t capacity) {
  pthread_mutex_lock(&c->mu);
  size_t n = c->stderr_len;
  if (n && buffer)
    memcpy(buffer, c->stderr_data, n < capacity ? n : capacity);
  pthread_mutex_unlock(&c->mu);
  return n;
}

uint64_t ext_channel_process_id(ext_channel *c) { return (uint64_t)c->pid; }

int ext_channel_exit_code(ext_channel *c) {
  pthread_mutex_lock(&c->mu);
  if (!c->observed && c->pid > 0) {
    siginfo_t info;
    memset(&info, 0, sizeof info);
    if (!waitid(P_PID, (id_t)c->pid, &info, WEXITED | WNOHANG | WNOWAIT) &&
        info.si_pid == c->pid) {
      c->observed = 1;
      c->exit_code =
          info.si_code == CLD_EXITED ? info.si_status : 128 + info.si_status;
    }
  }
  int result = c->observed ? c->exit_code : -1;
  pthread_mutex_unlock(&c->mu);
  return result;
}

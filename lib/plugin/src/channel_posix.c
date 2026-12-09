#define _GNU_SOURCE
#include "channel.h"
#include "command_socket.h"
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
#include <sys/wait.h>
#include <unistd.h>

/* A child's working directory needs posix_spawn_file_actions_addchdir_np: macOS
 * has it, iOS and the other Apple device SDKs mark it unavailable (apps cannot
 * start processes there anyway), and glibc has it from 2.29. Without it a launch
 * that names a directory is EXT_PLUGIN_UNSUPPORTED. */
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
  int reaped, exit_code;
  int fd, stderr_fd;
  pthread_mutex_t mu; /* guards the retained stderr */
  int stderr_started, stderr_stop;
  size_t stderr_limit, stderr_len;
  uint8_t *stderr_data;
  pthread_t stderr_thread;
};

/* Retains the first stderr_limit bytes of the child's stderr and discards the
 * rest, until the pipe closes or the channel is destroyed. */
static void *stderr_reader(void *arg) {
  ext_channel *c = arg;
  uint8_t chunk[1024];
  for (;;) {
    pthread_mutex_lock(&c->mu);
    int stop = c->stderr_stop;
    pthread_mutex_unlock(&c->mu);
    struct pollfd p = {c->stderr_fd, POLLIN, 0};
    int ready = poll(&p, 1, 100);
    if (ready < 0 && errno == EINTR)
      continue;
    if (ready < 0)
      break;
    if (!ready) {
      if (stop)
        break;
      continue;
    }
    ssize_t n = read(c->stderr_fd, chunk, sizeof(chunk));
    if (n < 0 && (errno == EINTR || errno == EAGAIN))
      continue;
    if (n <= 0)
      break;
    pthread_mutex_lock(&c->mu);
    size_t room = c->stderr_limit - c->stderr_len;
    size_t keep = (size_t)n < room ? (size_t)n : room;
    memcpy(c->stderr_data + c->stderr_len, chunk, keep);
    c->stderr_len += keep;
    pthread_mutex_unlock(&c->mu);
  }
  return NULL;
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

ext_plugin_status ext_channel_open(const ext_launch *launch, ext_channel **out) {
  struct stat st;
  if (stat(launch->path, &st))
    return EXT_PLUGIN_IO;
  if (!S_ISREG(st.st_mode))
    return EXT_PLUGIN_INVALID;
#ifndef EXT_HAVE_SPAWN_CHDIR
  if (launch->directory)
    return EXT_PLUGIN_UNSUPPORTED;
#endif
  ext_channel *c = calloc(1, sizeof(*c));
  if (!c)
    return EXT_PLUGIN_NOMEM;
  c->fd = c->stderr_fd = -1;
  if (pthread_mutex_init(&c->mu, NULL)) {
    free(c);
    return EXT_PLUGIN_IO;
  }
  if (launch->capture_stderr) {
    c->stderr_limit = launch->stderr_limit;
    c->stderr_data = malloc(c->stderr_limit ? c->stderr_limit : 1);
    if (!c->stderr_data) {
      pthread_mutex_destroy(&c->mu);
      free(c);
      return EXT_PLUGIN_NOMEM;
    }
  }
  if (launch->command &&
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
  if (launch->command) {
    for (size_t i = 0; i < 3 + launch->extra_count && !err; i++) {
      int source = i < 3 ? (int)launch->standard[i] : launch->extra_fds[i - 3];
      int target = i < 3 ? (int)i : source;
      int duplicate = fcntl(source, F_DUPFD_CLOEXEC, 65);
      if (duplicate < 0) {
        err = errno;
        break;
      }
      copies[copy_count++] = duplicate;
      err = posix_spawn_file_actions_adddup2(&actions, duplicate, target);
      if (!err)
        err = posix_spawn_file_actions_addclose(&actions, duplicate);
    }
  } else if (!(err = posix_spawn_file_actions_adddup2(&actions, fds[1],
                                                      STDIN_FILENO)))
    err = posix_spawn_file_actions_adddup2(&actions, fds[1], STDOUT_FILENO);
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
#ifdef EXT_HAVE_SPAWN_CHDIR
  /* Newer macOS SDKs deprecate the _np name in favor of one older systems lack. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
  if (!err && launch->directory)
    err = posix_spawn_file_actions_addchdir_np(&actions, launch->directory);
#pragma GCC diagnostic pop
#endif
  if (launch->command) {
#ifndef __APPLE__
    for (int fd = 3; fd < 65 && !err; fd++) {
      int keep = 0;
      for (size_t i = 0; i < launch->extra_count; i++)
        if (launch->extra_fds[i] == fd)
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
  if (initialized && launch->command && !err) {
    sigset_t defaults, mask;
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    sigemptyset(&mask);
    err = posix_spawnattr_setsigdefault(&attributes, &defaults);
    if (!err)
      err = posix_spawnattr_setsigmask(&attributes, &mask);
    if (!err)
      err = posix_spawnattr_setpgroup(&attributes, 0);
    if (!err)
      err = posix_spawnattr_setflags(
          &attributes, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK |
                           POSIX_SPAWN_SETPGROUP
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
                           | POSIX_SPAWN_CLOEXEC_DEFAULT
#endif
      );
  }
  if (!err)
    err = posix_spawn(&c->pid, launch->path, &actions, &attributes,
                      launch->arguments,
                      c->command ? ext_command_socket_environment(c->command)
                                 : launch->environment);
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
    goto fail;
  }
  c->fd = fds[0];
  if (launch->capture_stderr) {
    c->stderr_fd = errfds[0];
    if (pthread_create(&c->stderr_thread, NULL, stderr_reader, c)) {
      ext_channel_destroy(c);
      return EXT_PLUGIN_IO;
    }
    c->stderr_started = 1;
  }
  if (fcntl(c->fd, F_SETFL, fcntl(c->fd, F_GETFL) | O_NONBLOCK) < 0) {
    ext_channel_destroy(c);
    return EXT_PLUGIN_IO;
  }
  *out = c;
  return EXT_PLUGIN_OK;
fail:
  ext_command_socket_destroy(c->command);
  free(c->stderr_data);
  pthread_mutex_destroy(&c->mu);
  free(c);
  return EXT_PLUGIN_IO;
}

ext_plugin_status ext_channel_wait(ext_channel *c, int write, int timeout_ms) {
  if (c->command)
    return ext_command_socket_wait(c->command, write, timeout_ms);
  short events = write ? POLLOUT : POLLIN;
  struct pollfd p = {c->fd, events, 0};
  int r = poll(&p, 1, timeout_ms);
  if (r < 0 && errno == EINTR)
    return EXT_PLUGIN_TIMEOUT;
  if (r < 0)
    return EXT_PLUGIN_IO;
  if (!r)
    return EXT_PLUGIN_TIMEOUT;
  return (p.revents & events) ? EXT_PLUGIN_OK : EXT_PLUGIN_IO;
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

void ext_channel_kill(ext_channel *c) {
  if (c->fd >= 0)
    shutdown(c->fd, SHUT_RDWR);
  ext_command_socket_kill(c->command);
  pthread_mutex_lock(&c->mu);
  if (c->pid > 0 && c->command)
    kill(-c->pid, SIGKILL);
  if (c->pid > 0 && !c->reaped)
    kill(c->pid, SIGKILL);
  pthread_mutex_unlock(&c->mu);
}

void ext_channel_destroy(ext_channel *c) {
  if (!c)
    return;
  ext_channel_kill(c);
  if (c->pid > 0 && !c->reaped) {
    int status;
    while (waitpid(c->pid, &status, 0) < 0 && errno == EINTR) {
    }
  }
  if (c->fd >= 0)
    close(c->fd);
  if (c->stderr_started) {
    pthread_mutex_lock(&c->mu);
    c->stderr_stop = 1;
    pthread_mutex_unlock(&c->mu);
    pthread_join(c->stderr_thread, NULL);
  }
  if (c->stderr_fd >= 0)
    close(c->stderr_fd);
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
  if (!c->reaped && c->pid > 0) {
    int status;
    pid_t got = waitpid(c->pid, &status, WNOHANG);
    if (got == c->pid) {
      c->reaped = 1;
      c->exit_code = WIFEXITED(status)     ? WEXITSTATUS(status)
                     : WIFSIGNALED(status) ? 128 + WTERMSIG(status)
                                           : 1;
    }
  }
  int result = c->reaped ? c->exit_code : -1;
  pthread_mutex_unlock(&c->mu);
  return result;
}

#define _GNU_SOURCE
#include "ext_terminal.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

struct ext_terminal {
  int fd;         /* this side */
  uint64_t graph; /* the engine's, which holds the one program; 0 once it is ended */
  uint64_t pid;
  char *boundary;
};

static int64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
/* The graph holds one program, so its id is 1. */
static ext_pledge_status ask(uint64_t graph, const char *operation, char **answer) {
  static const char node[] = "{\"id\":1}";
  size_t length = 0;
  *answer = NULL;
  return ext_pledge_call(graph, operation, node, sizeof node - 1, answer, &length);
}
static long long number(const char *json, const char *key) {
  const char *at = json ? strstr(json, key) : NULL;
  return at ? strtoll(at + strlen(key), NULL, 10) : -1;
}

static int open_pair(int *program, uint16_t columns, uint16_t rows) {
  struct winsize size = {.ws_row = rows, .ws_col = columns};
  int fd = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC), flags;
  *program = -1;
  if (fd >= 0 && !grantpt(fd) && !unlockpt(fd) && (*program = ioctl(fd, TIOCGPTPEER, O_RDWR | O_NOCTTY | O_CLOEXEC)) >= 0 &&
      !ioctl(fd, TIOCSWINSZ, &size) && (flags = fcntl(fd, F_GETFL)) >= 0 && !fcntl(fd, F_SETFL, flags | O_NONBLOCK))
    return fd;
  if (*program >= 0) close(*program);
  if (fd >= 0) close(fd);
  return -1;
}

ext_pledge_status ext_terminal_start(const char *launch, uint16_t columns, uint16_t rows, ext_terminal **out) {
  static const char graph[] = "{\"object\":\"execution_graph\",\"mode\":\"commands\"}";
  int program;
  size_t length = launch ? strlen(launch) : 0, n = 0;
  if (length < 2 || launch[0] != '{' || launch[length - 1] != '}' || !columns || !rows) return EXT_PLEDGE_INVALID;
  ext_terminal *t = calloc(1, sizeof *t);
  if (!t) return EXT_PLEDGE_NOMEM;
  ext_pledge_status status = EXT_PLEDGE_IO;
  char *config = NULL, *answer = NULL;
  if ((t->fd = open_pair(&program, columns, rows)) < 0) {
    free(t);
    return status;
  }
  if (asprintf(&config, "%.*s,\"terminal\":%d}", (int)length - 1, launch, program) < 0) {
    config = NULL;
    status = EXT_PLEDGE_NOMEM;
  } else if (!(status = ext_pledge_open(graph, sizeof graph - 1, &t->graph)))
    status = ext_pledge_call(t->graph, "process_start", config, strlen(config), &answer, &n);
  close(program);
  free(config);
  ext_pledge_free(answer);
  answer = NULL;
  if (!status && !(status = ask(t->graph, "process_poll", &answer))) t->pid = (uint64_t)number(answer, "\"pid\":");
  ext_pledge_free(answer);
  answer = NULL;
  if (!status && !(status = ask(t->graph, "process_boundary", &answer)) && !(t->boundary = strdup(answer))) status = EXT_PLEDGE_NOMEM;
  ext_pledge_free(answer);
  if (status) {
    ext_terminal_free(t);
    return status;
  }
  *out = t;
  return EXT_PLEDGE_OK;
}

ptrdiff_t ext_terminal_read(ext_terminal *t, uint8_t *data, size_t size, int timeout_ms) {
  struct pollfd p = {t->fd, POLLIN, 0};
  for (;;) {
    ssize_t n = read(t->fd, data, size);
    if (n > 0) return n;
    if (n < 0 && errno == EINTR) continue;
    if (n == 0 || errno != EAGAIN) return -1; /* EIO: the program's side is closed */
    if (poll(&p, 1, timeout_ms) < 1) return 0;
    timeout_ms = 0;
  }
}

ptrdiff_t ext_terminal_write(ext_terminal *t, const uint8_t *data, size_t size, int timeout_ms) {
  size_t done = 0;
  int64_t end = now_ms() + timeout_ms;
  while (done < size) {
    ssize_t n = write(t->fd, data + done, size - done);
    if (n > 0) done += (size_t)n;
    else if (n < 0 && errno == EAGAIN) {
      struct pollfd p = {t->fd, POLLOUT, 0};
      int64_t left = end - now_ms();
      if (left <= 0) break;
      poll(&p, 1, left > 1000 ? 1000 : (int)left);
    } else if (n == 0 || errno != EINTR) return done ? (ptrdiff_t)done : -1;
  }
  return (ptrdiff_t)done;
}

int ext_terminal_resize(ext_terminal *t, uint16_t columns, uint16_t rows) {
  struct winsize size = {.ws_row = rows, .ws_col = columns};
  return columns && rows && !ioctl(t->fd, TIOCSWINSZ, &size) ? 0 : -1;
}

int ext_terminal_exit_code(ext_terminal *t) {
  char *answer;
  if (!t->graph || ask(t->graph, "process_poll", &answer)) return -1;
  int code = (int)number(answer, "\"exit\":");
  ext_pledge_free(answer);
  return code;
}
uint64_t ext_terminal_process_id(const ext_terminal *t) { return t->pid; }
const char *ext_terminal_boundary(const ext_terminal *t) { return t->boundary; }

void ext_terminal_hang_up(ext_terminal *t) {
  /* The engine keeps the program until it is ended, so the number is still its own. A stopped one hears
   * nothing until it goes on. */
  if (!t->graph) return;
  pid_t front = tcgetpgrp(t->fd), leader = (pid_t)t->pid;
  kill(-leader, SIGHUP);
  kill(-leader, SIGCONT);
  if (front > 1 && front != leader) {
    kill(-front, SIGHUP);
    kill(-front, SIGCONT);
  }
}
void ext_terminal_end(ext_terminal *t) {
  if (t->graph) ext_pledge_close(t->graph);
  t->graph = 0;
}
void ext_terminal_free(ext_terminal *t) {
  if (!t) return;
  ext_terminal_end(t);
  close(t->fd);
  free(t->boundary);
  free(t);
}

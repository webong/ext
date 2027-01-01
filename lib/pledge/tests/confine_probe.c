/* What the confinement tests run inside a sandbox: one operation, answered "ok" or "refused" on standard
 * output; or, as "guest", a JSON-line guest whose one operation reads a file. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sched.h>
#include <sys/syscall.h>
#endif
extern char **environ;

static int can_read(const char *path) {
  char byte;
  int fd = open(path, O_RDONLY), ok = fd >= 0 && read(fd, &byte, 1) == 1;
  if (fd >= 0) close(fd);
  return ok;
}
static int can_write(const char *path) {
  int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600), ok = fd >= 0 && write(fd, "x", 1) == 1;
  if (fd >= 0) close(fd);
  return ok;
}
static int can_connect(int port) {
  struct sockaddr_in a = {0};
  a.sin_family = AF_INET;
  a.sin_port = htons((uint16_t)port);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  return fd >= 0 && !connect(fd, (struct sockaddr *)&a, sizeof a);
}
/* Sends one request to the proxy the environment names and prints the status line's code, and the body's
 * first line for what is not a tunnel. target "host:port" is a tunnel, "http://..." a request. */
static int through_proxy(const char *target) {
  const char *at = getenv("https_proxy");
  struct sockaddr_in a = {0};
  char text[4096];
  size_t n = 0;
  ssize_t got;
  int port = 0, tunnel = strncmp(target, "http://", 7) != 0, fd = socket(AF_INET, SOCK_STREAM, 0);
  if (!at || sscanf(at, "http://127.0.0.1:%d", &port) != 1) return printf("no proxy"), 0;
  a.sin_family = AF_INET;
  a.sin_port = htons((uint16_t)port);
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof a)) return printf("no connection"), 0;
  int length = tunnel ? snprintf(text, sizeof text, "CONNECT %s HTTP/1.1\r\nHost: %s\r\n\r\n", target, target)
                      : snprintf(text, sizeof text, "GET %s HTTP/1.1\r\nHost: elsewhere\r\nProxy-Authorization: x\r\nX-Kept: yes\r\n\r\n", target);
  if (write(fd, text, (size_t)length) != length) return printf("no request"), 0;
  if (tunnel) {
    while (n < sizeof text - 1 && read(fd, text + n, 1) == 1) {
      text[++n] = 0;
      if (strstr(text, "\r\n\r\n")) break;
    }
    text[n] = 0;
    printf("%.3s", n > 12 ? text + 9 : "?");
    if (strncmp(text + 9, "200", 3)) return 0;
    if (write(fd, "ping", 4) != 4) return 0;
    shutdown(fd, SHUT_WR);
    n = 0;
  }
  while (n < sizeof text - 1 && (got = read(fd, text + n, sizeof text - 1 - n)) > 0) n += (size_t)got;
  text[n] = 0;
  if (tunnel) return printf(" %s", text), 0;
  char *body = strstr(text, "\r\n\r\n");
  printf("%.3s %s", n > 12 ? text + 9 : "?", body ? body + 4 : "");
  return 0;
}
static int can_connect_to(const char *address, int port) {
  struct sockaddr_in a = {0};
  a.sin_family = AF_INET;
  a.sin_port = htons((uint16_t)port);
  if (inet_pton(AF_INET, address, &a.sin_addr) != 1) return 0;
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  return fd >= 0 && !connect(fd, (struct sockaddr *)&a, sizeof a);
}
static int can_connect_unix(const char *name, int abstract) {
  struct sockaddr_un a = {0};
  size_t n = strlen(name);
  a.sun_family = AF_UNIX;
  if (n + 2 > sizeof a.sun_path) return 0;
  memcpy(a.sun_path + abstract, name, n);
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  return fd >= 0 && !connect(fd, (struct sockaddr *)&a, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + n + 1));
}
static int can_fork(const char *program) {
  int status = 1;
  pid_t child = fork();
  if (!child) {
    if (program) execl(program, program, (char *)NULL);
    _exit(program ? 1 : 0);
  }
  return child > 0 && waitpid(child, &status, 0) == child && !status;
}
/* Starts a program in a session of its own, which starts another, and ends both. */
static int can_end(void) {
  int ready[2], status = 0;
  char byte;
  if (pipe(ready)) return 0;
  pid_t child = fork();
  if (!child) {
    close(ready[0]);
    setsid();
    int started = fork() >= 0;
    alarm(10); /* where nobody may end them */
    if (started && write(ready[1], "", 1) == 1) pause();
    _exit(1);
  }
  close(ready[1]);
  int ok = child > 0 && read(ready[0], &byte, 1) == 1 && read(ready[0], &byte, 1) == 1 && !kill(-child, SIGKILL);
  ok = ok && waitpid(child, &status, 0) == child && WIFSIGNALED(status) && !read(ready[0], &byte, 1); /* the other one too */
  close(ready[0]);
  return ok;
}
static void *nothing(void *p) { return p; }

/* Just enough of a guest: the handshake, then "read" with {"path"} in the payload. */
static int guest(const char *descriptor) {
  static char line[65536];
  while (fgets(line, sizeof line, stdin)) {
    const char *id = strstr(line, "\"id\":\""), *path = strstr(line, "\"path\":\"");
    char name[256] = "", file[1024] = "";
    if (!strstr(line, "session.hello")) {
      if (id) sscanf(id + 6, "%255[^\"]", name);
      if (path) sscanf(path + 8, "%1023[^\"]", file);
      printf("{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"%s\",\"payload\":{\"read\":%s}}\n", name, can_read(file) ? "true" : "false");
    } else
      printf("{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"hello\",\"payload\":%s}\n", descriptor);
    fflush(stdout);
  }
  return 0;
}

int main(int argc, char **argv) {
  const char *op = argc > 1 ? argv[1] : "", *arg = argc > 2 ? argv[2] : "";
  int ok = 0;
  if (argc == 1 && getenv("EXT_TEST_DESCRIPTOR")) return guest(getenv("EXT_TEST_DESCRIPTOR"));
  if (!strcmp(op, "guest")) return guest(arg);
  if (!strcmp(op, "read")) ok = can_read(arg);
  else if (!strcmp(op, "write")) ok = can_write(arg);
  else if (!strcmp(op, "connect")) ok = can_connect(atoi(arg));
  else if (!strcmp(op, "proxy")) return through_proxy(arg);
  else if (!strcmp(op, "proxy-port")) { /* the proxy's port, at another address of this machine */
    const char *at = getenv("https_proxy");
    ok = at && can_connect_to(arg, atoi(strrchr(at, ':') + 1));
  } else if (!strcmp(op, "unix")) ok = can_connect_unix(arg, 0);
  else if (!strcmp(op, "abstract")) ok = can_connect_unix(arg, 1);
  else if (!strcmp(op, "fork")) ok = can_fork(NULL);
  else if (!strcmp(op, "spawn")) ok = can_fork(arg);
  else if (!strcmp(op, "end")) ok = can_end();
  else if (!strcmp(op, "signal")) ok = !kill((pid_t)atoi(arg), 0);
  else if (!strcmp(op, "exec")) {
    execl(arg, arg, "exit", "0", (char *)NULL);
  } else if (!strcmp(op, "thread")) {
    pthread_t t;
    ok = !pthread_create(&t, NULL, nothing, NULL) && !pthread_join(t, NULL);
  } else if (!strcmp(op, "socketpair")) {
    int fds[2];
    ok = !socketpair(AF_UNIX, SOCK_STREAM, 0, fds);
#ifdef __linux__
  } else if (!strcmp(op, "unshare")) {
    ok = !unshare(CLONE_NEWUSER);
  } else if (!strcmp(op, "ptrace")) {
    ok = !syscall(SYS_ptrace, 0, 0, 0, 0);
#endif
  } else if (!strcmp(op, "exit")) {
    return atoi(arg);
  } else if (!strcmp(op, "env")) {
    for (char **e = environ; *e; e++) printf("%s%s", *e, e[1] ? ";" : "");
    return 0;
  } else if (!strcmp(op, "directory")) {
    char here[4096];
    printf("%s", getcwd(here, sizeof here) ? here : "?");
    return 0;
  } else if (!strcmp(op, "state")) {
    /* What the child was given: its descriptors, its limits, its group and its signals. */
    struct rlimit files, cpu;
    struct sigaction pipe_action, user;
    sigset_t blocked;
    int count = 0, masked = 0;
    for (int fd = 0; fd < 4096; fd++)
      if (fcntl(fd, F_GETFD) >= 0) count++;
    getrlimit(RLIMIT_NOFILE, &files);
    getrlimit(RLIMIT_CPU, &cpu);
    sigaction(SIGPIPE, NULL, &pipe_action);
    sigaction(SIGUSR1, NULL, &user);
    sigprocmask(SIG_BLOCK, NULL, &blocked);
    for (int s = 1; s < 31; s++) masked |= sigismember(&blocked, s) == 1;
    printf("descriptors=%d files=%llu cpu=%llu leader=%d pipe=%d user=%d masked=%d", count, (unsigned long long)files.rlim_cur,
           (unsigned long long)cpu.rlim_cur, getpgrp() == getpid(), pipe_action.sa_handler == SIG_DFL, user.sa_handler == SIG_DFL, masked);
    return 0;
  } else
    return 3;
  printf("%s", ok ? "ok" : "refused");
  return 0;
}

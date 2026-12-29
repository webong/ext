#define _GNU_SOURCE
#include "internal.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SOCKET_NAME "wayland-0"

int64_t ext_desktop_now_ms(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Reads a process's state, parent and start time. The name can hold anything, so fields are counted
 * from its last parenthesis. */
static bool process_stat(pid_t pid, char *state, pid_t *parent, char start[24]) {
  char path[64], text[1024];
  snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  ssize_t n = read(fd, text, sizeof text - 1);
  close(fd);
  if (n <= 0) return false;
  text[n] = 0;
  char *at = strrchr(text, ')');
  if (!at) return false;
  int field = 2;
  char *save = NULL;
  for (char *word = strtok_r(at + 1, " ", &save); word; word = strtok_r(NULL, " ", &save)) {
    field++;
    if (field == 3) *state = *word;
    if (field == 4) *parent = (pid_t)atol(word);
    if (field == 22) {
      snprintf(start, 24, "%s", word);
      return true;
    }
  }
  return false;
}

void ext_desktop_process_start_id(pid_t pid, char out[24]) {
  char state;
  pid_t parent;
  if (!process_stat(pid, &state, &parent, out)) out[0] = 0;
}

/* Whether pid is this process or below it, and not below one of keep. */
static bool descends_except(pid_t pid, const pid_t keep[], size_t count) {
  pid_t self = getpid();
  char state, start[24];
  for (int depth = 0; depth < 256 && pid > 1; depth++) {
    if (pid == self) return true;
    for (size_t i = 0; i < count; i++) if (pid == keep[i]) return false;
    if (!process_stat(pid, &state, &pid, start)) return false;
  }
  return false;
}

static bool descends(pid_t pid) { return descends_except(pid, NULL, 0); }

/* Clients. */

static void client_gone(struct wl_listener *listener, void *data) {
  struct client *c = wl_container_of(listener, c, destroy);
  (void)data;
  wl_list_remove(&c->link);
  free(c);
}

/* Takes fd whatever happens. */
static bool client_add(ext_desktop *d, int fd, pid_t pid) {
  struct client *c = calloc(1, sizeof *c);
  if (!c || !(c->wl = wl_client_create(d->display, fd))) {
    close(fd);
    free(c);
    return false;
  }
  c->pid = pid;
  c->destroy.notify = client_gone;
  wl_client_add_destroy_listener(c->wl, &c->destroy);
  wl_list_insert(&d->clients, &c->link);
  return true;
}

pid_t ext_desktop_client_pid(ext_desktop *d, struct wl_client *client) {
  struct client *c;
  wl_list_for_each(c, &d->clients, link) if (c->wl == client) return c->pid;
  return 0;
}

static int accept_client(int fd, uint32_t mask, void *data) {
  ext_desktop *d = data;
  struct ucred peer;
  socklen_t length = sizeof peer;
  (void)mask;
  int connection = accept4(fd, NULL, NULL, SOCK_CLOEXEC);
  if (connection < 0) return 0;
  if (getsockopt(connection, SOL_SOCKET, SO_PEERCRED, &peer, &length) || !descends(peer.pid)) close(connection);
  else client_add(d, connection, peer.pid);
  return 0;
}

bool ext_desktop_socket_open(ext_desktop *d) {
  struct stat info;
  if (stat(d->runtime_dir, &info) || !S_ISDIR(info.st_mode) || info.st_uid != geteuid() || (info.st_mode & 077)) return false;
  struct sockaddr_un address = {.sun_family = AF_UNIX};
  int n = snprintf(address.sun_path, sizeof address.sun_path, "%s/" SOCKET_NAME, d->runtime_dir);
  if (n < 0 || (size_t)n >= sizeof address.sun_path) return false;
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (fd < 0) return false;
  /* A socket already there is another desktop's, so bind fails rather than replace it. */
  if (bind(fd, (struct sockaddr *)&address, sizeof address)) {
    close(fd);
    return false;
  }
  d->socket_fd = fd;
  d->socket_path = strdup(address.sun_path);
  return d->socket_path && !listen(fd, 128) &&
         (d->socket_source = wl_event_loop_add_fd(d->loop, fd, WL_EVENT_READABLE, accept_client, d));
}

void ext_desktop_socket_close(ext_desktop *d) {
  if (d->socket_fd >= 0) close(d->socket_fd);
  if (d->socket_path) unlink(d->socket_path);
  free(d->socket_path);
  d->socket_path = NULL;
  d->socket_fd = -1;
}

/* Launching. */

/* Variables that lead a program to a session other than this desktop. */
static const char *const foreign[] = {
    "DISPLAY", "XAUTHORITY", "WAYLAND_DISPLAY", "WAYLAND_SOCKET", "XDG_RUNTIME_DIR", "XDG_SESSION_ID", "XDG_SESSION_TYPE",
    "DBUS_SESSION_BUS_ADDRESS", "AT_SPI_BUS_ADDRESS", "PULSE_SERVER", "PIPEWIRE_REMOTE", "PIPEWIRE_RUNTIME_DIR",
    "SWAYSOCK", "HYPRLAND_INSTANCE_SIGNATURE",
};

static bool is_foreign(const char *entry) {
  for (size_t i = 0; i < sizeof foreign / sizeof *foreign; i++) {
    size_t n = strlen(foreign[i]);
    if (!strncmp(entry, foreign[i], n) && entry[n] == '=') return true;
  }
  return false;
}

/* The path execve takes: argv[0], or the first match on the environment's PATH. */
static char *resolve(const char *program, char *const env[]) {
  if (strchr(program, '/')) return strdup(program);
  const char *path = "/usr/local/bin:/usr/bin:/bin";
  for (size_t i = 0; env[i]; i++)
    if (!strncmp(env[i], "PATH=", 5)) path = env[i] + 5;
  while (*path) {
    size_t n = strcspn(path, ":");
    char *candidate;
    struct stat info;
    if (n && *path == '/') {
      if (asprintf(&candidate, "%.*s/%s", (int)n, path, program) < 0) return NULL;
      if (!access(candidate, X_OK) && !stat(candidate, &info) && S_ISREG(info.st_mode)) return candidate;
      free(candidate);
    }
    path += n + (path[n] == ':');
  }
  errno = ENOENT;
  return NULL;
}

/* Runs in the child between fork and exec, so it calls only async-signal-safe functions. */
static void child(const char *path, char *const argv[], char *const env[], int wayland, int report) {
  sigset_t none;
  sigemptyset(&none);
  for (int i = 1; i < NSIG; i++) signal(i, SIG_DFL);
  sigprocmask(SIG_SETMASK, &none, NULL);
  setsid();
  int null = open("/dev/null", O_RDWR);
  int error = null < 0 ? errno : 0;
  /* Move both descriptors clear of the ones assigned next. */
  report = fcntl(report, F_DUPFD_CLOEXEC, 10);
  if (wayland >= 0) wayland = fcntl(wayland, F_DUPFD, 10);
  if (!error) {
    for (int fd = 0; fd < 3; fd++) dup2(null, fd);
    int keep = 3;
    if (wayland >= 0) dup2(wayland, keep++);
    dup2(report, keep);
    fcntl(keep, F_SETFD, FD_CLOEXEC);
    report = keep;
    if (close_range(keep + 1, ~0u, 0)) error = errno;
  }
  if (!error) {
    execve(path, argv, env);
    error = errno;
  }
  if (write(report, &error, sizeof error) < 0) _exit(126);
  _exit(127);
}

ext_desktop_status ext_desktop_launch(ext_desktop *d, char *const argv[], char *const env[], pid_t *pid) {
  if (!argv || !argv[0] || !argv[0][0] || !env) return EXT_DESKTOP_INVALID;
  int pair[2] = {-1, -1}, report[2] = {-1, -1}, error = 0;
  char *runtime = NULL, *display = NULL, *path = NULL;
  size_t count = 0, n = 0;
  while (env[count]) count++;
  char **clean = calloc(count + 6, sizeof *clean);
  if (!clean) return EXT_DESKTOP_LIMIT;
  for (size_t i = 0; i < count; i++) {
    if (!strchr(env[i], '=') || env[i][0] == '=') {
      free(clean);
      return EXT_DESKTOP_INVALID;
    }
    if (!is_foreign(env[i])) clean[n++] = env[i];
  }
  clean[n++] = "XDG_SESSION_TYPE=wayland";
  if (ext_desktop_x11_display(d)) {
    if (asprintf(&display, "DISPLAY=%s", ext_desktop_x11_display(d)) < 0) display = NULL, error = ENOMEM;
    else clean[n++] = display;
  }
  if (d->runtime_dir) {
    if (asprintf(&runtime, "XDG_RUNTIME_DIR=%s", d->runtime_dir) < 0) runtime = NULL, error = ENOMEM;
    clean[n++] = runtime;
    clean[n++] = "WAYLAND_DISPLAY=" SOCKET_NAME;
  } else {
    clean[n++] = "WAYLAND_SOCKET=3"; /* where child puts it */
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair)) error = errno;
  }
  if (!error && !(path = resolve(argv[0], env))) error = errno;
  if (!error && pipe2(report, O_CLOEXEC)) error = errno;
  pid_t started = -1;
  if (!error) {
    started = fork();
    if (!started) child(path, argv, clean, pair[1], report[1]);
    if (started < 0) error = errno;
  }
  if (report[1] >= 0) close(report[1]);
  if (pair[1] >= 0) close(pair[1]);
  if (started > 0) {
    ssize_t got;
    do got = read(report[0], &error, sizeof error);
    while (got < 0 && errno == EINTR);
    if (got != sizeof error) error = 0; /* exec closed the pipe */
    else waitpid(started, NULL, 0);
  }
  if (report[0] >= 0) close(report[0]);
  if (!error && pair[0] >= 0 && !client_add(d, pair[0], started)) error = ENOMEM;
  else if (error && pair[0] >= 0) close(pair[0]);
  free(runtime);
  free(display);
  free(path);
  free(clean);
  if (error) {
    errno = error;
    return EXT_DESKTOP_UNAVAILABLE;
  }
  *pid = started;
  return EXT_DESKTOP_OK;
}

/* Stopping. */

static void reap(void) {
  while (waitpid(-1, NULL, WNOHANG) > 0) {}
}

int ext_desktop_reap(int signal, void *data) {
  (void)signal;
  (void)data;
  reap();
  return 0;
}

/* wlroots starts the X server so that it becomes this process's own child. */
static bool is_x_server(pid_t pid, pid_t parent) {
  char path[64], name[16] = "";
  if (parent != getpid()) return false;
  snprintf(path, sizeof path, "/proc/%d/comm", (int)pid);
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return false;
  ssize_t n = read(fd, name, sizeof name - 1);
  close(fd);
  return n > 0 && !strcmp(name, "Xwayland\n");
}

/* Signals every descendant that is still running and returns how many there were, or -1 when /proc
 * can't be read. With servers, it counts X servers there instead of signalling them. An orphan becomes this process's child, so none escapes the walk by leaving its
 * parent, session or process group. */
static int signal_descendants(int signal, const pid_t keep[], size_t count, int *servers) {
  DIR *proc = opendir("/proc");
  if (!proc) return -1;
  pid_t self = getpid();
  int found = 0;
  struct dirent *entry;
  while ((entry = readdir(proc))) {
    if (!isdigit((unsigned char)entry->d_name[0])) continue;
    pid_t pid = (pid_t)atol(entry->d_name), parent;
    char state, start[24];
    if (pid == self || !process_stat(pid, &state, &parent, start) || state == 'Z' || state == 'X' || !descends_except(pid, keep, count)) continue;
    if (servers && is_x_server(pid, parent)) {
      ++*servers;
      continue;
    }
    kill(pid, signal);
    found++;
  }
  closedir(proc);
  return found;
}

bool ext_desktop_stop_processes(ext_desktop *d, int grace_ms) {
  int64_t grace = ext_desktop_now_ms() + (grace_ms > 0 ? grace_ms : 0), limit = grace + 5000;
  bool asked = false;
  for (;;) {
    int64_t now = ext_desktop_now_ms();
    /* X11 programs lose their windows with the X server, so it goes after them. */
    int servers = 0;
    int left = signal_descendants(now >= grace ? SIGKILL : asked ? 0 : SIGTERM, NULL, 0, &servers);
    if (!left || now >= grace) {
      ext_desktop_x11_finish(d);
      if (servers) left = signal_descendants(SIGKILL, NULL, 0, NULL);
    }
    asked = true;
    reap();
    if (left == 0) return true;
    if (left < 0 || now >= limit) return false;
    /* Programs may still talk to the display while they shut down. */
    wl_display_flush_clients(d->display);
    wl_event_loop_dispatch(d->loop, 10);
  }
}

ext_desktop_status ext_desktop_stop_orphans(const pid_t keep[], size_t count) {
  for (int64_t limit = ext_desktop_now_ms() + 5000; ext_desktop_now_ms() < limit;) {
    int left = signal_descendants(SIGKILL, keep, count, NULL);
    if (left == 0) return EXT_DESKTOP_OK;
    if (left < 0) break;
    nanosleep(&(struct timespec){.tv_nsec = 5000000}, NULL);
  }
  return EXT_DESKTOP_UNAVAILABLE;
}

#define _GNU_SOURCE
#include "peer_io.h"
#include "platform.h"
#include "progress.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef EXT_PEER_SUPPORTED
#ifdef _WIN32
#define strcasecmp _stricmp
#ifdef _MSC_VER
#define strtok_r strtok_s
#endif
#else
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

struct ext_peer_listener {
  char *directory;
  char *path;
  int fd;
};

static ext_pledge_status wait_io(int fd, short event, int64_t until,
                                 ext_peer_canceled cancel, void *ctx) {
  for (;;) {
    if (cancel && cancel(ctx))
      return EXT_PLEDGE_CANCELED;
    int64_t left = until - ext_mono_ns() / 1000000;
    if (left <= 0)
      return EXT_PLEDGE_TIMEOUT;
    struct pollfd p = {fd, event, 0};
    int n = poll(&p, 1, left > 25 ? 25 : (int)left);
    if (n > 0)
      return (p.revents & (event | POLLHUP)) ? EXT_PLEDGE_OK : EXT_PLEDGE_IO;
    if (n < 0 && errno != EINTR)
      return EXT_PLEDGE_IO;
  }
}
static int prepare(int fd) {
#ifdef SO_NOSIGPIPE
  int one = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one))
    return -1;
#endif
  return fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ||
                 fcntl(fd, F_SETFL, O_NONBLOCK) < 0
             ? -1
             : 0;
}
static ext_pledge_status authenticate(int fd) {
#ifdef __linux__
  struct ucred c;
  socklen_t n = sizeof c;
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &c, &n) || n != sizeof c)
    return EXT_PLEDGE_IO;
  return c.uid == geteuid() ? EXT_PLEDGE_OK : EXT_PLEDGE_DENIED;
#else
  uid_t uid;
  gid_t gid;
  if (getpeereid(fd, &uid, &gid))
    return EXT_PLEDGE_IO;
  return uid == geteuid() ? EXT_PLEDGE_OK : EXT_PLEDGE_DENIED;
#endif
}
int ext_peer_endpoint_valid(const char *path) {
  return path && path[0] == '/' &&
         strlen(path) < sizeof(((struct sockaddr_un *)0)->sun_path);
}
static ext_pledge_status endpoint(const char *path) {
  if (!ext_peer_endpoint_valid(path))
    return EXT_PLEDGE_INVALID;
  char *dir = strdup(path);
  if (!dir)
    return EXT_PLEDGE_NOMEM;
  char *slash = strrchr(dir, '/');
  *slash = 0;
  struct stat d, s;
  int bad = lstat(*dir ? dir : "/", &d) || lstat(path, &s);
  free(dir);
  if (bad)
    return EXT_PLEDGE_NOT_FOUND;
  if (!S_ISDIR(d.st_mode) || (d.st_mode & 0077) || d.st_uid != geteuid() ||
      !S_ISSOCK(s.st_mode) || s.st_uid != geteuid())
    return EXT_PLEDGE_DENIED;
  return EXT_PLEDGE_OK;
}
ext_pledge_status ext_peer_listen_in(const char *dir, ext_peer_listener **out) {
  *out = NULL;
  const char *base = dir;
  int compact = dir != NULL;
  if (compact) {
    if (dir[0] != '/')
      return EXT_PLEDGE_INVALID;
  } else {
    base = getenv("TMPDIR");
    if (!base || base[0] != '/')
      base = "/tmp";
  }
  size_t base_len = strlen(base);
  while (base_len > 1 && base[base_len - 1] == '/')
    base_len--;
  const char *dir_fmt = compact ? "%.*s/p-XXXXXX" : "%.*s/ext-p-XXXXXX";
  const char *sock_suffix = compact ? "/s" : "/socket";
  size_t n = base_len + 24;
  ext_peer_listener *listener = calloc(1, sizeof *listener);
  if (!listener)
    return EXT_PLEDGE_NOMEM;
  listener->fd = -1;
  listener->directory = malloc(n);
  listener->path = malloc(n + 8);
  ext_pledge_status s = EXT_PLEDGE_NOMEM;
  if (!listener->directory || !listener->path)
    goto fail;
  snprintf(listener->directory, n, dir_fmt, (int)base_len, base);
  s = EXT_PLEDGE_IO;
  if (!mkdtemp(listener->directory))
    goto fail;
  snprintf(listener->path, n + 8, "%s%s", listener->directory, sock_suffix);
  struct sockaddr_un address;
  memset(&address, 0, sizeof address);
  address.sun_family = AF_UNIX;
  if (!ext_peer_endpoint_valid(listener->path)) {
    s = EXT_PLEDGE_INVALID;
    goto remove;
  }
  strcpy(address.sun_path, listener->path);
  listener->fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (listener->fd < 0 || prepare(listener->fd) ||
      bind(listener->fd, (struct sockaddr *)&address, sizeof address) ||
      listen(listener->fd, 16))
    goto remove;
  *out = listener;
  return EXT_PLEDGE_OK;
remove:
  ext_peer_unlisten(listener);
  return s;
fail:
  free(listener->directory);
  free(listener->path);
  free(listener);
  return s;
}
ext_pledge_status ext_peer_listen(ext_peer_listener **out) {
  return ext_peer_listen_in(NULL, out);
}
const char *ext_peer_endpoint(ext_peer_listener *listener) {
  return listener->path;
}
void ext_peer_unlisten(ext_peer_listener *listener) {
  if (!listener)
    return;
  ext_peer_close(listener->fd);
  unlink(listener->path);
  rmdir(listener->directory);
  free(listener->path);
  free(listener->directory);
  free(listener);
}
void ext_peer_close(int fd) {
  if (fd != EXT_PEER_INVALID)
    close(fd);
}
void ext_peer_finish(int fd, int64_t until, ext_peer_canceled cancel, void *ctx) {
  (void)fd;
  (void)until;
  (void)cancel;
  (void)ctx;
}
ext_pledge_status ext_peer_accept(ext_peer_listener *listener, int *out) {
  *out = accept(listener->fd, NULL, NULL);
  if (*out < 0)
    return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
               ? EXT_PLEDGE_TIMEOUT
               : EXT_PLEDGE_IO;
  ext_pledge_status s = prepare(*out) ? EXT_PLEDGE_IO : authenticate(*out);
  if (s) {
    close(*out);
    *out = -1;
  }
  return s;
}
ext_pledge_status ext_peer_accept_wait(ext_peer_listener *listener,
                                       intptr_t wake, int timeout_ms) {
  struct pollfd p[2] = {{listener->fd, POLLIN, 0}, {(int)wake, POLLIN, 0}};
  int n = poll(p, wake >= 0 ? 2 : 1, timeout_ms);
  if (n < 0)
    return errno == EINTR ? EXT_PLEDGE_TIMEOUT : EXT_PLEDGE_IO;
  return n > 0 && p[0].revents ? EXT_PLEDGE_OK : EXT_PLEDGE_TIMEOUT;
}
ext_pledge_status ext_peer_connect(const char *path, int64_t until,
                                   ext_peer_canceled cancel, void *ctx,
                                   int *out) {
  *out = -1;
  ext_pledge_status s = endpoint(path);
  if (s)
    return s;
  struct sockaddr_un a;
  memset(&a, 0, sizeof a);
  a.sun_family = AF_UNIX;
  strcpy(a.sun_path, path);
  int fd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0)
    return EXT_PLEDGE_IO;
  if (prepare(fd)) {
    close(fd);
    return EXT_PLEDGE_IO;
  }
  if (connect(fd, (struct sockaddr *)&a, sizeof a)) {
    if (errno != EINPROGRESS) {
      close(fd);
      return EXT_PLEDGE_IO;
    }
    s = wait_io(fd, POLLOUT, until, cancel, ctx);
    int e = 0;
    socklen_t len = sizeof e;
    if (!s && (getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &len) || e))
      s = EXT_PLEDGE_IO;
  }
  if (!s)
    s = authenticate(fd);
  if (s) {
    close(fd);
    return s;
  }
  *out = fd;
  return EXT_PLEDGE_OK;
}
ext_pledge_status ext_peer_transfer(int fd, char *data, size_t len, int write,
                                    int64_t until, ext_peer_canceled cancel,
                                    void *ctx) {
  while (len) {
    ext_pledge_status s =
        wait_io(fd, write ? POLLOUT : POLLIN, until, cancel, ctx);
    if (s)
      return s;
    ssize_t n;
    if (write) {
#ifdef MSG_NOSIGNAL
      n = send(fd, data, len, MSG_NOSIGNAL);
#else
      n = send(fd, data, len, 0);
#endif
    } else
      n = recv(fd, data, len, 0);
    if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
      continue;
    if (n <= 0)
      return EXT_PLEDGE_IO;
    data += n;
    len -= (size_t)n;
  }
  return EXT_PLEDGE_OK;
}
#endif
ext_pledge_status ext_peer_receive(ext_peer_handle fd, int response, int64_t until,
                                   ext_peer_canceled cancel, void *ctx,
                                   ext_peer_message *out) {
  memset(out, 0, sizeof *out);
  char headers[4097];
  size_t len = 0;
  while (len < 4096) {
    ext_pledge_status s =
        ext_peer_transfer(fd, headers + len, 1, 0, until, cancel, ctx);
    if (s)
      return s;
    if (headers[len] == 0)
      return EXT_PLEDGE_INVALID;
    len++;
    if (len >= 4 && !memcmp(headers + len - 4, "\r\n\r\n", 4))
      break;
  }
  if (len < 4 || memcmp(headers + len - 4, "\r\n\r\n", 4))
    return EXT_PLEDGE_CAPACITY;
  headers[len] = 0;
  char *save = NULL, *line = strtok_r(headers, "\r\n", &save);
  if (!line)
    return EXT_PLEDGE_INVALID;
  if (response) {
    if (strncmp(line, "HTTP/1.1 ", 9) && strncmp(line, "HTTP/1.0 ", 9))
      return EXT_PLEDGE_INVALID;
    if (strlen(line) < 12 || line[9] < '1' || line[9] > '5' || line[10] < '0' ||
        line[10] > '9' || line[11] < '0' || line[11] > '9')
      return EXT_PLEDGE_INVALID;
    out->status =
        (line[9] - '0') * 100 + (line[10] - '0') * 10 + line[11] - '0';
  } else {
    if (!strcmp(line, "POST /descriptor HTTP/1.1") ||
        !strcmp(line, "POST /descriptor HTTP/1.0"))
      strcpy(out->path, "/descriptor");
    else if (!strcmp(line, "POST /call HTTP/1.1") ||
             !strcmp(line, "POST /call HTTP/1.0"))
      strcpy(out->path, "/call");
    else
      return EXT_PLEDGE_INVALID;
  }
  int have_length = 0, have_session = 0;
  while ((line = strtok_r(NULL, "\r\n", &save))) {
    char *colon = strchr(line, ':');
    if (!colon || colon == line || line[0] == ' ' || line[0] == '\t')
      return EXT_PLEDGE_INVALID;
    *colon++ = 0;
    while (*colon == ' ' || *colon == '\t')
      colon++;
    if (!strcasecmp(line, "Content-Length")) {
      if (have_length++ || !*colon)
        return EXT_PLEDGE_INVALID;
      size_t size = 0;
      for (const char *p = colon; *p; p++) {
        if (*p < '0' || *p > '9' || size > EXT_PLEDGE_HOST_MAX_FRAME / 10)
          return EXT_PLEDGE_CAPACITY;
        size = size * 10 + (size_t)(*p - '0');
      }
      if (size > EXT_PLEDGE_HOST_MAX_FRAME)
        return EXT_PLEDGE_CAPACITY;
      out->length = size;
    } else if (!strcasecmp(line, "Ext-Peer-Session")) {
      if (have_session++ || strlen(colon) > 256)
        return EXT_PLEDGE_INVALID;
      strcpy(out->session, colon);
    } else if (!strcasecmp(line, "Transfer-Encoding") ||
               (!strcasecmp(line, "Content-Encoding") &&
                strcmp(colon, "identity")))
      return EXT_PLEDGE_INVALID;
  }
  if (!have_length && (response || !strcmp(out->path, "/call")))
    return EXT_PLEDGE_INVALID;
  if (!response && !have_session)
    return EXT_PLEDGE_DENIED;
  out->body = malloc(out->length + 1);
  if (!out->body)
    return EXT_PLEDGE_NOMEM;
  ext_pledge_status s =
      ext_peer_transfer(fd, out->body, out->length, 0, until, cancel, ctx);
  if (s) {
    free(out->body);
    out->body = NULL;
    return s;
  }
  out->body[out->length] = 0;
  return EXT_PLEDGE_OK;
}
ext_pledge_status ext_peer_send(ext_peer_handle fd, const char *path, const char *session,
                                int status, const char *body, size_t length,
                                int64_t until, ext_peer_canceled cancel,
                                void *ctx) {
  if (length > EXT_PLEDGE_HOST_MAX_FRAME)
    return EXT_PLEDGE_CAPACITY;
  char header[1024];
  int n;
  if (path)
    n = snprintf(header, sizeof header,
                 "POST %s HTTP/1.1\r\nHost: ext-peer\r\nExt-Peer-Session: "
                 "%s\r\nContent-Type: application/json\r\nContent-Length: "
                 "%zu\r\nConnection: close\r\n\r\n",
                 path, session, length);
  else
    n = snprintf(
        header, sizeof header,
        "HTTP/1.1 %d Ext\r\nContent-Type: application/json\r\nContent-Length: "
        "%zu\r\nConnection: close\r\n\r\n",
        status, length);
  if (n < 0 || (size_t)n >= sizeof header)
    return EXT_PLEDGE_INVALID;
  ext_pledge_status s =
      ext_peer_transfer(fd, header, (size_t)n, 1, until, cancel, ctx);
  if (!s)
    s = ext_peer_transfer(fd, (char *)(body ? body : ""), length, 1, until,
                          cancel, ctx);
  return s;
}
#else
/* Peer objects reject unsupported platforms before reaching these helpers. */
#endif

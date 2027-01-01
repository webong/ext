/* The egress proxy: one thread accepts, and each connection has a thread that reads one request, decides,
 * connects and relays. CONNECT opens a tunnel; an http:// request is sent on in origin form and its
 * connection closed after it, so a connection never changes host. The guest is hostile: everything it
 * sends is bounded, and it learns only whether its own request was allowed. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "egress.h"
#include "confine.h"
#if defined(EXT_CONFINE_SEATBELT) || defined(EXT_CONFINE_LANDLOCK)
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

enum {
  MAX_CONNECTIONS = 64,
  MAX_HEAD = 16 * 1024,
  RELAY = 16 * 1024,
  MAX_NAME = 254,
  HEAD_MS = 15000,       /* the whole request head */
  CONNECT_MS = 15000,    /* each address of a host */
  IDLE_MS = 30 * 60000,  /* an open connection that carries nothing */
  STACK = 512 * 1024
};

typedef struct {
  char host[MAX_NAME];
  int port;
} destination;

struct ext_egress {
  pthread_mutex_t mu;
  pthread_cond_t idle;
  size_t references, connections;
  int listener, stop[2]; /* stop[0] becomes readable when stop[1] is closed */
  int stopped;
  pthread_t acceptor;
  size_t count;
  destination allowed[];
};
typedef struct {
  ext_egress *e;
  int fd;
} connection;

static void release(ext_egress *e) {
  pthread_mutex_lock(&e->mu);
  int last = !--e->references;
  pthread_mutex_unlock(&e->mu);
  if (!last) return;
  close(e->listener);
  close(e->stop[0]);
  pthread_cond_destroy(&e->idle);
  pthread_mutex_destroy(&e->mu);
  free(e);
}

static int prepare(int fd) {
#ifdef SO_NOSIGPIPE
  int yes = 1;
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof yes);
#endif
  int flags = fcntl(fd, F_GETFL);
  return flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) || fcntl(fd, F_SETFD, FD_CLOEXEC);
}
static ssize_t send_some(int fd, const char *data, size_t length) {
#ifdef MSG_NOSIGNAL
  return send(fd, data, length, MSG_NOSIGNAL);
#else
  return send(fd, data, length, 0);
#endif
}
static int again(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
static int64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
/* Whether fd is ready for events before the deadline and before the proxy is stopped. */
static int ready(const ext_egress *e, int fd, short events, int64_t deadline) {
  for (;;) {
    int64_t left = deadline - now_ms();
    if (left <= 0) return 0;
    struct pollfd p[2] = {{fd, events, 0}, {e->stop[0], POLLIN, 0}};
    int n = poll(p, 2, (int)left);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0 || p[1].revents) return 0;
    return 1;
  }
}
static int send_all(const ext_egress *e, int fd, const char *data, size_t length, int64_t deadline) {
  while (length) {
    ssize_t n = send_some(fd, data, length);
    if (n < 0 && again()) {
      if (!ready(e, fd, POLLOUT, deadline)) return 0;
      continue;
    }
    if (n <= 0) return 0;
    data += n;
    length -= (size_t)n;
  }
  return 1;
}
static void answer(const ext_egress *e, int fd, const char *status, const char *why) {
  char text[256];
  int n = snprintf(text, sizeof text, "HTTP/1.1 %s\r\nContent-Type: text/plain\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n%s\n", status,
                   strlen(why) + 1, why);
  if (!send_all(e, fd, text, (size_t)n, now_ms() + 1000)) return;
  /* Closing with the request still unread would reset the connection and lose the answer. */
  shutdown(fd, SHUT_WR);
  char rest[1024];
  int64_t deadline = now_ms() + 1000;
  for (size_t read = 0; read < 64 * 1024 && ready(e, fd, POLLIN, deadline);) {
    ssize_t got = recv(fd, rest, sizeof rest, 0);
    if (got <= 0) return;
    read += (size_t)got;
  }
}

/* host[:port] of length bytes, as the grant writes it: lower case, no final dot, no address in brackets
 * (a grant names none). */
static int parse_authority(const char *text, size_t length, int port, destination *out) {
  const char *colon = memchr(text, ':', length);
  size_t name = colon ? (size_t)(colon - text) : length;
  if (name && text[name - 1] == '.') name--;
  if (!name || name >= sizeof out->host) return 0;
  for (size_t i = 0; i < name; i++) {
    char c = text[i];
    if (c >= 'A' && c <= 'Z') c = (char)(c + 'a' - 'A');
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.')) return 0;
    out->host[i] = c;
  }
  out->host[name] = 0;
  if (colon) {
    const char *end = text + length;
    size_t digits = (size_t)(end - ++colon);
    if (!digits || digits > 5) return 0;
    for (port = 0; colon < end; colon++) {
      if (*colon < '0' || *colon > '9') return 0;
      port = port * 10 + (*colon - '0');
    }
  }
  out->port = port;
  return port >= 1 && port <= 65535;
}
static int allowed(const ext_egress *e, const destination *d) {
  for (size_t i = 0; i < e->count; i++)
    if (e->allowed[i].port == d->port && !strcmp(e->allowed[i].host, d->host)) return 1;
  return 0;
}

/* Addresses that are this machine, its link or nobody in particular. Whoever holds a name's records could
 * point it at one, and so at a service the grant does not name. */
static int local_v4(uint32_t a) {
  return a >> 24 == 127 || a >> 24 == 0 || a >> 16 == 0xa9fe || a >> 28 >= 0xe;
}
static int local_address(const struct sockaddr *a) {
  if (a->sa_family == AF_INET) return local_v4(ntohl(((const struct sockaddr_in *)(const void *)a)->sin_addr.s_addr));
  if (a->sa_family != AF_INET6) return 1;
  const uint8_t *b = ((const struct sockaddr_in6 *)(const void *)a)->sin6_addr.s6_addr;
  static const uint8_t zero[12] = {0}, mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff}, nat64[12] = {0, 0x64, 0xff, 0x9b};
  if (!memcmp(b, zero, 12) || !memcmp(b, mapped, 12) || !memcmp(b, nat64, 12))
    return !memcmp(b, zero, 12) || local_v4((uint32_t)b[12] << 24 | (uint32_t)b[13] << 16 | (uint32_t)b[14] << 8 | b[15]);
  return b[0] == 0xff || (b[0] == 0xfe && (b[1] & 0xc0) == 0x80);
}

static int dial_one(const ext_egress *e, const struct addrinfo *a) {
  int fd = socket(a->ai_family, SOCK_STREAM, 0), error = 0;
  socklen_t n = sizeof error;
  if (fd < 0) return -1;
  if (!prepare(fd) &&
      (!connect(fd, a->ai_addr, a->ai_addrlen) ||
       ((errno == EINPROGRESS || errno == EINTR) && ready(e, fd, POLLOUT, now_ms() + CONNECT_MS) &&
        !getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &n) && !error)))
    return fd;
  close(fd);
  return -1;
}
/* -1 when no address of the host answers, -2 when every one it has is refused. */
static int dial(const ext_egress *e, const destination *d) {
  struct addrinfo hints, *all = NULL;
  struct in_addr literal;
  char port[8];
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  snprintf(port, sizeof port, "%d", d->port);
  /* An address, or this machine by its name, is in the grant because the caller meant it. */
  int meant = inet_pton(AF_INET, d->host, &literal) == 1 || !strcmp(d->host, "localhost");
  if (getaddrinfo(d->host, port, &hints, &all)) return -1;
  int fd = -1, refused = 0, tried = 0;
  for (struct addrinfo *a = all; a && fd < 0; a = a->ai_next) {
    struct pollfd stop = {e->stop[0], POLLIN, 0};
    if (poll(&stop, 1, 0)) break;
    if (!meant && local_address(a->ai_addr)) {
      refused = 1;
      continue;
    }
    tried = 1;
    fd = dial_one(e, a);
  }
  freeaddrinfo(all);
  return fd < 0 && refused && !tried ? -2 : fd;
}

typedef struct {
  int from, to, ended; /* ended: 1 from has no more, 2 and to was told */
  size_t start, length;
  char data[RELAY];
} stream;
/* Moves what it can. 0 when the connection is over. */
static int move(stream *s) {
  if (!s->length && !s->ended) {
    ssize_t n = recv(s->from, s->data, sizeof s->data, 0);
    if (n < 0 && !again()) return 0;
    if (!n) s->ended = 1;
    s->start = 0;
    s->length = n > 0 ? (size_t)n : 0;
  }
  if (s->length) {
    ssize_t n = send_some(s->to, s->data + s->start, s->length);
    if (n < 0 && !again()) return 0;
    if (n > 0) s->start += (size_t)n, s->length -= (size_t)n;
  }
  if (!s->length && s->ended == 1) {
    shutdown(s->to, SHUT_WR);
    s->ended = 2;
  }
  return 1;
}
static void relay(const ext_egress *e, int client, int host, const char *first, size_t length) {
  stream *s = malloc(2 * sizeof *s);
  if (!s) return;
  for (int i = 0; i < 2; i++) s[i].from = i ? host : client, s[i].to = i ? client : host, s[i].ended = 0, s[i].start = s[i].length = 0;
  memcpy(s[0].data, first, length); /* at most MAX_HEAD, which fits */
  s[0].length = length;
  while (s[0].ended < 2 || s[1].ended < 2) {
    struct pollfd p[3] = {{client, 0, 0}, {host, 0, 0}, {e->stop[0], POLLIN, 0}};
    for (int i = 0; i < 2; i++)
      if (s[i].length) p[!i].events |= POLLOUT;
      else if (!s[i].ended) p[i].events |= POLLIN;
    /* A hang-up is reported whether asked for or not: leave out a side with nothing to do. */
    for (int i = 0; i < 2; i++)
      if (!p[i].events) p[i].fd = -1;
    int n = poll(p, 3, IDLE_MS);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0 || p[2].revents || !move(&s[0]) || !move(&s[1])) break;
  }
  free(s);
}

static int named(const char *line, size_t length, const char *name) {
  size_t n = strlen(name);
  return length > n && line[n] == ':' && !strncasecmp(line, name, n);
}
/* The request an http:// one becomes: origin form, the host it was allowed for, one request only. head is
 * the whole request head, NUL-terminated. NULL when it is malformed. */
static char *origin_request(const char *head, const char *target, const char *path, size_t path_length, const destination *d, size_t *length) {
  size_t size = strlen(head) + MAX_NAME + 64, n = 0;
  char *out = malloc(size);
  if (!out) return NULL;
  const char *line = strstr(head, "\r\n") + 2;
  n += (size_t)snprintf(out, size, "%.*s%s%.*s HTTP/1.1\r\nHost: %s", (int)(target - head), head, path_length && *path == '/' ? "" : "/", (int)path_length, path,
                        d->host);
  n += (size_t)snprintf(out + n, size - n, d->port == 80 ? "\r\nConnection: close\r\n" : ":%d\r\nConnection: close\r\n", d->port);
  while (strncmp(line, "\r\n", 2)) {
    size_t l = (size_t)(strstr(line, "\r\n") - line);
    if (*line == ' ' || *line == '\t') { /* a folded line could hide a header this drops */
      free(out);
      return NULL;
    }
    if (!named(line, l, "host") && !named(line, l, "connection") && !named(line, l, "proxy-connection") && !named(line, l, "proxy-authorization") &&
        !named(line, l, "keep-alive")) {
      memcpy(out + n, line, l + 2);
      n += l + 2;
    }
    line += l + 2;
  }
  memcpy(out + n, "\r\n", 2);
  *length = n + 2;
  return out;
}

static void serve(const ext_egress *e, int client) {
  char head[MAX_HEAD + 1], *end = NULL;
  size_t length = 0;
  int64_t deadline = now_ms() + HEAD_MS;
  while (!end) {
    if (length == MAX_HEAD) {
      answer(e, client, "431 Request Header Fields Too Large", "ext: the request head is too large");
      return;
    }
    ssize_t n = recv(client, head + length, MAX_HEAD - length, 0);
    if (n < 0 && again()) {
      if (!ready(e, client, POLLIN, deadline)) return;
      continue;
    }
    if (n <= 0) return;
    size_t from = length > 3 ? length - 3 : 0;
    length += (size_t)n;
    head[length] = 0;
    end = memmem(head + from, length - from, "\r\n\r\n", 4);
  }
  end += 4;
  size_t body = length - (size_t)(end - head);
  char after = *end;
  *end = 0;
  const char *target = strchr(head, ' '), *last = target ? strchr(target + 1, ' ') : NULL, *eol = strstr(head, "\r\n");
  destination d;
  /* A NUL ends the text before the head does. */
  int ok = strlen(head) == (size_t)(end - head) && last && last < eol && eol - last == 9 && !strncmp(last, " HTTP/1.", 8) && target > head;
  int tunnel = ok && target - head == 7 && !strncmp(head, "CONNECT", 7);
  const char *path = NULL;
  if (ok) {
    target++;
    size_t n = (size_t)(last - target);
    if (tunnel)
      ok = parse_authority(target, n, 0, &d);
    else if ((ok = n > 7 && !strncasecmp(target, "http://", 7))) {
      const char *authority = target + 7;
      n = strcspn(authority, "/?# ");
      path = authority + n;
      ok = *path != '#' && parse_authority(authority, n, 80, &d);
    }
  }
  if (!ok) {
    answer(e, client, "400 Bad Request", "ext: this proxy takes CONNECT host:port and http:// requests");
    return;
  }
  if (!allowed(e, &d)) {
    answer(e, client, "403 Forbidden", "ext: the grant does not name this host and port");
    return;
  }
  char *request = NULL;
  size_t request_length = 0;
  if (!tunnel && !(request = origin_request(head, target, path, (size_t)(last - path), &d, &request_length))) {
    answer(e, client, "400 Bad Request", "ext: malformed request");
    return;
  }
  int host = dial(e, &d);
  if (host == -2)
    answer(e, client, "403 Forbidden", "ext: the host's name leads to a local address");
  else if (host < 0)
    answer(e, client, "502 Bad Gateway", "ext: the host could not be reached");
  else {
    static const char established[] = "HTTP/1.1 200 Connection established\r\n\r\n";
    *end = after;
    if (tunnel ? send_all(e, client, established, sizeof established - 1, now_ms() + CONNECT_MS)
               : send_all(e, host, request, request_length, now_ms() + CONNECT_MS))
      relay(e, client, host, end, body);
    close(host);
  }
  free(request);
}

static void *connected(void *raw) {
  connection c = *(connection *)raw;
  free(raw);
  if (!prepare(c.fd)) serve(c.e, c.fd);
  close(c.fd);
  pthread_mutex_lock(&c.e->mu);
  c.e->connections--;
  pthread_cond_signal(&c.e->idle);
  pthread_mutex_unlock(&c.e->mu);
  release(c.e);
  return NULL;
}
static void *accepting(void *raw) {
  ext_egress *e = raw;
  pthread_attr_t detached;
  pthread_attr_init(&detached);
  pthread_attr_setdetachstate(&detached, PTHREAD_CREATE_DETACHED);
  pthread_attr_setstacksize(&detached, STACK);
  for (;;) {
    pthread_mutex_lock(&e->mu);
    while (e->connections == MAX_CONNECTIONS && !e->stopped) pthread_cond_wait(&e->idle, &e->mu);
    int stopped = e->stopped;
    pthread_mutex_unlock(&e->mu);
    if (stopped) break;
    struct pollfd p[2] = {{e->listener, POLLIN, 0}, {e->stop[0], POLLIN, 0}};
    if (poll(p, 2, -1) < 0 && errno != EINTR) break;
    if (p[1].revents) break;
    if (!p[0].revents) continue;
    int fd = accept(e->listener, NULL, NULL);
    if (fd < 0) {
      /* Out of descriptors: the one waiting stays, so do not spin on it. */
      if (errno == EMFILE || errno == ENFILE || errno == ENOBUFS || errno == ENOMEM) poll(&p[1], 1, 50);
      continue;
    }
    connection *c = malloc(sizeof *c);
    pthread_t thread;
    if (!c) {
      close(fd);
      continue;
    }
    *c = (connection){e, fd};
    pthread_mutex_lock(&e->mu);
    e->connections++;
    e->references++;
    pthread_mutex_unlock(&e->mu);
    if (pthread_create(&thread, &detached, connected, c)) {
      free(c);
      close(fd);
      pthread_mutex_lock(&e->mu);
      e->connections--;
      e->references--; /* the acceptor's own is still held */
      pthread_mutex_unlock(&e->mu);
    }
  }
  pthread_attr_destroy(&detached);
  return NULL;
}

ext_pledge_status ext_egress_open(yyjson_val *hosts, int listener, ext_egress **out) {
  size_t count = yyjson_arr_size(hosts), i, n;
  ext_egress *e = calloc(1, sizeof *e + count * sizeof *e->allowed);
  yyjson_val *v;
  *out = NULL;
  if (!e || pipe(e->stop)) {
    ext_pledge_status status = e ? EXT_PLEDGE_IO : EXT_PLEDGE_NOMEM;
    free(e);
    close(listener);
    return status;
  }
  e->listener = listener;
  e->references = 1;
  e->count = count;
  yyjson_arr_foreach(hosts, i, n, v) {
    int64_t port = 0;
    ext_int64(yyjson_obj_get(v, "port"), &port);
    e->allowed[i].port = (int)port;
    snprintf(e->allowed[i].host, sizeof e->allowed[i].host, "%s", yyjson_get_str(yyjson_obj_get(v, "host")));
  }
  pthread_mutex_init(&e->mu, NULL);
  pthread_cond_init(&e->idle, NULL);
  /* The host's signal handlers run on its threads, not on these. */
  sigset_t all, before;
  sigfillset(&all);
  int bad = prepare(listener) || fcntl(e->stop[0], F_SETFD, FD_CLOEXEC) || fcntl(e->stop[1], F_SETFD, FD_CLOEXEC);
  pthread_sigmask(SIG_SETMASK, &all, &before);
  bad = bad || pthread_create(&e->acceptor, NULL, accepting, e);
  pthread_sigmask(SIG_SETMASK, &before, NULL);
  if (bad) {
    close(e->stop[1]);
    release(e);
    return EXT_PLEDGE_IO;
  }
  *out = e;
  return EXT_PLEDGE_OK;
}

void ext_egress_close(ext_egress *e) {
  if (!e) return;
  pthread_mutex_lock(&e->mu);
  e->stopped = 1;
  pthread_cond_signal(&e->idle);
  pthread_mutex_unlock(&e->mu);
  close(e->stop[1]);
  pthread_join(e->acceptor, NULL);
  release(e);
}
#else
typedef int ext_egress_has_no_driver;
#endif

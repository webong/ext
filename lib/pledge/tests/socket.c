/* A guest at the other end of a socket the application connected: the JSON-line
 * session without a child process. The peer is a thread that answers each line it
 * reads with the next of its answers, then falls silent. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET socket_t;
#define close_socket closesocket
#else
#define _POSIX_C_SOURCE 200809L
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int socket_t;
#define close_socket close
#endif
#include "ext_pledge_host.h"
#include "progress.h"
#include "sync.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HELLO_ID "{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"hello\",\"payload\":"
#define SELECTION(rest)                                                        \
  "{\"apiVersion\":\"ext.io.pc/v1\",\"identity\":{\"id\":\"socket/test\","     \
  "\"revision\":\"r1\"},\"contracts\":[{\"name\":\"socket.test\","             \
  "\"version\":\"v1\",\"operations\":[{\"name\":\"go\",\"surface\":"           \
  "\"action\"}]}]" rest "}"
#define PLAIN SELECTION("")
#define SPEAKS                                                                 \
  SELECTION(",\"reverse\":[{\"name\":\"host.svc\",\"version\":\"v1\","         \
            "\"operations\":[{\"name\":\"sign\"}]}]")
#define ANSWER(id, rest) "{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"" id "\"," rest "}"
#define CALL                                                                   \
  "{\"contract\":{\"name\":\"socket.test\",\"version\":\"v1\"},"               \
  "\"operation\":\"go\",\"payload\":{\"n\":1}}"

typedef struct {
  socket_t socket;
  const char *const *answers;
  pthread_t thread;
  pthread_mutex_t mu;
  int lines, ended;
  char last[4096];
} peer;

static void send_all(socket_t s, const char *p, size_t n) {
  while (n) {
    int sent = (int)send(s, p, (int)(n > 65536 ? 65536 : n), 0);
    if (sent <= 0)
      return;
    p += sent;
    n -= (size_t)sent;
  }
}
static void *peer_main(void *arg) {
  peer *p = arg;
  char line[4096];
  size_t len = 0;
  int next = 0;
  char c;
  while (recv(p->socket, &c, 1, 0) == 1) {
    if (c != '\n') {
      assert(len + 1 < sizeof line);
      line[len++] = c;
      continue;
    }
    line[len] = 0;
    len = 0;
    pthread_mutex_lock(&p->mu);
    memcpy(p->last, line, sizeof line);
    p->lines++;
    pthread_mutex_unlock(&p->mu);
    if (!p->answers[next])
      continue;
    const char *answer = p->answers[next++];
    if (!strcmp(answer, "endless")) {
      size_t n = EXT_PLEDGE_HOST_MAX_FRAME + (1u << 20);
      char *big = malloc(n);
      assert(big);
      memset(big, 'x', n);
      send_all(p->socket, big, n);
      free(big);
    } else {
      send_all(p->socket, answer, strlen(answer));
      send_all(p->socket, "\n", 1);
    }
  }
  pthread_mutex_lock(&p->mu);
  p->ended = 1;
  pthread_mutex_unlock(&p->mu);
  return NULL;
}
/* Two ends of a connection. Windows has no socketpair. */
static void connect_pair(socket_t *ours, socket_t *theirs) {
#ifdef _WIN32
  struct sockaddr_in address;
  int size = sizeof address;
  memset(&address, 0, sizeof address);
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(0x7f000001u);
  socket_t listener = socket(AF_INET, SOCK_STREAM, 0);
  assert(!bind(listener, (struct sockaddr *)&address, sizeof address) && !listen(listener, 1));
  assert(!getsockname(listener, (struct sockaddr *)&address, &size));
  *ours = socket(AF_INET, SOCK_STREAM, 0);
  assert(!connect(*ours, (struct sockaddr *)&address, sizeof address));
  *theirs = accept(listener, NULL, NULL);
  close_socket(listener);
#else
  int ends[2];
  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, ends));
  *ours = ends[0];
  *theirs = ends[1];
#endif
}
static socket_t start_peer(peer *p, const char *const *answers) {
  socket_t ours;
  memset(p, 0, sizeof *p);
  p->answers = answers;
  assert(!pthread_mutex_init(&p->mu, NULL));
  connect_pair(&ours, &p->socket);
  assert(!pthread_create(&p->thread, NULL, peer_main, p));
  return ours;
}
/* The peer's thread ends when the host has closed its end. */
static void end_peer(peer *p) {
  pthread_join(p->thread, NULL);
  close_socket(p->socket);
  pthread_mutex_destroy(&p->mu);
}
static int lines(peer *p) {
  pthread_mutex_lock(&p->mu);
  int n = p->lines;
  pthread_mutex_unlock(&p->mu);
  return n;
}

typedef struct {
  int verified, deny;
  char descriptor[1024];
} policy;
static int32_t verify(void *user, const uint8_t *json, size_t len) {
  policy *p = user;
  assert(len < sizeof p->descriptor);
  memcpy(p->descriptor, json, len);
  p->descriptor[len] = 0;
  p->verified++;
  return p->deny;
}
static int32_t allow(void *user, const uint8_t *json, size_t len) {
  (void)user, (void)json, (void)len;
  return 0;
}
static ext_pledge_status create(socket_t s, const char *descriptor, uint32_t flags, policy *p,
                                ext_pledge_host **host) {
  ext_pledge_host_options options = {EXT_PLEDGE_HOST_ABI_VERSION, sizeof options, (const uint8_t *)descriptor,
                                     descriptor ? strlen(descriptor) : 0, verify, allow, p};
  ext_pledge_jsonline_socket_options over = {sizeof over, flags, (intptr_t)s};
  ext_pledge_backend_options backend = {sizeof backend, EXT_PLEDGE_BACKEND_JSONLINE_SOCKET, &over, sizeof over};
  return ext_pledge_host_create(&options, &backend, host);
}
static ext_pledge_status call(ext_pledge_host *host, const char *input, uint32_t timeout_ms, char *out, size_t size) {
  ext_pledge_call_options o = {sizeof o, timeout_ms, NULL, NULL};
  ext_pledge_buffer b = {0};
  ext_pledge_status s = ext_pledge_host_call(host, (const uint8_t *)input, strlen(input), &o, &b);
  if (out) {
    assert(b.len < size);
    if (b.len)
      memcpy(out, b.data, b.len);
    out[b.len] = 0;
  }
  ext_pledge_buffer_free(&b);
  return s;
}

static void calls(int given, uint32_t flags) {
  static const char *const answers[] = {HELLO_ID PLAIN "}", ANSWER("1", "\"payload\":{\"a\":1}"),
                                        ANSWER("2", "\"error\":{\"code\":\"stale\",\"message\":\"gone\"}"), NULL};
  peer p;
  policy policy = {0};
  ext_pledge_host *host;
  char out[1024];
  socket_t s = start_peer(&p, answers);
  assert(!create(s, given ? PLAIN : NULL, flags, &policy, &host));
  assert(given || call(host, CALL, 1000, NULL, 0) == EXT_PLEDGE_UNSUPPORTED);
  assert(!policy.verified);
  assert(!ext_pledge_host_start(host, 5000));
  assert(policy.verified == 1 && !strcmp(policy.descriptor, PLAIN));
  assert(ext_pledge_host_get_state(host) == EXT_PLEDGE_HOST_READY);
  assert(!call(host, CALL, 5000, out, sizeof out) && strstr(out, "{\"a\":1}"));
  assert(!!strstr(p.last, "\"deadline\":\"9999-12-31T23:59:59.000Z\"") == !!flags);
  assert(strstr(p.last, "\"surface\":\"action\"") && strstr(p.last, "\"id\":\"socket/test\""));
  assert(!call(host, CALL, 5000, out, sizeof out) && strstr(out, "stale"));
  assert(call(host, "{\"contract\":{\"name\":\"socket.test\",\"version\":\"v1\"},\"operation\":\"stop\"}", 5000,
              NULL, 0) == EXT_PLEDGE_UNSUPPORTED);
  uint64_t pid;
  assert(ext_pledge_host_process_id(host, &pid) == EXT_PLEDGE_UNSUPPORTED);
  size_t length = 1;
  assert(!ext_pledge_host_process_stderr(host, NULL, 0, &length) && !length);
  /* A late answer would be read as the next call's, so it ends the session. */
  assert(call(host, CALL, 50, NULL, 0) == EXT_PLEDGE_TIMEOUT);
  assert(ext_pledge_host_get_state(host) == EXT_PLEDGE_HOST_FAILED);
  assert(call(host, CALL, 50, NULL, 0) == EXT_PLEDGE_CLOSED);
  ext_pledge_host_destroy(host);
  end_peer(&p);
}

/* What start says when the guest's first answer is hello. */
static void starts(const char *hello, const char *descriptor, int deny, ext_pledge_status want, int verified) {
  const char *const answers[] = {hello, NULL};
  peer p;
  policy policy = {0, deny, {0}};
  ext_pledge_host *host;
  socket_t s = start_peer(&p, answers);
  assert(!create(s, descriptor, 0, &policy, &host));
  ext_pledge_status got = ext_pledge_host_start(host, hello ? 5000 : 50);
  if (got != want || policy.verified != verified) {
    fprintf(stderr, "%s: start is %s and verified %d, want %s and %d\n", hello ? hello : "silence",
            ext_pledge_host_status_string(got), policy.verified, ext_pledge_host_status_string(want), verified);
    exit(1);
  }
  assert(call(host, CALL, 1000, NULL, 0) != EXT_PLEDGE_OK);
  ext_pledge_host_destroy(host);
  end_peer(&p);
  assert(lines(&p) == (descriptor && deny ? 0 : 1));
}
static void breaks(const char *answer, ext_pledge_status want) {
  const char *const answers[] = {HELLO_ID PLAIN "}", answer, NULL};
  peer p;
  policy policy = {0};
  ext_pledge_host *host;
  socket_t s = start_peer(&p, answers);
  assert(!create(s, NULL, EXT_PLEDGE_SOCKET_OWN_CLOCK, &policy, &host) && !ext_pledge_host_start(host, 5000));
  ext_pledge_status got = call(host, CALL, 20000, NULL, 0);
  if (got != want) {
    fprintf(stderr, "%s: %s, want %s\n", answer, ext_pledge_host_status_string(got), ext_pledge_host_status_string(want));
    exit(1);
  }
  assert(ext_pledge_host_get_state(host) == EXT_PLEDGE_HOST_FAILED);
  ext_pledge_host_destroy(host);
  end_peer(&p);
}

/* A create or an open that fails leaves the socket to the caller, who can still use it. */
static void refusals(void) {
  static const char *const answers[] = {HELLO_ID PLAIN "}", NULL};
  peer p;
  policy policy = {0};
  ext_pledge_host *host = NULL;
  uint64_t handle;
  char config[2048];
  socket_t s = start_peer(&p, answers), idle = socket(AF_INET, SOCK_DGRAM, 0);
  assert(create((socket_t)-1, NULL, 0, &policy, &host) == EXT_PLEDGE_INVALID && !host);
  assert(create(idle, NULL, 0, &policy, &host) == EXT_PLEDGE_INVALID && !host);
  close_socket(idle);
  idle = socket(AF_INET, SOCK_STREAM, 0); /* never connected */
  assert(create(idle, NULL, 0, &policy, &host) == EXT_PLEDGE_INVALID && !host);
  assert(!close_socket(idle));
  assert(create(s, NULL, 2, &policy, &host) == EXT_PLEDGE_INVALID && !host);
  assert(create(s, "{}", 0, &policy, &host) == EXT_PLEDGE_INVALID && !host);
  /* This one fails after the host was created, on its services. */
  snprintf(config, sizeof config,
           "{\"object\":\"host\",\"backend\":{\"kind\":\"socket\",\"socket\":%lld},\"verify\":\"allow\","
           "\"authorize\":\"allow\",\"services\":{\"max_in_flight\":100000}}", (long long)s);
  assert(ext_pledge_open(config, strlen(config), &handle) == EXT_PLEDGE_INVALID);
  static const char none[] = "{\"object\":\"host\",\"backend\":{\"kind\":\"socket\"},\"verify\":\"allow\","
                             "\"authorize\":\"allow\"}";
  assert(ext_pledge_open(none, sizeof none - 1, &handle) == EXT_PLEDGE_INVALID);
  assert(!create(s, NULL, 0, &policy, &host) && !ext_pledge_host_start(host, 5000));
  ext_pledge_host_destroy(host);
  end_peer(&p);
}

/* The same session through the library interface. */
static void through_the_interface(void) {
  static const char *const answers[] = {HELLO_ID PLAIN "}", ANSWER("1", "\"payload\":{\"a\":1}"), NULL};
  peer p;
  uint64_t handle;
  char config[512], *out = NULL;
  size_t len = 0;
  socket_t s = start_peer(&p, answers);
  snprintf(config, sizeof config,
           "{\"object\":\"host\",\"backend\":{\"kind\":\"socket\",\"socket\":%lld,\"own_clock\":true},"
           "\"verify\":\"allow\",\"authorize\":\"allow\"}", (long long)s);
  assert(!ext_pledge_open(config, strlen(config), &handle));
  assert(!ext_pledge_call(handle, "start", "{\"timeout_ms\":5000}", 19, &out, &len));
  ext_pledge_free(out);
  static const char input[] = "{\"call\":" CALL ",\"timeout_ms\":5000}";
  assert(!ext_pledge_call(handle, "call", input, sizeof input - 1, &out, &len));
  assert(strstr(out, "{\"a\":1}") && strstr(p.last, "9999-12-31"));
  ext_pledge_free(out);
  assert(!ext_pledge_close(handle));
  end_peer(&p);
}

/* Close ends a call that is waiting, from another thread. */
typedef struct {
  ext_pledge_host *host;
  ext_pledge_status status;
} waiting;
static void *wait_long(void *arg) {
  waiting *w = arg;
  w->status = call(w->host, CALL, 60000, NULL, 0);
  return NULL;
}
static void close_wakes(const char *descriptor) {
  char hello[1024];
  snprintf(hello, sizeof hello, HELLO_ID "%s}", descriptor);
  const char *const answers[] = {hello, NULL};
  peer p;
  policy policy = {0};
  waiting w = {0};
  pthread_t thread;
  socket_t s = start_peer(&p, answers);
  assert(!create(s, NULL, 0, &policy, &w.host) && !ext_pledge_host_start(w.host, 5000));
  assert(!pthread_create(&thread, NULL, wait_long, &w));
  int64_t start = ext_mono_ns();
  while (lines(&p) < 2)
    assert(ext_mono_ns() - start < 5000000000LL);
  ext_pledge_host_close(w.host);
  pthread_join(thread, NULL);
  assert(w.status == EXT_PLEDGE_CLOSED && ext_mono_ns() - start < 5000000000LL);
  ext_pledge_host_destroy(w.host);
  end_peer(&p);
}

/* A guest that took its own descriptor may still call the host, by a clock of its own. */
static ext_pledge_status sign(void *user, const ext_pledge_call_options *o, const uint8_t *request, size_t len,
                              ext_pledge_reverse_emit emit, void *sink) {
  (void)request, (void)len;
  assert(o->timeout_ms > 1);
  ++*(int *)user;
  return emit(sink, EXT_PLEDGE_HOST_REVERSE_PAYLOAD, (const uint8_t *)"{\"signed\":1}", 12);
}
static int32_t allow_reverse(void *user, const ext_pledge_call_options *o, const uint8_t *request, size_t len) {
  (void)user, (void)o, (void)request, (void)len;
  return 0;
}
static void reverse(uint32_t flags) {
  static const char *const answers[] = {
      HELLO_ID SPEAKS "}",
      "{\"frame\":\"reverse_request\",\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"r1\",\"parent\":\"1\",\"contract\":{\"name\":\"host.svc\","
      "\"version\":\"v1\"},\"operation\":\"sign\",\"deadline\":\"2001-01-01T00:00:00Z\",\"payload\":{}}",
      ANSWER("1", "\"payload\":{\"a\":1}"), NULL};
  peer p;
  policy policy = {0};
  ext_pledge_host *host;
  int served = 0;
  char out[1024];
  socket_t s = start_peer(&p, answers);
  assert(!create(s, NULL, flags, &policy, &host));
  ext_pledge_host_services services = {sizeof services, &served, allow_reverse, sign, 0, 0, 0, NULL};
  assert(!ext_pledge_host_set_services(host, &services));
  assert(!ext_pledge_host_start(host, 5000));
  assert(!call(host, CALL, 5000, out, sizeof out) && strstr(out, "{\"a\":1}"));
  /* The guest's clock is years behind: that matters only when it is said to be ours. */
  assert(served == !!flags && strstr(p.last, flags ? "\"signed\":1" : "expired"));
  ext_pledge_host_destroy(host);
  end_peer(&p);
}

int main(void) {
#ifdef _WIN32
  WSADATA data;
  assert(!WSAStartup(MAKEWORD(2, 2), &data));
#else
  signal(SIGPIPE, SIG_IGN); /* the peer's; the engine's own writes raise none */
#endif
  calls(0, 0);
  calls(0, EXT_PLEDGE_SOCKET_OWN_CLOCK);
  calls(1, 0);
  starts(HELLO_ID PLAIN "}", NULL, 1, EXT_PLEDGE_DENIED, 1);
  starts(HELLO_ID PLAIN "}", PLAIN, 1, EXT_PLEDGE_DENIED, 1);
  starts(HELLO_ID SPEAKS "}", PLAIN, 0, EXT_PLEDGE_MISMATCH, 1);
  starts(HELLO_ID "{}}", NULL, 0, EXT_PLEDGE_INVALID, 0);
  starts(HELLO_ID PLAIN "}\n{}", NULL, 0, EXT_PLEDGE_INVALID, 0);
  starts(ANSWER("hello", "\"error\":{\"code\":\"failed\",\"message\":\"\"}"), NULL, 0, EXT_PLEDGE_INVALID, 0);
  starts("nonsense", NULL, 0, EXT_PLEDGE_PROTOCOL, 0);
  starts(NULL, NULL, 0, EXT_PLEDGE_TIMEOUT, 0);
  breaks(ANSWER("9", "\"payload\":{}"), EXT_PLEDGE_PROTOCOL);
  breaks("nonsense", EXT_PLEDGE_PROTOCOL);
  breaks("{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"1\"}", EXT_PLEDGE_INVALID);
  breaks("endless", EXT_PLEDGE_INVALID);
  refusals();
  through_the_interface();
  close_wakes(PLAIN);
  close_wakes(SPEAKS);
  reverse(0);
  reverse(EXT_PLEDGE_SOCKET_OWN_CLOCK);
  puts("socket ok");
  return 0;
}

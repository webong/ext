/* The library interface: the pure services and the stores behind open, call and close. */
#include "ext_pledge_host.h"
#include "sync.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <direct.h>
#include <windows.h>
#define make_dir(p) _mkdir(p)
#else
#include <poll.h>
#include <sys/stat.h>
#define make_dir(p) mkdir(p, 0700)
#endif

static int failures;
#define CHECK(cond, ...)                                                                           \
  do {                                                                                             \
    if (!(cond)) {                                                                                 \
      fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                         \
      fprintf(stderr, __VA_ARGS__);                                                                \
      fprintf(stderr, "\n");                                                                       \
      failures++;                                                                                  \
    }                                                                                              \
  } while (0)

static uint64_t open_json(const char *config, ext_pledge_status want) {
  uint64_t h = 0;
  ext_pledge_status s = ext_pledge_open(config, strlen(config), &h);
  CHECK(s == want, "open %s: %s, want %s", config, ext_pledge_code_name(s), ext_pledge_code_name(want));
  return h;
}

static char *call(uint64_t h, const char *op, const char *in, ext_pledge_status want) {
  char *out = NULL;
  size_t n = 0;
  ext_pledge_status s = ext_pledge_call(h, op, in, in ? strlen(in) : 0, &out, &n);
  CHECK(s == want, "%s %s: %s, want %s", op, in ? in : "", ext_pledge_code_name(s), ext_pledge_code_name(want));
  CHECK(s != EXT_PLEDGE_OK || (out && strlen(out) == n), "%s: OK without output", op);
  CHECK(s == EXT_PLEDGE_OK || !out, "%s: output with an error", op);
  return out;
}

static void expect(uint64_t h, const char *op, const char *in, const char *contains) {
  char *out = call(h, op, in, EXT_PLEDGE_OK);
  CHECK(out && strstr(out, contains), "%s: %s lacks %s", op, out ? out : "(null)", contains);
  ext_pledge_free(out);
}


/* ---- hosts: callbacks as events, answered from another thread ---- */

typedef struct {
  uint64_t host;
  atomic_int stop, deny_authorize; /* written by the test while the answerer runs */
  atomic_int hold;     /* events are not taken while set */
  atomic_int progress; /* also read by the thread waiting for a call's events */
  int verify, authorize, reverse_authorize, reverse, tagged, connects, invokes, dropped;
  const char *descriptor;
} answerer;

static uint64_t ticket_after(const char *p) { return strtoull(p, NULL, 10); }

static void *answer_events(void *arg) {
  answerer *a = arg;
  while (!atomic_load(&a->stop)) {
    if (atomic_load(&a->hold)) {
      struct timespec pause = {0, 1000000};
      nanosleep(&pause, NULL);
      continue;
    }
    char *events = NULL;
    size_t n = 0;
    ext_pledge_status s = ext_pledge_call(a->host, "events", "{\"timeout_ms\":100}", 18, &events, &n);
    if (s) {
      if (s == EXT_PLEDGE_CLOSED || s == EXT_PLEDGE_NOT_FOUND)
        break;
      continue;
    }
    if (strstr(events, "\"kind\":\"dropped\""))
      a->dropped++;
    for (const char *p = events; (p = strstr(p, "\"ticket\":")); p++) {
      uint64_t ticket = ticket_after(p + 9);
      const char *kind = strstr(p, "\"kind\":\"") + 8;
      char reply[8192], transport[4096];
      const char *body = NULL;
      if (!strncmp(kind,"backend_connect\"",16)) {
        a->connects++;
        snprintf(transport,sizeof transport,"\"payload\":%s",a->descriptor);body=transport;
      } else if (!strncmp(kind,"backend_invoke\"",15)) {
        a->invokes++;
        body="\"payload\":{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"1\",\"payload\":\"transport-answer\"}";
      } else if (!strncmp(kind, "verify\"", 7))
        a->verify++, body = "\"allow\":true";
      else if (!strncmp(kind, "authorize\"", 10))
        a->authorize++, body = atomic_load(&a->deny_authorize) ? "\"allow\":false" : "\"allow\":true";
      else if (!strncmp(kind, "reverse_authorize\"", 18))
        a->reverse_authorize++, body = "\"allow\":true";
      else if (!strncmp(kind, "reverse\"", 8))
        a->reverse++, body = "\"payload\":{\"signed\":true}";
      else if (!strncmp(kind, "progress\"", 9)) {
        a->progress++;
        const char *end = strstr(p + 1, "{\"seq\":");
        const char *tag = strstr(p, "\"tag\":\"call-1\"");
        if (tag && (!end || tag < end))
          a->tagged++;
      }
      if (body) {
        int w = snprintf(reply, sizeof reply, "{\"ticket\":%llu,%s}", (unsigned long long)ticket, body);
        char *out = NULL;
        size_t on = 0;
        CHECK(ext_pledge_call(a->host, "answer", reply, (size_t)w, &out, &on) == EXT_PLEDGE_OK, "answer %s", reply);
        ext_pledge_free(out);
      }
    }
    ext_pledge_free(events);
  }
  return NULL;
}

struct release_args {
  answerer *a;
  struct timespec after;
};
static void *release_after(void *arg) {
  struct release_args *r = arg;
  nanosleep(&r->after, NULL);
  atomic_store(&r->a->hold, 0);
  return NULL;
}

static const char conformance[] =
    "{\"apiVersion\":\"ext.io.pc/v1\",\"identity\":{\"id\":\"ext/conformance\",\"revision\":\"fixture-1\"},"
    "\"contracts\":[{\"name\":\"ext.conformance\",\"version\":\"v1\",\"operations\":[{\"name\":\"echo\"},"
    "{\"name\":\"wait\"},{\"name\":\"private-error\"},{\"name\":\"public-error\"}]}]}";

static void event_backend(void) {
  char config[4096], input[256];
  snprintf(config,sizeof config,"{\"object\":\"host\",\"descriptor\":%s,\"backend\":{\"kind\":\"events\"},\"verify\":\"event\",\"authorize\":\"event\"}",conformance);
  answerer a={0};a.descriptor=conformance;a.host=open_json(config,EXT_PLEDGE_OK);
  pthread_t thread;pthread_create(&thread,NULL,answer_events,&a);
  ext_pledge_free(call(a.host,"start",NULL,EXT_PLEDGE_OK));
  expect(a.host,"call","{\"call\":{\"contract\":{\"name\":\"ext.conformance\",\"version\":\"v1\"},\"operation\":\"echo\"}}","transport-answer");
  uint64_t registry=open_json("{\"object\":\"registry\"}",EXT_PLEDGE_OK);
  snprintf(input,sizeof input,"{\"name\":\"ext.conformance\",\"version\":\"v1\",\"target\":%llu}",(unsigned long long)a.host);
  ext_pledge_free(call(registry,"register",input,EXT_PLEDGE_OK));
  ext_pledge_free(call(registry,"register",input,EXT_PLEDGE_EXISTS));
  ext_pledge_free(call(registry,"unregister",input,EXT_PLEDGE_OK));
  ext_pledge_free(call(registry,"unregister",input,EXT_PLEDGE_NOT_FOUND));
  CHECK(ext_pledge_close(registry)==EXT_PLEDGE_OK,"close event registry");
  CHECK(ext_pledge_close(a.host)==EXT_PLEDGE_OK,"close event host");
  pthread_join(thread,NULL);
  CHECK(a.connects==1 && a.invokes==1 && a.verify==1 && a.authorize==1,"event backend lifecycle");
}

#define REVERSE_DESCRIPTOR                                                                          \
  "{\"apiVersion\":\"ext.io.pc/v1\",\"identity\":{\"id\":\"reverse/guest\",\"revision\":\"r1\"},"   \
  "\"contracts\":[{\"name\":\"reverse.test\",\"version\":\"v1\",\"operations\":[{\"name\":\"run\","  \
  "\"progress\":true}]}],\"reverse\":[{\"name\":\"host.svc\",\"version\":\"v1\",\"operations\":["    \
  "{\"name\":\"sign\",\"surface\":\"signing\"},{\"name\":\"secret\"},{\"name\":\"empty\"},"         \
  "{\"name\":\"fail\"},{\"name\":\"twice\"},{\"name\":\"none\"},{\"name\":\"errok\"},"              \
  "{\"name\":\"errcode\"},{\"name\":\"errmsg\"},{\"name\":\"errretry\"},{\"name\":\"errretryok\"},"  \
  "{\"name\":\"badjson\"},{\"name\":\"big\"},{\"name\":\"slow\"},{\"name\":\"slowerr\"},"           \
  "{\"name\":\"gate\"},{\"name\":\"hang\"}]}]}"

/* Route handles pin target storage, but never keep a closed provider available. */
static void routing_lifetime(void) {
  char config[8192], descriptor[4096], routes[1024];
  snprintf(config, sizeof config,
    "{\"object\":\"host\",\"descriptor\":%s,\"backend\":{\"kind\":\"shared_library\",\"path\":\"%s\"},\"verify\":\"allow\",\"authorize\":\"allow\"}", conformance, EXT_TEST_GUEST);
  uint64_t target = open_json(config, EXT_PLEDGE_OK);
  ext_pledge_free(call(target, "start", "{\"timeout_ms\":5000}", EXT_PLEDGE_OK));
  uint64_t second = open_json(config, EXT_PLEDGE_OK);
  ext_pledge_free(call(second, "start", "{\"timeout_ms\":5000}", EXT_PLEDGE_OK));
  snprintf(descriptor, sizeof descriptor,
    "%.*s,\"reverse\":[{\"name\":\"ext.conformance\",\"version\":\"v1\",\"operations\":[{\"name\":\"echo\"},{\"name\":\"wait\"}]}]}",
    (int)strlen(conformance)-1, conformance);
  snprintf(routes, sizeof routes,
    "{\"contract\":{\"name\":\"ext.conformance\",\"version\":\"v1\"},\"operation\":\"echo\",\"target\":%llu}",
    (unsigned long long)target);
  snprintf(config, sizeof config,
    "{\"object\":\"host\",\"descriptor\":%s,\"backend\":{\"kind\":\"process\",\"executable\":\"%s\"},\"verify\":\"allow\",\"authorize\":\"allow\",\"routes\":[%s,%s]}", descriptor, EXT_REVERSE_GUEST, routes, routes);
  open_json(config, EXT_PLEDGE_EXISTS);
  snprintf(config, sizeof config,
    "{\"object\":\"host\",\"descriptor\":%s,\"backend\":{\"kind\":\"process\",\"executable\":\"%s\"},\"verify\":\"allow\",\"authorize\":\"allow\",\"routes\":[%s]}", conformance, EXT_REVERSE_GUEST, routes);
  open_json(config, EXT_PLEDGE_UNSUPPORTED); /* source did not declare reverse */
  snprintf(config, sizeof config,
    "{\"object\":\"host\",\"descriptor\":%s,\"backend\":{\"kind\":\"process\",\"executable\":\"%s\"},\"verify\":\"allow\",\"authorize\":\"allow\",\"routes\":[%s]}", descriptor, EXT_REVERSE_GUEST, routes);
  uint64_t source = open_json(config, EXT_PLEDGE_OK);
  CHECK(ext_pledge_close(source) == EXT_PLEDGE_OK, "close initial source");
  char single_config[8192];
  memcpy(single_config, config, sizeof single_config);
  snprintf(config, sizeof config,
    "{\"object\":\"host\",\"descriptor\":%s,\"backend\":{\"kind\":\"process\",\"executable\":\"%s\"},\"verify\":\"allow\",\"authorize\":\"allow\",\"routes\":[%s,{\"contract\":{\"name\":\"ext.conformance\",\"version\":\"v1\"},\"operation\":\"wait\",\"target\":%llu}]}", descriptor, EXT_REVERSE_GUEST, routes, (unsigned long long)second);
  source = open_json(config, EXT_PLEDGE_OK);
  CHECK(ext_pledge_close(source) == EXT_PLEDGE_OK, "close source with two targets of one contract");
  CHECK(ext_pledge_close(second) == EXT_PLEDGE_OK, "close second operation provider");
  memcpy(config, single_config, sizeof config);
  source = open_json(config, EXT_PLEDGE_OK);
  CHECK(ext_pledge_close(source) == EXT_PLEDGE_OK, "close source before target");
  expect(target, "state", NULL, "\"ready\"");
  source = open_json(config, EXT_PLEDGE_OK);
  CHECK(ext_pledge_close(target) == EXT_PLEDGE_OK, "close a pinned target");
  expect(source, "state", NULL, "\"created\"");
  open_json(config, EXT_PLEDGE_NOT_FOUND);
  CHECK(ext_pledge_close(source) == EXT_PLEDGE_OK, "release closed target after source");
}

static void hosts(void) {
  char config[8192];
  /* A shared-library guest whose verify and authorize policies are answered as events. */
  snprintf(config, sizeof config,
           "{\"object\":\"host\",\"descriptor\":%s,\"backend\":{\"kind\":\"shared_library\",\"path\":\"%s\"},"
           "\"verify\":\"event\",\"authorize\":\"event\",\"event_timeout_ms\":5000}",
           conformance, EXT_TEST_GUEST);
  answerer a = {0};
  a.host = open_json(config, EXT_PLEDGE_OK);
  pthread_t t;
  pthread_create(&t, NULL, answer_events, &a);
  ext_pledge_free(call(a.host, "start", "{\"timeout_ms\":5000}", EXT_PLEDGE_OK));
  expect(a.host, "state", NULL, "\"ready\"");
  expect(a.host, "call",
         "{\"call\":{\"contract\":{\"name\":\"ext.conformance\",\"version\":\"v1\"},\"operation\":\"echo\","
         "\"payload\":7},\"timeout_ms\":5000}",
         "\"echoed\":true");
  atomic_store(&a.deny_authorize, 1);
  char *denied = call(a.host, "call",
                      "{\"call\":{\"contract\":{\"name\":\"ext.conformance\",\"version\":\"v1\"},\"operation\":\"echo\","
                      "\"payload\":7},\"timeout_ms\":5000}",
                      EXT_PLEDGE_DENIED);
  ext_pledge_free(denied);
  ext_pledge_free(call(a.host, "answer", "{\"ticket\":999999,\"allow\":true}", EXT_PLEDGE_NOT_FOUND));
  ext_pledge_free(call(a.host, "answer", "{\"ticket\":1}", EXT_PLEDGE_INVALID));
  CHECK(ext_pledge_close(a.host) == EXT_PLEDGE_OK, "close the host");
  atomic_store(&a.stop, 1);
  pthread_join(t, NULL);
  CHECK(a.verify == 1 && a.authorize == 2, "policies asked: verify %d, authorize %d", a.verify, a.authorize);

  /* A process guest that reports progress and calls its host back while a call runs. */
  snprintf(config, sizeof config,
           "{\"object\":\"host\",\"descriptor\":%s,\"backend\":{\"kind\":\"process\",\"executable\":\"%s\","
           "\"arguments\":[\"--guest\",\"interleave\"]},\"verify\":\"allow\",\"authorize\":\"allow\","
           "\"services\":{\"timeout_ms\":5000}}",
           REVERSE_DESCRIPTOR, EXT_REVERSE_GUEST);
  answerer r = {0};
  r.host = open_json(config, EXT_PLEDGE_OK);
  pthread_create(&t, NULL, answer_events, &r);
  ext_pledge_free(call(r.host, "start", "{\"timeout_ms\":5000}", EXT_PLEDGE_OK));
  expect(r.host, "call",
         "{\"call\":{\"contract\":{\"name\":\"reverse.test\",\"version\":\"v1\"},\"operation\":\"run\","
         "\"payload\":{}},\"tag\":\"call-1\",\"progress\":{},\"timeout_ms\":5000}",
         "\"signed\":true");
  ext_pledge_free(call(r.host, "call",
                       "{\"call\":{\"contract\":{\"name\":\"reverse.test\",\"version\":\"v1\"},\"operation\":\"run\","
                       "\"payload\":{}},\"tag\":\"not a tag\",\"progress\":{},\"timeout_ms\":5000}",
                       EXT_PLEDGE_INVALID));
  /* The call queued two progress events and two reverse events, each with its own seq. */
  char *seq = call(r.host, "sequence", NULL, EXT_PLEDGE_OK);
  CHECK(seq && strtoull(seq, NULL, 10) >= 4, "sequence after the call: %s", seq ? seq : "(null)");
  ext_pledge_free(seq);
  CHECK(ext_pledge_close(r.host) == EXT_PLEDGE_OK, "close the reverse host");
  atomic_store(&r.stop, 1);
  pthread_join(t, NULL);
  CHECK(r.reverse_authorize == 1 && r.reverse == 1, "reverse asked: authorize %d, handle %d", r.reverse_authorize,
        r.reverse);
  CHECK(atomic_load(&r.progress) == 2 && r.tagged == 2, "progress events: %d, tagged %d", atomic_load(&r.progress), r.tagged);
  /* A call's progress is not dropped when the binding falls behind: with the reader held back
   * while the guest sends more than the queue holds, every event still arrives, in order. */
  snprintf(config, sizeof config,
           "{\"object\":\"host\",\"descriptor\":%s,\"backend\":{\"kind\":\"process\",\"executable\":\"%s\","
           "\"arguments\":[\"--guest\",\"flood\"]},\"verify\":\"allow\",\"authorize\":\"allow\"}",
           REVERSE_DESCRIPTOR, EXT_REVERSE_GUEST);
  answerer f = {0};
  f.host = open_json(config, EXT_PLEDGE_OK);
  atomic_store(&f.hold, 1);
  pthread_create(&t, NULL, answer_events, &f);
  ext_pledge_free(call(f.host, "start", "{\"timeout_ms\":5000}", EXT_PLEDGE_OK));
  struct timespec held = {0, 300000000};
  pthread_t release;
  pthread_create(&release, NULL, release_after, &(struct release_args){&f, held});
  expect(f.host, "call",
         "{\"call\":{\"contract\":{\"name\":\"reverse.test\",\"version\":\"v1\"},\"operation\":\"run\","
         "\"payload\":{}},\"tag\":\"call-1\",\"progress\":{\"events_per_second\":100000,"
         "\"bytes_per_second\":16777216},\"timeout_ms\":10000}",
         "\"done\":true");
  pthread_join(release, NULL);
  /* Every event is queued once the call returns; give the reader up to 5 s to take them. */
  for (int waited = 0; atomic_load(&f.progress) < 3000 && waited < 5000; waited++) {
    struct timespec pause = {0, 1000000};
    nanosleep(&pause, NULL);
  }
  CHECK(ext_pledge_close(f.host) == EXT_PLEDGE_OK, "close the flood host");
  atomic_store(&f.stop, 1);
  pthread_join(t, NULL);
  CHECK(atomic_load(&f.progress) == 3000 && f.tagged == 3000 && f.dropped == 0, "flood: %d progress, %d tagged, %d drops",
        atomic_load(&f.progress), f.tagged, f.dropped);
  /* A descriptor that does not meet the host's requirements is refused before anything starts. */
  snprintf(config, sizeof config,
           "{\"object\":\"host\",\"descriptor\":%s,\"backend\":{\"kind\":\"shared_library\",\"path\":\"%s\"},"
           "\"requirements\":[{\"contract\":{\"name\":\"other.contract\",\"version\":\"v1\"},\"operation\":\"echo\"}],"
           "\"verify\":\"allow\",\"authorize\":\"allow\"}",
           conformance, EXT_TEST_GUEST);
  open_json(config, EXT_PLEDGE_NOT_FOUND);
  snprintf(config, sizeof config,
           "{\"object\":\"host\",\"descriptor\":%s,\"backend\":{\"kind\":\"shared_library\",\"path\":\"%s\"},"
           "\"requirements\":[{\"contract\":{\"name\":\"ext.conformance\",\"version\":\"v1\"},\"operation\":\"echo\"}],"
           "\"verify\":\"allow\",\"authorize\":\"allow\"}",
           conformance, EXT_TEST_GUEST);
  CHECK(ext_pledge_close(open_json(config, EXT_PLEDGE_OK)) == EXT_PLEDGE_OK, "close a host that meets its requirements");
  open_json("{\"object\":\"host\",\"descriptor\":{},\"backend\":{\"kind\":\"process\"},\"verify\":\"allow\","
            "\"authorize\":\"allow\"}",
            EXT_PLEDGE_INVALID);
  open_json("{\"object\":\"host\",\"backend\":{\"kind\":\"shared_library\",\"path\":\"/x\"},\"verify\":\"maybe\"}",
            EXT_PLEDGE_INVALID);
}

static void contributed_graph(void) {
  const char *descriptor="{\"apiVersion\":\"ext.io.pc/v1\",\"identity\":{\"id\":\"peer/provider\",\"revision\":\"r1\"},\"contracts\":[{\"name\":\"example\",\"version\":\"v1\",\"operations\":[{\"name\":\"read\"}]}]}";
  const char *config="{\"object\":\"execution_graph\",\"os\":\"linux\",\"arch\":\"amd64\","
    "\"root\":{\"identity\":{\"id\":\"peer/provider\",\"revision\":\"r1\"},\"contract\":{\"name\":\"example\",\"version\":\"v1\"}},"
    "\"packages\":[{\"binding\":{\"host\":\"peer-host\",\"digest\":\"1111111111111111111111111111111111111111111111111111111111111111\"},"
    "\"manifest\":{\"apiVersion\":\"ext.io/v1\",\"kind\":\"package\",\"identity\":{\"id\":\"peer/provider\",\"revision\":\"r1\"},"
    "\"contracts\":[{\"name\":\"example\",\"version\":\"v1\",\"operations\":[{\"name\":\"read\"}]}]}}]}";
  uint64_t g=open_json(config,EXT_PLEDGE_OK);
  ext_pledge_free(call(g,"start","{\"reviews\":[{\"identity\":{\"id\":\"peer/provider\",\"revision\":\"r1\"},\"digest\":\"2222222222222222222222222222222222222222222222222222222222222222\"}]}",EXT_PLEDGE_MISMATCH));
  CHECK(ext_pledge_close(g)==EXT_PLEDGE_OK,"close mismatched contribution");
  answerer a={0};a.host=open_json(config,EXT_PLEDGE_OK);a.descriptor=descriptor;
  pthread_t thread;pthread_create(&thread,NULL,answer_events,&a);
  ext_pledge_free(call(a.host,"start","{\"reviews\":[{\"identity\":{\"id\":\"peer/provider\",\"revision\":\"r1\"},\"digest\":\"1111111111111111111111111111111111111111111111111111111111111111\"}]}",EXT_PLEDGE_OK));
  expect(a.host,"call","{\"call\":{\"contract\":{\"name\":\"example\",\"version\":\"v1\"},\"operation\":\"read\"}}","transport-answer");
  expect(a.host,"observe","{}","\"pid\":null");
  expect(a.host,"snapshot","{\"namespace\":\"example.graph\",\"processes\":[null]}","peer-host");
  CHECK(ext_pledge_close(a.host)==EXT_PLEDGE_OK,"close contributed graph");
  pthread_join(thread,NULL);
  CHECK(a.connects==1 && a.invokes==1,"directory-free contribution executed through host events");
}

static void execution_graph(void) {
  const char *config =
    "{\"object\":\"execution_graph\",\"temp_root\":\".\",\"os\":\"linux\",\"arch\":\"amd64\","
    "\"root\":{\"identity\":{\"id\":\"graph/root\",\"revision\":\"r1\"},\"contract\":{\"name\":\"example\",\"version\":\"v1\"}},"
    "\"packages\":[{\"directory\":\"missing\",\"manifest\":{\"apiVersion\":\"ext.io/v1\",\"kind\":\"package\","
    "\"identity\":{\"id\":\"graph/root\",\"revision\":\"r1\"},"
    "\"contracts\":[{\"name\":\"example\",\"version\":\"v1\",\"operations\":[{\"name\":\"read\"}]}],"
    "\"artifacts\":[{\"name\":\"guest\",\"path\":\"guest\",\"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"}]}}]}";
  uint64_t g = open_json(config, EXT_PLEDGE_OK);
  expect(g, "plan", "{}", "\"order\":[0]");
  ext_pledge_free(call(g, "call", "{\"call\":{}}", EXT_PLEDGE_CLOSED));
  ext_pledge_free(call(g, "start", "{\"reviews\":[],\"timeout_ms\":0}", EXT_PLEDGE_INVALID));
  ext_pledge_free(call(g, "start", "{\"reviews\":[]}", EXT_PLEDGE_DENIED));
  ext_pledge_free(call(g, "start", "{\"reviews\":[]}", EXT_PLEDGE_CLOSED));
  CHECK(ext_pledge_close(g) == EXT_PLEDGE_OK, "close denied graph");
  g = open_json(config, EXT_PLEDGE_OK);
  CHECK(ext_pledge_close(g) == EXT_PLEDGE_OK, "close graph before start");
  ext_pledge_free(call(g, "plan", "{}", EXT_PLEDGE_NOT_FOUND));
  open_json("{\"object\":\"execution_graph\"}", EXT_PLEDGE_INVALID);
}

static void command_nodes(void) {
  uint64_t graph=open_json("{\"object\":\"execution_graph\",\"mode\":\"commands\"}",EXT_PLEDGE_OK);
  ext_pledge_free(call(graph,"process_start","{}",EXT_PLEDGE_INVALID));
  ext_pledge_free(call(graph,"process_start","{\"executable\":\"relative\",\"arguments\":[],\"environment\":[],\"standard\":[0,1,2]}",EXT_PLEDGE_INVALID));
  ext_pledge_free(call(graph,"process_poll","{\"id\":0}",EXT_PLEDGE_INVALID));
  ext_pledge_free(call(graph,"process_poll","{\"id\":1}",EXT_PLEDGE_NOT_FOUND));
  ext_pledge_free(call(graph,"process_close","{\"id\":1}",EXT_PLEDGE_NOT_FOUND));
#ifndef _WIN32
  expect(graph,"process_start","{\"executable\":\"/bin/sh\",\"arguments\":[\"-c\",\"exit 7\"],\"environment\":[],\"standard\":[0,1,2]}","1");
  int exited=0;
  for(int i=0;i<100&&!exited;i++) {
    char *state=call(graph,"process_poll","{\"id\":1}",EXT_PLEDGE_OK);
    exited=state&&strstr(state,"\"exit\":7");ext_pledge_free(state);
    if(!exited){struct timespec pause={0,10000000};nanosleep(&pause,NULL);}
  }
  CHECK(exited,"native command exit status");
  expect(graph,"process_close","{\"id\":1}","null");
  ext_pledge_free(call(graph,"process_poll","{\"id\":1}",EXT_PLEDGE_NOT_FOUND));
  expect(graph,"process_start","{\"executable\":\"/bin/sleep\",\"arguments\":[\"60\"],\"environment\":[],\"standard\":[0,1,2]}","2");
#endif
  CHECK(ext_pledge_close(graph)==EXT_PLEDGE_OK,"close command nodes");
  ext_pledge_free(call(graph,"process_start","{}",EXT_PLEDGE_NOT_FOUND));
  open_json("{\"object\":\"execution_graph\",\"mode\":\"commands\",\"packages\":[]}",EXT_PLEDGE_INVALID);
}

static int wait_notify(intptr_t fd, int timeout_ms) {
#ifdef _WIN32
  return WaitForSingleObject((HANDLE)fd, timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms) == WAIT_OBJECT_0;
#else
  struct pollfd p = {(int)fd, POLLIN, 0};
  return poll(&p, 1, timeout_ms) > 0 && (p.revents & POLLIN);
#endif
}

/* Closing a handle while a submitted operation waits on policy ends the operation, and the
 * object is freed by the worker that ran it once it returns. */
static void async_close_in_flight(void) {
  char config[4096];
  snprintf(config, sizeof config,
           "{\"object\":\"host\",\"descriptor\":%s,\"backend\":{\"kind\":\"shared_library\",\"path\":\"%s\"},"
           "\"verify\":\"event\",\"authorize\":\"event\",\"event_timeout_ms\":30000}",
           conformance, EXT_TEST_GUEST);
  uint64_t host = open_json(config, EXT_PLEDGE_OK);
  if (!host)
    return;
  /* start waits for a verify answer that never comes. */
  expect(host, "submit", "{\"op\":\"start\",\"input\":{\"timeout_ms\":30000}}", "\"id\":1");
  struct timespec pause = {0, 50 * 1000000};
  nanosleep(&pause, NULL);
  int64_t asked = (int64_t)time(NULL);
  CHECK(ext_pledge_close(host) == EXT_PLEDGE_OK, "close with an operation in flight");
  ext_pledge_free(call(host, "results", "{}", EXT_PLEDGE_NOT_FOUND));
  /* The worker frees the host; give it the moment it needs, then the process must still be sound. */
  nanosleep(&pause, NULL);
  CHECK((int64_t)time(NULL) - asked < 5, "close did not wait for the policy timeout");
}

/* Every object runs its operations asynchronously the same way: a store, which has no events,
 * still has a descriptor that is readable while results wait, and the results of an unsupported
 * operation carry its code. */
static void async_store(uint64_t store) {
  char *fd_text = call(store, "notify_fd", "{}", EXT_PLEDGE_OK);
  intptr_t fd = fd_text ? (intptr_t)strtoll(fd_text, NULL, 10) : -1;
  ext_pledge_free(fd_text);
  CHECK(fd >= 0, "store notify_fd");
  CHECK(!wait_notify(fd, 0), "store notify_fd starts quiet");
  expect(store, "submit", "{\"op\":\"ids\"}", "\"id\":1");
  expect(store, "submit", "{\"op\":\"nothing\"}", "\"id\":2");
  int seen = 0, ok = 0, unsupported = 0;
  for (int i = 0; i < 20 && seen < 2; i++) {
    CHECK(wait_notify(fd, 2000), "store notify_fd woke");
    char *res = call(store, "results", "{\"timeout_ms\":0}", EXT_PLEDGE_OK);
    for (const char *at = res; at && (at = strstr(at, "\"id\":")); at++)
      seen++;
    if (res && strstr(res, "\"op\":\"ids\",\"status\":0,\"code\":\"ok\",\"result\":[]"))
      ok = 1;
    if (res && strstr(res, "\"op\":\"nothing\",\"status\":") && strstr(res, "\"code\":\"unsupported\""))
      unsupported = 1;
    ext_pledge_free(res);
  }
  CHECK(seen == 2 && ok && unsupported, "store results: seen %d ok %d unsupported %d", seen, ok, unsupported);
  CHECK(!wait_notify(fd, 0), "store notify_fd quiet once results are taken");
  ext_pledge_free(call(store, "cancel", "{\"id\":1}", EXT_PLEDGE_NOT_FOUND));
}

/* Single-threaded non-blocking event-loop test: drives start, call, policy events,
 * and cancellation solely by watching notify_fd with zero caller helper threads. */
static void nonblocking_host(void) {
  char config[4096];
  snprintf(config, sizeof config,
           "{\"object\":\"host\",\"descriptor\":%s,\"backend\":{\"kind\":\"shared_library\",\"path\":\"%s\"},"
           "\"verify\":\"event\",\"authorize\":\"event\",\"event_timeout_ms\":5000}",
           conformance, EXT_TEST_GUEST);
  uint64_t host = open_json(config, EXT_PLEDGE_OK);
  if (!host)
    return;

  char *fd_text = call(host, "notify_fd", "{}", EXT_PLEDGE_OK);
  intptr_t fd = fd_text ? (intptr_t)strtoll(fd_text, NULL, 10) : -1;
  ext_pledge_free(fd_text);
  CHECK(fd >= 0, "valid notify_fd");
  CHECK(!wait_notify(fd, 0), "notify_fd starts quiet");

  /* Validation checks on submit / cancel. */
  ext_pledge_free(call(host, "submit", "{}", EXT_PLEDGE_INVALID));
  /* The asynchronous operations are not themselves submitted. */
  ext_pledge_free(call(host, "submit", "{\"op\":\"results\"}", EXT_PLEDGE_INVALID));
  ext_pledge_free(call(host, "submit", "{\"op\":\"start\",\"input\":[1]}", EXT_PLEDGE_INVALID));
  ext_pledge_free(call(host, "cancel", "{\"id\":999}", EXT_PLEDGE_NOT_FOUND));
  expect(host, "results", "{\"timeout_ms\":0}", "[]");

  /* Submit start asynchronously and drive it via notify_fd on this thread. */
  expect(host, "submit", "{\"op\":\"start\",\"input\":{\"timeout_ms\":5000}}", "\"id\":1");
  int start_done = 0, verified = 0;
  for (int iter = 0; iter < 50 && !start_done; iter++) {
    CHECK(wait_notify(fd, 2000), "notify_fd woke for start step %d", iter);
    char *ev = call(host, "events", "{\"timeout_ms\":0}", EXT_PLEDGE_OK);
    if (ev) {
      for (const char *p = ev; (p = strstr(p, "\"ticket\":")); p++) {
        unsigned long long ticket = strtoull(p + 9, NULL, 10);
        if (ticket) {
          char ans[64];
          snprintf(ans, sizeof ans, "{\"ticket\":%llu,\"allow\":true}", ticket);
          ext_pledge_free(call(host, "answer", ans, EXT_PLEDGE_OK));
          verified++;
        }
      }
      ext_pledge_free(ev);
    }
    char *res = call(host, "results", "{\"timeout_ms\":0}", EXT_PLEDGE_OK);
    if (res) {
      if (strstr(res, "\"id\":1") && strstr(res, "\"code\":\"ok\""))
        start_done = 1;
      ext_pledge_free(res);
    }
  }
  CHECK(start_done && verified == 1, "async start completed (%d) with verify (%d)", start_done, verified);
  CHECK(!wait_notify(fd, 0), "notify_fd quiet after draining start");

  /* Submit echo call asynchronously; answer authorize and read result via notify_fd. */
  expect(host, "submit",
         "{\"op\":\"call\",\"input\":{\"call\":{\"contract\":{\"name\":\"ext.conformance\",\"version\":\"v1\"},"
         "\"operation\":\"echo\",\"payload\":7}}}",
         "\"id\":2");
  int call_done = 0, authorized = 0;
  for (int iter = 0; iter < 50 && !call_done; iter++) {
    if (!wait_notify(fd, 2000)) {
      CHECK(0, "notify_fd woke for call step %d", iter);
      break;
    }
    char *ev = call(host, "events", "{\"timeout_ms\":0}", EXT_PLEDGE_OK);
    if (ev) {
      for (const char *p = ev; (p = strstr(p, "\"ticket\":")); p++) {
        unsigned long long ticket = strtoull(p + 9, NULL, 10);
        if (ticket) {
          char ans[64];
          snprintf(ans, sizeof ans, "{\"ticket\":%llu,\"allow\":true}", ticket);
          ext_pledge_free(call(host, "answer", ans, EXT_PLEDGE_OK));
          authorized++;
        }
      }
      ext_pledge_free(ev);
    }
    char *res = call(host, "results", "{\"timeout_ms\":0}", EXT_PLEDGE_OK);
    if (res) {
      if (strstr(res, "\"id\":2") && strstr(res, "\"echoed\":true"))
        call_done = 1;
      ext_pledge_free(res);
    }
  }
  CHECK(call_done && authorized == 1, "async call completed (%d) with authorize (%d)", call_done, authorized);

  /* Submit a third call and cancel it while waiting for authorize: it must
   * unblock immediately (denied because authorize was interrupted) instead of
   * waiting 5000ms for event_timeout_ms. */
  expect(host, "submit",
         "{\"op\":\"call\",\"input\":{\"call\":{\"contract\":{\"name\":\"ext.conformance\",\"version\":\"v1\"},"
         "\"operation\":\"echo\",\"payload\":7}}}",
         "\"id\":3");
  CHECK(wait_notify(fd, 2000), "notify_fd woke for cancelable call");
  ext_pledge_free(call(host, "events", "{\"timeout_ms\":0}", EXT_PLEDGE_OK));
  expect(host, "cancel", "{\"id\":3}", "null");
  int interrupted_done = 0;
  for (int iter = 0; iter < 50 && !interrupted_done; iter++) {
    if (!wait_notify(fd, 1000)) {
      CHECK(0, "notify_fd woke for interrupted authorize step %d", iter);
      break;
    }
    char *res = call(host, "results", "{\"timeout_ms\":0}", EXT_PLEDGE_OK);
    if (res) {
      if (strstr(res, "\"id\":3") && strstr(res, "\"code\":\"denied\""))
        interrupted_done = 1;
      ext_pledge_free(res);
    }
  }
  CHECK(interrupted_done, "cancel immediately interrupted pending authorize");
  CHECK(ext_pledge_close(host) == EXT_PLEDGE_OK, "close nonblocking host");

  /* Also verify cancel on an in-flight events-backend call reports code "canceled". */
  snprintf(config, sizeof config,
           "{\"object\":\"host\",\"descriptor\":%s,\"backend\":{\"kind\":\"events\"},"
           "\"verify\":\"allow\",\"authorize\":\"allow\",\"event_timeout_ms\":5000}",
           conformance);
  uint64_t evhost = open_json(config, EXT_PLEDGE_OK);
  if (!evhost)
    return;
  char *evfd_text = call(evhost, "notify_fd", "{}", EXT_PLEDGE_OK);
  intptr_t evfd = evfd_text ? (intptr_t)strtoll(evfd_text, NULL, 10) : -1;
  ext_pledge_free(evfd_text);
  expect(evhost, "submit", "{\"op\":\"start\",\"input\":{\"timeout_ms\":5000}}", "\"id\":1");
  int ev_started = 0;
  for (int iter = 0; iter < 50 && !ev_started; iter++) {
    if (!wait_notify(evfd, 2000))
      break;
    char *ev = call(evhost, "events", "{\"timeout_ms\":0}", EXT_PLEDGE_OK);
    if (ev) {
      for (const char *p = ev; (p = strstr(p, "\"ticket\":")); p++) {
        unsigned long long ticket = strtoull(p + 9, NULL, 10);
        if (ticket) {
          char ans[1024];
          snprintf(ans, sizeof ans, "{\"ticket\":%llu,\"payload\":%s}", ticket, conformance);
          ext_pledge_free(call(evhost, "answer", ans, EXT_PLEDGE_OK));
        }
      }
      ext_pledge_free(ev);
    }
    char *res = call(evhost, "results", "{\"timeout_ms\":0}", EXT_PLEDGE_OK);
    if (res) {
      if (strstr(res, "\"id\":1") && strstr(res, "\"code\":\"ok\""))
        ev_started = 1;
      ext_pledge_free(res);
    }
  }
  CHECK(ev_started, "events-backend async start");
  expect(evhost, "submit",
         "{\"op\":\"call\",\"input\":{\"call\":{\"contract\":{\"name\":\"ext.conformance\",\"version\":\"v1\"},"
         "\"operation\":\"echo\",\"payload\":7},\"timeout_ms\":5000}}",
         "\"id\":2");
  CHECK(wait_notify(evfd, 2000), "notify_fd woke for backend_invoke");
  ext_pledge_free(call(evhost, "events", "{\"timeout_ms\":0}", EXT_PLEDGE_OK));
  expect(evhost, "cancel", "{\"id\":2}", "null");
  int canceled_done = 0;
  for (int iter = 0; iter < 50 && !canceled_done; iter++) {
    if (!wait_notify(evfd, 1000))
      break;
    char *res = call(evhost, "results", "{\"timeout_ms\":0}", EXT_PLEDGE_OK);
    if (res) {
      if (strstr(res, "\"id\":2") && strstr(res, "\"code\":\"canceled\""))
        canceled_done = 1;
      ext_pledge_free(res);
    }
  }
  CHECK(canceled_done, "async backend_invoke cancellation reported code canceled");
  CHECK(ext_pledge_close(evhost) == EXT_PLEDGE_OK, "close events-backend host");
}

/* ---- a guest: each request is an event the binding answers ---- */

#define GUEST_REQUEST(id, op)                                                                      \
  "{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"" id "\",\"plugin\":{\"id\":\"ext/conformance\","          \
  "\"revision\":\"fixture-1\"},\"contract\":{\"name\":\"ext.conformance\",\"version\":\"v1\"},"            \
  "\"operation\":\"" op "\",\"payload\":{\"value\":7},\"deadline\":\"2099-01-01T00:00:00Z\"}"

/* Waits on the guest's descriptor for the result of job id, answering each request event with
 * answer (a JSON member, or NULL to leave it unanswered). The result, or NULL. */
static char *guest_drive(uint64_t guest, intptr_t fd, int id, const char *answer, const char *tag) {
  char want[32];
  snprintf(want, sizeof want, "\"id\":%d", id);
  for (int i = 0; i < 100; i++) {
    if (!wait_notify(fd, 2000))
      return NULL;
    char *ev = call(guest, "events", "{\"timeout_ms\":0}", EXT_PLEDGE_OK);
    for (const char *p = ev; p && (p = strstr(p, "\"ticket\":")); p++) {
      unsigned long long ticket = strtoull(p + 9, NULL, 10);
      if (!ticket)
        continue;
      CHECK(strstr(ev, "\"kind\":\"request\""), "a request event: %s", ev);
      CHECK(!tag || strstr(ev, tag), "the request carries its invoke's tag: %s", ev);
      CHECK(strstr(ev, "\"operation\":\"echo\"") || strstr(ev, "\"operation\":\"wait\""), "the request: %s", ev);
      if (answer) {
        char reply[256];
        snprintf(reply, sizeof reply, "{\"ticket\":%llu,%s}", ticket, answer);
        ext_pledge_free(call(guest, "answer", reply, EXT_PLEDGE_OK));
      }
    }
    ext_pledge_free(ev);
    char *res = call(guest, "results", "{\"timeout_ms\":0}", EXT_PLEDGE_OK);
    if (res && strstr(res, want))
      return res;
    ext_pledge_free(res);
  }
  return NULL;
}

static void guest_object(void) {
  char config[4096];
  open_json("{\"object\":\"guest\"}", EXT_PLEDGE_INVALID);
  open_json("{\"object\":\"guest\",\"descriptor\":{\"apiVersion\":\"nope\"}}", EXT_PLEDGE_INVALID);
  snprintf(config, sizeof config, "{\"object\":\"guest\",\"descriptor\":%s,\"max_call_ms\":-1}", conformance);
  open_json(config, EXT_PLEDGE_INVALID);
  snprintf(config, sizeof config, "{\"object\":\"guest\",\"descriptor\":%s}", conformance);
  uint64_t guest = open_json(config, EXT_PLEDGE_OK);
  if (!guest)
    return;
  expect(guest, "descriptor", "{}", "\"ext/conformance\"");
  char *fd_text = call(guest, "notify_fd", "{}", EXT_PLEDGE_OK);
  intptr_t fd = fd_text ? (intptr_t)strtoll(fd_text, NULL, 10) : -1;
  ext_pledge_free(fd_text);
  CHECK(fd >= 0 && !wait_notify(fd, 0), "a quiet notify_fd");
  ext_pledge_free(call(guest, "invoke", "{}", EXT_PLEDGE_INVALID));

  /* A payload, and a public error, reach the response the engine frames. */
  expect(guest, "submit", "{\"op\":\"invoke\",\"input\":{\"request\":" GUEST_REQUEST("r1", "echo") ",\"tag\":\"t-1\"}}",
         "\"id\":1");
  char *res = guest_drive(guest, fd, 1, "\"payload\":{\"value\":8}", "\"tag\":\"t-1\"");
  CHECK(res && strstr(res, "\"code\":\"ok\"") && strstr(res, "\"payload\":{\"value\":8}") && strstr(res, "\"id\":\"r1\""),
        "the answered payload is the response: %s", res ? res : "(none)");
  ext_pledge_free(res);
  expect(guest, "submit", "{\"op\":\"invoke\",\"input\":{\"request\":" GUEST_REQUEST("r2", "echo") "}}", "\"id\":2");
  res = guest_drive(guest, fd, 2, "\"error\":{\"code\":\"busy\",\"message\":\"try later\"}", NULL);
  CHECK(res && strstr(res, "\"code\":\"busy\"") && strstr(res, "try later"), "the answered error is the response: %s",
        res ? res : "(none)");
  ext_pledge_free(res);

  /* A request not answered within its call's time fails, and is not a payload. */
  expect(guest, "submit",
         "{\"op\":\"invoke\",\"input\":{\"request\":" GUEST_REQUEST("r3", "echo") ",\"timeout_ms\":100}}", "\"id\":3");
  res = guest_drive(guest, fd, 3, NULL, NULL);
  CHECK(res && strstr(res, "\"code\":\"operation_failed\"") && !strstr(res, "\"payload\""),
        "an unanswered request fails: %s", res ? res : "(none)");
  ext_pledge_free(res);
  /* An answer that comes too late finds nothing to answer. */
  ext_pledge_free(call(guest, "answer", "{\"ticket\":3,\"payload\":1}", EXT_PLEDGE_NOT_FOUND));

  /* A request the guest does not serve never reaches the binding. */
  expect(guest, "invoke", "{\"request\":" GUEST_REQUEST("r4", "absent") "}", "\"invalid_request\"");
  CHECK(!wait_notify(fd, 0), "nothing to take after a request the engine refused");

  /* Cancel ends a waiting request; closing ends the rest without waiting for them. */
  expect(guest, "submit", "{\"op\":\"invoke\",\"input\":{\"request\":" GUEST_REQUEST("r5", "wait") "}}", "\"id\":4");
  CHECK(wait_notify(fd, 2000), "the request arrives");
  ext_pledge_free(call(guest, "cancel", "{\"id\":4}", EXT_PLEDGE_OK));
  res = guest_drive(guest, fd, 4, NULL, NULL);
  CHECK(res && strstr(res, "\"code\":\"canceled\""), "a canceled invoke: %s", res ? res : "(none)");
  ext_pledge_free(res);
  expect(guest, "submit", "{\"op\":\"invoke\",\"input\":{\"request\":" GUEST_REQUEST("r6", "wait") "}}", "\"id\":5");
  CHECK(wait_notify(fd, 2000), "the request arrives");
  int64_t before = (int64_t)time(NULL);
  CHECK(ext_pledge_close(guest) == EXT_PLEDGE_OK, "close the guest");
  CHECK((int64_t)time(NULL) - before < 5, "close does not wait for the request (30 s)");
}

int main(int argc, char **argv) {
  if (argc < 2) {
    fprintf(stderr, "usage: %s <work-dir>\n", argv[0]);
    return 2;
  }
  const char *work = argv[1];
  make_dir(work);
  char root[1024], user[1024], system_root[1024], trust[1024], config[4096], in[4096];
  snprintf(root, sizeof root, "%s/store", work);
  snprintf(user, sizeof user, "%s/user", work);
  snprintf(system_root, sizeof system_root, "%s/system", work);
  snprintf(trust, sizeof trust, "%s/trust.json", work);
  remove(trust);

  CHECK(ext_pledge_abi_version() == EXT_PLEDGE_ABI_VERSION, "abi version");

  CHECK(open_json("{\"object\":\"package_writer\",\"root\":\"bad\\u0000path\"}", EXT_PLEDGE_INVALID) == 0,
        "writer accepted a truncated root");
  /* A described writer contends with existing CLI directory locks. */
  snprintf(config, sizeof config, "{\"object\":\"package_writer\",\"root\":\"%s\"}", user);
  ext_pledge_store_writer *direct = NULL;
  CHECK(ext_pledge_store_writer_acquire(NULL, &direct) == EXT_PLEDGE_INVALID, "null writer home");
  CHECK(ext_pledge_store_writer_acquire(user, NULL) == EXT_PLEDGE_INVALID, "null writer output");
  CHECK(ext_pledge_store_writer_acquire(user, &direct) == EXT_PLEDGE_OK, "direct writer acquire");
  CHECK(open_json(config, EXT_PLEDGE_EXISTS) == 0, "described writer bypassed direct writer");
  CHECK(ext_pledge_store_writer_release(direct) == EXT_PLEDGE_OK, "direct writer release");
  CHECK(ext_pledge_store_writer_release(direct) == EXT_PLEDGE_OK, "direct release twice");
  ext_pledge_store_writer_free(direct);
  uint64_t writer = open_json(config, EXT_PLEDGE_OK);
  direct = NULL;
  CHECK(ext_pledge_store_writer_acquire(user, &direct) == EXT_PLEDGE_EXISTS && direct == NULL,
        "direct writer bypassed described writer");
  CHECK(open_json(config, EXT_PLEDGE_EXISTS) == 0, "contended writer returned a handle");
  ext_pledge_free(call(writer, "unknown", "{}", EXT_PLEDGE_UNSUPPORTED));
  CHECK(ext_pledge_close(writer) == EXT_PLEDGE_OK, "close writer");
  writer = open_json(config, EXT_PLEDGE_OK);
  CHECK(ext_pledge_close(writer) == EXT_PLEDGE_OK, "reacquire writer");

  /* Handle 0: a pure service, the digests and the trust records. */
  expect(0, "protocol.negotiate", "{\"preferred\":[\"a\",\"b\"],\"offered\":[\"b\"]}", "\"b\"");
  ext_pledge_free(call(0, "descriptor.match", "{}", EXT_PLEDGE_INVALID));
  ext_pledge_free(call(0, "no.such.service", "{}", EXT_PLEDGE_UNSUPPORTED));
  expect(0, "code_name", "{\"code\":10}", "\"not_found\"");
  /* The public description accepts manifest arrays, including an empty plan. */
  expect(0, "package.resolve", "[]", "\"order\":null");
  ext_pledge_free(call(0, "package.resolve", "{}", EXT_PLEDGE_INVALID));
  ext_pledge_free(call(0, "package.resolve", "[{}]", EXT_PLEDGE_INVALID));
  /* Previous wire versions and nested descriptors are not compatibility inputs. */
  ext_pledge_free(call(0,"package.validate","{\"apiVersion\":\"ext.package/v1\",\"kind\":\"package\",\"identity\":{\"id\":\"example/provider\",\"revision\":\"r1\"},\"contracts\":[{\"name\":\"example\",\"version\":\"v1\",\"operations\":[{\"name\":\"read\"}]}]}",EXT_PLEDGE_INVALID));
  ext_pledge_free(call(0,"package.validate","{\"apiVersion\":\"ext.io/v1\",\"kind\":\"other\",\"identity\":{\"id\":\"example/provider\",\"revision\":\"r1\"},\"contracts\":[{\"name\":\"example\",\"version\":\"v1\",\"operations\":[{\"name\":\"read\"}]}]}",EXT_PLEDGE_INVALID));
  ext_pledge_free(call(0,"package.validate","{\"apiVersion\":\"ext.io/v1\",\"kind\":\"package\",\"identity\":{\"id\":\"example/provider\",\"revision\":\"r1\"},\"contracts\":[{\"name\":\"example\",\"version\":\"v1\",\"operations\":[{\"name\":\"read\"}]}],\"descriptor\":{}}",EXT_PLEDGE_INVALID));
  ext_pledge_free(call(0,"descriptor.validate","{\"apiVersion\":\"ext.plugin/v1\",\"identity\":{\"id\":\"example/provider\",\"revision\":\"r1\"},\"contracts\":[{\"name\":\"example\",\"version\":\"v1\",\"operations\":[{\"name\":\"read\"}]}]}",EXT_PLEDGE_INVALID));
  /* An entrypoint's transport: stdio or socket, and only for a process. */
  {
    static const char *const head =
        "{\"apiVersion\":\"ext.io/v1\",\"kind\":\"package\",\"identity\":{\"id\":\"example/provider\",\"revision\":\"r1\"},"
        "\"contracts\":[{\"name\":\"example\",\"version\":\"v1\",\"operations\":[{\"name\":\"read\"}]}],"
        "\"artifacts\":[{\"name\":\"executable\",\"path\":\"bin/provider\",\"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"}],"
        "\"entrypoints\":[{\"name\":\"main\",\"artifact\":\"executable\",\"protocols\":[\"ext.io.pc/v1\"],";
    static const struct { const char *tail; ext_pledge_status want; } cases[] = {
        {"\"runtime\":\"process\"}]}", EXT_PLEDGE_OK},
        {"\"runtime\":\"process\",\"transport\":\"stdio\"}]}", EXT_PLEDGE_OK},
        {"\"runtime\":\"process\",\"transport\":\"socket\"}]}", EXT_PLEDGE_OK},
        {"\"runtime\":\"process\",\"transport\":\"pipe\"}]}", EXT_PLEDGE_INVALID},
        {"\"runtime\":\"process\",\"transport\":1}]}", EXT_PLEDGE_INVALID},
        {"\"runtime\":\"wasm\",\"transport\":\"socket\"}]}", EXT_PLEDGE_INVALID},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
      char manifest[2048];
      snprintf(manifest, sizeof manifest, "%s%s", head, cases[i].tail);
      ext_pledge_free(call(0, "package.validate", manifest, cases[i].want));
    }
  }
  /* A package with no entrypoint starts nothing, so it may serve nothing: a program-only package
   * ships files, such as a program its launchers put on PATH. One with an entrypoint declares a
   * contract, and a descriptor always does. */
  {
    static const char *const head =
        "{\"apiVersion\":\"ext.io/v1\",\"kind\":\"package\",\"identity\":{\"id\":\"example/program\",\"revision\":\"r1\"},"
        "\"artifacts\":[{\"name\":\"executable\",\"path\":\"bin/program\",\"sha256\":\"0000000000000000000000000000000000000000000000000000000000000000\"}]";
    static const struct { const char *tail; ext_pledge_status want; } cases[] = {
        {"}", EXT_PLEDGE_OK},
        {",\"contracts\":[]}", EXT_PLEDGE_OK},
        {",\"entrypoints\":[]}", EXT_PLEDGE_OK},
        {",\"contracts\":[],\"entrypoints\":[]}", EXT_PLEDGE_OK},
        {",\"contracts\":null}", EXT_PLEDGE_INVALID},
        {",\"contracts\":[],\"entrypoints\":[{\"name\":\"main\",\"runtime\":\"process\",\"artifact\":\"executable\",\"protocols\":[\"ext.io.pc/v1\"]}]}", EXT_PLEDGE_INVALID},
        {",\"entrypoints\":[{\"name\":\"main\",\"runtime\":\"process\",\"artifact\":\"executable\",\"protocols\":[\"ext.io.pc/v1\"]}]}", EXT_PLEDGE_INVALID},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
      char manifest[2048];
      snprintf(manifest, sizeof manifest, "%s%s", head, cases[i].tail);
      ext_pledge_free(call(0, "package.validate", manifest, cases[i].want));
    }
    ext_pledge_free(call(0, "descriptor.validate", "{\"apiVersion\":\"ext.io.pc/v1\",\"identity\":{\"id\":\"example/program\",\"version\":\"1.0.0\"},\"contracts\":[]}", EXT_PLEDGE_INVALID));
  }
  /* describe serves interface.json as it is. */
  FILE *f = fopen(EXT_INTERFACE_JSON, "rb");
  CHECK(f != NULL, "open %s", EXT_INTERFACE_JSON);
  if (f) {
    static char file[1 << 17];
    size_t fn = fread(file, 1, sizeof file, f);
    fclose(f);
    char *described = NULL;
    size_t dn = 0;
    CHECK(ext_pledge_call(0, "describe", NULL, 0, &described, &dn) == EXT_PLEDGE_OK, "describe");
    CHECK(described && dn == fn && !memcmp(described, file, fn), "describe is not interface.json (%zu and %zu bytes)", dn, fn);
    ext_pledge_free(described);
  }
  make_dir(root);
  snprintf(in, sizeof in, "{\"root\":\"%s\"}", root);
  char *digest = call(0, "directory_digest", in, EXT_PLEDGE_OK);
  CHECK(digest && strlen(digest) == 66, "a directory digest: %s", digest ? digest : "(null)");
  if (digest) {
    snprintf(in, sizeof in, "{\"path\":\"%s\",\"scope\":\"demo\",\"id\":\"example/demo\",\"digest\":%s}", trust, digest);
    expect(0, "trust_state", in, "\"untrusted\"");
    expect(0, "trust_record", in, "null");
    expect(0, "trust_state", in, "\"trusted\"");
    snprintf(in, sizeof in, "{\"path\":\"%s\",\"scope\":\"demo\",\"id\":\"example/demo\"}", trust);
    expect(0, "trust_revoke", in, "null");
  }
  ext_pledge_free(digest);
  ext_pledge_free(call(0, "trust_state", "{\"path\":\"x\",\"scope\":\"s\",\"id\":\"i\",\"digest\":\"zz\"}", EXT_PLEDGE_INVALID));

  /* A store and a layered view over an empty root. */
  open_json("{\"object\":\"store\",\"root\":\"root\",\"layout\":{\"manifest_path\":\"../peer.json\"}}", EXT_PLEDGE_INVALID);
  open_json("{\"object\":\"store\",\"root\":\"root\",\"layout\":{\"manifest_path\":\"peer.json\\u0000ignored\"}}", EXT_PLEDGE_INVALID);
  snprintf(config, sizeof config,
           "{\"object\":\"store\",\"root\":\"%s\",\"layout\":{\"manifest_path\":\"config/peer.json\"}}", root);
  uint64_t custom = open_json(config, EXT_PLEDGE_OK);
  expect(custom, "ids", NULL, "[]");
  CHECK(ext_pledge_close(custom) == EXT_PLEDGE_OK, "close the custom layout store");
  snprintf(config, sizeof config, "{\"object\":\"store\",\"root\":\"%s\"}", root);
  uint64_t store = open_json(config, EXT_PLEDGE_OK);
  expect(store, "ids", NULL, "[]");
  expect(store, "list", NULL, "[]");
  expect(store, "verify", NULL, "[]");
  expect(store, "list_unverified", NULL, "\"packages\"");
  ext_pledge_free(call(store, "load", "{\"id\":\"example/missing\"}", EXT_PLEDGE_NOT_FOUND));
  ext_pledge_free(call(store, "install", "{}", EXT_PLEDGE_INVALID));
  ext_pledge_free(call(store, "snapshot", "{}", EXT_PLEDGE_INVALID));
  ext_pledge_free(call(store, "nothing", "{}", EXT_PLEDGE_UNSUPPORTED));
  ext_pledge_free(call(store, "ids", "[1]", EXT_PLEDGE_INVALID));
  async_store(store);
  async_close_in_flight();
  make_dir(user);
  make_dir(system_root);
  snprintf(config, sizeof config, "{\"object\":\"layered\",\"roots\":[\"%s\",\"%s\"]}", user, system_root);
  uint64_t layered = open_json(config, EXT_PLEDGE_OK);
  expect(layered, "list", NULL, "[]");
  ext_pledge_free(call(layered, "load", "{\"id\":\"example/missing\"}", EXT_PLEDGE_NOT_FOUND));
  CHECK(ext_pledge_close(layered) == EXT_PLEDGE_OK, "close the layered view");
  CHECK(ext_pledge_close(store) == EXT_PLEDGE_OK, "close the store");
  CHECK(ext_pledge_close(store) == EXT_PLEDGE_NOT_FOUND, "close a closed handle");
  ext_pledge_free(call(store, "ids", NULL, EXT_PLEDGE_NOT_FOUND));
  open_json("{\"object\":\"store\"}", EXT_PLEDGE_INVALID);
  open_json("{\"object\":\"layered\",\"roots\":[]}", EXT_PLEDGE_INVALID);
  open_json("{\"object\":\"nothing\"}", EXT_PLEDGE_INVALID);
  open_json("not json", EXT_PLEDGE_INVALID);

  hosts();
  nonblocking_host();
  guest_object();
  event_backend();
  routing_lifetime();
  execution_graph();
  contributed_graph();
  command_nodes();

  if (failures) {
    fprintf(stderr, "%d failures\n", failures);
    return 1;
  }
  printf("library interface checks passed\n");
  return 0;
}

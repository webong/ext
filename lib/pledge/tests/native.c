#define _XOPEN_SOURCE 700
#include "ext_pledge_host.h"
#include <assert.h>
#include "../src/sync.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
static ext_pledge_buffer read_file(const char *p) {
  FILE *f = fopen(p, "rb");
  assert(f);
  assert(!fseek(f, 0, SEEK_END));
  long n = ftell(f);
  assert(n > 0);
  rewind(f);
  ext_pledge_buffer b = {malloc((size_t)n), (size_t)n};
  assert(b.data && fread(b.data, 1, b.len, f) == b.len);
  fclose(f);
  return b;
}
static int32_t allow(void *u, const uint8_t *p, size_t n) {
  (void)u;
  (void)p;
  (void)n;
  return 0;
}
static int32_t deny(void *u, const uint8_t *p, size_t n) {
  (void)u;
  (void)p;
  (void)n;
  return 1;
}

typedef struct {
  ext_pledge_host *host;
  ext_pledge_buffer request;
  ext_pledge_status result;
} call;
static void *invoke(void *p) {
  call *c = p;
  ext_pledge_buffer out = {0};
  c->result =
      ext_pledge_host_invoke(c->host, c->request.data, c->request.len, 3000, &out);
  ext_pledge_buffer_free(&out);
  return NULL;
}
/* Whether a child of this process has exited, without waiting for it or reaping it. */
#ifdef _WIN32
typedef HANDLE child_watch;
static child_watch watch_child(uint64_t pid) {
  HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)pid);
  assert(process);
  return process;
}
static int child_gone(child_watch process) {
  int gone = WaitForSingleObject(process, 0) == WAIT_OBJECT_0;
  CloseHandle(process);
  return gone;
}
#else
typedef pid_t child_watch;
static child_watch watch_child(uint64_t pid) { return (pid_t)pid; }
static int child_gone(child_watch pid) {
  siginfo_t info;
  memset(&info, 0, sizeof info);
  return !waitid(P_PID, (id_t)pid, &info, WEXITED | WNOHANG | WNOWAIT) && info.si_pid == pid;
}
#endif
/* Absolute paths that look right on this platform. */
#ifdef _WIN32
#define TEST_ROOT_DIR "C:\\"
#define TEST_MISSING "C:\\does\\not\\exist"
#else
#define TEST_ROOT_DIR "/"
#define TEST_MISSING "/does/not/exist"
#endif

static const char probe_descriptor[] =
    "{\"apiVersion\":\"ext.io.pc/v1\",\"identity\":{\"id\":\"ext/native-probe\",\"revision\":\"1\"},"
    "\"contracts\":[{\"name\":\"ext.probe\",\"version\":\"v1\",\"operations\":[{\"name\":\"check\"}]}]}";
static const char probe_request[] =
    "{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"1\",\"plugin\":{\"id\":\"ext/native-probe\",\"revision\":\"1\"},"
    "\"contract\":{\"name\":\"ext.probe\",\"version\":\"v1\"},\"operation\":\"check\","
    "\"deadline\":\"2099-01-01T00:00:00Z\",\"payload\":{}}";

/* Self-exec JSON-line guest verifying explicit argv quoting and scrubbed environment. */
static int run_probe_guest(int argc, char **argv) {
  if (argc != 5)
    return 2;
  if (strcmp(argv[2], "arg with spaces") != 0 ||
      strcmp(argv[3], "quote\"and\\slash\\") != 0 ||
      strcmp(argv[4], "") != 0)
    return 3;
  const char *val = getenv("EXT_NATIVE_TEST_VAL");
  if (!val || strcmp(val, "explicit-ok") != 0)
    return 4;
  if (getenv("EXT_NATIVE_SCRUBBED") != NULL)
    return 5;
  char line[4096];
  if (!fgets(line, sizeof(line), stdin))
    return 6;
  printf("{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"hello\",\"payload\":%s}\n",
         probe_descriptor);
  fflush(stdout);
  if (!fgets(line, sizeof(line), stdin))
    return 7;
  printf("{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"1\",\"payload\":{\"ok\":true}}\n");
  fflush(stdout);
  return 0;
}

#ifndef _WIN32
/* Self-exec guest that starts a grandchild before its handshake. The grandchild
 * holds the write end of a FIFO the test reads, so its exit shows as EOF even
 * while it waits, as a zombie, to be reaped by whoever adopted it. */
static int run_tree_guest(int argc, char **argv) {
  if (argc != 3)
    return 2;
  pid_t child = fork();
  if (child < 0)
    return 3;
  if (!child) {
    close(0);
    close(1);
    int fifo = open(argv[2], O_WRONLY);
    if (fifo < 0 || write(fifo, "x", 1) != 1)
      _exit(4);
    for (int i = 0; i < 300; i++) { /* bounded, so a failing run leaks nothing */
      struct timespec pause = {0, 100000000};
      nanosleep(&pause, NULL);
    }
    _exit(0);
  }
  char line[4096];
  if (!fgets(line, sizeof(line), stdin))
    return 5;
  printf("{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"hello\",\"payload\":%s}\n",
         probe_descriptor);
  fflush(stdout);
  while (fgets(line, sizeof(line), stdin)) {
  }
  return 0; /* EOF: the guest leaves; its grandchild must not outlive the host */
}

/* Reads from a nonblocking FIFO until a byte arrives (want 1) or every writer
 * has closed it (want 0), within about three seconds. */
static int fifo_reaches(int fd, int want) {
  for (int i = 0; i < 300; i++) {
    char byte;
    ssize_t n = read(fd, &byte, 1);
    if (n == want)
      return 1;
    if (n < 0 && errno != EAGAIN && errno != EINTR)
      return 0;
    struct timespec pause = {0, 10000000};
    nanosleep(&pause, NULL);
  }
  return 0;
}
#endif

typedef struct {
  ext_pledge_host *host;
  ext_pledge_buffer request;
  const ext_pledge_cancel *cancel;
  ext_pledge_status result;
} cancel_call;

static void *invoke_cancelable(void *p) {
  cancel_call *c = p;
  ext_pledge_buffer out = {0};
  ext_pledge_call_options opts = {sizeof(opts), 5000, c->cancel, NULL};
  c->result = ext_pledge_host_invoke_with_options(
      c->host, c->request.data, c->request.len, &opts, &out);
  ext_pledge_buffer_free(&out);
  return NULL;
}

static int resolve_self(const char *argv0, char *buf, size_t cap) {
#ifdef _WIN32
  (void)argv0;
  DWORD n = GetModuleFileNameA(NULL, buf, (DWORD)cap);
  return n > 0 && n < cap;
#else
  char *r = realpath(argv0, NULL);
  if (!r)
    return 0;
  size_t n = strlen(r);
  if (n >= cap) {
    free(r);
    return 0;
  }
  memcpy(buf, r, n + 1);
  free(r);
  return 1;
#endif
}

int main(int argc, char **argv) {
  if (argc >= 2 && strcmp(argv[1], "--probe-guest") == 0)
    return run_probe_guest(argc, argv);
#ifndef _WIN32
  if (argc >= 2 && strcmp(argv[1], "--tree-guest") == 0)
    return run_tree_guest(argc, argv);
#endif
  assert(argc == 5);
  ext_pledge_buffer descriptor = read_file(argv[2]), request = read_file(argv[3]),
             wait = read_file(argv[4]);
  const char *invalid[] = {
      "{\"x\":1,\"\\u0078\":2}",  "{} {}", "[1,]", "{\"x\":}", "\xff",
      "{\"x\":{\"x\":1,\"x\":2}}"};
  for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); i++)
    assert(ext_pledge_host_validate_json((const uint8_t *)invalid[i],
                                  strlen(invalid[i])) == EXT_PLEDGE_INVALID);
  ext_pledge_jsonline_process_options process = {argv[1]};
  ext_pledge_backend_options backend = {sizeof(backend), EXT_PLEDGE_BACKEND_JSONLINE_PROCESS,
                                 &process, sizeof(process)};
  ext_pledge_host_options o = {EXT_PLEDGE_HOST_ABI_VERSION,
                        sizeof(o),
                        descriptor.data,
                        descriptor.len,
                        allow,
                        allow,
                        NULL};
  for (int i = 0; i < 20; i++) {
    ext_pledge_host *h = NULL;
    ext_pledge_status created = ext_pledge_host_create(&o, &backend, &h);
    if (created != EXT_PLEDGE_OK)
      fprintf(stderr, "ext_pledge_host_create: %s (executable %s, descriptor %zu bytes)\n",
              ext_pledge_host_status_string(created), process.executable,
              descriptor.len);
    assert(created == EXT_PLEDGE_OK);
    assert(ext_pledge_host_start(h, 3000) == EXT_PLEDGE_OK);
    call calls[4];
    pthread_t threads[4];
    for (int k = 0; k < 4; k++) {
      calls[k] = (call){h, request, 0};
      assert(!pthread_create(&threads[k], NULL, invoke, &calls[k]));
    }
    for (int k = 0; k < 4; k++) {
      pthread_join(threads[k], NULL);
      assert(calls[k].result == EXT_PLEDGE_OK);
    }
    call active = {h, wait, 0};
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, invoke, &active));
    struct timespec delay = {0, 5000000};
    nanosleep(&delay, NULL);
    uint64_t pid = 0;
    assert(ext_pledge_host_process_id(h, &pid) == EXT_PLEDGE_OK && pid);
    child_watch child = watch_child(pid);
    ext_pledge_host_close(h);
    /* The call has not been joined and destroy has not run, and the child is gone all the same. */
    assert(child_gone(child));
    ext_pledge_host_close(h);
    pthread_join(thread, NULL);
    assert(active.result != EXT_PLEDGE_OK);
    ext_pledge_host_destroy(h);
  }
  ext_pledge_host *h = NULL;
  o.verify = deny;
  process.executable = TEST_MISSING;
  assert(ext_pledge_host_create(&o, &backend, &h) == EXT_PLEDGE_OK);
  assert(ext_pledge_host_start(h, 100) == EXT_PLEDGE_DENIED);
  ext_pledge_host_destroy(h);
  o.verify = allow;
  process.executable = argv[1];
  o.authorize = deny;
  assert(ext_pledge_host_create(&o, &backend, &h) == EXT_PLEDGE_OK);
  assert(ext_pledge_host_start(h, 3000) == EXT_PLEDGE_OK);
  ext_pledge_buffer out = {0};
  assert(ext_pledge_host_invoke(h, request.data, request.len, 3000, &out) ==
         EXT_PLEDGE_DENIED);
  assert(!out.data && !out.len);
  ext_pledge_host_destroy(h);
  /* Launch backend: working directory, bounded stderr capture, validation. */
  {
    o.verify = allow;
    o.authorize = allow;
    ext_pledge_jsonline_process_launch launch = {sizeof(launch), argv[1], NULL, 0,
                                          NULL,           0,       TEST_ROOT_DIR,  16};
    ext_pledge_backend_options launch_backend = {sizeof(launch_backend),
                                          EXT_PLEDGE_BACKEND_JSONLINE_PROCESS_LAUNCH,
                                          &launch, sizeof(launch)};
    ext_pledge_host *l = NULL;
    assert(ext_pledge_host_create(&o, &launch_backend, &l) == EXT_PLEDGE_OK);
    assert(ext_pledge_host_start(l, 3000) == EXT_PLEDGE_OK);
    ext_pledge_buffer reply = {0};
    assert(ext_pledge_host_invoke(l, request.data, request.len, 3000, &reply) ==
           EXT_PLEDGE_OK);
    ext_pledge_buffer_free(&reply);
    uint8_t retained[16];
    size_t length = 99;
    assert(ext_pledge_host_process_stderr(l, retained, sizeof(retained), &length) ==
               EXT_PLEDGE_OK &&
           length <= sizeof(retained));
    assert(ext_pledge_host_process_stderr(l, NULL, 0, &length) == EXT_PLEDGE_OK);
    assert(ext_pledge_host_process_stderr(l, NULL, 1, &length) == EXT_PLEDGE_INVALID);
    ext_pledge_host_destroy(l);

    launch.working_directory = "relative";
    assert(ext_pledge_host_create(&o, &launch_backend, &l) == EXT_PLEDGE_INVALID);
    launch.working_directory = TEST_MISSING;
    assert(ext_pledge_host_create(&o, &launch_backend, &l) == EXT_PLEDGE_OK);
    assert(ext_pledge_host_start(l, 1000) != EXT_PLEDGE_OK);
    ext_pledge_host_destroy(l);
    launch.working_directory = NULL;
    launch.stderr_bytes = (16u << 20) + 1;
    assert(ext_pledge_host_create(&o, &launch_backend, &l) == EXT_PLEDGE_INVALID);
    launch.stderr_bytes = 0;
    launch.executable = TEST_ROOT_DIR;
    assert(ext_pledge_host_create(&o, &launch_backend, &l) == EXT_PLEDGE_OK);
    assert(ext_pledge_host_start(l, 1000) != EXT_PLEDGE_OK);
    ext_pledge_host_destroy(l);
    const char *bad_env[] = {"NOEQUALS"};
    launch.executable = argv[1];
    launch.environment = bad_env;
    launch.environment_count = 1;
    assert(ext_pledge_host_create(&o, &launch_backend, &l) == EXT_PLEDGE_INVALID);
    ext_pledge_host *plain = NULL;
    assert(ext_pledge_host_create(&o, &backend, &plain) == EXT_PLEDGE_OK);
    assert(ext_pledge_host_process_stderr(plain, NULL, 0, &length) == EXT_PLEDGE_OK &&
           length == 0);
    ext_pledge_host_destroy(plain);

    /* Explicit arguments (spaces, quotes, backslashes, empty) and scrubbed environment. */
    char self_path[4096];
    assert(resolve_self(argv[0], self_path, sizeof(self_path)));
#ifdef _WIN32
    _putenv_s("EXT_NATIVE_SCRUBBED", "must-not-leak");
#else
    setenv("EXT_NATIVE_SCRUBBED", "must-not-leak", 1);
#endif
    const char *probe_args[] = {"--probe-guest", "arg with spaces", "quote\"and\\slash\\", ""};
    const char *probe_env[] = {"EXT_NATIVE_TEST_VAL=explicit-ok"};
    ext_pledge_jsonline_process_launch probe_launch = {
        sizeof(probe_launch), self_path, probe_args, 4, probe_env, 1, NULL, 1024};
    ext_pledge_backend_options probe_backend = {
        sizeof(probe_backend), EXT_PLEDGE_BACKEND_JSONLINE_PROCESS_LAUNCH,
        &probe_launch, sizeof(probe_launch)};
    ext_pledge_host_options po = {
        EXT_PLEDGE_HOST_ABI_VERSION, sizeof(po),
        (const uint8_t *)probe_descriptor, strlen(probe_descriptor),
        allow, allow, NULL};
    ext_pledge_host *ph = NULL;
    assert(ext_pledge_host_create(&po, &probe_backend, &ph) == EXT_PLEDGE_OK);
    assert(ext_pledge_host_start(ph, 3000) == EXT_PLEDGE_OK);
    ext_pledge_buffer probe_reply = {0};
    assert(ext_pledge_host_invoke(ph, (const uint8_t *)probe_request,
                                  strlen(probe_request), 3000, &probe_reply) == EXT_PLEDGE_OK);
    assert(probe_reply.data && probe_reply.len > 0);
    ext_pledge_buffer_free(&probe_reply);
    ext_pledge_host_destroy(ph);

#ifndef _WIN32
    /* Closing a session ends the guest's whole process tree, not only the guest. */
    {
      char fifo_path[] = "/tmp/ext-native-tree-XXXXXX";
      int made = mkstemp(fifo_path);
      assert(made >= 0);
      close(made);
      unlink(fifo_path);
      assert(!mkfifo(fifo_path, 0600));
      int fifo = open(fifo_path, O_RDONLY | O_NONBLOCK);
      assert(fifo >= 0);
      const char *tree_args[] = {"--tree-guest", fifo_path};
      ext_pledge_jsonline_process_launch tree_launch = {
          sizeof(tree_launch), self_path, tree_args, 2, NULL, 0, NULL, 1024};
      ext_pledge_backend_options tree_backend = {
          sizeof(tree_backend), EXT_PLEDGE_BACKEND_JSONLINE_PROCESS_LAUNCH,
          &tree_launch, sizeof(tree_launch)};
      ext_pledge_host *th = NULL;
      assert(ext_pledge_host_create(&po, &tree_backend, &th) == EXT_PLEDGE_OK);
      assert(ext_pledge_host_start(th, 3000) == EXT_PLEDGE_OK);
      assert(fifo_reaches(fifo, 1)); /* the grandchild is running */
      ext_pledge_host_destroy(th);
      assert(fifo_reaches(fifo, 0)); /* and gone with its guest */
      close(fifo);
      unlink(fifo_path);
    }
#endif

    /* Explicit call deadline timeout and cancellation via ext_pledge_cancel. */
    ext_pledge_host *ch = NULL;
    assert(ext_pledge_host_create(&o, &backend, &ch) == EXT_PLEDGE_OK);
    assert(ext_pledge_host_start(ch, 3000) == EXT_PLEDGE_OK);
    ext_pledge_buffer to_out = {0};
    assert(ext_pledge_host_invoke(ch, wait.data, wait.len, 50, &to_out) == EXT_PLEDGE_TIMEOUT);
    ext_pledge_buffer_free(&to_out);
    ext_pledge_host_destroy(ch);

    assert(ext_pledge_host_create(&o, &backend, &ch) == EXT_PLEDGE_OK);
    assert(ext_pledge_host_start(ch, 3000) == EXT_PLEDGE_OK);
    ext_pledge_cancel *cancel = NULL;
    assert(ext_pledge_cancel_create(&cancel) == EXT_PLEDGE_OK);
    cancel_call cc = {ch, wait, cancel, EXT_PLEDGE_OK};
    pthread_t cthread;
    assert(!pthread_create(&cthread, NULL, invoke_cancelable, &cc));
    struct timespec cdelay = {0, 30000000};
    nanosleep(&cdelay, NULL);
    ext_pledge_cancel_signal(cancel);
    pthread_join(cthread, NULL);
    assert(cc.result == EXT_PLEDGE_CANCELED);
    ext_pledge_cancel_destroy(cancel);
    ext_pledge_host_destroy(ch);
  }
  ext_pledge_buffer_free(&descriptor);
  ext_pledge_buffer_free(&request);
  ext_pledge_buffer_free(&wait);
  puts("C lifecycle/concurrency tests passed");
  return 0;
}

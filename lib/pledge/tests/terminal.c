/* A command in a terminal of its own, on POSIX: it is its controlling terminal, it hears keys and changes of
 * size, a grant confines it like any other, and closing it ends everything that was started in it.
 * tests/terminal_windows.c is the same for Windows. */
#define _GNU_SOURCE
#define _DARWIN_C_SOURCE
#include "ext_pledge_host.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static int failures;
#define CHECK(ok, ...)                                                                                                                        \
  do {                                                                                                                                       \
    if (!(ok)) {                                                                                                                             \
      fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                                                                    \
      fprintf(stderr, __VA_ARGS__);                                                                                                           \
      fputc('\n', stderr);                                                                                                                    \
      failures++;                                                                                                                             \
    }                                                                                                                                        \
  } while (0)

static uint64_t graph;
static char self[4096];
static ext_pledge_status call(uint64_t h, const char *op, const char *in, char **out) {
  size_t n = 0;
  *out = NULL;
  return ext_pledge_call(h, op, in, strlen(in), out, &n);
}
static const char *name_of(ext_pledge_status s) { return s ? ext_pledge_code_name(s) : "ok"; }
static void pause_ms(int ms) { nanosleep(&(struct timespec){ms / 1000, (long)(ms % 1000) * 1000000}, NULL); }

typedef struct {
  int ours, id;
  int program; /* kept open: macOS now and then drops what the last one that had it wrote */
  size_t n;
  char text[65536];
} session;
static int open_terminal(int *ours, int *program) {
  char *name;
  struct winsize size = {24, 80, 0, 0};
  *ours = -1;
  for (int i = 0; i < 10 && *ours < 0; i++) *ours = posix_openpt(O_RDWR | O_NOCTTY); /* macOS may ask for another try */
  if (*ours < 0 || grantpt(*ours) || unlockpt(*ours) || !(name = ptsname(*ours)) || (*program = open(name, O_RDWR | O_NOCTTY)) < 0) return 0;
  fcntl(*ours, F_SETFD, FD_CLOEXEC);
  fcntl(*program, F_SETFD, FD_CLOEXEC);
  return !ioctl(*program, TIOCSWINSZ, &size); /* macOS takes it only once the other side is open */
}
/* Runs "sh -c script" in a terminal. more is further JSON fields. */
static ext_pledge_status start(session *s, const char *script, const char *more) {
  char in[16384], *out = NULL;
  int program = -1;
  memset(s, 0, sizeof *s);
  CHECK(open_terminal(&s->ours, &program), "open a terminal: %s", strerror(errno));
  snprintf(in, sizeof in, "{\"executable\":\"/bin/sh\",\"arguments\":[\"-c\",\"%s\"],\"environment\":[\"PATH=/usr/bin:/bin\",\"SELF=%s\"],\"terminal\":%d%s}", script, self, program, more);
  ext_pledge_status status = call(graph, "process_start", in, &out);
  s->program = program;
  if (status) close(s->ours), close(program);
  else s->id = atoi(out);
  ext_pledge_free(out);
  return status;
}
/* Reads until want has appeared, or the terminal ends. */
static int until(session *s, const char *want) {
  for (int i = 0; i < 1000; i++) {
    if (strstr(s->text, want)) return 1;
    struct pollfd p = {s->ours, POLLIN, 0};
    if (poll(&p, 1, 10) < 1) continue;
    char some[4096];
    ssize_t got = read(s->ours, some, sizeof some);
    if (got <= 0 || (size_t)got >= sizeof s->text - s->n) return 0;
    memcpy(s->text + s->n, some, (size_t)got);
    s->n += (size_t)got;
    s->text[s->n] = 0;
  }
  return 0;
}
static void type(session *s, const char *keys) { CHECK(write(s->ours, keys, strlen(keys)) == (ssize_t)strlen(keys), "type"); }
static int exit_of(const session *s) {
  char in[64], *out;
  int code = -1;
  snprintf(in, sizeof in, "{\"id\":%d}", s->id);
  for (int i = 0; i < 1000 && code < 0; i++) {
    if (call(graph, "process_poll", in, &out)) return -2;
    code = atoi(strstr(out, "\"exit\":") + 7);
    ext_pledge_free(out);
    if (code < 0) pause_ms(10);
  }
  return code;
}
static void end(session *s) {
  char in[64], *out;
  snprintf(in, sizeof in, "{\"id\":%d}", s->id);
  CHECK(!call(graph, "process_close", in, &out), "process_close");
  ext_pledge_free(out);
  close(s->ours), close(s->program);
}
static int gone(pid_t pid) { /* init takes a moment to reap it */
  for (int i = 0; i < 300; i++) {
    if (kill(pid, 0) && errno == ESRCH) return 1;
    pause_ms(10);
  }
  return 0;
}

static session s;
static void a_terminal(void) {
  CHECK(!start(&s, "test -t 0 && test -t 1 && test -t 2 && stty size && tty && : < /dev/tty && echo mine; exit 7", ""), "start");
  CHECK(until(&s, "mine") && strstr(s.text, "24 80"), "a terminal of 24 by 80 that is its own: \"%s\"", s.text);
  CHECK(exit_of(&s) == 7, "exit code");
  end(&s);

  CHECK(!start(&s, "pwd; exit 0", ",\"directory\":\"/usr\""), "start in a directory");
  CHECK(until(&s, "/usr\r\n"), "directory: \"%s\"", s.text);
  end(&s);

  CHECK(!start(&s, "read line; echo got:$line", ""), "start");
  type(&s, "hello\n");
  CHECK(until(&s, "got:hello"), "what was typed: \"%s\"", s.text);
  end(&s);

  /* The interrupt key reaches the program and not this one. */
  CHECK(!start(&s, "trap 'echo interrupted; exit 3' INT; echo ready; while :; do sleep 1; done", ""), "start");
  CHECK(until(&s, "ready"), "ready");
  type(&s, "\003");
  CHECK(until(&s, "interrupted") && exit_of(&s) == 3, "the interrupt key: \"%s\"", s.text);
  end(&s);

  CHECK(!start(&s, "trap 'stty size; exit 0' WINCH; echo ready; while :; do sleep 0.1; done", ""), "start");
  CHECK(until(&s, "ready"), "ready");
  struct winsize size = {40, 120, 0, 0};
  CHECK(!ioctl(s.ours, TIOCSWINSZ, &size) && until(&s, "40 120"), "a new size: \"%s\"", s.text);
  end(&s);
}

/* One started in the background, one that ignores the hangup, one in a session of its own below a parent
 * that lives, and one of those again after the shell itself is over. */
static void ends_everything(void) {
  for (int over = 0; over < 2; over++) {
    char script[512];
    int pids[4] = {0};
    snprintf(script, sizeof script, "set -m; sleep 1000 & a=$!; (trap '' HUP; exec sleep 1000) & b=$!; \\\"$SELF\\\" apart & read c; echo pids $$ $a $b $c.; %s", over ? "exit 0" : "wait");
    CHECK(!start(&s, script, ""), "start");
    CHECK(until(&s, "apart "), "a program in a session of its own: \"%s\"", s.text);
    char *at = strstr(s.text, "apart "), number[32];
    snprintf(number, sizeof number, "%d\n", at ? atoi(at + 6) : 0);
    type(&s, number);
    CHECK(until(&s, ".\r\n") && (at = strstr(s.text, "pids ")) && sscanf(at, "pids %d %d %d %d.", pids, pids + 1, pids + 2, pids + 3) == 4, "pids: \"%s\"", s.text);
    if (over) CHECK(exit_of(&s) == 0, "the shell is over");
    for (int i = over; i < 4; i++) CHECK(pids[i] > 1 && !kill(pids[i], 0), "program %d runs before it ends", i);
    end(&s);
    for (int i = 0; i < 4; i++) CHECK(pids[i] > 1 && gone(pids[i]), "program %d (%d) outlives its terminal", i, pids[i]);
  }
}

static int can_confine(void) {
  char *out;
  CHECK(!call(0, "sandbox_drivers", "{}", &out), "sandbox_drivers");
  int yes = out && strstr(out, "\"filesystem\":{\"enforced\":true");
  ext_pledge_free(out);
  return yes;
}
static void confined(void) {
  const char *grant = ",\"sandbox\":{\"runner\":[\"lifecycle.fresh\"],\"accept\":[\"lifecycle.fresh\"],\"grant\":{\"filesystem\":[{\"path\":\"/bin\",\"access\":[\"read\",\"execute\"]},"
                      "{\"path\":\"/usr\",\"access\":[\"read\",\"execute\"]},{\"path\":\"/private/var/select\",\"access\":[\"read\"]}],\"process\":{\"children\":true},\"lifecycle\":{\"mode\":\"fresh\"}}}";
  ext_pledge_status status = start(&s, "stty size && stty -echo && : < /dev/tty && echo mine; cat /etc/passwd || echo confined", grant);
  if (status == EXT_PLEDGE_UNSUPPORTED && !getenv("EXT_TEST_CONFINE")) {
    printf("terminal: this machine cannot confine\n");
    return;
  }
  CHECK(!status, "start confined: %s", name_of(status));
  if (status) return;
  CHECK(until(&s, "confined\r\n") && strstr(s.text, "24 80") && strstr(s.text, "mine"), "a confined terminal: \"%s\"", s.text);
  end(&s);
  CHECK(!start(&s, "trap 'echo interrupted; exit 3' INT; sleep 1000 & echo pid $!.; while :; do sleep 1; done", grant), "start");
  CHECK(until(&s, ".\r\n"), "ready: \"%s\"", s.text);
  pid_t pid = atoi(strstr(s.text, "pid ") ? strstr(s.text, "pid ") + 4 : "0");
  type(&s, "\003");
  CHECK(until(&s, "interrupted") && exit_of(&s) == 3, "the interrupt key, confined: \"%s\"", s.text);
  end(&s);
  CHECK(pid > 1 && gone(pid), "a confined program outlives its terminal");
}

static void refused(void) {
  int null = open("/dev/null", O_RDWR), ours, program;
  CHECK(open_terminal(&ours, &program), "open a terminal");
  struct {
    const char *field;
    int fd;
  } bad[] = {{"\"terminal\":%d", 0}, {"\"terminal\":%d", -1}, {"\"terminal\":\"%d\"", program}, {"\"terminal\":%d", 1000000}, {"\"terminal\":%d", null}, {"\"terminal\":%d,\"standard\":[0,1,2]", program}};
  for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
    char field[64], in[512], *out;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
    snprintf(field, sizeof field, bad[i].field, bad[i].fd);
#pragma GCC diagnostic pop
    snprintf(in, sizeof in, "{\"executable\":\"/bin/sh\",\"arguments\":[\"-c\",\"exit 0\"],\"environment\":[],%s}", field);
    ext_pledge_status status = call(graph, "process_start", in, &out);
    CHECK(status == EXT_PLEDGE_INVALID, "%s: %s", field, name_of(status));
    ext_pledge_free(out);
  }
  close(null), close(ours), close(program);
}

/* A program that leaves the terminal's session but not its parent. */
static _Noreturn void apart(void) {
  pid_t child = fork();
  if (!child) {
    signal(SIGHUP, SIG_IGN);
    setsid();
    printf("apart %d\n", (int)getpid());
    fflush(stdout);
    for (;;) pause();
  }
  signal(SIGHUP, SIG_IGN);
  for (;;) pause();
}

int main(int argc, char **argv) {
  if (argc > 1 && !strcmp(argv[1], "apart")) apart();
  CHECK(realpath(argv[0], self) != NULL, "this program");
  signal(SIGINT, SIG_IGN), signal(SIGQUIT, SIG_IGN), signal(SIGHUP, SIG_IGN); /* a host may; its terminals hear their keys still */
  const char *config = "{\"object\":\"execution_graph\",\"mode\":\"commands\"}";
  CHECK(!ext_pledge_open(config, strlen(config), &graph), "open a command graph");
  a_terminal();
  ends_everything();
  if (can_confine()) confined();
  refused();
  CHECK(!ext_pledge_close(graph), "close");
  if (!failures) printf("terminal: passed\n");
  return failures != 0;
}

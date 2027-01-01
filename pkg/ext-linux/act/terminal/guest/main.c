/* Serves ext.system.terminal/v1 (tests/fixtures/system/terminal/v1): every stream of ext.stream/v2 is a
 * program in a terminal. */
#define _GNU_SOURCE
#include "ext_pledge_stream.h"
#include "ext_terminal.h"
#include "guest_io.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define CHUNK 65536
#define GRACE_MS 2000 /* between a hangup and the end of what ignores it */

static ext_pledge_event_streams *streams;
static const struct guest served;

static int64_t now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
/* Whether object has no field but those named. */
static bool only(yyjson_val *object, const char *const *names) {
  size_t i, n;
  yyjson_val *key, *value;
  if (!yyjson_is_obj(object)) return false;
  yyjson_obj_foreach(object, i, n, key, value) {
    const char *const *name = names;
    while (*name && !yyjson_equals_str(key, *name)) name++;
    if (!*name) return false;
  }
  return true;
}
static bool is_text(yyjson_val *value, size_t least, size_t most) {
  size_t n = yyjson_get_len(value);
  return yyjson_is_str(value) && n >= least && n <= most && strlen(yyjson_get_str(value)) == n;
}
static bool read_size(yyjson_val *size, uint16_t *columns, uint16_t *rows) {
  static const char *const names[] = {"columns", "rows", NULL};
  yyjson_val *c = yyjson_obj_get(size, "columns"), *r = yyjson_obj_get(size, "rows");
  if (!only(size, names) || !yyjson_is_uint(c) || !yyjson_is_uint(r) || yyjson_get_uint(c) - 1 >= 1000 || yyjson_get_uint(r) - 1 >= 1000) return false;
  *columns = (uint16_t)yyjson_get_uint(c);
  *rows = (uint16_t)yyjson_get_uint(r);
  return true;
}

/* One session: a thread reads the terminal, another what the host sends. */
struct session {
  ext_terminal *terminal;
  ext_pledge_event_stream *stream;
  atomic_bool stopping, over, bad_input;
};

static bool emit(struct session *s, yyjson_mut_doc *doc) {
  size_t size;
  char *text = yyjson_mut_write(doc, 0, &size);
  ext_pledge_status status = text ? ext_pledge_event_stream_write(s->stream, (const uint8_t *)text, size, EXT_PLEDGE_EVENT_WAIT_FOREVER) : EXT_PLEDGE_NOMEM;
  free(text);
  yyjson_mut_doc_free(doc);
  return !status;
}
static yyjson_mut_doc *item(yyjson_mut_val **root) {
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  *root = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, *root);
  return doc;
}
static bool emit_started(struct session *s) {
  yyjson_mut_val *root, *started;
  yyjson_mut_doc *doc = item(&root);
  const char *boundary = ext_terminal_boundary(s->terminal);
  started = yyjson_mut_obj_add_obj(doc, root, "started");
  yyjson_mut_obj_add_uint(doc, started, "pid", ext_terminal_process_id(s->terminal));
  yyjson_mut_obj_add_val(doc, started, "boundary", yyjson_mut_raw(doc, boundary));
  return emit(s, doc);
}
static bool emit_output(struct session *s, const uint8_t *data, size_t size) {
  yyjson_mut_val *root;
  yyjson_mut_doc *doc = item(&root);
  add_bytes(doc, root, "output", data, size);
  return emit(s, doc);
}
static bool emit_exit(struct session *s, int code) {
  yyjson_mut_val *root, *over;
  yyjson_mut_doc *doc = item(&root);
  over = yyjson_mut_obj_add_obj(doc, root, "exit");
  if (code >= 0) yyjson_mut_obj_add_int(doc, over, "code", code);
  return emit(s, doc);
}

/* NULL for what is not base64 of at most CHUNK bytes. */
static uint8_t *from_base64(const char *text, size_t length, size_t *size) {
  uint8_t *out = malloc(length / 4 * 3 + 1);
  uint32_t bits = 0;
  size_t n = 0, pad = length && text[length - 1] == '=' ? length > 1 && text[length - 2] == '=' ? 2 : 1 : 0;
  bool ok = out && length % 4 == 0;
  for (size_t i = 0; ok && i < length; i++) {
    unsigned char c = (unsigned char)text[i];
    uint32_t v = c >= 'A' && c <= 'Z' ? c - 'A' + 0u : c >= 'a' && c <= 'z' ? c - 'a' + 26u : c >= '0' && c <= '9' ? c - '0' + 52u : c == '+' ? 62 : c == '/' ? 63 : 64;
    if (i >= length - pad) v = 0;
    ok = v < 64;
    bits = bits << 6 | v;
    if (i % 4 != 3) continue;
    out[n++] = (uint8_t)(bits >> 16), out[n++] = (uint8_t)(bits >> 8), out[n++] = (uint8_t)bits;
  }
  *size = n - (ok ? pad : 0);
  if (ok && *size <= CHUNK) return out;
  free(out);
  return NULL;
}
static bool take(struct session *s, yyjson_val *input) {
  static const char *const names[] = {"write", "resize", NULL};
  yyjson_val *typed = yyjson_obj_get(input, "write"), *resize = yyjson_obj_get(input, "resize");
  uint16_t columns, rows;
  size_t size;
  if (!only(input, names) || yyjson_obj_size(input) != 1) return false;
  if (resize) return read_size(resize, &columns, &rows) && (ext_terminal_resize(s->terminal, columns, rows), true);
  uint8_t *data = yyjson_is_str(typed) ? from_base64(yyjson_get_str(typed), yyjson_get_len(typed), &size) : NULL;
  if (!data) return false;
  for (size_t done = 0; done < size && !s->over;) { /* a program that does not read keeps what is typed waiting */
    ptrdiff_t n = ext_terminal_write(s->terminal, data + done, size - done, 100);
    if (n < 0) break;
    done += (size_t)n;
  }
  free(data);
  return true;
}
static void *take_input(void *user) {
  struct session *s = user;
  while (!s->over) {
    ext_pledge_buffer value = {0};
    ext_pledge_status status = ext_pledge_event_stream_input(s->stream, 50, &value);
    if (status == EXT_PLEDGE_TIMEOUT) continue;
    if (status) break;
    yyjson_doc *doc = yyjson_read((const char *)value.data, value.len, 0);
    bool ok = take(s, yyjson_doc_get_root(doc));
    yyjson_doc_free(doc);
    ext_pledge_buffer_free(&value);
    if (!ok) {
      s->bad_input = true;
      break;
    }
  }
  return NULL;
}

static void *run(void *user) {
  struct session *s = user;
  uint8_t *data = malloc(CHUNK);
  pthread_t input;
  int code = -1;
  int64_t hung_up = 0;
  bool takes = data && !pthread_create(&input, NULL, take_input, s), open = takes && emit_started(s);
  while (open && !s->bad_input && (code = ext_terminal_exit_code(s->terminal)) < 0) {
    if (s->stopping && !hung_up) {
      ext_terminal_hang_up(s->terminal);
      hung_up = now_ms();
    }
    if (hung_up && now_ms() - hung_up > GRACE_MS) break;
    ptrdiff_t n = ext_terminal_read(s->terminal, data, CHUNK, hung_up ? 20 : 100);
    if (n > 0) open = emit_output(s, data, (size_t)n);
    if (n < 0) nanosleep(&(struct timespec){0, 5000000}, NULL); /* it closed its terminal, and may go on */
  }
  ext_terminal_end(s->terminal);
  for (ptrdiff_t n; open && (n = ext_terminal_read(s->terminal, data, CHUNK, 1000)) > 0;) open = emit_output(s, data, (size_t)n);
  s->over = true;
  if (takes) pthread_join(input, NULL);
  if (open) emit_exit(s, code);
  free(data);
  ext_terminal_free(s->terminal);
  s->terminal = NULL;
  const char *failed = s->bad_input ? "invalid" : !takes ? "io" : NULL;
  ext_pledge_event_stream_finish(s->stream, failed, failed ? s->bad_input ? "the input is not one" : "the session could not be served" : NULL);
  return NULL;
}

static void stop(void *user, void *work) {
  (void)user;
  ((struct session *)work)->stopping = true;
}
static void release(void *user, void *work) {
  (void)user;
  free(work);
}
static void ready(void *user, const char *id) {
  char payload[80];
  (void)user;
  snprintf(payload, sizeof payload, "{\"id\":\"%s\"}", id);
  guest_signal(&served, payload);
}

/* Why an open was refused, for the call that asked. */
struct refusal {
  const char *code, *message;
};
/* process_start's fields from a stream's parameters. NULL when they are not valid. */
static char *launch_of(yyjson_val *p, uint16_t *columns, uint16_t *rows) {
  static const char *const names[] = {"argv", "environment", "directory", "size", "sandbox", NULL}, *const sandbox_names[] = {"grant", "accept", "driver", "secrets", NULL};
  yyjson_val *argv = yyjson_obj_get(p, "argv"), *environment = yyjson_obj_get(p, "environment"), *directory = yyjson_obj_get(p, "directory"),
             *sandbox = yyjson_obj_get(p, "sandbox"), *value;
  size_t i, n;
  if (!only(p, names) || !yyjson_is_arr(argv) || !yyjson_arr_size(argv) || yyjson_arr_size(argv) > 257 || !read_size(yyjson_obj_get(p, "size"), columns, rows) ||
      (environment && (!yyjson_is_arr(environment) || yyjson_arr_size(environment) > 255)) || (directory && !is_text(directory, 1, 4096)) ||
      (sandbox && (!only(sandbox, sandbox_names) || !yyjson_is_obj(yyjson_obj_get(sandbox, "grant")))) || !is_text(yyjson_arr_get_first(argv), 1, 4096) || *yyjson_get_str(yyjson_arr_get_first(argv)) != '/')
    return NULL;
  yyjson_mut_val *root, *arguments, *variables;
  yyjson_mut_doc *doc = item(&root);
  bool ok = true, term = false;
  arguments = yyjson_mut_arr(doc);
  yyjson_arr_foreach(argv, i, n, value) {
    ok = ok && is_text(value, 0, 4096);
    if (!i) yyjson_mut_obj_add_val(doc, root, "executable", yyjson_val_mut_copy(doc, value));
    else yyjson_mut_arr_append(arguments, yyjson_val_mut_copy(doc, value));
  }
  yyjson_mut_obj_add_val(doc, root, "arguments", arguments);
  variables = yyjson_mut_obj_add_arr(doc, root, "environment");
  if (environment) yyjson_arr_foreach(environment, i, n, value) {
    ok = ok && is_text(value, 2, 8192) && *yyjson_get_str(value) != '=' && strchr(yyjson_get_str(value), '=');
    term = term || (ok && !strncmp(yyjson_get_str(value), "TERM=", 5));
    yyjson_mut_arr_append(variables, yyjson_val_mut_copy(doc, value));
  }
  if (!term) yyjson_mut_arr_add_str(doc, variables, "TERM=xterm-256color");
  if (directory) yyjson_mut_obj_add_val(doc, root, "directory", yyjson_val_mut_copy(doc, directory));
  if (sandbox) yyjson_mut_obj_add_val(doc, root, "sandbox", yyjson_val_mut_copy(doc, sandbox));
  char *text = ok ? yyjson_mut_write(doc, 0, NULL) : NULL;
  yyjson_mut_doc_free(doc);
  return text;
}
static ext_pledge_status open_session(void *user, const ext_pledge_call_options *call, const uint8_t *parameters, size_t size, ext_pledge_event_stream *stream, void **work) {
  struct refusal *why = call->value;
  (void)user;
  yyjson_doc *doc = yyjson_read((const char *)parameters, size, 0);
  yyjson_val *p = yyjson_doc_get_root(doc);
  uint16_t columns, rows;
  struct stat program;
  ext_pledge_status status = EXT_PLEDGE_OK;
  struct session *s = calloc(1, sizeof *s);
  char *launch = launch_of(p, &columns, &rows);
  pthread_t thread;
  if (!s) *why = (struct refusal){"io", "out of memory"};
  else if (!launch) *why = (struct refusal){"invalid", "the parameters are not valid"};
  else if (stat(yyjson_get_str(yyjson_arr_get_first(yyjson_obj_get(p, "argv"))), &program)) *why = (struct refusal){"not_found", "there is no such program"};
  else if ((status = ext_terminal_start(launch, columns, rows, &s->terminal)))
    *why = status == EXT_PLEDGE_INVALID       ? (struct refusal){"invalid", "the program cannot be started so"}
           : status == EXT_PLEDGE_DENIED      ? (struct refusal){"denied", "the grant does not let the program run"}
           : status == EXT_PLEDGE_UNSUPPORTED ? (struct refusal){"unsupported", "this machine does not enforce what the grant asks"}
                                              : (struct refusal){"io", "the program did not start"};
  else {
    s->stream = stream;
    if (pthread_create(&thread, NULL, run, s)) *why = (struct refusal){"io", "the session could not be served"};
    else pthread_detach(thread);
  }
  free(launch);
  yyjson_doc_free(doc);
  if (why->code) {
    if (s) ext_terminal_free(s->terminal);
    free(s);
    return EXT_PLEDGE_IO;
  }
  *work = s;
  return EXT_PLEDGE_OK;
}

static ext_pledge_status describe(struct sink *sink, yyjson_val *request) {
  char *drivers = NULL;
  size_t size = 0;
  if (!yyjson_is_obj(request) || yyjson_obj_size(request)) return refuse(sink, "invalid", "describe takes nothing");
  bool confines = !ext_pledge_call(0, "sandbox_drivers", "{}", 2, &drivers, &size) && strstr(drivers, "\"filesystem\":{\"enforced\":true");
  ext_pledge_free(drivers);
  const char *answer = confines ? "{\"driver\":\"pty\",\"confines\":true}" : "{\"driver\":\"pty\",\"confines\":false}";
  return reply(sink, false, answer, strlen(answer));
}
static ext_pledge_status handle(void *user, void *call_user, const uint8_t *request, size_t length, uint32_t remaining, ext_pledge_guest_emit emit_answer, void *to) {
  struct sink sink = {emit_answer, to};
  (void)user, (void)call_user;
  yyjson_doc *doc = yyjson_read((const char *)request, length, 0);
  yyjson_val *root = yyjson_doc_get_root(doc), *payload = yyjson_obj_get(root, "payload");
  const char *operation = yyjson_get_str(yyjson_obj_get(root, "operation"));
  ext_pledge_status status;
  if (!strcmp(operation, "describe")) status = describe(&sink, payload);
  else {
    struct refusal why = {0};
    ext_pledge_call_options options = {.struct_size = sizeof options, .timeout_ms = remaining ? remaining : 1, .value = &why};
    ext_pledge_buffer out = {0};
    size_t size = 0;
    char *asked = yyjson_val_write(payload, 0, &size);
    status = asked ? ext_pledge_event_streams_call(streams, (const uint8_t *)"host", 4, operation, (const uint8_t *)asked, size, &options, &out) : EXT_PLEDGE_INVALID;
    const char *code = why.code ? why.code : status ? ext_pledge_event_stream_error(status) : NULL;
    if (!status) status = reply(&sink, false, (const char *)out.data, out.len);
    else if (code) status = refuse(&sink, code, why.code ? why.message : "the stream request was refused");
    ext_pledge_buffer_free(&out);
    free(asked);
  }
  yyjson_doc_free(doc);
  return status;
}

static const struct guest_contract contracts[] = {
    {"ext.system.terminal", "?describe", "v1", 0},
    {"ext.stream", "open read send stop close", "v2", 1},
};
static const struct guest_contract signal_ready = {"ext.stream.signal", "ready", "v2", 1};
static const struct guest served = {"system.terminal.linux", "1.0.0", contracts, 2, 30000, handle, &signal_ready};

int main(int argc, char **argv) {
  if (argc == 2 && !strcmp(argv[1], "licenses")) return fputs(guest_licenses, stdout) < 0;
  if (argc > 2 || (argc == 2 && strcmp(argv[1], "run"))) {
    fprintf(stderr, "usage: terminal-linux [run|licenses]\n");
    return 2;
  }
  ext_pledge_event_stream_options options = {.struct_size = sizeof options, .capacity = 64, .open = open_session, .stop = stop, .release = release, .ready = ready};
  if (ext_pledge_event_streams_create(&options, &streams)) return 1;
  int failed = guest_serve(&served);
  /* Every program ends with the guest. */
  ext_pledge_event_streams_close(streams);
  for (int i = 0; i < 500 && ext_pledge_event_streams_destroy(streams) == EXT_PLEDGE_DRAINING; i++) nanosleep(&(struct timespec){0, 10000000}, NULL);
  return failed;
}

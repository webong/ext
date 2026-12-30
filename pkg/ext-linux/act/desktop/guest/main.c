/* system.desktop.linux: serves ext.system.surface.desktop/v1 over Ext's compositor, with
 * ext.system.surface.session/v1 for the windows and ext.system.media/v1 for a viewer. */
#define _GNU_SOURCE
#include "guest.h"

#include "ext_pledge_author.h"
#include "ext_pledge_surface.h"
#include "sha256.h"

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <linux/vm_sockets.h>
#include <unistd.h>

#define MAX_DESKTOPS 8
#define PLUGIN_ID "system.desktop.linux"
#define VERSION "1.0.0"

struct slot {
  uint64_t prefix; /* 0 when free */
  pid_t pid;       /* 0 once the desktop ended on its own */
  int fd, width, height;
  double scale;
};
static struct slot slots[MAX_DESKTOPS];
static bool from_vm_host; /* the caller is the host of the VM this runs in */

struct sink {
  ext_pledge_guest_emit emit;
  void *to;
};
static ext_pledge_status reply(struct sink *sink, uint32_t kind, const char *body, size_t size) {
  return sink->emit(sink->to, kind == REPLY_ERROR ? EXT_PLEDGE_GUEST_PUBLIC_ERROR : EXT_PLEDGE_GUEST_PAYLOAD, (const uint8_t *)body, size);
}
static ext_pledge_status refuse(struct sink *sink, const char *code, const char *message) {
  char *body = error_json(code, message);
  ext_pledge_status status = body ? reply(sink, REPLY_ERROR, body, strlen(body)) : EXT_PLEDGE_NOMEM;
  free(body);
  return status;
}
static ext_pledge_status reply_doc(struct sink *sink, yyjson_mut_doc *doc) {
  size_t size;
  char *body = yyjson_mut_write(doc, 0, &size);
  ext_pledge_status status = body ? reply(sink, REPLY_PAYLOAD, body, size) : EXT_PLEDGE_NOMEM;
  free(body);
  yyjson_mut_doc_free(doc);
  return status;
}

/* Collects every child that ended. A desktop's PID is forgotten here and nowhere else, so none is
 * used after the system may have given it to another process. */
static void collect(void) {
  for (pid_t pid; (pid = waitpid(-1, NULL, WNOHANG)) > 0;)
    for (size_t i = 0; i < MAX_DESKTOPS; i++) if (slots[i].pid == pid) slots[i].pid = 0;
}

/* Ends a desktop's process, if it has not ended, and all that it left behind. */
static bool reap(struct slot *slot) {
  pid_t keep[MAX_DESKTOPS];
  size_t count = 0;
  if (slot->fd >= 0) close(slot->fd);
  slot->fd = -1;
  collect();
  if (slot->pid) {
    kill(slot->pid, SIGKILL);
    while (waitpid(slot->pid, NULL, 0) < 0 && errno == EINTR) {}
  }
  slot->pid = 0;
  for (size_t i = 0; i < MAX_DESKTOPS; i++) if (slots[i].pid) keep[count++] = slots[i].pid;
  bool stopped = ext_desktop_stop_orphans(keep, count) == EXT_DESKTOP_OK;
  collect();
  return stopped;
}

/* The answer of a desktop's process, or false when it did not come in time or the process ended. */
static bool receive(struct slot *slot, uint32_t remaining, uint32_t *kind, char **body, uint32_t *size, bool *late) {
  struct pollfd on = {.fd = slot->fd, .events = POLLIN};
  int ready;
  do ready = poll(&on, 1, (int)remaining);
  while (ready < 0 && errno == EINTR);
  *late = ready == 0;
  return ready > 0 && frame_read(slot->fd, kind, body, size);
}

/* Where every desktop of this user mounts its own runtime directory, which only its namespace sees.
 * It stays empty and is never removed, so a guest that is killed leaves nothing of its own. */
static bool mount_point(char out[48]) {
  struct stat info;
  snprintf(out, 48, "/tmp/ext-desktop-%u", (unsigned)getuid());
  if (mkdir(out, 0700) && errno != EEXIST) return false;
  return !lstat(out, &info) && S_ISDIR(info.st_mode) && info.st_uid == getuid();
}

static ext_pledge_status create(struct sink *sink, yyjson_val *payload, uint32_t remaining) {
  struct slot *slot = NULL;
  for (size_t i = 0; i < MAX_DESKTOPS && !slot; i++) if (!slots[i].prefix) slot = &slots[i];
  int width = (int)yyjson_get_int(yyjson_obj_get(payload, "width")), height = (int)yyjson_get_int(yyjson_obj_get(payload, "height"));
  double scale = yyjson_get_num(yyjson_obj_get(payload, "scale"));
  if (!slot) return refuse(sink, "limit", "too many desktops");
  if (width * scale * height * scale > MAX_FRAME_PIXELS) return refuse(sink, "limit", "the desktop has too many pixels");
  *slot = (struct slot){.fd = -1, .width = width, .height = height, .scale = scale};

  uint64_t prefix = 0;
  int pair[2] = {-1, -1};
  char runtime_dir[48];
  if (!mount_point(runtime_dir)) return refuse(sink, "unavailable", "no directory for the desktop");
  if (getrandom(&prefix, sizeof prefix, 0) != sizeof prefix || !prefix || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) ||
      (slot->pid = fork()) < 0) {
    if (pair[0] >= 0) close(pair[0]), close(pair[1]);
    slot->pid = 0;
    reap(slot);
    return refuse(sink, "unavailable", "no process for the desktop");
  }
  if (!slot->pid) {
    /* Its own session, so that the host ending the guest's group leaves it to stop its programs. */
    setsid();
    close(pair[0]);
    for (size_t i = 0; i < MAX_DESKTOPS; i++) if (slots[i].fd >= 0 && slots[i].prefix) close(slots[i].fd);
    if (!freopen("/dev/null", "r", stdin) || !freopen("/dev/null", "w", stdout)) _exit(1);
    desktop_serve(pair[1], prefix, runtime_dir, width, height, scale);
    _exit(0);
  }
  close(pair[1]);
  slot->fd = pair[0];

  int64_t asked = yyjson_get_sint(yyjson_obj_get(payload, "timeout_ms"));
  uint32_t kind, size;
  char *body;
  bool late;
  if (!receive(slot, asked < remaining ? (uint32_t)asked : remaining, &kind, &body, &size, &late)) {
    reap(slot);
    return refuse(sink, late ? "timeout" : "unavailable", "the desktop did not start");
  }
  if (kind == REPLY_ERROR) {
    reap(slot);
    ext_pledge_status status = reply(sink, kind, body, size);
    free(body);
    return status;
  }
  free(body);
  slot->prefix = prefix;
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *out = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, out);
  add_handle(doc, out, "desktop", prefix, HANDLE_DESKTOP, 1);
  add_displays(doc, out, width, height, scale);
  yyjson_mut_obj_add_str(doc, out, "boundary", "confined");
  add_features(doc, out);
  return reply_doc(sink, doc);
}

static ext_pledge_status destroy(struct sink *sink, struct slot *slot, uint32_t remaining) {
  uint32_t kind = REPLY_PAYLOAD, size = 0, grace = remaining / 2 < 2000 ? remaining / 2 : 2000;
  char *body = NULL;
  bool late, stopped = true;
  /* Without an answer the process is gone or stuck, and reap ends what is left. */
  if (slot->pid && frame_write(slot->fd, grace, "", 0) && receive(slot, remaining, &kind, &body, &size, &late)) stopped = kind == REPLY_PAYLOAD;
  free(body);
  stopped = reap(slot) && stopped;
  *slot = (struct slot){.fd = -1};
  return stopped ? reply(sink, REPLY_PAYLOAD, "{}", 2) : refuse(sink, "unavailable", "a program of the desktop could not be stopped");
}

/* What describe says of a desktop that ended on its own. */
static ext_pledge_status describe_ended(struct sink *sink, const struct slot *slot) {
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *out = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, out);
  add_displays(doc, out, slot->width, slot->height, slot->scale);
  add_features(doc, out);
  yyjson_mut_obj_add_str(doc, out, "state", "ended");
  return reply_doc(sink, doc);
}

/* Passes a call to the desktop's process and its answer back. */
static ext_pledge_status forward(struct sink *sink, struct slot *slot, const uint8_t *request, size_t length, uint32_t remaining, bool describe) {
  uint32_t kind, size;
  char *body;
  bool late = false;
  if (slot->pid && frame_write(slot->fd, remaining, request, (uint32_t)length) && receive(slot, remaining, &kind, &body, &size, &late)) {
    ext_pledge_status status = reply(sink, kind, body, size);
    free(body);
    return status;
  }
  /* A late answer would be taken for the next call's, so a desktop that missed its deadline ends. */
  if (slot->fd >= 0) reap(slot);
  if (late) return refuse(sink, "timeout", "the desktop did not answer and was ended");
  return describe ? describe_ended(sink, slot) : refuse(sink, "unavailable", "the desktop ended");
}

static ext_pledge_status endpoints(struct sink *sink) {
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *out = yyjson_mut_obj(doc), *list = yyjson_mut_obj_add_arr(doc, out, "endpoints");
  yyjson_mut_doc_set_root(doc, out);
  for (size_t i = 0; i < MAX_DESKTOPS; i++) {
    if (!slots[i].pid) continue;
    yyjson_mut_val *endpoint = yyjson_mut_arr_add_obj(doc, list);
    add_handle(doc, endpoint, "id", slots[i].prefix, HANDLE_DESKTOP, 1);
    yyjson_mut_obj_add_str(doc, endpoint, "name", "Desktop");
    yyjson_mut_arr_add_str(doc, yyjson_mut_obj_add_arr(doc, endpoint, "kinds"), "video");
    yyjson_mut_arr_add_str(doc, yyjson_mut_obj_add_arr(doc, endpoint, "formats"), "jpeg");
  }
  yyjson_mut_obj_add_int(doc, out, "maxSampleBytes", MEDIA_SAMPLE_BYTES);
  yyjson_mut_obj_add_int(doc, out, "maxDurationMs", MEDIA_DURATION_MS);
  yyjson_mut_obj_add_int(doc, out, "idleTimeoutMs", MEDIA_IDLE_MS);
  return reply_doc(sink, doc);
}

/* A process belongs to one desktop, so the first that knows it answers. */
static ext_pledge_status discover(struct sink *sink, const uint8_t *request, size_t length, uint32_t remaining) {
  for (size_t i = 0; i < MAX_DESKTOPS; i++) {
    uint32_t kind, size;
    char *body;
    bool late;
    if (!slots[i].pid) continue;
    if (!frame_write(slots[i].fd, remaining, request, (uint32_t)length) || !receive(&slots[i], remaining, &kind, &body, &size, &late)) {
      reap(&slots[i]);
      continue;
    }
    bool found = kind == REPLY_ERROR || !strstr(body, "\"windows\":[]");
    ext_pledge_status status = found ? reply(sink, kind, body, size) : EXT_PLEDGE_OK;
    free(body);
    if (found) return status;
  }
  return reply(sink, REPLY_PAYLOAD, "{\"windows\":[]}", 14);
}

static ext_pledge_status dispatch(struct sink *sink, yyjson_val *root, const uint8_t *request, size_t length, uint32_t remaining) {
  const char *contract = yyjson_get_str(yyjson_obj_get(yyjson_obj_get(root, "contract"), "name")), *problem;
  const char *operation = yyjson_get_str(yyjson_obj_get(root, "operation"));
  yyjson_val *payload = yyjson_obj_get(root, "payload");
  if (!strncmp(operation, "ax-", 3)) return refuse(sink, "unsupported", "a desktop's windows have no Accessibility tree yet");
  char named[EXT_PLEDGE_SURFACE_HANDLE_SIZE];
  size_t size = 0;
  char *text = yyjson_val_write(payload, 0, &size);
  int code = ext_pledge_surface_check_request(contract, operation, text, size, from_vm_host ? EXT_PLEDGE_SURFACE_FROM_VM_HOST : 0, named, &problem);
  free(text);
  if (code) return refuse(sink, ext_pledge_surface_code_name(code), problem);
  if (!strcmp(operation, "attach") || !strcmp(operation, "detach"))
    return refuse(sink, "unsupported", "this provider only has desktops that it created");
  if (!strcmp(operation, "create")) return create(sink, payload, remaining);
  if (!strcmp(operation, "endpoints")) return endpoints(sink);
  if (!strcmp(operation, "discover")) return discover(sink, request, length, remaining);

  uint64_t prefix, id;
  unsigned kind;
  struct slot *slot = NULL;
  handle_read(named, &prefix, &kind, &id);
  for (size_t i = 0; i < MAX_DESKTOPS; i++) if (slots[i].prefix && slots[i].prefix == prefix) slot = &slots[i];
  bool on_desktop = !strcmp(contract, "ext.system.surface.desktop");
  if (!slot || (on_desktop && (kind != HANDLE_DESKTOP || id != 1))) return refuse(sink, "stale", "the handle names nothing that is open");
  if (on_desktop && !strcmp(operation, "destroy")) return destroy(sink, slot, remaining);

  collect(); /* the process may have ended since the last call */
  return forward(sink, slot, request, length, remaining, on_desktop && !strcmp(operation, "describe"));
}

static ext_pledge_status handle(void *user, void *call_user, const uint8_t *request, size_t length, uint32_t remaining,
                                ext_pledge_guest_emit emit, void *to) {
  struct sink sink = {emit, to};
  (void)user, (void)call_user;
  yyjson_doc *doc = yyjson_read((const char *)request, length, 0);
  if (!doc) return EXT_PLEDGE_INVALID;
  /* What is left after this process's own part. */
  ext_pledge_status status = dispatch(&sink, yyjson_doc_get_root(doc), request, length, remaining > 20 ? remaining - 10 : remaining);
  yyjson_doc_free(doc);
  return status;
}

static bool own_digest(char out[65]) {
  uint8_t block[65536], digest[32];
  ext_hash hash;
  FILE *file = fopen("/proc/self/exe", "rb");
  if (!file) return false;
  ext_hash_init(&hash);
  for (size_t n; (n = fread(block, 1, sizeof block, file)) > 0;) ext_hash_update(&hash, block, n);
  bool ok = !ferror(file);
  fclose(file);
  ext_hash_finish(&hash, digest);
  ext_hash_hex(digest, out);
  return ok;
}

static char *descriptor(void) {
  static const struct {
    const char *name, *operations; /* an observation has a ? before it */
  } contracts[] = {
      {"ext.system.surface.desktop", "create ?describe launch ?windows ?wait destroy"},
      {"ext.system.surface.session", "?discover ?bind ?describe ?capture input ?ax-observe ?ax-read ax-set ax-perform close"},
      {"ext.system.media", "?endpoints open ?read stop"},
  };
  char revision[65], names[128];
  if (!own_digest(revision)) return NULL;
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *root = yyjson_mut_obj(doc), *identity, *list;
  yyjson_mut_doc_set_root(doc, root);
  yyjson_mut_obj_add_str(doc, root, "apiVersion", "ext.io.pc/v1");
  identity = yyjson_mut_obj_add_obj(doc, root, "identity");
  yyjson_mut_obj_add_str(doc, identity, "id", PLUGIN_ID);
  yyjson_mut_obj_add_str(doc, identity, "revision", revision);
  yyjson_mut_obj_add_str(doc, identity, "version", VERSION);
  list = yyjson_mut_obj_add_arr(doc, root, "contracts");
  for (size_t i = 0; i < sizeof contracts / sizeof *contracts; i++) {
    yyjson_mut_val *contract = yyjson_mut_arr_add_obj(doc, list);
    yyjson_mut_obj_add_str(doc, contract, "name", contracts[i].name);
    yyjson_mut_obj_add_str(doc, contract, "version", "v1");
    yyjson_mut_val *operations = yyjson_mut_obj_add_arr(doc, contract, "operations");
    char *save = NULL;
    strcpy(names, contracts[i].operations);
    for (char *name = strtok_r(names, " ", &save); name; name = strtok_r(NULL, " ", &save)) {
      yyjson_mut_val *operation = yyjson_mut_arr_add_obj(doc, operations);
      yyjson_mut_obj_add_strcpy(doc, operation, "name", name + (*name == '?'));
      yyjson_mut_obj_add_str(doc, operation, "surface", *name == '?' ? "observation" : "action");
    }
  }
  char *text = yyjson_mut_write(doc, 0, NULL);
  yyjson_mut_doc_free(doc);
  return text;
}

static bool put_line(const char *data, size_t size) {
  return fwrite(data, 1, size, stdout) == size && putchar('\n') != EOF && !fflush(stdout);
}

/* Answers session.hello. Returns false when the line is another request. */
static bool hello(const char *line, size_t size, const char *described, bool *ok) {
  yyjson_doc *doc = yyjson_read(line, size, 0);
  yyjson_val *root = yyjson_doc_get_root(doc), *id = yyjson_obj_get(root, "id");
  bool is = yyjson_equals_str(yyjson_obj_get(root, "operation"), "session.hello") && yyjson_equals_str(id, "hello");
  if (is) {
    char *text;
    int n = asprintf(&text, "{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"hello\",\"payload\":%s}", described);
    *ok = n > 0 && put_line(text, (size_t)n);
    if (n > 0) free(text);
  }
  yyjson_doc_free(doc);
  return is;
}

/* Inside a VM: waits on a vsock port for the provider that booted it, and makes that connection this
 * process's standard streams. Programs in the VM can reach the port too, and only the host is let in. */
static bool take_host(const char *number) {
  char *end;
  unsigned long port = strtoul(number, &end, 10);
  struct sockaddr_vm address = {.svm_family = AF_VSOCK, .svm_cid = VMADDR_CID_ANY, .svm_port = (unsigned)port}, peer;
  int listener = socket(AF_VSOCK, SOCK_STREAM | SOCK_CLOEXEC, 0), connection = -1;
  if (*end || !port || port >= VMADDR_PORT_ANY || listener < 0 || bind(listener, (struct sockaddr *)&address, sizeof address) ||
      listen(listener, 1)) {
    fprintf(stderr, "desktop guest: cannot listen on vsock port %s: %s\n", number, strerror(errno));
    return false;
  }
  while (connection < 0) {
    socklen_t size = sizeof peer;
    connection = accept(listener, (struct sockaddr *)&peer, &size);
    if (connection >= 0 && peer.svm_cid != VMADDR_CID_HOST) close(connection), connection = -1;
    else if (connection < 0 && errno != EINTR && errno != ECONNABORTED) return false;
  }
  close(listener);
  bool ok = dup2(connection, 0) == 0 && dup2(connection, 1) == 1;
  close(connection);
  return ok;
}

int main(int argc, char **argv) {
  extern const char desktop_licenses[];
  if (argc == 2 && !strcmp(argv[1], "licenses")) return fputs(desktop_licenses, stdout) < 0;
  from_vm_host = argc == 3 && !strcmp(argv[1], "serve");
  if (!from_vm_host && (argc != 2 || strcmp(argv[1], "run"))) {
    fprintf(stderr, "usage: desktop-linux run|serve VSOCK_PORT|licenses\n");
    return 2;
  }
  if (from_vm_host && !take_host(argv[2])) return 1;
  for (size_t i = 0; i < MAX_DESKTOPS; i++) slots[i].fd = -1;
  /* A desktop's process that dies leaves its programs to this one, which stops them. */
  if (prctl(PR_SET_CHILD_SUBREAPER, 1)) return 1;
  char *described = descriptor(), *line = NULL;
  ext_pledge_guest_options options = {.abi_version = EXT_PLEDGE_HOST_ABI_VERSION, .struct_size = sizeof options,
                                      .descriptor = (const uint8_t *)described, .descriptor_len = described ? strlen(described) : 0,
                                      .max_call_ms = 600000, .handle = handle};
  ext_pledge_guest *guest;
  if (!described || ext_pledge_guest_create(&options, &guest) != EXT_PLEDGE_OK) {
    fprintf(stderr, "desktop guest: the descriptor is not valid\n");
    return 1;
  }
  size_t capacity = 0;
  ssize_t n;
  bool greeted = false, ok = true;
  while (ok && (n = getline(&line, &capacity, stdin)) > 0) {
    if (line[n - 1] != '\n' || n - 1 > (ssize_t)EXT_PLEDGE_HOST_MAX_FRAME) {
      ok = false;
      break;
    }
    if (!greeted) {
      greeted = hello(line, (size_t)n - 1, described, &ok);
      ok = ok && greeted;
      continue;
    }
    ext_pledge_buffer out = {0};
    ok = ext_pledge_guest_invoke(guest, (const uint8_t *)line, (size_t)n - 1, 600000, NULL, &out) == EXT_PLEDGE_OK &&
         out.len <= EXT_PLEDGE_HOST_MAX_FRAME && put_line((const char *)out.data, out.len);
    ext_pledge_buffer_free(&out);
  }
  /* Every desktop sees its stream end and stops at the same time. */
  for (size_t i = 0; i < MAX_DESKTOPS; i++) if (slots[i].fd >= 0) close(slots[i].fd), slots[i].fd = -1;
  for (int wait = 0; wait < 700; wait++) {
    bool left = false;
    collect();
    for (size_t i = 0; i < MAX_DESKTOPS; i++) left |= slots[i].pid != 0;
    if (!left) break;
    nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
  }
  for (size_t i = 0; i < MAX_DESKTOPS; i++) if (slots[i].prefix) reap(&slots[i]);
  ext_pledge_guest_destroy(guest);
  free(described);
  free(line);
  return ok ? 0 : 1;
}

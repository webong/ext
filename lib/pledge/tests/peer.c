/* Native peer lifetime through the described ABI, including direct ledger
 * forwarding. Usage: ext_peer_test <absolute ledger shared library> <absolute
 * empty ledger path>. Policy answers stay on this caller thread. */
#define _POSIX_C_SOURCE 200809L
#include "peer_io.h"
#include "progress.h"
#include "sync.h"
#include "wire.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef EXT_PEER_SUPPORTED
#ifdef _WIN32
#include <windows.h>
#include <aclapi.h>
#else
#include <unistd.h>
#endif

static int endpoint_exists(const char *endpoint) {
#ifdef _WIN32
  return WaitNamedPipeA(endpoint, 1) || GetLastError() != ERROR_FILE_NOT_FOUND;
#else
  return access(endpoint, F_OK) == 0;
#endif
}

#ifdef _WIN32
static void check_pipe_permissions(const char *endpoint) {
  HANDLE pipe = CreateFileA(endpoint, FILE_GENERIC_READ | FILE_WRITE_DATA, 0,
                            NULL, OPEN_EXISTING, SECURITY_SQOS_PRESENT |
                                SECURITY_IDENTIFICATION, NULL);
  assert(pipe != INVALID_HANDLE_VALUE);
  PSID owner = NULL;
  PACL acl = NULL;
  PSECURITY_DESCRIPTOR security = NULL;
  assert(GetSecurityInfo(pipe, SE_KERNEL_OBJECT,
                         OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
                         &owner, NULL, &acl, NULL, &security) == ERROR_SUCCESS);
  assert(owner && acl && acl->AceCount == 1);
  void *entry = NULL;
  assert(GetAce(acl, 0, &entry));
  ACCESS_ALLOWED_ACE *allow = entry;
  assert(allow->Header.AceType == ACCESS_ALLOWED_ACE_TYPE &&
         EqualSid(owner, &allow->SidStart));
  HANDLE token;
  assert(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token));
  struct {
    TOKEN_USER info;
    BYTE sid[SECURITY_MAX_SID_SIZE];
  } user;
  DWORD bytes = 0;
  assert(GetTokenInformation(token, TokenUser, &user, sizeof user, &bytes));
  assert(EqualSid(owner, user.info.User.Sid));
  CloseHandle(token);
  LocalFree(security);
  CloseHandle(pipe);
}
#endif
static const char *descriptor =
    "{\"apiVersion\":\"ext.io.pc/v1\",\"identity\":{\"id\":\"example/"
    "native\",\"revision\":\"fixture-1\"},\"contracts\":[{\"name\":\"example."
    "value\",\"version\":\"v1\",\"operations\":[{\"name\":\"read\"}]}]}";
static yyjson_doc *call(uint64_t h, const char *op, const char *json) {
  char *out = NULL;
  size_t n = 0;
  ext_pledge_status s = ext_pledge_call(h, op, json, strlen(json), &out, &n);
  if (s) {
    fprintf(stderr, "%s: %s\n", op, ext_pledge_code_name(s));
    abort();
  }
  yyjson_doc *d = ext_parse((uint8_t *)out, n);
  ext_pledge_free(out);
  assert(d);
  return d;
}
static void discard(uint64_t h, const char *op, const char *json) {
  yyjson_doc_free(call(h, op, json));
}
static uint64_t open_config(yyjson_mut_doc *d) {
  size_t n = 0;
  char *json = yyjson_mut_write(d, 0, &n);
  assert(json);
  uint64_t h = 0;
  ext_pledge_status s = ext_pledge_open(json, n, &h);
  free(json);
  yyjson_mut_doc_free(d);
  if (s) {
    fprintf(stderr, "open: %s\n", ext_pledge_code_name(s));
    abort();
  }
  return h;
}
static yyjson_mut_doc *config(const char *mode, const char *lib,
                              const char *path) {
  yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
  assert(d);
  yyjson_mut_val *o = yyjson_mut_obj(d);
  yyjson_mut_doc_set_root(d, o);
  yyjson_mut_obj_add_str(d, o, "object", "peer");
  yyjson_mut_obj_add_str(d, o, "mode", mode);
  yyjson_mut_obj_add_str(d, o, "ledger_library", lib);
  yyjson_mut_obj_add_str(d, o, "ledger_path", path);
  return d;
}
static void policy(uint64_t server) {
  yyjson_doc *events = call(server, "events", "{}");
  size_t i, n;
  yyjson_val *e;
  yyjson_arr_foreach(yyjson_doc_get_root(events), i, n, e) {
    const char *kind = yyjson_get_str(yyjson_obj_get(e, "kind"));
    assert(kind &&
           (!strcmp(kind, "peer_review") || !strcmp(kind, "peer_renew")));
    int64_t ticket = 0;
    assert(ext_int64(yyjson_obj_get(e, "ticket"), &ticket));
    char answer[128];
    snprintf(answer, sizeof answer, "{\"ticket\":%lld,\"payload\":null}",
             (long long)ticket);
    discard(server, "answer", answer);
  }
  yyjson_doc_free(events);
}
static yyjson_doc *wait_state(uint64_t h, uint64_t server, const char *want) {
  for (int i = 0; i < 1000; i++) {
    if (server)
      policy(server);
    yyjson_doc *d = call(h, "status", "{}");
    yyjson_val *root = yyjson_doc_get_root(d);
    const char *state = yyjson_get_str(yyjson_obj_get(root, "state"));
    if (!strcmp(state, want)) {
      assert(yyjson_equals_str(yyjson_obj_get(root, "code"), "ok"));
      return d;
    }
    if (!strcmp(state, "failed")) {
      char *s = yyjson_write(d, 0, NULL);
      fprintf(stderr, "failed: %s\n", s);
      free(s);
      abort();
    }
    yyjson_doc_free(d);
    struct timespec pause = {0, 5000000};
    nanosleep(&pause, NULL);
  }
  fprintf(stderr, "waiting for %s timed out\n", want);
  abort();
}
int main(int argc, char **argv) {
  assert(argc == 3);
  yyjson_doc *desc = ext_parse((uint8_t *)descriptor, strlen(descriptor));
  assert(desc);
  yyjson_mut_doc *d = config("server", argv[1], argv[2]);
  yyjson_mut_val *root = yyjson_mut_doc_get_root(d);
  yyjson_mut_obj_add_str(d, root, "namespace", "example.native");
  yyjson_mut_obj_add_val(d, root, "descriptor",
                         yyjson_val_mut_copy(d, yyjson_doc_get_root(desc)));
  uint64_t server = open_config(d);
  discard(server, "start", "{}");
  yyjson_doc *ready = wait_state(server, server, "ready");
  const char *endpoint = yyjson_get_str(yyjson_obj_get(
      yyjson_obj_get(yyjson_doc_get_root(ready), "advertisement"), "socket"));
  char *socket = strdup(endpoint);
  assert(socket && ext_peer_endpoint_valid(socket) && endpoint_exists(socket));
  yyjson_doc_free(ready);
  uint64_t directory = open_config(config("directory", argv[1], argv[2]));
  discard(directory, "start", "{\"operation\":\"list\"}");
  yyjson_doc *listed = wait_state(directory, server, "done");
  yyjson_val *ads = yyjson_obj_get(yyjson_doc_get_root(listed), "result");
  assert(yyjson_arr_size(ads) == 1);
  yyjson_val *ad = yyjson_arr_get_first(ads);
  d = config("client", argv[1], argv[2]);
  root = yyjson_mut_doc_get_root(d);
  yyjson_mut_val *advert = yyjson_val_mut_copy(d, ad);
  yyjson_mut_obj_remove_str(advert, "binding_digest");
  yyjson_mut_obj_add_val(d, root, "advertisement", advert);
  yyjson_mut_obj_add_str(d, root, "binding_digest",
                         yyjson_get_str(yyjson_obj_get(ad, "binding_digest")));
  uint64_t client = open_config(d);
  discard(client, "start", "{\"operation\":\"descriptor\"}");
  yyjson_doc *result = wait_state(client, server, "done");
  assert(ext_match(yyjson_doc_get_root(desc),
                   yyjson_obj_get(yyjson_doc_get_root(result), "result")));
  yyjson_doc_free(result);
  yyjson_doc_free(listed);
  yyjson_doc_free(desc);
  assert(ext_pledge_close(client) == EXT_PLEDGE_OK);
#ifdef _WIN32
  check_pipe_permissions(socket);
  ext_peer_handle refused;
  assert(ext_peer_connect(
             "\\\\remote\\pipe\\ext-peer-00000000000000000000000000000000",
             ext_mono_ns() / 1000000 + 1000, NULL, NULL, &refused) == EXT_PLEDGE_INVALID);
#endif
  assert(ext_pledge_close(directory) == EXT_PLEDGE_OK);
  // stop wakes the server's accept wait: it does not sleep until the next
  // renewal, a second away, before it withdraws.
  int64_t asked = ext_mono_ns() / 1000000;
  discard(server, "stop", "{}");
  yyjson_doc_free(wait_state(server, 0, "closed"));
  int64_t took = ext_mono_ns() / 1000000 - asked;
  if (took >= 500) {
    fprintf(stderr, "stop took %lld ms\n", (long long)took);
    abort();
  }
  assert(!endpoint_exists(socket));
  assert(ext_pledge_close(server) == EXT_PLEDGE_OK);
  free(socket);
  // An unpublished server must also remove its endpoint when forcibly closed.
  d = config("server", argv[1], argv[2]);
  root = yyjson_mut_doc_get_root(d);
  yyjson_mut_obj_add_str(d, root, "namespace", "example.native");
  desc = ext_parse((uint8_t *)descriptor, strlen(descriptor));
  yyjson_mut_obj_add_val(d, root, "descriptor",
                         yyjson_val_mut_copy(d, yyjson_doc_get_root(desc)));
  server = open_config(d);
  ready = call(server, "status", "{}");
  endpoint = yyjson_get_str(yyjson_obj_get(
      yyjson_obj_get(yyjson_doc_get_root(ready), "advertisement"), "socket"));
  socket = strdup(endpoint);
  assert(ext_pledge_close(server) == EXT_PLEDGE_OK);
  assert(!endpoint_exists(socket));
  free(socket);
  yyjson_doc_free(ready);
  yyjson_doc_free(desc);
  puts("native peer lifecycle passed");
  return 0;
}
#else
int main(void) {
  uint64_t h = 0;
  const char *config = "{\"object\":\"peer\",\"mode\":\"directory\"}";
  assert(ext_pledge_open(config, strlen(config), &h) == EXT_PLEDGE_UNSUPPORTED);
  return 0;
}
#endif

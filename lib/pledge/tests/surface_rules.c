/* Runs the shared cases: surface_fixtures <tests/fixtures/system>. */
#include "ext_pledge_surface.h"
#include "yyjson.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int cases, failures;

static yyjson_doc *load(const char *root, const char *name) {
  char path[4096];
  snprintf(path, sizeof path, "%s/%s", root, name);
  yyjson_doc *doc = yyjson_read_file(path, 0, NULL, NULL);
  if (!doc) {
    fprintf(stderr, "cannot read %s\n", path);
    exit(2);
  }
  return doc;
}
static void expect(yyjson_val *c, int code, const char *why) {
  const char *want = yyjson_get_str(yyjson_obj_get(c, "code"));
  cases++;
  if (!strcmp(want ? want : "ok", ext_pledge_surface_code_name(code)) && !why == !code) return;
  failures++;
  fprintf(stderr, "%s: %s (%s), want %s\n", yyjson_get_str(yyjson_obj_get(c, "name")), ext_pledge_surface_code_name(code), why ? why : "", want ? want : "ok");
}
static void requests(yyjson_doc *doc, const char *contract) {
  yyjson_val *c;
  size_t i, n;
  yyjson_arr_foreach(yyjson_obj_get(yyjson_doc_get_root(doc), "requests"), i, n, c) {
    size_t len;
    const char *why;
    char *text = yyjson_val_write(yyjson_obj_get(c, "request"), 0, &len);
    int code = ext_pledge_surface_check_request(contract, yyjson_get_str(yyjson_obj_get(c, "operation")), text, len, 0, NULL, &why);
    expect(c, code, why);
    free(text);
  }
}
static void check(int ok, const char *what) {
  cases++;
  if (ok) return;
  failures++;
  fprintf(stderr, "%s\n", what);
}
static int request(const char *contract, const char *operation, const char *text, unsigned flags) {
  return ext_pledge_surface_check_request(contract, operation, text, strlen(text), flags, NULL, NULL);
}

int main(int argc, char **argv) {
  static const char desktop[] = "ext.system.surface.desktop", session[] = "ext.system.surface.session", media[] = "ext.system.media";
  static const struct { const char *name; int value; } limits[] = {
      {"maxPoints", EXT_PLEDGE_SURFACE_MAX_POINTS}, {"maxScale", EXT_PLEDGE_SURFACE_MAX_SCALE}, {"maxDisplays", EXT_PLEDGE_SURFACE_MAX_DISPLAYS},
      {"maxCreateTimeoutMs", EXT_PLEDGE_SURFACE_MAX_CREATE_TIMEOUT_MS}, {"maxTimeoutMs", EXT_PLEDGE_SURFACE_MAX_TIMEOUT_MS},
      {"maxArgs", EXT_PLEDGE_SURFACE_MAX_ARGS}, {"maxArgBytes", EXT_PLEDGE_SURFACE_MAX_ARG_BYTES}, {"maxEnvNames", EXT_PLEDGE_SURFACE_MAX_ENV_NAMES},
      {"maxEnvNameBytes", EXT_PLEDGE_SURFACE_MAX_ENV_NAME_BYTES}, {"maxWindows", EXT_PLEDGE_SURFACE_MAX_WINDOWS}, {"maxEvents", EXT_PLEDGE_SURFACE_MAX_EVENTS},
      {"maxRegions", EXT_PLEDGE_SURFACE_MAX_REGIONS}, {"maxCursorBytes", EXT_PLEDGE_SURFACE_MAX_CURSOR_BYTES},
      {"maxProcessStartIdBytes", EXT_PLEDGE_SURFACE_MAX_PROCESS_START_ID_BYTES}};
  yyjson_val *c;
  size_t i, n;
  if (argc != 2) return 2;

  yyjson_doc *doc = load(argv[1], "surface/v1/desktop.json");
  requests(doc, desktop);
  yyjson_arr_foreach(yyjson_obj_get(yyjson_doc_get_root(doc), "responses"), i, n, c) {
    size_t asked_len, len;
    const char *why, *operation = yyjson_get_str(yyjson_obj_get(c, "operation"));
    /* An answer that depends on nothing asked has no request in its case. */
    yyjson_val *asked = yyjson_obj_get(c, "request");
    char *request_text = asked ? yyjson_val_write(asked, 0, &asked_len)
                               : strcpy(malloc(256), !strcmp(operation, "launch")
                                   ? "{\"desktop\":\"6f1c2a3e-8d4b-4c5a-9e7f-0a1b2c3d4e5f\",\"argv\":[\"a\"],\"environment\":[],\"timeout_ms\":1}"
                                   : "{\"desktop\":\"6f1c2a3e-8d4b-4c5a-9e7f-0a1b2c3d4e5f\"}");
    if (!asked) asked_len = strlen(request_text);
    char *text = yyjson_val_write(yyjson_obj_get(c, "response"), 0, &len);
    int code = ext_pledge_surface_check_response(desktop, operation, request_text, asked_len, text, len, &why);
    expect(c, code, why);
    free(request_text);
    free(text);
  }
  yyjson_val *bounds = yyjson_obj_get(yyjson_doc_get_root(doc), "limits");
  check(yyjson_obj_size(bounds) == sizeof limits / sizeof *limits, "the header has other limits than the fixture");
  for (i = 0; i < sizeof limits / sizeof *limits; i++) check(yyjson_get_int(yyjson_obj_get(bounds, limits[i].name)) == limits[i].value, limits[i].name);
  yyjson_doc_free(doc);

  doc = load(argv[1], "surface/v1/session.json");
  requests(doc, session);
  yyjson_doc_free(doc);

  doc = load(argv[1], "surface/v1/control.json");
  requests(doc, "ext.system.surface");
  static const char *const operations[] = {"capture", "input"};
  for (i = 0; i < 2; i++) {
    char *request_text = yyjson_val_write(yyjson_obj_get(yyjson_doc_get_root(doc), operations[i]), 0, NULL);
    check(request_text && request("ext.system.surface", operations[i], request_text, 0) == EXT_PLEDGE_SURFACE_OK, operations[i]);
    free(request_text);
  }
  yyjson_doc_free(doc);

  doc = load(argv[1], "media/v1/session.json");
  size_t len;
  char *text = yyjson_val_write(yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(doc), "desktop"), "open"), 0, &len);
  check(text && request(media, "open", text, 0) == EXT_PLEDGE_SURFACE_OK, "the media fixture's open");
  free(text);
  yyjson_doc_free(doc);

  /* Beyond the fixtures. */
  static const char launch[] = "{\"desktop\":\"6f1c2a3e-8d4b-4c5a-9e7f-0a1b2c3d4e5f\",\"argv\":[\"a\"],\"environment\":[\"A\"],\"timeout_ms\":1,\"values\":{\"A\":\"b\"}}";
  char handle[EXT_PLEDGE_SURFACE_HANDLE_SIZE];
  check(request(desktop, "launch", launch, 0) == EXT_PLEDGE_SURFACE_INVALID, "a caller can't send values");
  check(request(desktop, "launch", launch, EXT_PLEDGE_SURFACE_FROM_VM_HOST) == EXT_PLEDGE_SURFACE_OK, "a VM's host can");
  check(!ext_pledge_surface_check_request(desktop, "launch", launch, strlen(launch), EXT_PLEDGE_SURFACE_FROM_VM_HOST, handle, NULL) &&
            !strcmp(handle, "6f1c2a3e-8d4b-4c5a-9e7f-0a1b2c3d4e5f"), "the request's handle");
  check(request(desktop, "describe", "{\"desktop\":\"6f1c2a3e-8d4b-4c5a-9e7f-0a1b2c3d4e5f\",\"more\":1}", 0) == EXT_PLEDGE_SURFACE_INVALID, "an unknown field");
  check(request(desktop, "describe", "{\"desktop\":\"6f1c2a3e-8d4b-4c5a-9e7f-0a1b2c3d4e5f\",\"desktop\":\"x\"}", 0) == EXT_PLEDGE_SURFACE_INVALID, "a repeated field");
  check(request(desktop, "pause", "{}", 0) == EXT_PLEDGE_SURFACE_UNSUPPORTED && request("other", "create", "{}", 0) == EXT_PLEDGE_SURFACE_UNSUPPORTED, "an unknown operation");
  check(request(desktop, "create", "not JSON", 0) == EXT_PLEDGE_SURFACE_INVALID && request(media, "endpoints", "[]", 0) == EXT_PLEDGE_SURFACE_INVALID, "not an object");
  check(request(media, "endpoints", "{}", 0) == EXT_PLEDGE_SURFACE_OK, "endpoints takes nothing");
  for (int code = 0; code <= EXT_PLEDGE_SURFACE_NOT_FOCUSED; code++)
    check(code == EXT_PLEDGE_SURFACE_OK || ext_pledge_surface_code_of(ext_pledge_surface_code_name(code)) == code, "a code's word");
  check(ext_pledge_surface_code_of("ok") == EXT_PLEDGE_SURFACE_UNAVAILABLE && ext_pledge_surface_code_of(NULL) == EXT_PLEDGE_SURFACE_UNAVAILABLE, "an unknown word");

  printf("%d checks, %d failed\n", cases, failures);
  return failures != 0;
}

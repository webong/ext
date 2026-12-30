/* The language-neutral fixtures for progress events and reverse calls
 * (testdata/v1/frame-cases.json, progress-limiter-cases.json, model-cases.json)
 * and the route cases (route-cases.json),
 * which the Go contract computes and every SDK must reproduce. This is the C
 * engine reproducing them. Usage: ext_fixtures_test <testdata/v1 directory> */
#define _XOPEN_SOURCE 700
#include "progress.h"
#include "reverse.h"
#include "wire.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *read_file(const char *dir, const char *name, size_t *length) {
  char path[1024];
  snprintf(path, sizeof(path), "%s/%s", dir, name);
  FILE *f = fopen(path, "rb");
  if (!f) {
    fprintf(stderr, "cannot open %s\n", path);
    exit(2);
  }
  assert(!fseek(f, 0, SEEK_END));
  long n = ftell(f);
  assert(n > 0);
  rewind(f);
  char *data = malloc((size_t)n + 1);
  assert(data && fread(data, 1, (size_t)n, f) == (size_t)n);
  data[n] = 0;
  fclose(f);
  *length = (size_t)n;
  return data;
}
static yyjson_doc *load(const char *dir, const char *name) {
  size_t length;
  char *data = read_file(dir, name, &length);
  yyjson_doc *doc = ext_parse((const uint8_t *)data, length);
  assert(doc);
  free(data); /* ext_parse copies */
  return doc;
}
static const char *str(yyjson_val *obj, const char *key) {
  return yyjson_get_str(yyjson_obj_get(obj, key));
}
/* The parser keeps numbers as raw text, so read them through the engine's own
 * integer rule. */
static int64_t integer(yyjson_val *v) {
  int64_t out = 0;
  assert(v && ext_int64(v, &out));
  return out;
}
static long failures;
static void mismatch(const char *section, yyjson_val *c, const char *what) {
  failures++;
  if (failures <= 10)
    fprintf(stderr, "%s: %s: %s\n", section, str(c, "name"), what);
}

/* A frame is valid when it parses strictly and the frame rules accept it. */
static int frame_valid(const char *section, const char *text) {
  yyjson_doc *doc = ext_parse((const uint8_t *)text, strlen(text));
  if (!doc)
    return 0;
  yyjson_val *root = yyjson_doc_get_root(doc);
  int ok;
  if (!strcmp(section, "progress")) {
    ext_progress_event event;
    yyjson_val *parent;
    ok = ext_progress_frame(root, &event, &parent) == EXT_PLEDGE_OK;
  } else {
    ext_reverse_request request;
    ok = ext_reverse_request_frame(root, &request) == EXT_PLEDGE_OK;
  }
  yyjson_doc_free(doc);
  return ok;
}
static void test_frames(const char *dir) {
  yyjson_doc *doc = load(dir, "frame-cases.json");
  yyjson_val *root = yyjson_doc_get_root(doc);
  size_t checked = 0;
  /* Reverse responses are a guest's to receive; the host engine never reads one. */
  const char *sections[] = {"progress", "reverseRequest"};
  for (size_t s = 0; s < 2; s++) {
    yyjson_val *cases = yyjson_obj_get(root, sections[s]), *c;
    size_t i, n, valid = 0, invalid = 0;
    assert(yyjson_is_arr(cases) && yyjson_arr_size(cases) > 100);
    yyjson_arr_foreach(cases, i, n, c) {
      int want = yyjson_get_bool(yyjson_obj_get(c, "valid"));
      if (frame_valid(sections[s], str(c, "frame")) != want)
        mismatch(sections[s], c, want ? "should be accepted" : "should be refused");
      want ? valid++ : invalid++;
      checked++;
    }
    assert(valid >= 5 && invalid >= 5);
  }
  assert(!failures);
  yyjson_doc_free(doc);
  printf("%zu frame cases\n", checked);
}

static void test_limiter(const char *dir) {
  yyjson_doc *doc = load(dir, "progress-limiter-cases.json");
  yyjson_val *cases = yyjson_obj_get(yyjson_doc_get_root(doc), "cases"), *c;
  size_t i, n, steps_checked = 0;
  assert(yyjson_is_arr(cases) && yyjson_arr_size(cases) >= 10);
  yyjson_arr_foreach(cases, i, n, c) {
    ext_limiter limiter;
    ext_limiter_init(&limiter, integer(yyjson_obj_get(c, "eventsPerSecond")),
                     integer(yyjson_obj_get(c, "bytesPerSecond")), 0);
    yyjson_val *steps = yyjson_obj_get(c, "steps"), *step;
    size_t j, m;
    yyjson_arr_foreach(steps, j, m, step) {
      uint64_t dropped = 0;
      int admitted = ext_limiter_admit(
          &limiter, (size_t)integer(yyjson_obj_get(step, "textBytes")),
          integer(yyjson_obj_get(step, "atMs")) * 1000000LL, &dropped);
      int want = yyjson_get_bool(yyjson_obj_get(step, "admitted"));
      yyjson_val *recorded = yyjson_obj_get(step, "dropped");
      uint64_t want_dropped = recorded ? (uint64_t)integer(recorded) : 0;
      if (admitted != want || (want && dropped != want_dropped)) {
        char what[128];
        snprintf(what, sizeof(what), "step %zu: admitted %d dropped %llu, want %d %llu", j,
                 admitted, (unsigned long long)dropped, want, (unsigned long long)want_dropped);
        mismatch("limiter", c, what);
      }
      steps_checked++;
    }
    if (ext_limiter_pending(&limiter) != (uint64_t)integer(yyjson_obj_get(c, "pending")))
      mismatch("limiter", c, "pending count");
  }
  assert(!failures);
  yyjson_doc_free(doc);
  printf("%zu limiter steps\n", steps_checked);
}

static void test_model(const char *dir) {
  yyjson_doc *doc = load(dir, "model-cases.json");
  yyjson_val *root = yyjson_doc_get_root(doc), *c;
  yyjson_val *descriptors = yyjson_obj_get(root, "descriptors"),
             *requests = yyjson_obj_get(root, "requests");
  size_t i, n, checked = 0;
  assert(yyjson_is_arr(descriptors) && yyjson_arr_size(descriptors) > 100);
  yyjson_arr_foreach(descriptors, i, n, c) {
    const char *text = str(c, "descriptor");
    yyjson_doc *d = ext_parse((const uint8_t *)text, strlen(text));
    int ok = d && ext_descriptor(yyjson_doc_get_root(d));
    if (ok != yyjson_get_bool(yyjson_obj_get(c, "valid")))
      mismatch("descriptor", c, ok ? "should be refused" : "should be accepted");
    yyjson_doc_free(d);
    checked++;
  }
  /* The requests are judged against one descriptor, given as an object. */
  size_t selection_len;
  char *selection_text = yyjson_val_write(yyjson_obj_get(root, "requestDescriptor"), 0, &selection_len);
  assert(selection_text);
  yyjson_doc *selection = ext_parse((const uint8_t *)selection_text, selection_len);
  assert(selection && ext_descriptor(yyjson_doc_get_root(selection)));
  assert(yyjson_is_arr(requests) && yyjson_arr_size(requests) > 100);
  yyjson_arr_foreach(requests, i, n, c) {
    const char *text = str(c, "request");
    yyjson_doc *r = ext_parse((const uint8_t *)text, strlen(text));
    int64_t deadline;
    int ok = r && ext_request(yyjson_doc_get_root(selection), yyjson_doc_get_root(r), &deadline) == EXT_PLEDGE_OK;
    int want = yyjson_get_bool(yyjson_obj_get(c, "valid"));
    if (ok != want) {
      mismatch("request", c, ok ? "should be refused" : "should be accepted");
    } else if (ok && yyjson_get_bool(yyjson_obj_get(c, "reporter"))) {
      /* The call gets a progress reporter at the rate with defaults filled in. */
      int declared;
      int64_t events, bytes;
      ext_request_progress(yyjson_doc_get_root(r), &declared, &events, &bytes);
      if (!declared || (events > 0 ? events : 50) != integer(yyjson_obj_get(c, "events")) ||
          (bytes > 0 ? bytes : 65536) != integer(yyjson_obj_get(c, "bytes")))
        mismatch("request", c, "progress rate");
    }
    yyjson_doc_free(r);
    checked++;
  }
  assert(!failures);
  free(selection_text);
  yyjson_doc_free(selection);
  yyjson_doc_free(doc);
  printf("%zu model cases\n", checked);
}

/* route.resolve with sandbox boundaries (route-cases.json): the outcome of each
 * case, and for ok the whole route. */
static ext_pledge_status route_outcome(const char *name) {
  if (!strcmp(name, "ok"))
    return EXT_PLEDGE_OK;
  if (!strcmp(name, "invalid"))
    return EXT_PLEDGE_INVALID;
  if (!strcmp(name, "denied"))
    return EXT_PLEDGE_DENIED;
  if (!strcmp(name, "unsupported"))
    return EXT_PLEDGE_UNSUPPORTED;
  fprintf(stderr, "unknown outcome %s\n", name);
  abort();
}
static void test_routes(const char *dir) {
  yyjson_doc *doc = load(dir, "route-cases.json");
  yyjson_val *cases = yyjson_obj_get(yyjson_doc_get_root(doc), "cases"), *c;
  size_t i, n, counts[4] = {0};
  assert(yyjson_is_arr(cases) && yyjson_arr_size(cases) >= 15);
  yyjson_arr_foreach(cases, i, n, c) {
    ext_pledge_status want = route_outcome(str(c, "outcome"));
    size_t input_len;
    char *input = yyjson_val_write(yyjson_obj_get(c, "input"), 0, &input_len);
    assert(input);
    ext_pledge_buffer out = {0};
    ext_pledge_status got = ext_pledge_services_call("route.resolve", (const uint8_t *)input, input_len, &out);
    if (got != want) {
      mismatch("route", c, ext_pledge_host_status_string(got));
    } else if (got == EXT_PLEDGE_OK) {
      yyjson_doc *route = yyjson_read((const char *)out.data, out.len, 0);
      if (!route || !yyjson_equals(yyjson_doc_get_root(route), yyjson_obj_get(c, "route")))
        mismatch("route", c, "route differs");
      yyjson_doc_free(route);
    }
    counts[want == EXT_PLEDGE_OK ? 0 : want == EXT_PLEDGE_INVALID ? 1 : want == EXT_PLEDGE_DENIED ? 2 : 3]++;
    ext_pledge_buffer_free(&out);
    free(input);
  }
  assert(!failures);
  /* Every outcome is stated at least once. */
  for (int k = 0; k < 4; k++)
    assert(counts[k] >= 1);
  yyjson_doc_free(doc);
  printf("%zu route cases\n", n);
}

static void test_services(const char *dir, const char *file) {
  yyjson_doc *doc = load(dir, file);
  yyjson_val *cases = yyjson_obj_get(yyjson_doc_get_root(doc), "cases"), *c;
  size_t i, n;
  assert(yyjson_is_arr(cases) && yyjson_arr_size(cases) >= 10);
  yyjson_arr_foreach(cases, i, n, c) {
    size_t len;
    char *input = yyjson_val_write(yyjson_obj_get(c, "input"), 0, &len);
    assert(input);
    ext_pledge_buffer out = {0};
    ext_pledge_status got = ext_pledge_services_call(str(c, "operation"), (const uint8_t *)input, len, &out);
    if (strcmp(ext_pledge_code_name(got), str(c, "status")))
      mismatch(file, c, ext_pledge_code_name(got));
    else if (got == EXT_PLEDGE_OK) {
      yyjson_doc *value = ext_parse(out.data, out.len);
      if (!value || !yyjson_equals(yyjson_doc_get_root(value), yyjson_obj_get(c, "result")))
        mismatch(file, c, "result differs");
      yyjson_doc_free(value);
    }
    free(input);
    ext_pledge_buffer_free(&out);
  }
  assert(!failures);
  yyjson_doc_free(doc);
  printf("%zu %s cases\n", n, file);
}

/* ext.peer.directory/v1 (tests/fixtures/peer/directory/v1/cases.json): each
 * request case through peer.directory.request.validate and each result case
 * through the consumer's peer.directory.result.check. */
static void directory_case(const char *op, yyjson_val *c, yyjson_val *input) {
  size_t len = 0;
  char *text = yyjson_val_write(input, 0, &len);
  assert(text);
  ext_pledge_buffer out = {0};
  ext_pledge_status got = ext_pledge_services_call(op, (const uint8_t *)text, len, &out);
  yyjson_val *code = yyjson_obj_get(c, "code");
  const char *want = yyjson_is_null(code) ? "ok" : yyjson_get_str(code);
  if (!want || strcmp(ext_pledge_code_name(got), want))
    mismatch("peer/directory/v1", c, ext_pledge_code_name(got));
  free(text);
  ext_pledge_buffer_free(&out);
}

static void test_peer_directory(const char *dir) {
  const char *name = "../../../../tests/fixtures/peer/directory/v1/cases.json";
  char path[1024];
  snprintf(path, sizeof(path), "%s/%s", dir, name);
  FILE *f = fopen(path, "rb");
  if (!f)
    return; /* fixtures outside lib/pledge may be absent in standalone tarballs */
  fclose(f);
  yyjson_doc *doc = load(dir, name);
  yyjson_val *root = yyjson_doc_get_root(doc), *c;
  yyjson_val *requests = yyjson_obj_get(root, "request"), *results = yyjson_obj_get(root, "result");
  assert(yyjson_is_arr(requests) && yyjson_arr_size(requests) >= 10);
  assert(yyjson_is_arr(results) && yyjson_arr_size(results) >= 10);
  size_t i, n;
  yyjson_arr_foreach(requests, i, n, c) directory_case("peer.directory.request.validate", c, yyjson_obj_get(c, "request"));
  yyjson_arr_foreach(results, i, n, c) {
    yyjson_mut_doc *in = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *obj = yyjson_mut_obj(in);
    yyjson_mut_doc_set_root(in, obj);
    yyjson_mut_obj_add_val(in, obj, "directory", yyjson_val_mut_copy(in, yyjson_obj_get(root, "directory")));
    yyjson_mut_obj_add_val(in, obj, "request", yyjson_val_mut_copy(in, yyjson_obj_get(c, "request")));
    yyjson_mut_obj_add_val(in, obj, "result", yyjson_val_mut_copy(in, yyjson_obj_get(c, "result")));
    yyjson_doc *input = yyjson_mut_doc_imut_copy(in, NULL);
    yyjson_mut_doc_free(in);
    assert(input);
    directory_case("peer.directory.result.check", c, yyjson_doc_get_root(input));
    yyjson_doc_free(input);
  }
  assert(!failures);
  printf("%zu peer/directory/v1 cases\n", yyjson_arr_size(requests) + yyjson_arr_size(results));
  yyjson_doc_free(doc);
}

static void test_envelope(const char *dir) {
  char path[1024];
  snprintf(path, sizeof(path), "%s/../../../../tests/fixtures/envelope/v1/cases.json", dir);
  FILE *f = fopen(path, "rb");
  if (!f)
    return; /* fixtures outside lib/pledge may be absent in standalone tarballs */
  fclose(f);
  yyjson_doc *doc = load(dir, "../../../../tests/fixtures/envelope/v1/cases.json");
  yyjson_val *cases = yyjson_obj_get(yyjson_doc_get_root(doc), "cases"), *c;
  size_t i, n;
  assert(yyjson_is_arr(cases) && yyjson_arr_size(cases) >= 10);
  yyjson_arr_foreach(cases, i, n, c) {
    yyjson_mut_doc *req = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_obj(req);
    yyjson_mut_doc_set_root(req, root);
    yyjson_mut_obj_add_str(req, root, "kind", str(c, "kind"));
    yyjson_mut_obj_add_val(req, root, "envelope",
                           yyjson_val_mut_copy(req, yyjson_obj_get(c, "envelope")));
    yyjson_val *schema = yyjson_obj_get(c, "schema");
    if (schema)
      yyjson_mut_obj_add_val(req, root, "schema", yyjson_val_mut_copy(req, schema));
    size_t len = 0;
    char *input = yyjson_mut_write(req, 0, &len);
    yyjson_mut_doc_free(req);
    assert(input);
    ext_pledge_buffer out = {0};
    ext_pledge_status got = ext_pledge_services_call("envelope.validate", (const uint8_t *)input, len, &out);
    int want = yyjson_get_bool(yyjson_obj_get(c, "valid"));
    if ((got == EXT_PLEDGE_OK) != want)
      mismatch("envelope/v1", c, want ? "should be accepted" : "should be refused");
    free(input);
    ext_pledge_buffer_free(&out);
  }
  assert(!failures);
  yyjson_doc_free(doc);
  printf("%zu envelope/v1 cases\n", n);

  /* Validate ext.action/v1 (install, update, remove, run) over ext.io/v1
   * using tests/fixtures/system/action/v1/data-schema.json. */
  snprintf(path, sizeof(path), "%s/../../../../tests/fixtures/system/action/v1/envelope-cases.json", dir);
  f = fopen(path, "rb");
  if (!f)
    return;
  fclose(f);
  yyjson_doc *adoc = load(dir, "../../../../tests/fixtures/system/action/v1/envelope-cases.json");
  yyjson_doc *sdoc = load(dir, "../../../../tests/fixtures/system/action/v1/data-schema.json");
  yyjson_val *acases = yyjson_obj_get(yyjson_doc_get_root(adoc), "cases");
  yyjson_val *data_schema = yyjson_doc_get_root(sdoc);
  assert(yyjson_is_arr(acases) && yyjson_arr_size(acases) >= 5);
  yyjson_arr_foreach(acases, i, n, c) {
    yyjson_mut_doc *req = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_obj(req);
    yyjson_mut_doc_set_root(req, root);
    const char *kind = str(c, "kind");
    yyjson_mut_obj_add_str(req, root, "kind", kind);
    yyjson_mut_obj_add_val(req, root, "envelope",
                           yyjson_val_mut_copy(req, yyjson_obj_get(c, "message")));
    if (!strcmp(kind, "request"))
      yyjson_mut_obj_add_val(req, root, "schema", yyjson_val_mut_copy(req, data_schema));
    size_t len = 0;
    char *input = yyjson_mut_write(req, 0, &len);
    yyjson_mut_doc_free(req);
    assert(input);
    ext_pledge_buffer out = {0};
    ext_pledge_status got = ext_pledge_services_call("envelope.validate", (const uint8_t *)input, len, &out);
    int want = yyjson_get_bool(yyjson_obj_get(c, "valid"));
    if ((got == EXT_PLEDGE_OK) != want)
      mismatch("action/v1-envelope", c, want ? "should be accepted" : "should be refused");
    free(input);
    ext_pledge_buffer_free(&out);
  }
  assert(!failures);
  yyjson_doc_free(adoc);
  yyjson_doc_free(sdoc);
  printf("%zu action/v1 envelope cases\n", n);
}

static void test_privilege(const char *dir) {
  yyjson_doc *doc = load(dir, "privilege-cases.json");
  yyjson_val *root = yyjson_doc_get_root(doc), *c;
  yyjson_val *descriptors = yyjson_obj_get(root, "descriptors");
  yyjson_val *handshakes = yyjson_obj_get(root, "handshakes");
  size_t i, n, checked = 0;
  assert(yyjson_is_arr(descriptors) && yyjson_arr_size(descriptors) > 0);
  assert(yyjson_is_arr(handshakes) && yyjson_arr_size(handshakes) > 0);
  yyjson_arr_foreach(descriptors, i, n, c) {
    const char *raw = str(c, "descriptor");
    yyjson_doc *d = ext_parse((const uint8_t *)raw, strlen(raw));
    int ok = d && ext_descriptor(yyjson_doc_get_root(d));
    yyjson_doc_free(d);
    int want = yyjson_get_bool(yyjson_obj_get(c, "valid"));
    if (ok != want)
      mismatch("privilege.descriptors", c, want ? "should be accepted" : "should be refused");
    checked++;
  }
  yyjson_arr_foreach(handshakes, i, n, c) {
    const char *sel = str(c, "selected"), *act = str(c, "actual");
    yyjson_doc *sd = ext_parse((const uint8_t *)sel, strlen(sel));
    yyjson_doc *ad = ext_parse((const uint8_t *)act, strlen(act));
    assert(sd && ad);
    int ok = ext_match(yyjson_doc_get_root(sd), yyjson_doc_get_root(ad));
    yyjson_doc_free(sd);
    yyjson_doc_free(ad);
    int want = yyjson_get_bool(yyjson_obj_get(c, "match"));
    if (ok != want)
      mismatch("privilege.handshakes", c, want ? "should match" : "should mismatch");
    checked++;
  }
  assert(!failures);
  yyjson_doc_free(doc);
  printf("%zu privilege cases\n", checked);
}

int main(int argc, char **argv) {
  assert(argc == 2);
  test_frames(argv[1]);
  test_limiter(argv[1]);
  test_model(argv[1]);
  test_privilege(argv[1]);
  test_routes(argv[1]);
  test_envelope(argv[1]);
  test_services(argv[1], "catalog-cases.json");
  test_services(argv[1], "bundle-cases.json");
  test_services(argv[1], "resource-cases.json");
  test_services(argv[1], "dependency-cases.json");
  test_services(argv[1], "routing-cases.json");
  test_services(argv[1], "graph-cases.json");
  test_services(argv[1], "execution-cases.json");
  test_services(argv[1], "mobile-peer-cases.json");
  test_peer_directory(argv[1]);
  puts("fixture checks passed");
  return 0;
}

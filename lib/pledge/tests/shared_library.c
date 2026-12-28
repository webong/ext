/* The shared-library backend (ext_pledge_shared_library_backend_create) against the C
 * test guests in shared_guest.c. With arguments, it also runs a library built
 * elsewhere, such as the Go c-shared guest the Go loader runs:
 *   ext_shared_library_test <library> <descriptor.json>
 */
#define _POSIX_C_SOURCE 200809L
#include "ext_pledge_host.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

static const char descriptor[] =
    "{\"apiVersion\":\"ext.io.pc/v1\",\"identity\":{\"id\":\"ext/"
    "conformance\",\"revision\":\"fixture-1\"},\"contracts\":[{\"name\":"
    "\"ext.conformance\",\"version\":\"v1\",\"operations\":[{\"name\":\"echo\"},"
    "{\"name\":\"wait\"},{\"name\":\"private-error\"},{\"name\":\"public-"
    "error\"}]}]}";
static const char other[] =
    "{\"apiVersion\":\"ext.io.pc/v1\",\"identity\":{\"id\":\"ext/"
    "other\",\"revision\":\"fixture-1\"},\"contracts\":[{\"name\":"
    "\"ext.conformance\",\"version\":\"v1\",\"operations\":[{\"name\":\"echo\"}]}]}";

static int32_t allow(void *u, const uint8_t *p, size_t n) {
  (void)u, (void)p, (void)n;
  return 0;
}
static int32_t deny(void *u, const uint8_t *p, size_t n) {
  (void)u, (void)p, (void)n;
  return 1;
}

static ext_pledge_status open_host(const char *library, const uint8_t *desc, size_t desc_len,
                            ext_pledge_policy verify, ext_pledge_host **out) {
  ext_pledge_shared_library_options lo = {sizeof(lo), library};
  ext_pledge_backend_extension_context ext;
  ext_pledge_status s = ext_pledge_shared_library_backend_create(&lo, &ext);
  if (s)
    return s;
  ext_pledge_host_options o = {EXT_PLEDGE_HOST_ABI_VERSION, sizeof(o), desc, desc_len, verify, allow, NULL};
  ext_pledge_backend_options b = {sizeof(b), EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT, &ext, sizeof(ext)};
  s = ext_pledge_host_create(&o, &b, out);
  if (s)
    ext.release(ext.user);
  return s;
}

static ext_pledge_status call(ext_pledge_host *h, const char *operation, const char *value,
                       uint32_t timeout_ms, ext_pledge_buffer *out) {
  char request[512];
  int n = snprintf(request, sizeof(request),
                   "{\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"1\",\"plugin\":{\"id\":"
                   "\"ext/conformance\",\"revision\":\"fixture-1\"},\"contract\":{"
                   "\"name\":\"ext.conformance\",\"version\":\"v1\"},\"operation\":"
                   "\"%s\",\"deadline\":\"2099-01-01T00:00:00Z\",\"payload\":{"
                   "\"value\":%s}}",
                   operation, value);
  return ext_pledge_host_invoke(h, (const uint8_t *)request, (size_t)n, timeout_ms, out);
}

static int contains(const ext_pledge_buffer *b, const char *needle) {
  size_t n = strlen(needle);
  for (size_t i = 0; i + n <= b->len; i++)
    if (!memcmp(b->data + i, needle, n))
      return 1;
  return 0;
}

typedef void (*counts_fn)(uint64_t *, uint64_t *);
static void counts(const char *library, uint64_t *opened, uint64_t *closed) {
  void *p;
#ifdef _WIN32
  HMODULE h = LoadLibraryA(library);
  assert(h);
  p = (void *)GetProcAddress(h, "ext_test_guest_counts");
#else
  void *h = dlopen(library, RTLD_NOW | RTLD_LOCAL);
  assert(h);
  p = dlsym(h, "ext_test_guest_counts");
#endif
  assert(p);
  counts_fn f;
  memcpy(&f, &p, sizeof(p));
  f(opened, closed);
}

static void rejects_bad_options(void) {
  ext_pledge_backend_extension_context ext;
  assert(ext_pledge_shared_library_backend_create(NULL, &ext) == EXT_PLEDGE_INVALID);
  ext_pledge_shared_library_options lo = {sizeof(lo), "relative/libguest.so"};
  assert(ext_pledge_shared_library_backend_create(&lo, &ext) == EXT_PLEDGE_INVALID);
  lo.path = "";
  assert(ext_pledge_shared_library_backend_create(&lo, &ext) == EXT_PLEDGE_INVALID);
  lo.path = NULL;
  assert(ext_pledge_shared_library_backend_create(&lo, &ext) == EXT_PLEDGE_INVALID);
  ext_pledge_shared_library_options wrong = {sizeof(wrong) - 1, EXT_TEST_GUEST};
  assert(ext_pledge_shared_library_backend_create(&wrong, &ext) == EXT_PLEDGE_INVALID);
#ifndef _WIN32
  lo.path = "/tmp/\xff.so";
  assert(ext_pledge_shared_library_backend_create(&lo, &ext) == EXT_PLEDGE_INVALID);
#endif
  lo.path = EXT_TEST_GUEST;
  assert(ext_pledge_shared_library_backend_create(&lo, NULL) == EXT_PLEDGE_INVALID);
  /* Creating loads nothing, so a missing file is found only at start. */
#ifdef _WIN32
  lo.path = "C:\\does\\not\\exist.dll";
#else
  lo.path = "/does/not/exist.so";
#endif
  assert(ext_pledge_shared_library_backend_create(&lo, &ext) == EXT_PLEDGE_OK);
  ext.release(ext.user);
}

static void serves_calls(void) {
  uint64_t opened0, closed0, opened, closed;
  counts(EXT_TEST_GUEST, &opened0, &closed0);
  ext_pledge_host *h = NULL;
  assert(open_host(EXT_TEST_GUEST, (const uint8_t *)descriptor, sizeof(descriptor) - 1,
                   allow, &h) == EXT_PLEDGE_OK);
  assert(ext_pledge_host_start(h, 3000) == EXT_PLEDGE_OK);
  ext_pledge_buffer out = {0};
  assert(call(h, "echo", "7", 3000, &out) == EXT_PLEDGE_OK);
  assert(contains(&out, "\"echoed\":true"));
  ext_pledge_buffer_free(&out);
  assert(call(h, "public-error", "7", 3000, &out) == EXT_PLEDGE_OK);
  assert(contains(&out, "\"code\":\"denied\""));
  ext_pledge_buffer_free(&out);
  /* A handler failure is a domain error, sanitized; the session continues. */
  assert(call(h, "private-error", "7", 3000, &out) == EXT_PLEDGE_OK);
  assert(contains(&out, "\"error\""));
  assert(!contains(&out, "EXT_PLEDGE_IO"));
  ext_pledge_buffer_free(&out);
  counts(EXT_TEST_GUEST, &opened, &closed);
  assert(opened == opened0 + 1 && closed == closed0);
  /* A transport failure ends the session, and nothing is retried. */
  assert(call(h, "echo", "\"abi-fail\"", 3000, &out) != EXT_PLEDGE_OK);
  ext_pledge_buffer_free(&out);
  assert(call(h, "echo", "7", 3000, &out) != EXT_PLEDGE_OK);
  ext_pledge_buffer_free(&out);
  ext_pledge_host_close(h);
  ext_pledge_host_destroy(h);
  counts(EXT_TEST_GUEST, &opened, &closed);
  assert(opened == opened0 + 1 && closed == closed0 + 1);
}

static void shares_the_image(void) {
  uint64_t opened0, closed0, opened, closed;
  counts(EXT_TEST_GUEST, &opened0, &closed0);
  ext_pledge_host *a = NULL, *b = NULL;
  assert(open_host(EXT_TEST_GUEST, (const uint8_t *)descriptor, sizeof(descriptor) - 1,
                   allow, &a) == EXT_PLEDGE_OK);
  assert(open_host(EXT_TEST_GUEST, (const uint8_t *)descriptor, sizeof(descriptor) - 1,
                   allow, &b) == EXT_PLEDGE_OK);
  assert(ext_pledge_host_start(a, 3000) == EXT_PLEDGE_OK);
  assert(ext_pledge_host_start(b, 3000) == EXT_PLEDGE_OK);
  counts(EXT_TEST_GUEST, &opened, &closed);
  assert(opened == opened0 + 2);
  ext_pledge_host_destroy(a);
  ext_pledge_host_destroy(b);
  counts(EXT_TEST_GUEST, &opened, &closed);
  assert(closed == closed0 + 2);
}

static void checks_the_handshake(void) {
  ext_pledge_host *h = NULL;
  assert(open_host(EXT_TEST_GUEST, (const uint8_t *)other, sizeof(other) - 1, allow,
                   &h) == EXT_PLEDGE_OK);
  assert(ext_pledge_host_start(h, 3000) == EXT_PLEDGE_MISMATCH);
  ext_pledge_host_destroy(h);
}

static void refuses_bad_libraries(void) {
  ext_pledge_host *h = NULL;
  /* The verify policy runs before the library is loaded. */
  assert(open_host(EXT_TEST_BAD_VERSION_GUEST, (const uint8_t *)descriptor,
                   sizeof(descriptor) - 1, deny, &h) == EXT_PLEDGE_OK);
  assert(ext_pledge_host_start(h, 3000) == EXT_PLEDGE_DENIED);
  ext_pledge_host_destroy(h);
  const char *bad[] = {EXT_TEST_BAD_VERSION_GUEST, EXT_TEST_NO_CLOSE_GUEST};
  for (size_t i = 0; i < 2; i++) {
    for (int again = 0; again < 2; again++) { /* a failed image stays failed */
      assert(open_host(bad[i], (const uint8_t *)descriptor, sizeof(descriptor) - 1,
                       allow, &h) == EXT_PLEDGE_OK);
      assert(ext_pledge_host_start(h, 3000) == EXT_PLEDGE_UNSUPPORTED);
      ext_pledge_host_destroy(h);
    }
  }
#ifdef _WIN32
  const char *missing = "C:\\does\\not\\exist.dll";
#else
  const char *missing = "/does/not/exist.so";
#endif
  assert(open_host(missing, (const uint8_t *)descriptor, sizeof(descriptor) - 1, allow,
                   &h) == EXT_PLEDGE_OK);
  assert(ext_pledge_host_start(h, 3000) == EXT_PLEDGE_NOT_FOUND);
  ext_pledge_host_destroy(h);
}

static void ends_a_late_call(void) {
  ext_pledge_host *h = NULL;
  assert(open_host(EXT_TEST_GUEST, (const uint8_t *)descriptor, sizeof(descriptor) - 1,
                   allow, &h) == EXT_PLEDGE_OK);
  assert(ext_pledge_host_start(h, 3000) == EXT_PLEDGE_OK);
  ext_pledge_buffer out = {0};
  assert(call(h, "echo", "\"slow\"", 100, &out) == EXT_PLEDGE_TIMEOUT);
  ext_pledge_buffer_free(&out);
  assert(call(h, "echo", "7", 3000, &out) != EXT_PLEDGE_OK);
  ext_pledge_buffer_free(&out);
  ext_pledge_host_destroy(h);
}

static ext_pledge_buffer read_file(const char *path) {
  FILE *f = fopen(path, "rb");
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

/* A library built elsewhere, serving the conformance descriptor. */
static void serves_external(const char *library, const char *descriptor_path) {
  ext_pledge_buffer d = read_file(descriptor_path);
  ext_pledge_host *h = NULL;
  assert(open_host(library, d.data, d.len, allow, &h) == EXT_PLEDGE_OK);
  assert(ext_pledge_host_start(h, 5000) == EXT_PLEDGE_OK);
  ext_pledge_buffer out = {0};
  assert(call(h, "echo", "7", 5000, &out) == EXT_PLEDGE_OK);
  assert(contains(&out, "\"value\":7"));
  ext_pledge_buffer_free(&out);
  assert(call(h, "public-error", "7", 5000, &out) == EXT_PLEDGE_OK);
  assert(contains(&out, "\"error\""));
  ext_pledge_buffer_free(&out);
  ext_pledge_host_destroy(h);
  ext_pledge_buffer_free(&d);
}

/* An extension backend that takes the engine's handshake (handshake set) or writes its own
 * (connect), with the struct's first version (no handshake) still accepted. */
static struct {
  int connects, handshakes;
  char request[128];
} seen;
static ext_pledge_status fake_handshake(void *u, const uint8_t *request, size_t len,
                                        const ext_pledge_call_options *o, ext_pledge_emit emit, void *c) {
  (void)u, (void)o;
  seen.handshakes++;
  assert(len < sizeof(seen.request));
  memcpy(seen.request, request, len);
  seen.request[len] = 0;
  return emit(c, (const uint8_t *)descriptor, strlen(descriptor));
}
static ext_pledge_status fake_connect(void *u, const ext_pledge_call_options *o, ext_pledge_emit emit, void *c) {
  (void)u, (void)o;
  seen.connects++;
  return emit(c, (const uint8_t *)descriptor, strlen(descriptor));
}
static ext_pledge_status fake_invoke(void *u, const uint8_t *r, size_t n, const ext_pledge_call_options *o,
                                     ext_pledge_emit emit, void *c) {
  (void)u, (void)r, (void)n, (void)o, (void)emit, (void)c;
  return EXT_PLEDGE_CLOSED;
}
static void fake_close(void *u) { (void)u; }
static void fake_release(void *u) { (void)u; }
/* Opens and starts a host over ext, passing size as its config_size, then destroys it. */
static ext_pledge_status start_fake(ext_pledge_backend_extension_context *ext, size_t size) {
  ext_pledge_backend_options b = {sizeof(b), EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT, ext, size};
  ext_pledge_host_options o = {EXT_PLEDGE_HOST_ABI_VERSION, sizeof(o), (const uint8_t *)descriptor,
                               strlen(descriptor), allow, allow, NULL};
  ext_pledge_host *h = NULL;
  ext_pledge_status s = ext_pledge_host_create(&o, &b, &h);
  if (s)
    return s;
  s = ext_pledge_host_start(h, 5000);
  ext_pledge_host_destroy(h);
  return s;
}
/* start_fake for the shared-library backend, whose host owns the backend once created. */
static ext_pledge_status start_fake_size(ext_pledge_backend_extension_context *ext, size_t size) {
  ext_pledge_backend_options b = {sizeof(b), EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT, ext, size};
  ext_pledge_host_options o = {EXT_PLEDGE_HOST_ABI_VERSION, sizeof(o), (const uint8_t *)descriptor,
                               strlen(descriptor), allow, allow, NULL};
  ext_pledge_host *h = NULL;
  ext_pledge_status s = ext_pledge_host_create(&o, &b, &h);
  if (s) {
    ext->release(ext->user);
    return s;
  }
  s = ext_pledge_host_start(h, 5000);
  ext_pledge_host_destroy(h);
  return s;
}
static void sends_the_handshake(void) {
  ext_pledge_backend_extension_context ext = {sizeof(ext), 0, NULL, NULL, fake_invoke, fake_close,
                                              fake_release, fake_handshake};
  /* The engine writes the handshake and the backend gets it as is. */
  memset(&seen, 0, sizeof(seen));
  assert(start_fake(&ext, sizeof(ext)) == EXT_PLEDGE_OK);
  assert(seen.handshakes == 1 && !seen.connects);
  time_t now = time(NULL);
  struct tm t;
#ifdef _WIN32
  gmtime_s(&t, &now);
#else
  gmtime_r(&now, &t);
#endif
  char year[24];
  snprintf(year, sizeof(year), "{\"deadline\":\"%04d-", t.tm_year + 1900);
  size_t n = strlen(seen.request);
  assert(!strncmp(seen.request, year, strlen(year)) && n == 39 && !strcmp(seen.request + n - 3, "Z\"}"));
  /* With both, the engine sends it. */
  ext.connect = fake_connect;
  memset(&seen, 0, sizeof(seen));
  assert(start_fake(&ext, sizeof(ext)) == EXT_PLEDGE_OK);
  assert(seen.handshakes == 1 && !seen.connects);
  /* The struct's first version has no handshake: connect writes its own. */
  ext.struct_size = (uint32_t)EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT_V1_SIZE;
  memset(&seen, 0, sizeof(seen));
  assert(start_fake(&ext, EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT_V1_SIZE) == EXT_PLEDGE_OK);
  assert(seen.connects == 1 && !seen.handshakes);
  /* Neither way to make the handshake, or a struct that claims more than the caller's room,
   * is refused. */
  ext.connect = NULL;
  assert(start_fake(&ext, EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT_V1_SIZE) == EXT_PLEDGE_INVALID);
  ext.struct_size = sizeof(ext);
  ext.handshake = NULL;
  assert(start_fake(&ext, sizeof(ext)) == EXT_PLEDGE_INVALID);
  ext.handshake = fake_handshake;
  assert(start_fake(&ext, EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT_V1_SIZE) == EXT_PLEDGE_INVALID);
  /* A caller built against the first version passes its smaller struct, and a backend of the
   * first version fills in no more than that, into a struct of either size. */
  struct {
    ext_pledge_backend_extension_context ext;
    unsigned char guard[16];
  } shared;
  memset(&shared, 0xa5, sizeof(shared));
  ext_pledge_shared_library_options lib = {sizeof(lib), EXT_TEST_GUEST};
  assert(ext_pledge_shared_library_backend_create(&lib, &shared.ext) == EXT_PLEDGE_OK);
  assert(shared.ext.struct_size == EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT_V1_SIZE);
  const unsigned char *rest = (const unsigned char *)&shared.ext + EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT_V1_SIZE;
  for (size_t i = 0; i < sizeof(shared) - EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT_V1_SIZE; i++)
    assert(rest[i] == 0xa5); /* nothing written past the first version */
  assert(start_fake_size(&shared.ext, EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT_V1_SIZE) == EXT_PLEDGE_OK);
  memset(&shared, 0xa5, sizeof(shared));
  assert(ext_pledge_shared_library_backend_create(&lib, &shared.ext) == EXT_PLEDGE_OK);
  assert(start_fake_size(&shared.ext, sizeof(shared.ext)) == EXT_PLEDGE_OK);
}

int main(int argc, char **argv) {
  if (argc == 3) {
    serves_external(argv[1], argv[2]);
    puts("ok external");
    return 0;
  }
  rejects_bad_options();
  serves_calls();
  shares_the_image();
  checks_the_handshake();
  refuses_bad_libraries();
  ends_a_late_call();
  sends_the_handshake();
  puts("ok");
  return 0;
}

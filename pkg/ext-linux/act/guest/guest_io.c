#define _GNU_SOURCE
#include "guest_io.h"

#include "sha256.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

char *error_json(const char *code, const char *message) {
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *root = yyjson_mut_obj(doc);
  yyjson_mut_doc_set_root(doc, root);
  yyjson_mut_obj_add_str(doc, root, "code", code);
  yyjson_mut_obj_add_str(doc, root, "message", message);
  char *text = yyjson_mut_write(doc, 0, NULL);
  yyjson_mut_doc_free(doc);
  return text;
}

ext_pledge_status reply(struct sink *sink, bool failed, const char *body, size_t size) {
  return sink->emit(sink->to, failed ? EXT_PLEDGE_GUEST_PUBLIC_ERROR : EXT_PLEDGE_GUEST_PAYLOAD, (const uint8_t *)body, size);
}
ext_pledge_status refuse(struct sink *sink, const char *code, const char *message) {
  char *body = error_json(code, message);
  ext_pledge_status status = body ? reply(sink, true, body, strlen(body)) : EXT_PLEDGE_NOMEM;
  free(body);
  return status;
}
ext_pledge_status reply_doc(struct sink *sink, yyjson_mut_doc *doc) {
  size_t size;
  char *body = yyjson_mut_write(doc, 0, &size);
  ext_pledge_status status = body ? reply(sink, false, body, size) : EXT_PLEDGE_NOMEM;
  free(body);
  yyjson_mut_doc_free(doc);
  return status;
}

void add_bytes(yyjson_mut_doc *doc, yyjson_mut_val *object, const char *key, const uint8_t *data, size_t size) {
  static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  char *out = malloc(size / 3 * 4 + 5), *p = out;
  if (!out) return;
  for (size_t i = 0; i < size; i += 3) {
    uint32_t v = (uint32_t)data[i] << 16 | (i + 1 < size ? (uint32_t)data[i + 1] << 8 : 0) | (i + 2 < size ? data[i + 2] : 0);
    *p++ = digits[v >> 18];
    *p++ = digits[v >> 12 & 63];
    *p++ = i + 1 < size ? digits[v >> 6 & 63] : '=';
    *p++ = i + 2 < size ? digits[v & 63] : '=';
  }
  yyjson_mut_obj_add_strncpy(doc, object, key, out, (size_t)(p - out));
  free(out);
}

#if defined(EXT_GUEST_PNG)
#include <png.h>
int guest_png(const uint8_t *rgba, int width, int height, size_t max_bytes, uint8_t **data, size_t *size) {
  png_image png = {.version = PNG_IMAGE_VERSION, .width = (png_uint_32)width, .height = (png_uint_32)height,
                   .format = PNG_FORMAT_RGBA, .flags = PNG_IMAGE_FLAG_FAST};
  png_alloc_size_t length = max_bytes;
  if (!(*data = malloc(max_bytes))) return IMAGE_TOO_LARGE;
  if (png_image_write_to_memory(&png, *data, &length, 0, rgba, 0, NULL)) {
    *size = length;
    return IMAGE_OK;
  }
  free(*data);
  *data = NULL;
  /* It gives the length it needed when the space was the only problem. */
  return length > max_bytes ? IMAGE_TOO_LARGE : IMAGE_FAILED;
}
#endif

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

static void add_contract(yyjson_mut_doc *doc, yyjson_mut_val *list, const struct guest_contract *served) {
  char names[128], *save = NULL;
  yyjson_mut_val *contract = yyjson_mut_arr_add_obj(doc, list);
  yyjson_mut_obj_add_str(doc, contract, "name", served->name);
  yyjson_mut_obj_add_str(doc, contract, "version", served->version ? served->version : "v1");
  yyjson_mut_val *operations = yyjson_mut_obj_add_arr(doc, contract, "operations");
  strcpy(names, served->operations);
  for (char *name = strtok_r(names, " ", &save); name; name = strtok_r(NULL, " ", &save)) {
    yyjson_mut_val *operation = yyjson_mut_arr_add_obj(doc, operations);
    yyjson_mut_obj_add_strcpy(doc, operation, "name", name + (*name == '?'));
    if (!served->unmarked) yyjson_mut_obj_add_str(doc, operation, "surface", *name == '?' ? "observation" : "action");
  }
}

static char *descriptor(const struct guest *guest) {
  char revision[65];
  if (!own_digest(revision)) return NULL;
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *root = yyjson_mut_obj(doc), *identity, *list;
  yyjson_mut_doc_set_root(doc, root);
  yyjson_mut_obj_add_str(doc, root, "apiVersion", "ext.io.pc/v1");
  identity = yyjson_mut_obj_add_obj(doc, root, "identity");
  yyjson_mut_obj_add_str(doc, identity, "id", guest->id);
  yyjson_mut_obj_add_str(doc, identity, "revision", revision);
  yyjson_mut_obj_add_str(doc, identity, "version", guest->version);
  list = yyjson_mut_obj_add_arr(doc, root, "contracts");
  for (size_t i = 0; i < guest->contract_count; i++) add_contract(doc, list, &guest->contracts[i]);
  if (guest->signal) add_contract(doc, yyjson_mut_obj_add_arr(doc, root, "reverse"), guest->signal);
  char *text = yyjson_mut_write(doc, 0, NULL);
  yyjson_mut_doc_free(doc);
  return text;
}

static bool put_line(const char *data, size_t size) {
  flockfile(stdout); /* a signal is another thread's */
  bool ok = fwrite(data, 1, size, stdout) == size && putchar('\n') != EOF && !fflush(stdout);
  funlockfile(stdout);
  return ok;
}

void guest_signal(const struct guest *guest, const char *payload) {
  static atomic_uint issued;
  char deadline[32], *text;
  time_t until = time(NULL) + 30;
  struct tm utc;
  strftime(deadline, sizeof deadline, "%Y-%m-%dT%H:%M:%SZ", gmtime_r(&until, &utc));
  int n = asprintf(&text,
                   "{\"frame\":\"reverse_request\",\"apiVersion\":\"ext.io.pc/v1\",\"id\":\"g%u\",\"contract\":{\"name\":\"%s\",\"version\":\"%s\"},"
                   "\"operation\":\"%s\",\"deadline\":\"%s\",\"payload\":%s}",
                   atomic_fetch_add(&issued, 1) + 1, guest->signal->name, guest->signal->version ? guest->signal->version : "v1",
                   guest->signal->operations, deadline, payload);
  if (n < 0) return;
  put_line(text, (size_t)n);
  free(text);
}

/* The host's answer to a signal. */
static bool is_answer(const char *line, size_t size) {
  yyjson_doc *doc = yyjson_read(line, size, 0);
  bool is = yyjson_equals_str(yyjson_obj_get(yyjson_doc_get_root(doc), "frame"), "reverse_response");
  yyjson_doc_free(doc);
  return is;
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

int guest_serve(const struct guest *served) {
  char *described = descriptor(served), *line = NULL;
  ext_pledge_guest_options options = {.abi_version = EXT_PLEDGE_HOST_ABI_VERSION, .struct_size = sizeof options,
                                      .descriptor = (const uint8_t *)described, .descriptor_len = described ? strlen(described) : 0,
                                      .max_call_ms = served->max_call_ms, .handle = served->handle};
  ext_pledge_guest *guest;
  if (!described || ext_pledge_guest_create(&options, &guest) != EXT_PLEDGE_OK) {
    fprintf(stderr, "%s: the descriptor is not valid\n", served->id);
    free(described);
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
    if (served->signal && is_answer(line, (size_t)n - 1)) continue;
    ext_pledge_buffer out = {0};
    ok = ext_pledge_guest_invoke(guest, (const uint8_t *)line, (size_t)n - 1, served->max_call_ms, NULL, &out) == EXT_PLEDGE_OK &&
         out.len <= EXT_PLEDGE_HOST_MAX_FRAME && put_line((const char *)out.data, out.len);
    ext_pledge_buffer_free(&out);
  }
  ext_pledge_guest_destroy(guest);
  free(described);
  free(line);
  return ok ? 0 : 1;
}

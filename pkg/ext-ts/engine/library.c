/* The Node-API addon under library.mjs, for a Node.js without node:ffi: loads one of the engine's C
 * libraries by path and passes bytes to its six exports. It names no library and needs none to
 * build, only Node's headers:
 *   cc -std=c11 -O2 -shared -fPIC -I <node headers> library.c -o ext_library.node
 * (on macOS add -undefined dynamic_lookup). */
#define NAPI_VERSION 8
#include <node_api.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

typedef struct {
  uint32_t (*abi_version)(void);
  int32_t (*open)(const char *, size_t, uint64_t *);
  int32_t (*call)(uint64_t, const char *, const char *, size_t, char **, size_t *);
  int32_t (*close)(uint64_t);
  void (*release)(void *);
  const char *(*code_name)(int32_t);
} library;

static napi_value fail(napi_env env, const char *message) {
  bool pending = false;
  if (napi_is_exception_pending(env, &pending) == napi_ok && !pending)
    napi_throw_error(env, NULL, message);
  return NULL;
}

/* The NUL-terminated UTF-8 of a string argument, freed by the caller. */
static char *text(napi_env env, napi_value value, size_t *len) {
  size_t size = 0;
  char *out;
  if (napi_get_value_string_utf8(env, value, NULL, 0, &size) != napi_ok)
    return NULL;
  out = malloc(size + 1);
  if (out && napi_get_value_string_utf8(env, value, out, size + 1, len) != napi_ok) {
    free(out);
    return NULL;
  }
  return out;
}

static library *arguments(napi_env env, napi_callback_info info, size_t want, napi_value *args) {
  void *data = NULL;
  size_t count = want;
  if (napi_get_cb_info(env, info, &count, args, NULL, &data) != napi_ok || count < want)
    return NULL;
  return data;
}

static napi_value number(napi_env env, int64_t value) {
  napi_value out = NULL;
  return napi_create_int64(env, value, &out) == napi_ok ? out : fail(env, "out of memory");
}

/* [code, value] */
static napi_value pair(napi_env env, int32_t code, napi_value value) {
  napi_value out = NULL, first = number(env, code);
  if (!first || napi_create_array_with_length(env, 2, &out) != napi_ok ||
      napi_set_element(env, out, 0, first) != napi_ok || napi_set_element(env, out, 1, value) != napi_ok)
    return fail(env, "out of memory");
  return out;
}

static napi_value abi_version(napi_env env, napi_callback_info info) {
  library *lib = arguments(env, info, 0, NULL);
  return lib ? number(env, lib->abi_version()) : fail(env, "invalid arguments");
}

static napi_value code_name(napi_env env, napi_callback_info info) {
  napi_value args[1], out = NULL;
  library *lib = arguments(env, info, 1, args);
  int32_t code = 0;
  const char *name;
  if (!lib || napi_get_value_int32(env, args[0], &code) != napi_ok)
    return fail(env, "invalid arguments");
  name = lib->code_name(code);
  return napi_create_string_utf8(env, name ? name : "", NAPI_AUTO_LENGTH, &out) == napi_ok ? out : fail(env, "out of memory");
}

static napi_value open_object(napi_env env, napi_callback_info info) {
  napi_value args[1], value;
  library *lib = arguments(env, info, 1, args);
  size_t len = 0;
  char *config = lib ? text(env, args[0], &len) : NULL;
  uint64_t handle = 0;
  int32_t code;
  if (!config)
    return fail(env, "invalid arguments");
  code = lib->open(config, len, &handle);
  free(config);
  value = number(env, (int64_t)handle);
  return value ? pair(env, code, value) : NULL;
}

static napi_value call(napi_env env, napi_callback_info info) {
  napi_value args[3], value = NULL;
  library *lib = arguments(env, info, 3, args);
  int64_t handle = 0;
  size_t op_len = 0, len = 0, out_len = 0;
  char *op = NULL, *input = NULL, *out = NULL;
  int32_t code;
  napi_status status;
  if (!lib || napi_get_value_int64(env, args[0], &handle) != napi_ok || !(op = text(env, args[1], &op_len)) ||
      !(input = text(env, args[2], &len))) {
    free(op);
    return fail(env, "invalid arguments");
  }
  code = lib->call((uint64_t)handle, op, input, len, &out, &out_len);
  free(op);
  free(input);
  status = napi_create_string_utf8(env, out ? out : "", out ? out_len : 0, &value);
  lib->release(out);
  return status == napi_ok ? pair(env, code, value) : fail(env, "out of memory");
}

static napi_value close_object(napi_env env, napi_callback_info info) {
  napi_value args[1];
  library *lib = arguments(env, info, 1, args);
  int64_t handle = 0;
  if (!lib || napi_get_value_int64(env, args[0], &handle) != napi_ok)
    return fail(env, "invalid arguments");
  return number(env, lib->close((uint64_t)handle));
}

#ifdef _WIN32
static void *load(const char *path, char *why, size_t size) {
  void *module = NULL;
  int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
  wchar_t *wide = len > 0 ? malloc((size_t)len * sizeof *wide) : NULL;
  if (wide && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, len) > 0)
    module = (void *)LoadLibraryW(wide);
  if (!module)
    snprintf(why, size, "%.400s could not be loaded (error %lu)", path, (unsigned long)GetLastError());
  free(wide);
  return module;
}
#define SYMBOL(module, name) ((void *)GetProcAddress((HMODULE)(module), name))
#else
static void *load(const char *path, char *why, size_t size) {
  void *module = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (!module)
    snprintf(why, size, "%s", dlerror());
  return module;
}
#define SYMBOL(module, name) dlsym(module, name)
#endif

/* load(prefix, path): the library's exports as functions. It stays loaded, and so does the small table
 * of its functions, which JavaScript may still hold when everything else is gone. */
static napi_value load_library(napi_env env, napi_callback_info info) {
  napi_value args[2], out = NULL;
  size_t count = 2, len = 0, i;
  char *prefix = NULL, *path = NULL, why[1024] = "";
  void *module = NULL;
  library *lib = NULL;
  static const char *const names[] = {"abi_version", "open", "call", "close", "free", "code_name"};
  void *symbols[6];
  if (napi_get_cb_info(env, info, &count, args, NULL, NULL) != napi_ok || count < 2 ||
      !(prefix = text(env, args[0], &len)) || !(path = text(env, args[1], &len))) {
    free(prefix);
    return fail(env, "load needs a prefix and a path");
  }
  module = load(path, why, sizeof why);
  for (i = 0; module && i < 6; i++) {
    char name[256];
    int size = snprintf(name, sizeof name, "%s_%s", prefix, names[i]);
    symbols[i] = size > 0 && (size_t)size < sizeof name ? SYMBOL(module, name) : NULL;
    if (!symbols[i]) {
      snprintf(why, sizeof why, "%.400s is not %.100s: %.200s is missing", path, prefix, name);
      module = NULL;
    }
  }
  free(prefix);
  free(path);
  if (!module)
    return fail(env, why);
  lib = malloc(sizeof *lib);
  if (!lib)
    return fail(env, "out of memory");
  /* ISO C has no conversion from an object pointer to a function pointer. */
  memcpy(&lib->abi_version, &symbols[0], sizeof symbols[0]);
  memcpy(&lib->open, &symbols[1], sizeof symbols[1]);
  memcpy(&lib->call, &symbols[2], sizeof symbols[2]);
  memcpy(&lib->close, &symbols[3], sizeof symbols[3]);
  memcpy(&lib->release, &symbols[4], sizeof symbols[4]);
  memcpy(&lib->code_name, &symbols[5], sizeof symbols[5]);
  {
    const napi_property_descriptor functions[] = {
        {"abiVersion", NULL, abi_version, NULL, NULL, NULL, napi_enumerable, lib},
        {"codeName", NULL, code_name, NULL, NULL, NULL, napi_enumerable, lib},
        {"open", NULL, open_object, NULL, NULL, NULL, napi_enumerable, lib},
        {"call", NULL, call, NULL, NULL, NULL, napi_enumerable, lib},
        {"close", NULL, close_object, NULL, NULL, NULL, napi_enumerable, lib}};
    if (napi_create_object(env, &out) != napi_ok ||
        napi_define_properties(env, out, sizeof functions / sizeof functions[0], functions) != napi_ok)
      return fail(env, "out of memory");
  }
  return out;
}

NAPI_MODULE_INIT() {
  const napi_property_descriptor properties[] = {
      {"load", NULL, load_library, NULL, NULL, NULL, napi_enumerable, NULL}};
  if (napi_define_properties(env, exports, 1, properties) != napi_ok)
    return fail(env, "out of memory");
  return exports;
}

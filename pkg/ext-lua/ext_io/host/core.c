/* ext_io.host.core: the C module under the Lua host (ext_io.host).
 *
 * It loads the C engine's shared library (libext_pledge_host) at run time, so it is built against the
 * Lua headers and ext_pledge_host.h only and links to no engine. It moves bytes and policy decisions:
 * JSON is encoded and decoded in Lua (ext_io/host/init.lua), and every rule a host must get
 * right is the engine's.
 *
 * Policies run on the thread making the engine call (ext_pledge_host.h), which is the Lua thread that
 * called start or call here, so they are called on that lua_State with lua_pcall: an error or a
 * yield denies, and a policy that calls back into the same host is refused. Lua 5.1 to 5.5 and
 * LuaJIT.
 *
 * It also serves lua-source guests (engine:source): a tree of Lua source run in a Lua state of its
 * own, beside this one; see "source guests" below. */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L /* lstat, clock_gettime under -std=c99 */
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"
#ifdef LUA_JITLIBNAME /* LuaJIT */
#include "luajit.h"
#endif

#define EXT_PLEDGE_HOST_STATIC /* declarations only: every engine function is resolved at run time */
#include "ext_pledge_host.h"

#ifdef _WIN32
#include <wchar.h>
#include <windows.h>
#else
#include <dirent.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <time.h>
#endif

#if LUA_VERSION_NUM < 502
#define lua_rawlen lua_objlen
static void compat_setfuncs(lua_State *L, const luaL_Reg *l) {
  for (; l->name; l++) {
    lua_pushcfunction(L, l->func);
    lua_setfield(L, -2, l->name);
  }
}
#define luaL_setfuncs(L, l, n) compat_setfuncs(L, l)
#endif

#define WRITER_MT "ext_io.host.PackageWriter"
#define PEER_MT "ext_io.host.Peer"
#define STREAM_MT "ext_io.host.Stream"
#define ENGINE_MT "ext_io.host.Engine"
#define HOST_MT "ext_io.host.Host"
#define REGISTRY_MT "ext_io.host.Registry"
#define STDERR_CAPACITY 65536u

/* The engine functions a host uses, resolved from one loaded library. An engine is never
 * unloaded, as ctypes never unloads one: a host's callbacks and buffers belong to it. */
typedef struct {
  ext_pledge_status (*object_open)(const char *, size_t, uint64_t *);
  ext_pledge_status (*object_close)(uint64_t);
  ext_pledge_status (*object_call)(uint64_t, const char *, const char *, size_t, char **, size_t *);
  void (*object_free)(void *);
  ext_pledge_status (*open_stream)(ext_pledge_host *, const char *, size_t, uint64_t *);
  uint32_t (*abi_version)(void);
  ext_pledge_status (*create)(const ext_pledge_host_options *, const ext_pledge_backend_options *, ext_pledge_host **);
  ext_pledge_status (*start)(ext_pledge_host *, const ext_pledge_call_options *);
  ext_pledge_status (*call)(ext_pledge_host *, const uint8_t *, size_t, const ext_pledge_call_options *, ext_pledge_buffer *);
  ext_pledge_status (*call_progress)(ext_pledge_host *, const uint8_t *, size_t, const ext_pledge_call_options *,
                                     const ext_pledge_progress_options *, ext_pledge_buffer *);
  ext_pledge_status (*backend_progress)(ext_pledge_host *, const uint8_t *, size_t, int *);
  ext_pledge_status (*backend_reverse_admit)(ext_pledge_host *, const uint8_t *, size_t, ext_pledge_reverse_ticket **,
                                             ext_pledge_buffer *);
  ext_pledge_status (*backend_reverse_run)(ext_pledge_host *, ext_pledge_reverse_ticket *, const ext_pledge_cancel *,
                                           ext_pledge_buffer *);
  ext_pledge_status (*invoke)(ext_pledge_host *, const uint8_t *, size_t, const ext_pledge_call_options *, ext_pledge_buffer *);
  ext_pledge_status (*drain)(ext_pledge_host *, const ext_pledge_call_options *);
  void (*close)(ext_pledge_host *);
  void (*destroy)(ext_pledge_host *);
  ext_pledge_host_state (*state)(ext_pledge_host *);
  ext_pledge_status (*stderr_copy)(ext_pledge_host *, uint8_t *, size_t, size_t *);
  ext_pledge_status (*set_sandbox)(ext_pledge_host *, const uint8_t *, size_t);
  ext_pledge_status (*boundary)(ext_pledge_host *, ext_pledge_buffer *);
  void (*buffer_free)(ext_pledge_buffer *);
  ext_pledge_status (*shared_library)(const ext_pledge_shared_library_options *, ext_pledge_backend_extension_context *);
  ext_pledge_status (*set_services)(ext_pledge_host *, const ext_pledge_host_services *);
  ext_pledge_status (*set_reverse_mode)(ext_pledge_host *, uint32_t);
  ext_pledge_status (*serve_reverse)(ext_pledge_host *, const ext_pledge_call_options *);
  ext_pledge_status (*registry_create)(ext_pledge_registry **);
  ext_pledge_status (*registry_register)(ext_pledge_registry *, const char *, const char *, ext_pledge_host *);
  ext_pledge_status (*registry_unregister)(ext_pledge_registry *, const char *, const char *);
  ext_pledge_status (*registry_route)(ext_pledge_registry *, const ext_pledge_registry_edge *);
  ext_pledge_status (*registry_attach)(ext_pledge_registry *, ext_pledge_host *, const ext_pledge_host_services *);
  void (*registry_destroy)(ext_pledge_registry *);
  ext_pledge_status (*sha256)(const uint8_t *, size_t, uint8_t[32]);
  ext_pledge_status (*directory_digest)(const char *, uint8_t[32]);
  int (*cancel_is_signaled)(const ext_pledge_cancel *); /* optional */
} engine_api;

typedef struct {
  const engine_api *api;
} engine_ud;

/* A host. The policies' Lua functions are held in the registry; L is the thread of the engine
 * call in progress (NULL between calls), so a policy runs only inside one. */
/* A guest registry, counted: its userdata, each host attached to it and each contract
 * registered in it hold a reference, so the native registry is freed only once none of them can
 * call into it, whatever order the collector frees them in. */
typedef struct registration registration;
typedef struct {
  const engine_api *api;
  ext_pledge_registry *handle;
  int refs;
  registration *entries;
} registry_ref;

typedef struct host_ud host_ud;
struct registration {
  registry_ref *registry;
  host_ud *host;
  int host_ref; /* a strong reference: a registered host lives until it leaves */
  char *name, *version;
  registration *next_in_registry, *next_in_host;
};

static void registry_release(registry_ref *r) {
  if (r && --r->refs == 0) {
    r->api->registry_destroy(r->handle);
    free(r);
  }
}

struct host_ud {
  const engine_api *api;
  ext_pledge_host *handle;
  lua_State *L;
  int verify, authorize; /* registry references, or LUA_NOREF to allow */
  int busy;
  /* Reverse services: references to the hooks, or LUA_NOREF. In the engine's caller-thread mode
   * they run on the thread of an engine call in progress. */
  int reverse_authorize, reverse_handle;
  int source_ref;            /* a reference to the registry userdata this host is a source of */
  registry_ref *source_of;   /* its native registry, counted */
  registration *registrations;
  struct stream_ud *streams; /* its event streams, closed before the engine's host is destroyed */
};

/* An event stream of a host (host:open_stream): the engine's stream object. */
typedef struct stream_ud {
  host_ud *host; /* NULL once released */
  int host_ref;  /* a strong reference: the host lives as long as its stream */
  uint64_t handle;
  struct stream_ud *next;
} stream_ud;

static void stream_release(lua_State *L, stream_ud *s) {
  host_ud *h = s->host;
  stream_ud **at;
  if (!h) return;
  for (at = &h->streams; *at && *at != s; at = &(*at)->next) {}
  if (*at) *at = s->next;
  s->host = NULL;
  h->api->object_close(s->handle);
  luaL_unref(L, LUA_REGISTRYINDEX, s->host_ref);
}

/* The Lua thread of the innermost engine call in progress: a registry forward call reaches
 * another host from C, inside a call on this one, and that host's policies and hooks run here. */
static lua_State *active_L;

static const char *const status_names[] = {
    "ok",       "invalid",  "denied",   "mismatch", "unsupported", "closed",   "timeout",
    "io",       "nomem",    "draining", "not_found", "ambiguous",  "canceled", "updating",
    "capacity", "sequence", "protocol", "expired",  "exists",      "missing",
};
static const char *const state_names[] = {"created", "ready", "draining", "closed", "failed"};

static const char *status_name(ext_pledge_status s) {
  return s >= 0 && (size_t)s < sizeof status_names / sizeof *status_names ? status_names[s] : "unknown";
}

/* Raises the host failure as a table that ext_io.host turns into a HostError:
 * {host_error = true, code = <number>, status = <name>, action = <string>}. */
static int raise_status(lua_State *L, ext_pledge_status s, const char *action) {
  lua_newtable(L);
  lua_pushboolean(L, 1);
  lua_setfield(L, -2, "host_error");
  lua_pushinteger(L, s);
  lua_setfield(L, -2, "code");
  lua_pushstring(L, status_name(s));
  lua_setfield(L, -2, "status");
  lua_pushstring(L, action);
  lua_setfield(L, -2, "action");
  return lua_error(L);
}

/* ---- loading the engine ---- */

static void *library_open(const char *path, char *why, size_t n) {
#ifdef _WIN32
  int wide = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
  wchar_t *w;
  HMODULE m;
  if (wide <= 0) {
    snprintf(why, n, "the path is not UTF-8");
    return NULL;
  }
  w = (wchar_t *)malloc((size_t)wide * sizeof *w);
  if (!w) {
    snprintf(why, n, "out of memory");
    return NULL;
  }
  MultiByteToWideChar(CP_UTF8, 0, path, -1, w, wide);
  m = LoadLibraryExW(w, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (!m) m = LoadLibraryW(w); /* a bare name: the default search order */
  free(w);
  if (!m) snprintf(why, n, "LoadLibrary failed (%lu)", (unsigned long)GetLastError());
  return (void *)m;
#else
  void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (!h) {
    const char *e = dlerror();
    snprintf(why, n, "%s", e ? e : "dlopen failed");
  }
  return h;
#endif
}

static void *library_symbol(void *lib, const char *name) {
#ifdef _WIN32
  return (void *)GetProcAddress((HMODULE)lib, name);
#else
  return dlsym(lib, name);
#endif
}

/* core.open(path) -> engine. Raises a string error naming what failed. */
static int core_open(lua_State *L) {
  const char *path = luaL_checkstring(L, 1);
  char why[512] = {0};
  engine_api *api;
  engine_ud *ud;
  void *lib = library_open(path, why, sizeof why);
  if (!lib) return luaL_error(L, "the ext engine library could not be loaded from %s: %s", path, why);
  api = (engine_api *)calloc(1, sizeof *api);
  if (!api) return luaL_error(L, "out of memory");
#define RESOLVE(field, name)                                                                   \
  do {                                                                                         \
    *(void **)(&api->field) = library_symbol(lib, name);                                       \
    if (!api->field) {                                                                         \
      free(api);                                                                               \
      return luaL_error(L, "%s is not an ext engine library: %s is missing", path, name);      \
    }                                                                                          \
  } while (0)
  RESOLVE(abi_version, "ext_pledge_host_abi_version");
  if (api->abi_version() != EXT_PLEDGE_HOST_ABI_VERSION) {
    unsigned got = api->abi_version();
    free(api);
    return luaL_error(L, "ext engine ABI %d, this module needs %d", (int)got, (int)EXT_PLEDGE_HOST_ABI_VERSION);
  }
  RESOLVE(create, "ext_pledge_host_create");
  RESOLVE(start, "ext_pledge_host_start_with_options");
  RESOLVE(call, "ext_pledge_host_call");
  RESOLVE(call_progress, "ext_pledge_host_call_progress");
  RESOLVE(backend_progress, "ext_pledge_host_backend_progress");
  RESOLVE(backend_reverse_admit, "ext_pledge_host_backend_reverse_admit");
  RESOLVE(backend_reverse_run, "ext_pledge_host_backend_reverse_run");
  RESOLVE(invoke, "ext_pledge_host_invoke_with_options");
  RESOLVE(drain, "ext_pledge_host_drain_with_options");
  RESOLVE(close, "ext_pledge_host_close");
  RESOLVE(destroy, "ext_pledge_host_destroy");
  RESOLVE(state, "ext_pledge_host_get_state");
  RESOLVE(stderr_copy, "ext_pledge_host_process_stderr");
  RESOLVE(set_sandbox, "ext_pledge_host_set_sandbox");
  RESOLVE(boundary, "ext_pledge_host_boundary");
  RESOLVE(buffer_free, "ext_pledge_buffer_free");
  RESOLVE(shared_library, "ext_pledge_shared_library_backend_create");
  RESOLVE(set_services, "ext_pledge_host_set_services");
  RESOLVE(set_reverse_mode, "ext_pledge_host_set_reverse_mode");
  RESOLVE(serve_reverse, "ext_pledge_host_serve_reverse");
  RESOLVE(registry_create, "ext_pledge_registry_create");
  RESOLVE(registry_register, "ext_pledge_registry_register");
  RESOLVE(registry_unregister, "ext_pledge_registry_unregister");
  RESOLVE(registry_route, "ext_pledge_registry_route");
  RESOLVE(registry_attach, "ext_pledge_registry_attach");
  RESOLVE(registry_destroy, "ext_pledge_registry_destroy");
  RESOLVE(sha256, "ext_pledge_sha256");
  RESOLVE(directory_digest, "ext_pledge_directory_digest");
#undef RESOLVE
  *(void **)(&api->cancel_is_signaled) = library_symbol(lib, "ext_pledge_cancel_is_signaled");
  *(void **)(&api->object_open) = library_symbol(lib, "ext_pledge_open");
  *(void **)(&api->object_close) = library_symbol(lib, "ext_pledge_close");
  *(void **)(&api->object_call) = library_symbol(lib, "ext_pledge_call");
  *(void **)(&api->object_free) = library_symbol(lib, "ext_pledge_free");
  *(void **)(&api->open_stream) = library_symbol(lib, "ext_pledge_host_open_stream");
  ud = (engine_ud *)lua_newuserdata(L, sizeof *ud);
  ud->api = api; /* never freed: the library stays loaded, and so does its table */
  luaL_getmetatable(L, ENGINE_MT);
  lua_setmetatable(L, -2);
  return 1;
}

/* ---- policies ---- */

/* Calls the policy with the borrowed JSON as a string; a true result allows. Anything else, an
 * error, or a call outside an engine call denies. Never unwinds into the engine. */
static int32_t run_policy(host_ud *h, int ref, const uint8_t *json, size_t len) {
  lua_State *L = h->L ? h->L : active_L;
  int top, allowed;
  if (ref == LUA_NOREF) return 0;
  if (!L) return 1;
  top = lua_gettop(L);
  if (!lua_checkstack(L, 3)) return 1;
  lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
  lua_pushlstring(L, (const char *)json, len);
  allowed = lua_pcall(L, 1, 1, 0) == 0 && lua_toboolean(L, -1);
  lua_settop(L, top);
  return allowed ? 0 : 1;
}

static int32_t verify_cb(void *user, const uint8_t *json, size_t len) {
  host_ud *h = (host_ud *)user;
  return run_policy(h, h->verify, json, len);
}

static int32_t authorize_cb(void *user, const uint8_t *json, size_t len) {
  host_ud *h = (host_ud *)user;
  return run_policy(h, h->authorize, json, len);
}

/* ---- creating hosts ---- */

static engine_ud *check_engine(lua_State *L) { return (engine_ud *)luaL_checkudata(L, 1, ENGINE_MT); }

static int policy_ref(lua_State *L, int index) {
  if (lua_isnoneornil(L, index)) return LUA_NOREF;
  luaL_checktype(L, index, LUA_TFUNCTION);
  lua_pushvalue(L, index);
  return luaL_ref(L, LUA_REGISTRYINDEX);
}

/* Pushes a new, empty host bound to engine and its policies (stack index 3 and 4). */
static host_ud *new_host(lua_State *L, const engine_api *api, int verify_index, int authorize_index) {
  host_ud *h = (host_ud *)lua_newuserdata(L, sizeof *h);
  memset(h, 0, sizeof *h);
  h->api = api;
  h->verify = LUA_NOREF;
  h->authorize = LUA_NOREF;
  h->reverse_authorize = h->reverse_handle = h->source_ref = LUA_NOREF;
  luaL_getmetatable(L, HOST_MT);
  lua_setmetatable(L, -2);
  h->verify = policy_ref(L, verify_index);
  h->authorize = policy_ref(L, authorize_index);
  return h;
}

static ext_pledge_status create_host(host_ud *h, const char *descriptor, size_t len,
                              const ext_pledge_backend_options *backend) {
  ext_pledge_host_options options;
  ext_pledge_status s;
  memset(&options, 0, sizeof options);
  options.abi_version = EXT_PLEDGE_HOST_ABI_VERSION;
  options.struct_size = (uint32_t)sizeof options;
  options.descriptor = (const uint8_t *)descriptor;
  options.descriptor_len = len;
  options.verify = verify_cb;
  options.authorize = authorize_cb;
  options.user = h;
  s = h->api->create(&options, backend, &h->handle);
  /* Lua runs only on the thread that called into it, so every host runs its reverse hooks and
   * hands over its progress events there (EXT_PLEDGE_HOST_REVERSE_CALLER_THREAD), whether or not it
   * serves reverse calls: a process that declares reverse operations is read on an engine thread.
   * It fails only for a host that has started, or a mode it does not know. */
  if (!s) (void)h->api->set_reverse_mode(h->handle, EXT_PLEDGE_HOST_REVERSE_CALLER_THREAD);
  return s;
}

/* Reads an array of strings at index into a NULL-free array; returns its count. */
static size_t string_array(lua_State *L, int index, const char ***out) {
  size_t n, i;
  const char **items;
  *out = NULL;
  if (lua_isnoneornil(L, index)) return 0;
  luaL_checktype(L, index, LUA_TTABLE);
  n = lua_rawlen(L, index);
  if (n == 0) return 0;
  items = (const char **)lua_newuserdata(L, n * sizeof *items); /* collected with the call */
  for (i = 0; i < n; i++) {
    lua_rawgeti(L, index, (int)(i + 1));
    if (lua_type(L, -1) != LUA_TSTRING) luaL_error(L, "every entry of argument %d must be a string", index);
    items[i] = lua_tostring(L, -1);
    lua_pop(L, 1); /* still referenced by the table */
  }
  *out = items;
  return n;
}

/* engine:process(descriptor, executable, arguments, environment, working_directory,
 *                stderr_bytes, verify, authorize) -> host */
static int engine_process(lua_State *L) {
  engine_ud *e = check_engine(L);
  size_t len;
  const char *descriptor = luaL_checklstring(L, 2, &len);
  const char *executable = luaL_checkstring(L, 3);
  const char *working = luaL_optstring(L, 6, NULL);
  lua_Integer stderr_bytes = luaL_optinteger(L, 7, 4096);
  ext_pledge_jsonline_process_launch launch;
  ext_pledge_backend_options backend;
  host_ud *h;
  ext_pledge_status s;
  luaL_argcheck(L, stderr_bytes >= 0 && stderr_bytes <= 0xFFFFFFFF, 7, "out of range");
  memset(&launch, 0, sizeof launch);
  launch.struct_size = (uint32_t)sizeof launch;
  launch.executable = executable;
  launch.argument_count = string_array(L, 4, (const char ***)&launch.arguments);
  launch.environment_count = string_array(L, 5, (const char ***)&launch.environment);
  launch.working_directory = working;
  launch.stderr_bytes = (uint32_t)stderr_bytes;
  memset(&backend, 0, sizeof backend);
  backend.struct_size = (uint32_t)sizeof backend;
  backend.kind = EXT_PLEDGE_BACKEND_JSONLINE_PROCESS_LAUNCH;
  backend.config = &launch;
  backend.config_size = sizeof launch;
  h = new_host(L, e->api, 8, 9);
  s = create_host(h, descriptor, len, &backend);
  if (s) return raise_status(L, s, "create");
  return 1;
}

/* engine:shared_library(descriptor, path, verify, authorize) -> host */
static int engine_shared_library(lua_State *L) {
  engine_ud *e = check_engine(L);
  size_t len;
  const char *descriptor = luaL_checklstring(L, 2, &len);
  ext_pledge_shared_library_options options;
  ext_pledge_backend_extension_context ext;
  ext_pledge_backend_options backend;
  host_ud *h;
  ext_pledge_status s;
  options.struct_size = (uint32_t)sizeof options;
  options.path = luaL_checkstring(L, 3);
  h = new_host(L, e->api, 4, 5);
  memset(&ext, 0, sizeof ext);
  s = e->api->shared_library(&options, &ext);
  if (s) return raise_status(L, s, "shared library");
  memset(&backend, 0, sizeof backend);
  backend.struct_size = (uint32_t)sizeof backend;
  backend.kind = EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT;
  backend.config = &ext;
  backend.config_size = sizeof ext;
  s = create_host(h, descriptor, len, &backend);
  if (s) {
    ext.release(ext.user); /* ownership stays with the caller on a failed create */
    return raise_status(L, s, "create");
  }
  return 1;
}

/* ---- source guests (lua-source) ----
 *
 * A guest shipped as Lua source runs in the host's process, in a Lua state of its own
 * (docs/adr-source-guests.md). The backend is an engine extension: the engine runs the
 * policies, the handshake check, validation, deadlines and the session's lifecycle, and calls
 * connect and invoke on the thread of the engine call, one at a time.
 *
 * connect reads the tree once into memory, refusing links and special files, holds what it read
 * to the artifact's digest (the directory digest over the bytes read, never the files again),
 * makes the guest's state and evaluates the tree's init.lua there, as text, through ext_io.source.
 * A count hook stops guest code at the call's deadline, when the session closes, or when the call
 * is canceled: it raises an error at every instruction from then on, so no pcall in the guest can
 * keep it running. LuaJIT runs no hooks inside compiled traces, so on LuaJIT the guest's state
 * runs with its compiler off. No C function is interrupted (string.rep, a pattern match), and
 * nothing bounds the state's memory. */

#define SOURCE_MAX_BYTES (16u << 20)
#define SOURCE_MAX_FILES 4096u
#define SOURCE_MAX_DEPTH 64
#define SOURCE_HOOK_COUNT 1000

typedef struct {
  char *path; /* slash path below the tree */
  char *data;
  size_t len;
} source_file;

typedef struct {
  const engine_api *api;
  char *dir;
  char digest[65];     /* lowercase hex */
  char *package_path;  /* package.path inside the guest's state */
  char **grants;
  size_t grant_count;
  size_t max_bytes, max_files;
  lua_State *G;        /* the guest's own state, from connect */
  ext_pledge_host *host; /* the host it serves, which takes its progress and reverse frames */
  int runner;          /* a reference in G's registry */
  volatile int closing;
  ext_pledge_status stopped; /* why the hook stopped a call (0: it has not); the state is then
                              * inconsistent and takes no further calls */
  int broken;          /* no further calls */
  uint64_t deadline_ms;
  const ext_pledge_cancel *cancel;
  /* reading the tree */
  source_file *files;
  size_t file_count, file_cap, total;
} source_backend;

static char source_hook_key;

static uint64_t monotonic_ms(void) {
#ifdef _WIN32
  return (uint64_t)GetTickCount64();
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
#endif
}

static char *copy_bytes(const char *s, size_t n) {
  char *out = (char *)malloc(n + 1);
  if (!out) return NULL;
  memcpy(out, s, n);
  out[n] = 0;
  return out;
}

static void source_free_files(source_backend *b) {
  size_t i;
  for (i = 0; i < b->file_count; i++) {
    free(b->files[i].path);
    free(b->files[i].data);
  }
  free(b->files);
  b->files = NULL;
  b->file_count = b->file_cap = b->total = 0;
}

/* Adds one file's bytes; the path is the slash path below the tree. */
static ext_pledge_status source_add(source_backend *b, const char *relative, char *data, size_t len) {
  source_file *f;
  if (strchr(relative, '\r') || strchr(relative, '\n')) {
    free(data);
    return EXT_PLEDGE_INVALID;
  }
  if (b->file_count >= b->max_files || len > b->max_bytes - b->total) {
    free(data);
    return EXT_PLEDGE_INVALID;
  }
  if (b->file_count == b->file_cap) {
    size_t cap = b->file_cap ? b->file_cap * 2 : 16;
    source_file *grown = (source_file *)realloc(b->files, cap * sizeof *grown);
    if (!grown) {
      free(data);
      return EXT_PLEDGE_NOMEM;
    }
    b->files = grown;
    b->file_cap = cap;
  }
  f = &b->files[b->file_count];
  f->path = copy_bytes(relative, strlen(relative));
  if (!f->path) {
    free(data);
    return EXT_PLEDGE_NOMEM;
  }
  f->data = data;
  f->len = len;
  b->file_count++;
  b->total += len;
  return EXT_PLEDGE_OK;
}

/* Reads at most limit + 1 bytes of an open file. */
static ext_pledge_status source_read_stream(FILE *fp, size_t limit, char **out, size_t *out_len) {
  size_t cap = 4096, len = 0;
  char *data = (char *)malloc(cap);
  if (!data) return EXT_PLEDGE_NOMEM;
  for (;;) {
    size_t got;
    if (len == cap) {
      char *grown;
      if (len > limit) break;
      cap *= 2;
      grown = (char *)realloc(data, cap);
      if (!grown) {
        free(data);
        return EXT_PLEDGE_NOMEM;
      }
      data = grown;
    }
    got = fread(data + len, 1, cap - len, fp);
    len += got;
    if (got == 0) break;
  }
  if (ferror(fp)) {
    free(data);
    return EXT_PLEDGE_IO;
  }
  *out = data;
  *out_len = len;
  return EXT_PLEDGE_OK;
}

static size_t source_remaining(const source_backend *b) { return b->max_bytes - b->total; }

#ifdef _WIN32
#ifndef WC_ERR_INVALID_CHARS
#define WC_ERR_INVALID_CHARS 0x80 /* Vista and later; some headers hide it */
#endif
static wchar_t *wide_of(const char *s) {
  int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
  wchar_t *w;
  if (n <= 0) return NULL;
  w = (wchar_t *)malloc((size_t)n * sizeof *w);
  if (w) MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n);
  return w;
}

static char *utf8_of(const wchar_t *w) {
  int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, -1, NULL, 0, NULL, NULL);
  char *s;
  if (n <= 0) return NULL;
  s = (char *)malloc((size_t)n);
  if (s) WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL);
  return s;
}

static ext_pledge_status source_walk(source_backend *b, const char *dir, const char *relative, int depth) {
  char *pattern;
  wchar_t *wpattern;
  WIN32_FIND_DATAW entry;
  HANDLE find;
  ext_pledge_status s = EXT_PLEDGE_OK;
  size_t n;
  if (depth > SOURCE_MAX_DEPTH) return EXT_PLEDGE_INVALID;
  n = strlen(dir);
  pattern = (char *)malloc(n + 3);
  if (!pattern) return EXT_PLEDGE_NOMEM;
  memcpy(pattern, dir, n);
  memcpy(pattern + n, "\\*", 3);
  wpattern = wide_of(pattern);
  free(pattern);
  if (!wpattern) return EXT_PLEDGE_INVALID;
  find = FindFirstFileW(wpattern, &entry);
  free(wpattern);
  if (find == INVALID_HANDLE_VALUE) return EXT_PLEDGE_IO;
  do {
    char *name, *path, *rel;
    size_t nl, rl;
    if (wcscmp(entry.cFileName, L".") == 0 || wcscmp(entry.cFileName, L"..") == 0) continue;
    if (entry.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
      s = EXT_PLEDGE_INVALID; /* a link */
      break;
    }
    name = utf8_of(entry.cFileName);
    if (!name) {
      s = EXT_PLEDGE_INVALID;
      break;
    }
    nl = strlen(name);
    rl = strlen(relative);
    path = (char *)malloc(n + nl + 2);
    rel = (char *)malloc(rl + nl + 2);
    if (!path || !rel) {
      free(name);
      free(path);
      free(rel);
      s = EXT_PLEDGE_NOMEM;
      break;
    }
    sprintf(path, "%s\\%s", dir, name);
    if (rl) sprintf(rel, "%s/%s", relative, name);
    else memcpy(rel, name, nl + 1);
    free(name);
    if (entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      s = source_walk(b, path, rel, depth + 1);
    } else {
      wchar_t *wpath = wide_of(path);
      FILE *fp = wpath ? _wfopen(wpath, L"rb") : NULL;
      free(wpath);
      if (!fp) {
        s = EXT_PLEDGE_IO;
      } else {
        char *data;
        size_t len;
        s = source_read_stream(fp, source_remaining(b), &data, &len);
        fclose(fp);
        if (!s) s = source_add(b, rel, data, len);
      }
    }
    free(path);
    free(rel);
  } while (!s && FindNextFileW(find, &entry));
  FindClose(find);
  return s;
}
#else
static ext_pledge_status source_walk(source_backend *b, const char *dir, const char *relative, int depth) {
  DIR *d;
  struct dirent *entry;
  ext_pledge_status s = EXT_PLEDGE_OK;
  size_t n = strlen(dir), rl = strlen(relative);
  if (depth > SOURCE_MAX_DEPTH) return EXT_PLEDGE_INVALID;
  d = opendir(dir);
  if (!d) return EXT_PLEDGE_IO;
  while (!s && (entry = readdir(d)) != NULL) {
    struct stat st;
    size_t nl = strlen(entry->d_name);
    char *path, *rel;
    if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
    path = (char *)malloc(n + nl + 2);
    rel = (char *)malloc(rl + nl + 2);
    if (!path || !rel) {
      free(path);
      free(rel);
      s = EXT_PLEDGE_NOMEM;
      break;
    }
    snprintf(path, n + nl + 2, "%s/%s", dir, entry->d_name);
    if (rl) snprintf(rel, rl + nl + 2, "%s/%s", relative, entry->d_name);
    else memcpy(rel, entry->d_name, nl + 1);
    if (lstat(path, &st) != 0) {
      s = EXT_PLEDGE_IO;
    } else if (S_ISDIR(st.st_mode)) {
      s = source_walk(b, path, rel, depth + 1);
    } else if (!S_ISREG(st.st_mode)) {
      s = EXT_PLEDGE_INVALID; /* a link or a special file */
    } else {
      FILE *fp = fopen(path, "rb");
      if (!fp) {
        s = EXT_PLEDGE_IO;
      } else {
        char *data;
        size_t len;
        s = source_read_stream(fp, source_remaining(b), &data, &len);
        fclose(fp);
        if (!s) s = source_add(b, rel, data, len);
      }
    }
    free(path);
    free(rel);
  }
  closedir(d);
  return s;
}
#endif

static int source_file_order(const void *a, const void *b) {
  return strcmp(((const source_file *)a)->path, ((const source_file *)b)->path);
}

static void hex_of(const uint8_t digest[32], char out[65]) {
  static const char digits[] = "0123456789abcdef";
  int i;
  for (i = 0; i < 32; i++) {
    out[2 * i] = digits[digest[i] >> 4];
    out[2 * i + 1] = digits[digest[i] & 15];
  }
  out[64] = 0;
}

/* The directory digest of the files read: SHA-256 over "./<path> <file sha256>\n" in path order,
 * the engine's ext_pledge_directory_digest computed over these bytes. */
static ext_pledge_status source_digest(source_backend *b, char out[65]) {
  size_t i, size = 0, at = 0;
  char *lines;
  uint8_t digest[32];
  ext_pledge_status s;
  qsort(b->files, b->file_count, sizeof *b->files, source_file_order);
  for (i = 0; i < b->file_count; i++) size += strlen(b->files[i].path) + 68;
  lines = (char *)malloc(size + 1);
  if (!lines) return EXT_PLEDGE_NOMEM;
  for (i = 0; i < b->file_count; i++) {
    char hex[65];
    size_t pl = strlen(b->files[i].path);
    s = b->api->sha256((const uint8_t *)b->files[i].data, b->files[i].len, digest);
    if (s) {
      free(lines);
      return s;
    }
    hex_of(digest, hex);
    memcpy(lines + at, "./", 2);
    memcpy(lines + at + 2, b->files[i].path, pl);
    lines[at + 2 + pl] = ' ';
    memcpy(lines + at + 3 + pl, hex, 64);
    lines[at + 67 + pl] = '\n';
    at += pl + 68;
  }
  s = b->api->sha256((const uint8_t *)lines, at, digest);
  free(lines);
  if (!s) hex_of(digest, out);
  return s;
}

static source_backend *source_of(lua_State *G) {
  source_backend *b;
  lua_pushlightuserdata(G, &source_hook_key);
  lua_rawget(G, LUA_REGISTRYINDEX);
  b = (source_backend *)lua_touserdata(G, -1);
  lua_pop(G, 1);
  return b;
}

static void source_hook(lua_State *G, lua_Debug *ar) {
  source_backend *b = source_of(G);
  (void)ar;
  if (!b) return;
  if (!b->stopped) {
    if (b->closing) b->stopped = EXT_PLEDGE_CLOSED;
    else if (b->cancel && b->api->cancel_is_signaled && b->api->cancel_is_signaled(b->cancel)) b->stopped = EXT_PLEDGE_CANCELED;
    else if (monotonic_ms() >= b->deadline_ms) b->stopped = EXT_PLEDGE_TIMEOUT;
    else return;
    lua_sethook(G, source_hook, LUA_MASKCOUNT, 1); /* from now on, at every instruction */
  }
  luaL_error(G, "%s", b->stopped == EXT_PLEDGE_CLOSED     ? "the session is closed"
                      : b->stopped == EXT_PLEDGE_CANCELED ? "the call was canceled"
                                                          : "deadline exceeded");
}

/* load_text(text, chunkname, env) -> function: loads Lua source, never bytecode, with env as
 * its environment. */
static int source_load_text(lua_State *G) {
  size_t len;
  const char *text = luaL_checklstring(G, 1, &len);
  const char *name = luaL_checkstring(G, 2);
  int s;
  luaL_checktype(G, 3, LUA_TTABLE);
  if (len > 0 && text[0] == '\033') return luaL_error(G, "%s: a source guest is loaded as text, not bytecode", name);
#if LUA_VERSION_NUM >= 502
  s = luaL_loadbufferx(G, text, len, name, "t");
#else
  s = luaL_loadbuffer(G, text, len, name);
#endif
  if (s != 0) return lua_error(G);
  lua_pushvalue(G, 3);
#if LUA_VERSION_NUM >= 502
  if (!lua_setupvalue(G, -2, 1)) lua_pop(G, 1); /* _ENV */
#else
  lua_setfenv(G, -2);
#endif
  return 1;
}

static void source_open_lib(lua_State *G, const char *name, lua_CFunction open) {
#if LUA_VERSION_NUM >= 502
  luaL_requiref(G, name, open, 1);
  lua_pop(G, 1);
#else
  lua_pushcfunction(G, open);
  lua_pushstring(G, name);
  lua_call(G, 1, 0);
#endif
}

static int source_granted(const source_backend *b, const char *name) {
  size_t i;
  for (i = 0; i < b->grant_count; i++)
    if (strcmp(b->grants[i], name) == 0) return 1;
  return 0;
}

/* frames.progress(frame) -> true, or false and the status: a progress frame of the call in flight,
 * handed to the engine, which checks it and passes it to the host's progress function. */
static int source_frame_progress(lua_State *G) {
  source_backend *b = (source_backend *)lua_touserdata(G, lua_upvalueindex(1));
  size_t len;
  const char *frame = luaL_checklstring(G, 1, &len);
  ext_pledge_status s = b->closing || !b->host ? EXT_PLEDGE_CLOSED
                                               : b->api->backend_progress(b->host, (const uint8_t *)frame, len, NULL);
  if (!s) {
    lua_pushboolean(G, 1);
    return 1;
  }
  lua_pushboolean(G, 0);
  lua_pushstring(G, status_name(s));
  return 2;
}

/* frames.reverse(frame) -> the reverse_response, or nil and the status: a reverse request,
 * admitted or refused by the engine, and when admitted its hooks run here, on this thread, before
 * the answer comes back. */
static int source_frame_reverse(lua_State *G) {
  source_backend *b = (source_backend *)lua_touserdata(G, lua_upvalueindex(1));
  size_t len;
  const char *frame = luaL_checklstring(G, 1, &len);
  ext_pledge_reverse_ticket *ticket = NULL;
  ext_pledge_buffer answer = {NULL, 0};
  ext_pledge_status s;
  if (b->closing || !b->host) {
    s = EXT_PLEDGE_CLOSED;
  } else {
    s = b->api->backend_reverse_admit(b->host, (const uint8_t *)frame, len, &ticket, &answer);
    if (!s && ticket) s = b->api->backend_reverse_run(b->host, ticket, NULL, &answer);
  }
  if (s) {
    if (answer.data) b->api->buffer_free(&answer);
    lua_pushnil(G);
    lua_pushstring(G, status_name(s));
    return 2;
  }
  lua_pushlstring(G, answer.data ? (const char *)answer.data : "", answer.len);
  if (answer.data) b->api->buffer_free(&answer);
  return 1;
}

/* Runs fn on G under the hook, with the call's deadline and cancellation. Returns the status of
 * lua_pcall; a call the hook stopped breaks the backend. */
static int source_pcall(source_backend *b, const ext_pledge_call_options *o, int args, int results) {
  int s;
  uint32_t timeout = o && o->timeout_ms ? o->timeout_ms : 0xFFFFFFFFu;
  b->deadline_ms = monotonic_ms() + timeout;
  b->cancel = o ? o->cancel : NULL;
  lua_sethook(b->G, source_hook, LUA_MASKCOUNT, SOURCE_HOOK_COUNT);
  s = lua_pcall(b->G, args, results, 0);
  lua_sethook(b->G, NULL, 0, 0);
  b->cancel = NULL;
  if (b->stopped) {
    b->broken = 1;
    if (s == 0) { /* the hook stopped a coroutine, and the guest went on without it */
      lua_pop(b->G, results);
      lua_pushliteral(b->G, "stopped");
      s = LUA_ERRRUN;
    }
  }
  return s;
}

/* The status a failed call reports: why the hook stopped it, else fallback. */
static ext_pledge_status source_failure(source_backend *b, ext_pledge_status fallback) {
  return b->stopped ? b->stopped : fallback;
}

static ext_pledge_status source_connect(void *user, const ext_pledge_call_options *o, ext_pledge_emit emit, void *context) {
  source_backend *b = (source_backend *)user;
  ext_pledge_status s;
  char digest[65];
  lua_State *G;
  size_t i, len;
  const char *text;
  if (b->closing) return EXT_PLEDGE_CLOSED;
  if (b->G) return EXT_PLEDGE_INVALID;
  /* The tree, once, into memory, and held to its digest. */
  s = source_walk(b, b->dir, "", 0);
  if (!s) s = source_digest(b, digest);
  if (!s && strcmp(digest, b->digest) != 0) s = EXT_PLEDGE_MISMATCH;
  if (s) {
    source_free_files(b);
    return s;
  }
  G = luaL_newstate();
  if (!G) {
    source_free_files(b);
    return EXT_PLEDGE_NOMEM;
  }
  b->G = G;
#ifdef LUA_JITLIBNAME
  /* A compiled trace runs no hooks, so the guest's state runs interpreted and the deadline holds.
   * Opening the jit library is what turns LuaJIT's compiler on, and this state never opens it;
   * the compiler is switched off here as well, so no later change can turn it on. The host's own
   * state keeps its compiler. */
  luaJIT_setmode(G, 0, LUAJIT_MODE_ENGINE | LUAJIT_MODE_OFF);
#endif
#if LUA_VERSION_NUM >= 502
  source_open_lib(G, "_G", luaopen_base);
  source_open_lib(G, LUA_COLIBNAME, luaopen_coroutine);
#else
  source_open_lib(G, "", luaopen_base);
#endif
  source_open_lib(G, LUA_LOADLIBNAME, luaopen_package);
  source_open_lib(G, LUA_STRLIBNAME, luaopen_string);
  source_open_lib(G, LUA_TABLIBNAME, luaopen_table);
  source_open_lib(G, LUA_MATHLIBNAME, luaopen_math);
  source_open_lib(G, LUA_OSLIBNAME, luaopen_os); /* the SDK's clock; the guest only if granted */
#if LUA_VERSION_NUM >= 503
  source_open_lib(G, LUA_UTF8LIBNAME, luaopen_utf8);
#endif
  if (source_granted(b, "io")) source_open_lib(G, LUA_IOLIBNAME, luaopen_io);
  if (source_granted(b, "debug")) source_open_lib(G, LUA_DBLIBNAME, luaopen_debug);
  /* The SDK comes from the host's package.path; no C module loads in the guest's state. */
  lua_getglobal(G, LUA_LOADLIBNAME);
  lua_pushstring(G, b->package_path);
  lua_setfield(G, -2, "path");
  lua_pushstring(G, "");
  lua_setfield(G, -2, "cpath");
  lua_pop(G, 1);
  lua_pushlightuserdata(G, &source_hook_key);
  lua_pushlightuserdata(G, b);
  lua_rawset(G, LUA_REGISTRYINDEX);
  /* source.start(files, grants, load_text, frames), then runner.handshake() */
  lua_getglobal(G, "require");
  lua_pushstring(G, "ext_io.source");
  if (lua_pcall(G, 1, 1, 0) != 0) {
    source_free_files(b);
    return EXT_PLEDGE_UNSUPPORTED; /* ext_io.source is not on package.path */
  }
  lua_getfield(G, -1, "start");
  lua_newtable(G);
  for (i = 0; i < b->file_count; i++) {
    lua_pushlstring(G, b->files[i].data, b->files[i].len);
    lua_setfield(G, -2, b->files[i].path);
  }
  source_free_files(b); /* the state holds the only copy now */
  lua_newtable(G);
  for (i = 0; i < b->grant_count; i++) {
    lua_pushstring(G, b->grants[i]);
    lua_rawseti(G, -2, (int)(i + 1));
  }
  lua_pushcfunction(G, source_load_text);
  lua_newtable(G); /* the engine's side of the guest's frames */
  lua_pushlightuserdata(G, b);
  lua_pushcclosure(G, source_frame_progress, 1);
  lua_setfield(G, -2, "progress");
  lua_pushlightuserdata(G, b);
  lua_pushcclosure(G, source_frame_reverse, 1);
  lua_setfield(G, -2, "reverse");
  if (source_pcall(b, o, 4, 1) != 0) {
    b->broken = 1;
    return source_failure(b, EXT_PLEDGE_INVALID);
  }
  b->runner = luaL_ref(G, LUA_REGISTRYINDEX);
  lua_settop(G, 0);
  lua_rawgeti(G, LUA_REGISTRYINDEX, b->runner);
  lua_getfield(G, -1, "handshake");
  if (source_pcall(b, o, 0, 1) != 0 || !(text = lua_tolstring(G, -1, &len))) {
    b->broken = 1;
    lua_settop(G, 0);
    return source_failure(b, EXT_PLEDGE_PROTOCOL);
  }
  s = emit(context, (const uint8_t *)text, len);
  lua_settop(G, 0);
  return s;
}

static ext_pledge_status source_invoke(void *user, const uint8_t *request, size_t request_len,
                                       const ext_pledge_call_options *o, ext_pledge_emit emit, void *context) {
  source_backend *b = (source_backend *)user;
  ext_pledge_status s;
  const char *text;
  size_t len;
  lua_State *G = b->G;
  if (b->closing || b->broken || !G) return EXT_PLEDGE_CLOSED;
  lua_settop(G, 0);
  lua_rawgeti(G, LUA_REGISTRYINDEX, b->runner);
  lua_getfield(G, -1, "invoke");
  lua_pushlstring(G, (const char *)request, request_len);
  if (source_pcall(b, o, 1, 2) != 0) {
    b->broken = 1;
    lua_settop(G, 0);
    return source_failure(b, EXT_PLEDGE_PROTOCOL);
  }
  if (!lua_toboolean(G, -2) || !(text = lua_tolstring(G, -1, &len))) {
    b->broken = 1; /* an envelope serve would end the stream on */
    lua_settop(G, 0);
    return EXT_PLEDGE_PROTOCOL;
  }
  s = emit(context, (const uint8_t *)text, len);
  lua_settop(G, 0);
  return s;
}

static void source_close(void *user) { ((source_backend *)user)->closing = 1; }

static void source_release(void *user) {
  source_backend *b = (source_backend *)user;
  size_t i;
  if (b->G) lua_close(b->G);
  source_free_files(b);
  for (i = 0; i < b->grant_count; i++) free(b->grants[i]);
  free(b->grants);
  free(b->package_path);
  free(b->dir);
  free(b);
}

static int source_absolute(const char *path) {
#ifdef _WIN32
  return (((path[0] | 32) >= 'a' && (path[0] | 32) <= 'z') && path[1] == ':' && (path[2] == '\\' || path[2] == '/')) ||
         (path[0] == '\\' && path[1] == '\\');
#else
  return path[0] == '/';
#endif
}

/* engine:source(descriptor, dir, digest, grants, package_path, max_bytes, max_files, verify,
 *               authorize) -> host */
static int engine_source(lua_State *L) {
  engine_ud *e = check_engine(L);
  size_t len, dl, i;
  const char *descriptor = luaL_checklstring(L, 2, &len);
  const char *dir = luaL_checkstring(L, 3);
  const char *digest = luaL_checklstring(L, 4, &dl);
  const char *package_path = luaL_checkstring(L, 6);
  lua_Integer max_bytes = luaL_optinteger(L, 7, SOURCE_MAX_BYTES);
  lua_Integer max_files = luaL_optinteger(L, 8, SOURCE_MAX_FILES);
  const char **grants;
  size_t grant_count;
  source_backend *b;
  ext_pledge_backend_extension_context ext;
  ext_pledge_backend_options backend;
  host_ud *h;
  ext_pledge_status s;
  luaL_argcheck(L, source_absolute(dir), 3, "the tree must be an absolute path");
  luaL_argcheck(L, dl == 64, 4, "the digest must be 64 hexadecimal digits");
  for (i = 0; i < 64; i++)
    luaL_argcheck(L, (digest[i] >= '0' && digest[i] <= '9') || (digest[i] >= 'a' && digest[i] <= 'f'), 4,
                  "the digest must be lowercase hexadecimal");
  luaL_argcheck(L, max_bytes > 0 && (lua_Number)max_bytes <= 1073741824.0, 7, "out of range");
  luaL_argcheck(L, max_files > 0 && max_files <= 1000000, 8, "out of range");
  grant_count = string_array(L, 5, &grants);
  b = (source_backend *)calloc(1, sizeof *b);
  if (!b) return luaL_error(L, "out of memory");
  b->api = e->api;
  b->runner = LUA_NOREF;
  b->max_bytes = (size_t)max_bytes;
  b->max_files = (size_t)max_files;
  memcpy(b->digest, digest, 65);
  b->dir = copy_bytes(dir, strlen(dir));
  b->package_path = copy_bytes(package_path, strlen(package_path));
  b->grants = grant_count ? (char **)calloc(grant_count, sizeof *b->grants) : NULL;
  if (!b->dir || !b->package_path || (grant_count && !b->grants)) {
    source_release(b);
    return luaL_error(L, "out of memory");
  }
  for (i = 0; i < grant_count; i++) {
    b->grants[i] = copy_bytes(grants[i], strlen(grants[i]));
    b->grant_count = i + 1;
    if (!b->grants[i]) {
      source_release(b);
      return luaL_error(L, "out of memory");
    }
  }
  h = new_host(L, e->api, 9, 10);
  memset(&ext, 0, sizeof ext);
  ext.struct_size = (uint32_t)EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT_V1_SIZE;
  ext.flags = EXT_PLEDGE_BACKEND_FRAMES; /* the guest's progress and reverse frames go to the engine */
  ext.user = b;
  ext.connect = source_connect;
  ext.invoke = source_invoke;
  ext.close = source_close;
  ext.release = source_release;
  memset(&backend, 0, sizeof backend);
  backend.struct_size = (uint32_t)sizeof backend;
  backend.kind = EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT;
  backend.config = &ext;
  backend.config_size = sizeof ext;
  s = create_host(h, descriptor, len, &backend);
  if (s) {
    source_release(b); /* ownership stays with the caller on a failed create */
    return raise_status(L, s, "create");
  }
  b->host = h->handle;
  return 1;
}

/* engine:directory_digest(path) -> the directory digest of a tree on disk, as lowercase hex */
static int engine_directory_digest(lua_State *L) {
  engine_ud *e = check_engine(L);
  const char *path = luaL_checkstring(L, 2);
  uint8_t digest[32];
  char hex[65];
  ext_pledge_status s = e->api->directory_digest(path, digest);
  if (s) return raise_status(L, s, "directory digest");
  hex_of(digest, hex);
  lua_pushstring(L, hex);
  return 1;
}

/* ---- using hosts ---- */

static host_ud *check_host(lua_State *L) { return (host_ud *)luaL_checkudata(L, 1, HOST_MT); }

/* The host, ready for one engine call from L: refuses a destroyed host and a call from inside
 * a policy of the same host. */
static host_ud *enter(lua_State *L, const char *action) {
  host_ud *h = check_host(L);
  if (!h->handle) raise_status(L, EXT_PLEDGE_CLOSED, "destroyed");
  if (h->busy) raise_status(L, EXT_PLEDGE_INVALID, action); /* a policy may not reenter its host */
  return h;
}

static ext_pledge_call_options call_options(lua_State *L, int index) {
  ext_pledge_call_options o;
  lua_Number seconds = luaL_optnumber(L, index, 3.0);
  lua_Number ms = seconds * 1000.0;
  luaL_argcheck(L, ms >= 1.0, index, "timeout must be at least 1 ms");
  memset(&o, 0, sizeof o);
  o.struct_size = (uint32_t)sizeof o;
  o.timeout_ms = ms >= 4294967295.0 ? 0xFFFFFFFFu : (uint32_t)ms;
  return o;
}

/* host:start(timeout) */
static int host_start(lua_State *L) {
  host_ud *h = enter(L, "start");
  ext_pledge_call_options o = call_options(L, 2);
  ext_pledge_status s;
  lua_State *outer = active_L;
  h->busy = 1;
  h->L = L;
  active_L = L;
  s = h->api->start(h->handle, &o);
  h->L = NULL;
  h->busy = 0;
  active_L = outer;
  if (s) return raise_status(L, s, "start");
  return 0;
}

typedef ext_pledge_status (*exchange_fn)(ext_pledge_host *, const uint8_t *, size_t, const ext_pledge_call_options *,
                                  ext_pledge_buffer *);

/* The progress of one call: the Lua function (at a stack index of the calling thread) that
 * receives each event as JSON, and the first error it raised, which stops its events. The engine
 * delivers every event on the calling thread (create_host's mode), before the call returns. */
typedef struct {
  lua_State *L;
  int fn;
  int failed;
  int error_ref;
} progress_ctx;

static void progress_cb(void *user, const uint8_t *json, size_t len) {
  progress_ctx *p = (progress_ctx *)user;
  lua_State *L = p->L;
  int top;
  if (p->failed) return;
  top = lua_gettop(L);
  if (!lua_checkstack(L, 3)) {
    p->failed = 1;
    return;
  }
  lua_pushvalue(L, p->fn);
  lua_pushlstring(L, (const char *)json, len);
  if (lua_pcall(L, 1, 0, 0) != 0) {
    p->failed = 1;
    p->error_ref = luaL_ref(L, LUA_REGISTRYINDEX); /* never unwinds into the engine */
  }
  lua_settop(L, top);
}

static uint32_t rate_arg(lua_State *L, int index, lua_Number most) {
  lua_Number n = luaL_optnumber(L, index, 0);
  luaL_argcheck(L, n >= 0 && n <= most && n == (lua_Number)(uint32_t)n, index, "out of range");
  return (uint32_t)n;
}

static int exchange(lua_State *L, int use_call, const char *action) {
  host_ud *h = enter(L, action);
  size_t len;
  const char *data = luaL_checklstring(L, 2, &len);
  ext_pledge_call_options o = call_options(L, 3);
  exchange_fn fn = use_call ? h->api->call : h->api->invoke;
  ext_pledge_buffer out = {NULL, 0};
  ext_pledge_status s;
  lua_State *outer = active_L;
  progress_ctx progress = {NULL, 0, 0, LUA_NOREF};
  ext_pledge_progress_options rate;
  int with_progress = use_call && !lua_isnoneornil(L, 5);
  if (with_progress) {
    luaL_checktype(L, 5, LUA_TFUNCTION);
    memset(&rate, 0, sizeof rate);
    rate.struct_size = (uint32_t)sizeof rate;
    rate.deliver = progress_cb;
    rate.user = &progress;
    rate.events_per_second = rate_arg(L, 6, 1048576.0);
    rate.bytes_per_second = rate_arg(L, 7, 1073741824.0);
    progress.L = L;
    progress.fn = 5;
  }
  h->busy = 1;
  h->L = L;
  active_L = L;
  if (with_progress) s = h->api->call_progress(h->handle, (const uint8_t *)data, len, &o, &rate, &out);
  else s = fn(h->handle, (const uint8_t *)data, len, &o, &out);
  h->L = NULL;
  h->busy = 0;
  active_L = outer;
  if (progress.error_ref != LUA_NOREF) {
    if (out.data) h->api->buffer_free(&out);
    lua_rawgeti(L, LUA_REGISTRYINDEX, progress.error_ref);
    luaL_unref(L, LUA_REGISTRYINDEX, progress.error_ref);
    return lua_error(L); /* the progress function's own error, once the call has returned */
  }
  if (s) {
    if (out.data) h->api->buffer_free(&out);
    return raise_status(L, s, action);
  }
  lua_pushlstring(L, out.data ? (const char *)out.data : "", out.len);
  if (out.data) h->api->buffer_free(&out);
  return 1;
}

/* host:call_json(request, timeout, action, progress, events_per_second, bytes_per_second) ->
 * response: ext_pledge_host_call, {contract, operation, payload?} in and a complete response
 * envelope out. With progress (a function of one JSON string), ext_pledge_host_call_progress. */
static int host_call_json(lua_State *L) { return exchange(L, 1, luaL_optstring(L, 4, "call")); }

/* host:invoke(request, timeout) -> response envelope bytes. */
static int host_invoke(lua_State *L) { return exchange(L, 0, "invoke"); }

/* host:drain(timeout) */
static int host_drain(lua_State *L) {
  host_ud *h = enter(L, "drain");
  ext_pledge_call_options o = call_options(L, 2);
  ext_pledge_status s;
  lua_State *outer = active_L;
  h->busy = 1;
  h->L = L;
  active_L = L;
  s = h->api->drain(h->handle, &o);
  h->L = NULL;
  h->busy = 0;
  active_L = outer;
  if (s) return raise_status(L, s, "drain");
  return 0;
}

/* host:close(): aborts the session; harmless after destroy. */
static int host_close(lua_State *L) {
  host_ud *h = check_host(L);
  if (h->busy) return raise_status(L, EXT_PLEDGE_INVALID, "close");
  if (h->handle) h->api->close(h->handle);
  return 0;
}

/* host:state() -> name */
static int host_state(lua_State *L) {
  host_ud *h = enter(L, "state");
  ext_pledge_host_state s = h->api->state(h->handle);
  lua_pushstring(L, (int)s >= 0 && (size_t)s < sizeof state_names / sizeof *state_names ? state_names[s] : "unknown");
  return 1;
}

/* host:stderr() -> bytes, bounded and untrusted */
static int host_stderr(lua_State *L) {
  host_ud *h = enter(L, "stderr");
  size_t len = 0;
  uint8_t *buf = (uint8_t *)lua_newuserdata(L, STDERR_CAPACITY);
  ext_pledge_status s = h->api->stderr_copy(h->handle, buf, STDERR_CAPACITY, &len);
  if (s) return raise_status(L, s, "stderr");
  lua_pushlstring(L, (const char *)buf, len < STDERR_CAPACITY ? len : STDERR_CAPACITY);
  return 1;
}

/* host:confine(sandbox): confines the guest to the grant of a JSON launch, before start and once */
static int host_confine(lua_State *L) {
  host_ud *h = enter(L, "sandbox");
  size_t len;
  const char *sandbox = luaL_checklstring(L, 2, &len);
  ext_pledge_status s = h->api->set_sandbox(h->handle, (const uint8_t *)sandbox, len);
  if (s) return raise_status(L, s, "sandbox");
  return 0;
}

/* host:boundary() -> the JSON boundary report of a ready host */
static int host_boundary(lua_State *L) {
  host_ud *h = enter(L, "boundary");
  ext_pledge_buffer out = {NULL, 0};
  ext_pledge_status s = h->api->boundary(h->handle, &out);
  if (s) return raise_status(L, s, "boundary");
  lua_pushlstring(L, (const char *)out.data, out.len);
  h->api->buffer_free(&out);
  return 1;
}

/* host:destroy(): frees the host once; again is harmless. Also __gc and __close. */
static void unref(lua_State *L, int *ref) {
  if (*ref != LUA_NOREF) luaL_unref(L, LUA_REGISTRYINDEX, *ref);
  *ref = LUA_NOREF;
}

static void unlink_from_registry(registration *e) {
  registration **at = &e->registry->entries;
  while (*at && *at != e) at = &(*at)->next_in_registry;
  if (*at) *at = e->next_in_registry;
}

static void free_registration(lua_State *L, registration *e) {
  unref(L, &e->host_ref);
  registry_release(e->registry);
  free(e->name);
  free(e->version);
  free(e);
}

static int host_destroy(lua_State *L) {
  host_ud *h = check_host(L);
  if (h->busy) return raise_status(L, EXT_PLEDGE_INVALID, "destroy");
  if (h->handle) {
    h->api->close(h->handle);
    while (h->streams) stream_release(L, h->streams);
    /* Calls routed here have ended with the close; unregistering waits for them. */
    while (h->registrations) {
      registration *e = h->registrations;
      h->registrations = e->next_in_host;
      h->api->registry_unregister(e->registry->handle, e->name, e->version);
      unlink_from_registry(e);
      free_registration(L, e);
    }
    h->api->destroy(h->handle);
    h->handle = NULL;
    registry_release(h->source_of);
    h->source_of = NULL;
  }
  unref(L, &h->verify);
  unref(L, &h->authorize);
  unref(L, &h->reverse_authorize);
  unref(L, &h->reverse_handle);
  unref(L, &h->source_ref);
  return 0;
}

/* ---- reverse services ---- */

/* Calls a hook with the request JSON and the milliseconds left. authorize returns true to allow;
 * handle returns (public_error, json). Runs only inside an engine call on this Lua state. */
static int call_hook(host_ud *h, int ref, const uint8_t *json, size_t len, uint32_t ms, int results) {
  lua_State *L = h->L ? h->L : active_L;
  if (ref == LUA_NOREF || !L || !lua_checkstack(L, 4)) return -1;
  lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
  lua_pushlstring(L, (const char *)json, len);
  lua_pushnumber(L, (lua_Number)ms);
  return lua_pcall(L, 2, results, 0) == 0 ? lua_gettop(L) : -1;
}

static int32_t reverse_authorize_cb(void *user, const ext_pledge_call_options *o, const uint8_t *json, size_t len) {
  host_ud *h = (host_ud *)user;
  lua_State *L = h->L ? h->L : active_L;
  int top = L ? lua_gettop(L) : 0, allowed = 0;
  if (call_hook(h, h->reverse_authorize, json, len, o->timeout_ms, 1) > 0) allowed = lua_toboolean(L, -1);
  if (L) lua_settop(L, top);
  return allowed ? 0 : 1;
}

static ext_pledge_status reverse_handle_cb(void *user, const ext_pledge_call_options *o, const uint8_t *json, size_t len,
                                    ext_pledge_reverse_emit emit, void *sink) {
  host_ud *h = (host_ud *)user;
  lua_State *L = h->L ? h->L : active_L;
  int top = L ? lua_gettop(L) : 0;
  ext_pledge_status s = EXT_PLEDGE_IO; /* the plugin sees operation_failed */
  if (call_hook(h, h->reverse_handle, json, len, o->timeout_ms, 2) > 0 && lua_type(L, -1) == LUA_TSTRING) {
    size_t n = 0;
    const char *body = lua_tolstring(L, -1, &n);
    s = emit(sink, lua_toboolean(L, -2) ? EXT_PLEDGE_HOST_REVERSE_PUBLIC_ERROR : EXT_PLEDGE_HOST_REVERSE_PAYLOAD,
             (const uint8_t *)body, n);
  }
  if (L) lua_settop(L, top);
  return s;
}

static ext_pledge_host_services reverse_services(lua_State *L, host_ud *h, int first, int with_handle) {
  ext_pledge_host_services services;
  memset(&services, 0, sizeof services);
  services.struct_size = (uint32_t)sizeof services;
  services.user = h;
  services.authorize = reverse_authorize_cb;
  services.handle = with_handle ? reverse_handle_cb : NULL;
  services.timeout_ms = (uint32_t)luaL_optinteger(L, first, 0);
  services.max_payload_bytes = (uint32_t)luaL_optinteger(L, first + 1, 0);
  services.max_in_flight = (uint32_t)luaL_optinteger(L, first + 2, 0);
  return services;
}

/* host:serve(authorize, handle, timeout_ms, max_payload, max_in_flight): before start. */
static int host_serve(lua_State *L) {
  host_ud *h = enter(L, "serve");
  ext_pledge_host_services services;
  ext_pledge_status s;
  luaL_checktype(L, 2, LUA_TFUNCTION);
  luaL_checktype(L, 3, LUA_TFUNCTION);
  services = reverse_services(L, h, 4, 1);
  s = h->api->set_reverse_mode(h->handle, EXT_PLEDGE_HOST_REVERSE_CALLER_THREAD);
  if (!s) s = h->api->set_services(h->handle, &services);
  if (s) return raise_status(L, s, "serve");
  unref(L, &h->reverse_authorize);
  unref(L, &h->reverse_handle);
  h->reverse_authorize = policy_ref(L, 2);
  h->reverse_handle = policy_ref(L, 3);
  return 0;
}

/* host:serve_reverse(timeout) -> true when it served a request, false when none came in time. */
static int host_serve_reverse(lua_State *L) {
  host_ud *h = enter(L, "serve_reverse");
  ext_pledge_call_options o = call_options(L, 2);
  ext_pledge_status s;
  lua_State *outer = active_L;
  h->busy = 1;
  h->L = L;
  active_L = L;
  s = h->api->serve_reverse(h->handle, &o);
  h->L = NULL;
  h->busy = 0;
  active_L = outer;
  if (s == EXT_PLEDGE_TIMEOUT) {
    lua_pushboolean(L, 0);
    return 1;
  }
  if (s) return raise_status(L, s, "serve_reverse");
  lua_pushboolean(L, 1);
  return 1;
}

/* ---- registries ---- */

typedef struct {
  registry_ref *ref;
} registry_ud;

static registry_ref *check_registry(lua_State *L, int index) {
  return ((registry_ud *)luaL_checkudata(L, index, REGISTRY_MT))->ref;
}

/* engine:registry() -> a new registry */
static int engine_registry(lua_State *L) {
  const engine_api *api = check_engine(L)->api;
  registry_ud *ud = (registry_ud *)lua_newuserdata(L, sizeof *ud);
  registry_ref *r;
  ext_pledge_status s;
  ud->ref = NULL;
  luaL_getmetatable(L, REGISTRY_MT);
  lua_setmetatable(L, -2);
  r = (registry_ref *)calloc(1, sizeof *r);
  if (!r) return luaL_error(L, "out of memory");
  r->api = api;
  r->refs = 1;
  s = api->registry_create(&r->handle);
  if (s) {
    free(r);
    return raise_status(L, s, "registry");
  }
  ud->ref = r;
  return 1;
}

static int registry_gc(lua_State *L) {
  registry_ud *ud = (registry_ud *)luaL_checkudata(L, 1, REGISTRY_MT);
  registry_release(ud->ref);
  ud->ref = NULL;
  return 0;
}

static char *copy_string(const char *s) {
  size_t n = strlen(s) + 1;
  char *c = (char *)malloc(n);
  if (c) memcpy(c, s, n);
  return c;
}

/* registry:register(name, version, host) */
static int registry_register(lua_State *L) {
  registry_ref *r = check_registry(L, 1);
  const char *name = luaL_checkstring(L, 2), *version = luaL_checkstring(L, 3);
  host_ud *h = (host_ud *)luaL_checkudata(L, 4, HOST_MT);
  registration *e;
  ext_pledge_status s;
  if (!h->handle) return raise_status(L, EXT_PLEDGE_CLOSED, "destroyed");
  s = r->api->registry_register(r->handle, name, version, h->handle);
  if (s) return raise_status(L, s, "register");
  e = (registration *)calloc(1, sizeof *e);
  if (!e || !(e->name = copy_string(name)) || !(e->version = copy_string(version))) {
    if (e) free(e->name);
    free(e);
    r->api->registry_unregister(r->handle, name, version);
    return luaL_error(L, "out of memory");
  }
  e->registry = r;
  e->host = h;
  lua_pushvalue(L, 4);
  e->host_ref = luaL_ref(L, LUA_REGISTRYINDEX);
  e->next_in_registry = r->entries;
  r->entries = e;
  e->next_in_host = h->registrations;
  h->registrations = e;
  r->refs++;
  return 0;
}

/* registry:unregister(name, version): waits for the calls routed to its host. */
static int registry_unregister(lua_State *L) {
  registry_ref *r = check_registry(L, 1);
  const char *name = luaL_checkstring(L, 2), *version = luaL_checkstring(L, 3);
  ext_pledge_status s = r->api->registry_unregister(r->handle, name, version);
  if (s) return raise_status(L, s, "unregister");
  for (registration **at = &r->entries; *at; at = &(*at)->next_in_registry) {
    registration *e = *at;
    if (!strcmp(e->name, name) && !strcmp(e->version, version)) {
      *at = e->next_in_registry;
      for (registration **in = &e->host->registrations; *in; in = &(*in)->next_in_host)
        if (*in == e) {
          *in = e->next_in_host;
          break;
        }
      free_registration(L, e);
      break;
    }
  }
  return 0;
}

/* registry:route(from_name, from_version, from_operation, to_name, to_version, to_operation) */
static int registry_route(lua_State *L) {
  registry_ref *r = check_registry(L, 1);
  ext_pledge_registry_edge edge;
  ext_pledge_status s;
  memset(&edge, 0, sizeof edge);
  edge.struct_size = (uint32_t)sizeof edge;
  edge.from_name = luaL_checkstring(L, 2);
  edge.from_version = luaL_checkstring(L, 3);
  edge.from_operation = luaL_checkstring(L, 4);
  edge.to_name = luaL_checkstring(L, 5);
  edge.to_version = luaL_checkstring(L, 6);
  edge.to_operation = luaL_checkstring(L, 7);
  s = r->api->registry_route(r->handle, &edge);
  if (s) return raise_status(L, s, "route");
  return 0;
}

/* host:attach(registry, authorize, timeout_ms, max_payload, max_in_flight): a source of the
 * registry, in place of serve, before start. */
static int host_attach(lua_State *L) {
  host_ud *h = enter(L, "attach");
  registry_ref *r = check_registry(L, 2);
  ext_pledge_host_services services;
  ext_pledge_status s;
  luaL_checktype(L, 3, LUA_TFUNCTION);
  services = reverse_services(L, h, 4, 0);
  s = h->api->set_reverse_mode(h->handle, EXT_PLEDGE_HOST_REVERSE_CALLER_THREAD);
  if (!s) s = r->api->registry_attach(r->handle, h->handle, &services);
  if (s) return raise_status(L, s, "attach");
  unref(L, &h->reverse_authorize);
  h->reverse_authorize = policy_ref(L, 3);
  registry_release(h->source_of);
  h->source_of = r;
  r->refs++;
  unref(L, &h->source_ref);
  lua_pushvalue(L, 2);
  h->source_ref = luaL_ref(L, LUA_REGISTRYINDEX);
  return 0;
}

static int host_destroyed(lua_State *L) {
  lua_pushboolean(L, check_host(L)->handle == NULL);
  return 1;
}

typedef struct {
  const engine_api *api;
  uint64_t handle;
} object_ud;

static ext_pledge_status object_release(object_ud *obj) {
  uint64_t handle = obj->handle;
  obj->handle = 0;
  return handle ? obj->api->object_close(handle) : EXT_PLEDGE_OK;
}
static int writer_close(lua_State *L) {
  ext_pledge_status s = object_release((object_ud *)luaL_checkudata(L, 1, WRITER_MT));
  return s ? raise_status(L, s, "package writer close") : 0;
}
static int writer_gc(lua_State *L) {
  object_release((object_ud *)luaL_checkudata(L, 1, WRITER_MT));
  return 0;
}
static int engine_package_writer(lua_State *L) {
  const engine_api *api = check_engine(L)->api;
  size_t len;
  const char *config = luaL_checklstring(L, 2, &len);
  object_ud *w;
  ext_pledge_status s;
  if (!api->object_open || !api->object_close)
    return raise_status(L, EXT_PLEDGE_UNSUPPORTED, "package writer");
  /* Allocate and attach finalization before acquiring a native resource. */
  w = (object_ud *)lua_newuserdata(L, sizeof *w);
  w->api = api;
  w->handle = 0;
  luaL_getmetatable(L, WRITER_MT);
  lua_setmetatable(L, -2);
  s = api->object_open(config, len, &w->handle);
  return s ? raise_status(L, s, "package writer open") : 1;
}
static const luaL_Reg writer_methods[] = {{"close", writer_close}, {NULL, NULL}};

/* A peer speaks the described ABI only. Its native worker never runs Lua. */
static int peer_close(lua_State *L) {
  ext_pledge_status s = object_release((object_ud *)luaL_checkudata(L, 1, PEER_MT));
  return s ? raise_status(L, s, "peer close") : 0;
}
static int peer_gc(lua_State *L) {
  object_release((object_ud *)luaL_checkudata(L, 1, PEER_MT));
  return 0;
}
static int engine_peer(lua_State *L) {
  const engine_api *api = check_engine(L)->api;
  size_t len;
  const char *config = luaL_checklstring(L, 2, &len);
  if (!api->object_open || !api->object_close || !api->object_call || !api->object_free)
    return raise_status(L, EXT_PLEDGE_UNSUPPORTED, "peer interface");
  object_ud *p = (object_ud *)lua_newuserdata(L, sizeof *p);
  p->api = api;
  p->handle = 0;
  luaL_getmetatable(L, PEER_MT);
  lua_setmetatable(L, -2);
  ext_pledge_status s = api->object_open(config, len, &p->handle);
  return s ? raise_status(L, s, "peer open") : 1;
}
static int peer_copy_output(lua_State *L) {
  lua_pushlstring(L, (const char *)lua_touserdata(L, 1), (size_t)lua_tointeger(L, 2));
  return 1;
}
static int peer_call(lua_State *L) {
  object_ud *p = (object_ud *)luaL_checkudata(L, 1, PEER_MT);
  size_t op_len, len, output_len = 0;
  const char *operation = luaL_checklstring(L, 2, &op_len);
  const char *input = luaL_checklstring(L, 3, &len);
  if (!p->handle) return raise_status(L, EXT_PLEDGE_CLOSED, "peer call");
  if (memchr(operation, '\0', op_len)) return raise_status(L, EXT_PLEDGE_INVALID, "peer operation");
  lua_pushcfunction(L, peer_copy_output);
  char *output = NULL;
  ext_pledge_status s = p->api->object_call(p->handle, operation, input, len, &output, &output_len);
  if (s) {
    if (output) p->api->object_free(output);
    return raise_status(L, s, operation);
  }
  lua_pushlightuserdata(L, output ? output : (void *)"null");
  lua_pushinteger(L, output ? (lua_Integer)output_len : 4);
  int copy = lua_pcall(L, 2, 1, 0);
  if (output) p->api->object_free(output);
  return copy ? lua_error(L) : 1;
}
static const luaL_Reg peer_methods[] = {{"close", peer_close}, {"call", peer_call}, {NULL, NULL}};

/* host:open_stream(config) -> stream, with {"parameters"} or {"id","after","input"} */
static int host_open_stream(lua_State *L) {
  host_ud *h = enter(L, "stream");
  size_t len;
  const char *config = luaL_checklstring(L, 2, &len);
  stream_ud *s;
  ext_pledge_status status;
  if (!h->api->open_stream || !h->api->object_call || !h->api->object_close || !h->api->object_free)
    return raise_status(L, EXT_PLEDGE_UNSUPPORTED, "stream");
  s = (stream_ud *)lua_newuserdata(L, sizeof *s);
  memset(s, 0, sizeof *s);
  luaL_getmetatable(L, STREAM_MT);
  lua_setmetatable(L, -2);
  lua_pushvalue(L, 1);
  s->host_ref = luaL_ref(L, LUA_REGISTRYINDEX);
  status = h->api->open_stream(h->handle, config, len, &s->handle);
  if (status) {
    luaL_unref(L, LUA_REGISTRYINDEX, s->host_ref);
    return raise_status(L, status, "stream");
  }
  s->host = h;
  s->next = h->streams;
  h->streams = s;
  return 1;
}
/* stream:call(operation, input) -> output, both JSON. The host's policies run inside it, on L. */
static int stream_call(lua_State *L) {
  stream_ud *s = (stream_ud *)luaL_checkudata(L, 1, STREAM_MT);
  const char *operation = luaL_checkstring(L, 2), *action = lua_pushfstring(L, "stream %s", operation);
  size_t len, output_len = 0;
  const char *input = luaL_checklstring(L, 3, &len);
  host_ud *h = s->host;
  lua_State *outer = active_L;
  char *output = NULL;
  ext_pledge_status status;
  int copy;
  if (!h) return raise_status(L, EXT_PLEDGE_CLOSED, action);
  if (h->busy) return raise_status(L, EXT_PLEDGE_INVALID, action);
  lua_pushcfunction(L, peer_copy_output);
  h->busy = 1;
  h->L = L;
  active_L = L;
  status = h->api->object_call(s->handle, operation, input, len, &output, &output_len);
  h->L = NULL;
  h->busy = 0;
  active_L = outer;
  if (status) {
    if (output) h->api->object_free(output);
    return raise_status(L, status, action);
  }
  lua_pushlightuserdata(L, output ? output : (void *)"null");
  lua_pushinteger(L, output ? (lua_Integer)output_len : 4);
  copy = lua_pcall(L, 2, 1, 0);
  if (output) h->api->object_free(output);
  return copy ? lua_error(L) : 1;
}
static int stream_close(lua_State *L) {
  stream_ud *s = (stream_ud *)luaL_checkudata(L, 1, STREAM_MT);
  if (s->host && s->host->busy) return raise_status(L, EXT_PLEDGE_INVALID, "stream detach");
  stream_release(L, s);
  return 0;
}
static int stream_gc(lua_State *L) {
  stream_release(L, (stream_ud *)luaL_checkudata(L, 1, STREAM_MT));
  return 0;
}
static const luaL_Reg stream_methods[] = {{"close", stream_close}, {"call", stream_call}, {NULL, NULL}};

static const luaL_Reg engine_methods[] = {
    {"package_writer", engine_package_writer},
    {"peer", engine_peer},
    {"process", engine_process},
    {"shared_library", engine_shared_library},
    {"source", engine_source},
    {"directory_digest", engine_directory_digest},
    {"registry", engine_registry},
    {NULL, NULL},
};

static const luaL_Reg host_methods[] = {
    {"start", host_start},     {"call_json", host_call_json}, {"invoke", host_invoke},
    {"drain", host_drain},     {"close", host_close},         {"state", host_state},
    {"confine", host_confine}, {"boundary", host_boundary},
    {"stderr", host_stderr},   {"destroy", host_destroy},     {"destroyed", host_destroyed},
    {"serve", host_serve},     {"serve_reverse", host_serve_reverse}, {"attach", host_attach},
    {"open_stream", host_open_stream},
    {NULL, NULL},
};

static const luaL_Reg registry_methods[] = {
    {"register", registry_register},
    {"unregister", registry_unregister},
    {"route", registry_route},
    {NULL, NULL},
};

static void metatable(lua_State *L, const char *name, const luaL_Reg *methods, int closable) {
  luaL_newmetatable(L, name);
  lua_newtable(L);
  luaL_setfuncs(L, methods, 0);
  lua_setfield(L, -2, "__index");
  if (closable) {
    lua_pushcfunction(L, host_destroy);
    lua_setfield(L, -2, "__gc");
    lua_pushcfunction(L, host_destroy);
    lua_setfield(L, -2, "__close");
  }
  lua_pushstring(L, name);
  lua_setfield(L, -2, "__name");
  lua_pop(L, 1);
}

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

EXPORT int luaopen_ext_io_host_core(lua_State *L) {
  static const luaL_Reg functions[] = {{"open", core_open}, {NULL, NULL}};
  size_t i;
  metatable(L, WRITER_MT, writer_methods, 0);
  luaL_getmetatable(L, WRITER_MT);
  lua_pushcfunction(L, writer_gc);
  lua_setfield(L, -2, "__gc");
  lua_pushcfunction(L, writer_close);
  lua_setfield(L, -2, "__close");
  lua_pop(L, 1);
  metatable(L, PEER_MT, peer_methods, 0);
  luaL_getmetatable(L, PEER_MT);
  lua_pushcfunction(L, peer_gc);
  lua_setfield(L, -2, "__gc");
  lua_pushcfunction(L, peer_close);
  lua_setfield(L, -2, "__close");
  lua_pop(L, 1);
  metatable(L, STREAM_MT, stream_methods, 0);
  luaL_getmetatable(L, STREAM_MT);
  lua_pushcfunction(L, stream_gc);
  lua_setfield(L, -2, "__gc");
  lua_pop(L, 1);
  metatable(L, ENGINE_MT, engine_methods, 0);
  metatable(L, HOST_MT, host_methods, 1);
  metatable(L, REGISTRY_MT, registry_methods, 0);
  luaL_getmetatable(L, REGISTRY_MT);
  lua_pushcfunction(L, registry_gc);
  lua_setfield(L, -2, "__gc");
  lua_pop(L, 1);
  lua_newtable(L);
  luaL_setfuncs(L, functions, 0);
  lua_pushinteger(L, EXT_PLEDGE_HOST_ABI_VERSION);
  lua_setfield(L, -2, "ABI_VERSION");
  lua_newtable(L);
  for (i = 0; i < sizeof status_names / sizeof *status_names; i++) {
    lua_pushstring(L, status_names[i]);
    lua_rawseti(L, -2, (int)i);
  }
  lua_setfield(L, -2, "STATUS_NAMES");
  return 1;
}

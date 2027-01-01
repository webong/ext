/* ext_io.engine.core: the C module under ext_io.engine.
 *
 * It loads one of the engine's C libraries (ext_ledger, ext_agenda ...) by path and binds the
 * functions every one of them has, by the library's prefix. It moves bytes: JSON is encoded and
 * decoded in Lua (ext_io/engine/init.lua). It needs the Lua headers only. Lua 5.1 to 5.5 and LuaJIT. */
#include <stdint.h>
#include <string.h>

#include "lauxlib.h"
#include "lua.h"

#ifdef _WIN32
#include <windows.h>
#define EXPORT __declspec(dllexport)
#else
#include <dlfcn.h>
#define EXPORT __attribute__((visibility("default")))
#endif

#define LIBRARY_MT "ext_io.engine.core.Library"
#define OBJECT_MT "ext_io.engine.core.Object"

/* A library is never unloaded: its objects may outlive the value that opened them. */
typedef struct {
  uint32_t (*abi_version)(void);
  int32_t (*open)(const char *, size_t, uint64_t *);
  int32_t (*call)(uint64_t, const char *, const char *, size_t, char **, size_t *);
  int32_t (*close)(uint64_t);
  void (*free)(void *);
  const char *(*code_name)(int32_t);
} library_api;

typedef struct {
  library_api api;
  uint64_t handle;
  int open;
} object_ud;

static void *library_open(lua_State *L, const char *path) {
#ifdef _WIN32
  wchar_t wide[32768];
  HMODULE m;
  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, 32768))
    luaL_error(L, "the library's path is not UTF-8");
  m = LoadLibraryExW(wide, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
  if (!m) m = LoadLibraryW(wide); /* a bare name: the default search order */
  if (!m) luaL_error(L, "%s was not loaded (error %d)", path, (int)GetLastError());
  return (void *)m;
#else
  void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (!h) {
    const char *why = dlerror();
    luaL_error(L, "%s was not loaded: %s", path, why ? why : "dlopen failed");
  }
  return h;
#endif
}

static void symbol(lua_State *L, void *library, const char *prefix, const char *name, void *out) {
  const char *full = lua_pushfstring(L, "%s_%s", prefix, name);
#ifdef _WIN32
  FARPROC found = GetProcAddress((HMODULE)library, full);
#else
  void *found = dlsym(library, full);
#endif
  if (!found) luaL_error(L, "the library has no %s", full);
  memcpy(out, &found, sizeof found);
  lua_pop(L, 1);
}

/* nil and the code's name, for init.lua to raise */
static int failed(lua_State *L, const library_api *api, int32_t status) {
  const char *name = api->code_name(status);
  lua_pushnil(L);
  lua_pushstring(L, name && *name ? name : "unknown");
  return 2;
}

static int core_load(lua_State *L) {
  const char *prefix = luaL_checkstring(L, 1), *path = luaL_checkstring(L, 2);
  library_api *api = (library_api *)lua_newuserdata(L, sizeof *api);
  void *library;
  luaL_getmetatable(L, LIBRARY_MT);
  lua_setmetatable(L, -2);
  library = library_open(L, path);
  symbol(L, library, prefix, "abi_version", &api->abi_version);
  symbol(L, library, prefix, "open", &api->open);
  symbol(L, library, prefix, "call", &api->call);
  symbol(L, library, prefix, "close", &api->close);
  symbol(L, library, prefix, "free", &api->free);
  symbol(L, library, prefix, "code_name", &api->code_name);
  lua_pushinteger(L, (lua_Integer)api->abi_version());
  return 2;
}

static int run(lua_State *L, const library_api *api, uint64_t handle) {
  const char *operation = luaL_checkstring(L, 2);
  size_t len, size = 0;
  const char *input = luaL_checklstring(L, 3, &len);
  char *out = NULL;
  int32_t status = api->call(handle, operation, input, len, &out, &size);
  if (status) {
    api->free(out);
    return failed(L, api, status);
  }
  lua_pushlstring(L, out ? out : "null", out ? size : 4);
  api->free(out);
  return 1;
}

static int library_call(lua_State *L) { return run(L, (library_api *)luaL_checkudata(L, 1, LIBRARY_MT), 0); }

static int library_object(lua_State *L) {
  library_api *api = (library_api *)luaL_checkudata(L, 1, LIBRARY_MT);
  size_t len;
  const char *config = luaL_checklstring(L, 2, &len);
  object_ud *o = (object_ud *)lua_newuserdata(L, sizeof *o);
  int32_t status;
  o->api = *api;
  o->handle = 0;
  o->open = 0;
  luaL_getmetatable(L, OBJECT_MT);
  lua_setmetatable(L, -2);
  status = api->open(config, len, &o->handle);
  if (status) return failed(L, api, status);
  o->open = 1;
  return 1;
}

static int object_call(lua_State *L) {
  object_ud *o = (object_ud *)luaL_checkudata(L, 1, OBJECT_MT);
  if (!o->open) {
    lua_pushnil(L);
    lua_pushliteral(L, "closed");
    return 2;
  }
  return run(L, &o->api, o->handle);
}

static int object_close(lua_State *L) {
  object_ud *o = (object_ud *)luaL_checkudata(L, 1, OBJECT_MT);
  if (o->open) {
    int32_t status = o->api.close(o->handle);
    if (status) return failed(L, &o->api, status);
    o->open = 0;
  }
  lua_pushboolean(L, 1);
  return 1;
}

/* A library counts its handles from 1, so a Lua number holds one exactly. */
static int object_handle(lua_State *L) {
  object_ud *o = (object_ud *)luaL_checkudata(L, 1, OBJECT_MT);
  if (!o->open) {
    lua_pushnil(L);
    lua_pushliteral(L, "closed");
    return 2;
  }
  lua_pushinteger(L, (lua_Integer)o->handle);
  return 1;
}

static void metatable(lua_State *L, const char *name, const luaL_Reg *methods) {
  luaL_newmetatable(L, name);
  lua_newtable(L);
  for (; methods->name; methods++) {
    lua_pushcfunction(L, methods->func);
    lua_setfield(L, -2, methods->name);
  }
  lua_setfield(L, -2, "__index");
}

EXPORT int luaopen_ext_io_engine_core(lua_State *L) {
  static const luaL_Reg library_methods[] = {{"call", library_call}, {"open", library_object}, {NULL, NULL}};
  static const luaL_Reg object_methods[] = {
      {"call", object_call}, {"close", object_close}, {"handle", object_handle}, {NULL, NULL}};
  metatable(L, LIBRARY_MT, library_methods);
  lua_pop(L, 1);
  metatable(L, OBJECT_MT, object_methods);
  lua_pushcfunction(L, object_close);
  lua_setfield(L, -2, "__gc");
  lua_pop(L, 1);
  lua_newtable(L);
  lua_pushcfunction(L, core_load);
  lua_setfield(L, -2, "load");
  return 1;
}

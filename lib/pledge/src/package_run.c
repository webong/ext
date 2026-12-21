/* Running one installed package's command once, from a private copy of the reviewed bytes
 * (ext_pledge_package_run in ext_pledge_host.h). Policy stays with the caller: what to run,
 * with what environment, and what the output means. This owns the mechanics every host needs
 * the same way: review, copy, resolve, bound and clean up. */
#define _POSIX_C_SOURCE 200809L
#include "package_run.h"
#include "channel.h"
#include "fs.h"
#include "interface_store.h"
#include "services.h"
#include "wire.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

#define MAX_TIMEOUT_MS 3600000u
#define MAX_STDOUT (64u << 20)
#define MAX_STDERR (1u << 20)
#define MAX_STDIN (4u << 20)
#define WRITER_WAIT_MS 10000
#define MAX_ARGUMENTS 1024
#define MAX_VALUES 256

static void pause_ms(unsigned ms) {
#ifdef _WIN32
  Sleep(ms);
#else
  struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L};
  nanosleep(&t, NULL);
#endif
}

static uint64_t now_ms(void) {
#ifdef _WIN32
  return (uint64_t)GetTickCount64();
#else
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
#endif
}

void ext_pledge_run_result_free(ext_pledge_run_result *r) {
  if (!r)
    return;
  ext_pledge_buffer_free(&r->out);
  ext_pledge_buffer_free(&r->err);
  memset(r, 0, sizeof *r);
}

static int hex_digest(const char *hex, uint8_t out[32]) {
  if (!hex || strlen(hex) != 64)
    return 0;
  for (int i = 0; i < 32; i++) {
    unsigned v = 0;
    for (int j = 0; j < 2; j++) {
      char c = hex[2 * i + j];
      v <<= 4;
      if (c >= '0' && c <= '9')
        v |= (unsigned)(c - '0');
      else if (c >= 'a' && c <= 'f')
        v |= (unsigned)(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F')
        v |= (unsigned)(c - 'A' + 10);
      else
        return 0;
    }
    out[i] = (uint8_t)v;
  }
  return 1;
}

static void hex_of(const uint8_t d[32], char out[65]) {
  static const char digits[] = "0123456789abcdef";
  for (int i = 0; i < 32; i++)
    out[2 * i] = digits[d[i] >> 4], out[2 * i + 1] = digits[d[i] & 15];
  out[64] = 0;
}

static char *default_temp(void) {
  char *path = NULL;
#ifdef _WIN32
  char buffer[MAX_PATH + 2];
  DWORD n = GetTempPathA(sizeof buffer, buffer);
  if (n && n < sizeof buffer)
    path = _strdup(buffer);
#else
  const char *t = getenv("TMPDIR");
  path = strdup(t && *t ? t : "/tmp");
#endif
  return path;
}

/* The manifest's entrypoint of this name serves a command: its runtime is argv. */
static int is_argv(const ext_pledge_buffer *manifest, const char *name) {
  yyjson_doc *doc = ext_parse(manifest->data, manifest->len);
  int found = 0;
  yyjson_val *list = doc ? yyjson_obj_get(yyjson_doc_get_root(doc), "entrypoints") : NULL;
  for (size_t i = 0; yyjson_is_arr(list) && i < yyjson_arr_size(list) && !found; i++) {
    yyjson_val *e = yyjson_arr_get(list, i);
    const char *n = yyjson_get_str(yyjson_obj_get(e, "name")),
               *r = yyjson_get_str(yyjson_obj_get(e, "runtime"));
    found = n && r && !strcmp(n, name) && !strcmp(r, "argv");
  }
  yyjson_doc_free(doc);
  return found;
}

/* Reviews the installed package and copies it, and resolves its command inside the copy. */
static ext_pledge_status prepare(const ext_pledge_run_options *o, const char *temp,
                                 char **directory, char **executable) {
  ext_pledge_status s = EXT_PLEDGE_OK;
  ext_pledge_store_writer *writer = NULL;
  uint64_t waited = 0;
  while ((s = ext_pledge_store_writer_acquire(o->home, &writer)) == EXT_PLEDGE_EXISTS &&
         waited < WRITER_WAIT_MS) {
    pause_ms(20);
    waited += 20;
  }
  if (s)
    return s;
  uint8_t digest[32], reviewed[32];
  char hex[65], *source = NULL, *name = NULL, *private_dir = NULL;
  ext_fs *fs = NULL;
  ext_pledge_store *copy = NULL;
  ext_pledge_buffer manifest = {0}, entry = {0};
  yyjson_doc *entry_doc = NULL;
  s = ext_pledge_store_digest_with_layout(o->packages_root, o->id, o->layout, digest);
  if (!s && o->reviewed_digest && (!hex_digest(o->reviewed_digest, reviewed) || memcmp(reviewed, digest, 32)))
    s = EXT_PLEDGE_MISMATCH;
  if (!s && o->trust_path) {
    ext_pledge_trust_state state;
    s = ext_pledge_trust_state_of(o->trust_path, o->trust_scope, o->id, digest, &state);
    if (!s && state != EXT_PLEDGE_TRUST_TRUSTED)
      s = EXT_PLEDGE_DENIED;
  }
  if (!s && !(source = ext_store_package_dir(o->packages_root, o->id)))
    s = EXT_PLEDGE_NOMEM;
  if (!s && (s = ext_fs_open(temp, &fs)))
    fs = NULL;
  if (!s && (s = ext_fs_mkdtemp(fs, "", "ext-run-", &name)))
    name = NULL;
  if (!s) {
    size_t n = strlen(temp), m = strlen(name);
    private_dir = malloc(n + m + 2);
    if (!private_dir)
      s = EXT_PLEDGE_NOMEM;
    else {
      memcpy(private_dir, temp, n);
      if (n && temp[n - 1] != '/' && temp[n - 1] != '\\')
        private_dir[n++] = '/';
      memcpy(private_dir + n, name, m + 1);
    }
  }
  if (!s) {
    ext_pledge_store_layout layout = {0};
    if (o->layout)
      layout = *o->layout;
    s = o->layout ? ext_pledge_store_open_with_layout(private_dir, NULL, &layout, &copy)
                  : ext_pledge_store_open(private_dir, NULL, &copy);
  }
  hex_of(digest, hex);
  if (!s)
    s = ext_pledge_store_snapshot(copy, source, o->id, hex, &manifest);
  /* The reviewed bytes are in the copy: the installed package may change again. */
  ext_pledge_store_writer_release(writer);
  ext_pledge_store_writer_free(writer);
  if (!s)
    s = ext_pledge_store_resolve_entrypoint(copy, o->id, o->contract, o->version, o->protocol, hex,
                                            o->os, o->arch, &entry);
  if (!s && !(entry_doc = ext_parse(entry.data, entry.len)))
    s = EXT_PLEDGE_INVALID;
  if (!s) {
    yyjson_val *root = yyjson_doc_get_root(entry_doc);
    const char *path = yyjson_get_str(yyjson_obj_get(root, "path")),
               *entry_name = yyjson_get_str(yyjson_obj_get(root, "name"));
    if (!path || !entry_name || !is_argv(&manifest, entry_name))
      s = EXT_PLEDGE_UNSUPPORTED;
    else if (!(*executable = strdup(path)))
      s = EXT_PLEDGE_NOMEM;
  }
  yyjson_doc_free(entry_doc);
  ext_pledge_buffer_free(&entry);
  ext_pledge_buffer_free(&manifest);
  if (copy)
    ext_pledge_store_close(copy);
  if (fs && name && s)
    ext_fs_remove_all(fs, name);
  if (fs)
    ext_fs_close(fs);
  if (!s)
    *directory = private_dir;
  else
    free(private_dir);
  free(name);
  free(source);
  return s;
}

static int append(ext_pledge_buffer *b, size_t *cap, const uint8_t *data, size_t n) {
  if (b->len + n > *cap) {
    size_t next = *cap ? *cap : 4096;
    while (next < b->len + n)
      next *= 2;
    uint8_t *grown = realloc(b->data, next);
    if (!grown)
      return 0;
    b->data = grown;
    *cap = next;
  }
  memcpy(b->data + b->len, data, n);
  b->len += n;
  return 1;
}

static int ends_with(const char *s, const char *suffix) {
  size_t n = strlen(s), m = strlen(suffix);
  if (n < m)
    return 0;
  for (size_t i = 0; i < m; i++) {
    char a = s[n - m + i], b = suffix[i];
    if (a >= 'A' && a <= 'Z')
      a = (char)(a - 'A' + 'a');
    if (a != b)
      return 0;
  }
  return 1;
}

/* A NULL-terminated list of strings it owns. */
typedef struct {
  char **items;
  size_t len, cap;
} strv;

static void strv_free(strv *v) {
  for (size_t i = 0; i < v->len; i++)
    free(v->items[i]);
  free(v->items);
  memset(v, 0, sizeof *v);
}

/* Takes a, then b (either may be NULL for empty), as one new entry. */
static int strv_add(strv *v, const char *a, const char *b) {
  if (v->len + 2 > v->cap) {
    size_t next = v->cap ? v->cap * 2 : 16;
    char **grown = realloc(v->items, next * sizeof *grown);
    if (!grown)
      return 0;
    v->items = grown;
    v->cap = next;
  }
  size_t n = a ? strlen(a) : 0, m = b ? strlen(b) : 0;
  char *s = malloc(n + m + 1);
  if (!s)
    return 0;
  if (n)
    memcpy(s, a, n);
  if (m)
    memcpy(s + n, b, m);
  s[n + m] = 0;
  v->items[v->len++] = s;
  v->items[v->len] = NULL;
  return 1;
}

static int upper(int c) { return c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c; }

/* Whether the entry's name (before '=') is key, or starts with it when prefix is set, in any case. */
static int names(const char *entry, const char *key, int prefix) {
  size_t i = 0;
  for (; key[i]; i++)
    if (!entry[i] || entry[i] == '=' || upper((unsigned char)entry[i]) != key[i])
      return 0;
  return prefix || entry[i] == '=' || !entry[i];
}

static size_t count(const char *const *list) {
  size_t n = 0;
  while (list && list[n])
    n++;
  return n;
}

/* The arguments after the entrypoint: the operation, and for an adapter what its contract adds. */
static ext_pledge_status arguments_of(const ext_pledge_run_options *o, strv *argv) {
  const ext_pledge_adapter_invocation *a = o->adapter;
  const char *op = o->operation;
  if (!strv_add(argv, op, NULL))
    return EXT_PLEDGE_NOMEM;
  if (!a || !strcmp(op, "list") || !strcmp(op, "observe") || !strcmp(op, "inventory"))
    return EXT_PLEDGE_OK;
  int programs = !strcmp(op, "programs");
  if (!strcmp(op, "validate") || !strcmp(op, "doctor"))
    return strv_add(argv, a->selection, NULL) ? EXT_PLEDGE_OK : EXT_PLEDGE_NOMEM;
  if (!programs && a->selection && !strv_add(argv, a->selection, NULL))
    return EXT_PLEDGE_NOMEM;
  if (!programs && !strv_add(argv, "--", NULL))
    return EXT_PLEDGE_NOMEM;
  for (size_t i = 0; a->arguments && a->arguments[i]; i++)
    if (!strv_add(argv, a->arguments[i], NULL))
      return EXT_PLEDGE_NOMEM;
  return EXT_PLEDGE_OK;
}

/* The environment: as given, or for an adapter the given one with the contract's variables set. */
static ext_pledge_status environment_of(const ext_pledge_run_options *o, strv *env) {
  static const char *const ours[] = {"EXT_ADAPTER_API", "EXT_ADAPTER_NAME", "EXT_ADAPTER_COMMAND",
                                     "EXT_ADAPTER_REAL_COMMAND", "EXT_PROJECT_DIR", "EXT_PROFILE"};
  const ext_pledge_adapter_invocation *a = o->adapter;
  for (size_t i = 0; o->environment[i]; i++) {
    const char *e = o->environment[i];
    int drop = a && names(e, "EXT_ADAPTER_VALUE_", 1);
    for (size_t k = 0; a && !drop && k < sizeof ours / sizeof *ours; k++)
      drop = names(e, ours[k], 0);
    if (!drop && !strv_add(env, e, NULL))
      return EXT_PLEDGE_NOMEM;
  }
  if (!a)
    return EXT_PLEDGE_OK;
  if (!strv_add(env, "EXT_ADAPTER_API=", o->version) || !strv_add(env, "EXT_ADAPTER_NAME=", o->id) ||
      !strv_add(env, "EXT_ADAPTER_COMMAND=", a->command ? a->command : o->id) ||
      !strv_add(env, "EXT_ADAPTER_REAL_COMMAND=", a->real_command) ||
      !strv_add(env, "EXT_PROJECT_DIR=", a->project) || !strv_add(env, "EXT_PROFILE=", a->profile))
    return EXT_PLEDGE_NOMEM;
  for (size_t i = 0; a->values && a->values[i]; i++) {
    const char *v = a->values[i], *eq = strchr(v, '=');
    char key[18 + 129] = "EXT_ADAPTER_VALUE_";
    size_t n = eq ? (size_t)(eq - v) : 0;
    if (!n || n > 128)
      return EXT_PLEDGE_INVALID;
    for (size_t j = 0; j < n; j++) {
      int c = upper((unsigned char)v[j]);
      if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
        return EXT_PLEDGE_INVALID;
      key[18 + j] = (char)c;
    }
    key[18 + n] = '=';
    key[18 + n + 1] = 0;
    for (size_t j = 0; j < i; j++) /* a key given twice, in any case, is ambiguous */
      if (!strncmp(env->items[env->len - i + j], key, 18 + n + 1))
        return EXT_PLEDGE_INVALID;
    if (!strv_add(env, key, eq + 1))
      return EXT_PLEDGE_NOMEM;
  }
  return EXT_PLEDGE_OK;
}

/* What runs: the program, its whole argv (argv[0] included) and its environment. */
typedef struct {
  char *program;
  strv argv, env;
} invocation;

static void invocation_free(invocation *v) {
  free(v->program);
  strv_free(&v->argv);
  strv_free(&v->env);
  memset(v, 0, sizeof *v);
}

#ifdef _WIN32
/* A file in the system directory (System32), such as the PowerShell or cmd that ships with Windows. */
static char *system_file(const char *leaf) {
  char dir[MAX_PATH + 1];
  UINT n = GetSystemDirectoryA(dir, MAX_PATH);
  if (!n || n >= MAX_PATH)
    return NULL;
  size_t m = strlen(leaf);
  char *path = malloc(n + m + 2);
  if (path) {
    memcpy(path, dir, n);
    path[n] = '\\';
    memcpy(path + n + 1, leaf, m + 1);
  }
  return path;
}

/* PowerShell's -File reads forwarded flags (`--` among them) as named script parameters, so the
 * script runs from an encoded command that passes every argument as a literal string, prints UTF-8
 * and keeps errors readable (an uncaught one would be serialized as CLIXML). */
static char *powershell_command(const char *script, const strv *arguments) {
  strv parts = {0};
  int ok = strv_add(&parts, "$ProgressPreference = 'SilentlyContinue'; "
                            "[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false); "
                            "$OutputEncoding = [Console]::OutputEncoding; $extInvocationArguments = @(", NULL);
  for (size_t i = 1; ok && i < arguments->len; i++) { /* items[0] is the script itself */
    ok = strv_add(&parts, i > 1 ? ",'" : "'", NULL);
    for (const char *c = arguments->items[i]; ok && *c; c++)
      ok = strv_add(&parts, *c == '\'' ? "''" : (char[]){*c, 0}, NULL);
    ok = ok && strv_add(&parts, "'", NULL);
  }
  ok = ok && strv_add(&parts, "); try { & '", NULL);
  for (const char *c = script; ok && *c; c++)
    ok = strv_add(&parts, *c == '\'' ? "''" : (char[]){*c, 0}, NULL);
  ok = ok && strv_add(&parts, "' @extInvocationArguments; if (-not $?) { if ($LASTEXITCODE) { exit $LASTEXITCODE }; "
                              "exit 1 }; exit $LASTEXITCODE } catch { [Console]::Error.WriteLine($_.ToString()); exit 1 }",
                      NULL);
  char *text = NULL, *encoded = NULL;
  size_t n = 0;
  for (size_t i = 0; ok && i < parts.len; i++)
    n += strlen(parts.items[i]);
  if (ok && (text = malloc(n + 1))) {
    text[0] = 0;
    for (size_t i = 0, at = 0; i < parts.len; i++) {
      size_t m = strlen(parts.items[i]);
      memcpy(text + at, parts.items[i], m + 1);
      at += m;
    }
  }
  strv_free(&parts);
  if (!text)
    return NULL;
  /* -EncodedCommand is base64 of UTF-16LE. */
  int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
  wchar_t *wide = units > 0 ? malloc((size_t)units * sizeof *wide) : NULL;
  if (wide && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, wide, units) == units) {
    size_t bytes = (size_t)(units - 1) * 2;
    uint8_t *raw = malloc(bytes ? bytes : 1);
    if (raw) {
      for (int i = 0; i < units - 1; i++)
        raw[2 * i] = (uint8_t)(wide[i] & 0xff), raw[2 * i + 1] = (uint8_t)(wide[i] >> 8);
      static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
      if ((encoded = malloc((bytes + 2) / 3 * 4 + 1))) {
        size_t at = 0;
        for (size_t i = 0; i < bytes; i += 3) {
          uint32_t chunk = (uint32_t)raw[i] << 16 | (i + 1 < bytes ? (uint32_t)raw[i + 1] << 8 : 0) |
                           (i + 2 < bytes ? raw[i + 2] : 0);
          encoded[at++] = alphabet[chunk >> 18 & 63];
          encoded[at++] = alphabet[chunk >> 12 & 63];
          encoded[at++] = i + 1 < bytes ? alphabet[chunk >> 6 & 63] : '=';
          encoded[at++] = i + 2 < bytes ? alphabet[chunk & 63] : '=';
        }
        encoded[at] = 0;
      }
      free(raw);
    }
  }
  free(wide);
  free(text);
  return encoded;
}
#endif

static ext_pledge_status invocation_of(const ext_pledge_run_options *o, const char *executable, invocation *v) {
  memset(v, 0, sizeof *v);
  strv rest = {0}; /* the operation's arguments, after argv[0] */
  ext_pledge_status s = strv_add(&rest, executable, NULL) ? arguments_of(o, &rest) : EXT_PLEDGE_NOMEM;
  if (!s)
    s = environment_of(o, &v->env);
#ifdef _WIN32
  if (!s && ends_with(executable, ".ps1")) {
    char *encoded = powershell_command(executable, &rest);
    v->program = system_file("WindowsPowerShell\\v1.0\\powershell.exe");
    static const char *const flags[] = {"-NoLogo", "-NoProfile", "-OutputFormat", "Text", "-EncodedCommand"};
    if (!encoded || !v->program || !strv_add(&v->argv, v->program, NULL))
      s = EXT_PLEDGE_NOMEM;
    for (size_t i = 0; !s && i < sizeof flags / sizeof *flags; i++)
      if (!strv_add(&v->argv, flags[i], NULL))
        s = EXT_PLEDGE_NOMEM;
    if (!s && !strv_add(&v->argv, encoded, NULL))
      s = EXT_PLEDGE_NOMEM;
    free(encoded);
  } else if (!s && (ends_with(executable, ".cmd") || ends_with(executable, ".bat"))) {
    /* A batch file runs under cmd: /d skips AutoRun, /s keeps the quoting of what follows /c. */
    char comspec[MAX_PATH + 1];
    DWORD n = GetEnvironmentVariableA("COMSPEC", comspec, sizeof comspec);
    v->program = n && n < sizeof comspec && ext_path_is_absolute(comspec) ? _strdup(comspec) : system_file("cmd.exe");
    static const char *const flags[] = {"/d", "/s", "/c"};
    if (!v->program || !strv_add(&v->argv, v->program, NULL))
      s = EXT_PLEDGE_NOMEM;
    for (size_t i = 0; !s && i < sizeof flags / sizeof *flags; i++)
      if (!strv_add(&v->argv, flags[i], NULL))
        s = EXT_PLEDGE_NOMEM;
    for (size_t i = 0; !s && i < rest.len; i++)
      if (!strv_add(&v->argv, rest.items[i], NULL))
        s = EXT_PLEDGE_NOMEM;
  } else
#else
  (void)ends_with;
#endif
  if (!s) {
    v->program = strdup(executable);
    v->argv = rest;
    rest = (strv){0};
    if (!v->program)
      s = EXT_PLEDGE_NOMEM;
  }
  strv_free(&rest);
  if (s)
    invocation_free(v);
  return s;
}

static ext_pledge_status run(const ext_pledge_run_options *o, const char *executable,
                             ext_pledge_run_result *r) {
  invocation v;
  ext_pledge_status s = invocation_of(o, executable, &v);
  if (s)
    return s;
  ext_launch launch = {0};
  launch.path = v.program;
  launch.arguments = v.argv.items;
  launch.environment = v.env.items;
  launch.capture_stderr = 1;
  launch.stderr_limit = o->max_stderr ? o->max_stderr : 1;
  launch.own_group = 1;
  ext_channel *c = NULL;
  s = ext_channel_open(&launch, &c);
  invocation_free(&v);
  if (s)
    return s;
  size_t stdin_off = 0;
  int stdin_open = o->stdin_data && o->stdin_len > 0;
  if (!stdin_open)
    ext_channel_close_input(c);
  const uint64_t deadline = now_ms() + o->timeout_ms;
  size_t cap = 0;
  uint8_t chunk[16384];
  int eof = 0;
  r->state = EXT_PLEDGE_RUN_OK;
  while (!eof && r->state == EXT_PLEDGE_RUN_OK) {
    uint64_t now = now_ms();
    if (now >= deadline) {
      r->state = EXT_PLEDGE_RUN_TIMEOUT;
      break;
    }
    if (stdin_open) {
      while (stdin_off < o->stdin_len) {
        ptrdiff_t w = ext_channel_write(c, o->stdin_data + stdin_off, o->stdin_len - stdin_off);
        if (w < 0) {
          stdin_open = 0;
          ext_channel_close_input(c);
          break;
        }
        if (w == 0)
          break;
        stdin_off += (size_t)w;
      }
      if (stdin_open && stdin_off >= o->stdin_len) {
        stdin_open = 0;
        ext_channel_close_input(c);
      }
    }
    uint64_t left = deadline - now;
    int wait_ms = left < 50 ? (int)left : 50;
    if (stdin_open)
      (void)ext_channel_wait(c, 1, wait_ms < 10 ? wait_ms : 10);
    else
      (void)ext_channel_wait(c, 0, wait_ms);
    for (;;) {
      ptrdiff_t n = ext_channel_read(c, chunk, sizeof chunk);
      if (n < 0) {
        eof = 1;
        break;
      }
      if (n == 0)
        break;
      if (r->out.len + (size_t)n > o->max_stdout) {
        r->state = EXT_PLEDGE_RUN_TOO_LARGE;
        break;
      }
      if (!append(&r->out, &cap, chunk, (size_t)n)) {
        s = EXT_PLEDGE_NOMEM;
        r->state = EXT_PLEDGE_RUN_TOO_LARGE;
        break;
      }
    }
    /* A child that has exited but left the output open (a background helper) ends the run. */
    if (!eof && r->state == EXT_PLEDGE_RUN_OK && ext_channel_exit_code(c) >= 0) {
      if (stdin_open) {
        stdin_open = 0;
        ext_channel_close_input(c);
      }
      pause_ms(10);
      for (ptrdiff_t n; (n = ext_channel_read(c, chunk, sizeof chunk)) > 0;)
        if (r->out.len + (size_t)n > o->max_stdout || !append(&r->out, &cap, chunk, (size_t)n))
          break;
      break;
    }
  }
  if (r->state == EXT_PLEDGE_RUN_OK) {
    while (ext_channel_exit_code(c) < 0 && now_ms() < deadline)
      pause_ms(5);
    if (ext_channel_exit_code(c) < 0)
      r->state = EXT_PLEDGE_RUN_TIMEOUT;
  }
  if (r->state != EXT_PLEDGE_RUN_OK) {
    ext_channel_kill(c);
    r->exit_code = -1;
  } else {
    r->exit_code = ext_channel_exit_code(c);
    pause_ms(10); /* the standard error reader finishes just after the child */
    if (r->exit_code != 0)
      r->state = EXT_PLEDGE_RUN_FAILED;
  }
  size_t kept = ext_channel_stderr(c, NULL, 0);
  if (kept) {
    r->err.data = malloc(kept);
    if (r->err.data)
      r->err.len = ext_channel_stderr(c, r->err.data, kept);
  }
  ext_channel_destroy(c);
  return s;
}

ext_pledge_status ext_pledge_package_run(const ext_pledge_run_options *o, ext_pledge_run_result *r) {
  if (!r)
    return EXT_PLEDGE_INVALID;
  memset(r, 0, sizeof *r);
  if (!o || !o->packages_root || !*o->packages_root || !o->home || !*o->home || !o->id ||
      !o->contract || !o->version || !o->protocol || !o->operation || !*o->operation ||
      !o->environment || !o->timeout_ms || o->timeout_ms > MAX_TIMEOUT_MS || !o->max_stdout ||
      o->max_stdout > MAX_STDOUT || o->max_stderr > MAX_STDERR ||
      o->stdin_len > MAX_STDIN || (o->stdin_len && !o->stdin_data) ||
      (!o->reviewed_digest && !o->trust_path) || (o->trust_path && !o->trust_scope))
    return EXT_PLEDGE_INVALID;
  if (o->adapter && (strncmp(o->protocol, "ext.adapter/", 12) || count(o->adapter->arguments) > MAX_ARGUMENTS ||
                     count(o->adapter->values) > MAX_VALUES))
    return EXT_PLEDGE_INVALID;
  char *own_temp = o->temp_root ? NULL : default_temp();
  const char *temp = o->temp_root ? o->temp_root : own_temp;
  char *directory = NULL, *executable = NULL;
  ext_pledge_status s = temp && ext_path_is_absolute(temp) ? EXT_PLEDGE_OK : EXT_PLEDGE_INVALID;
  if (!s)
    s = prepare(o, temp, &directory, &executable);
  if (!s)
    s = run(o, executable, r);
  if (directory) {
    ext_fs *fs = NULL;
    /* The copy is below temp: remove it by its name there. */
    if (!ext_fs_open(temp, &fs)) {
      size_t n = strlen(temp);
      ext_fs_remove_all(fs, directory + n + (temp[n - 1] == '/' || temp[n - 1] == '\\' ? 0 : 1));
      ext_fs_close(fs);
    }
  }
  free(directory);
  free(executable);
  free(own_temp);
  if (s)
    ext_pledge_run_result_free(r);
  return s;
}

/* ---- the library interface: package_run ---- */

/* Whether the bytes are well-formed UTF-8 (no overlong forms, surrogates or values past U+10FFFF). */
static int utf8_ok(const uint8_t *s, size_t n) {
  for (size_t i = 0; i < n;) {
    uint8_t c = s[i];
    size_t len = c < 0x80 ? 1 : (c >= 0xC2 && c <= 0xDF) ? 2 : (c >= 0xE0 && c <= 0xEF) ? 3
               : (c >= 0xF0 && c <= 0xF4) ? 4 : 0;
    if (!len || i + len > n)
      return 0;
    uint32_t cp = len == 1 ? c : c & (0xFFu >> (len + 1));
    for (size_t j = 1; j < len; j++) {
      if ((s[i + j] & 0xC0) != 0x80)
        return 0;
      cp = cp << 6 | (s[i + j] & 0x3Fu);
    }
    if ((len == 3 && (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))) ||
        (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)))
      return 0;
    i += len;
  }
  return 1;
}

/* Standard error is for people: bytes that are not UTF-8 become '?'. */
static void lossy(ext_pledge_buffer *b) {
  for (size_t i = 0; i < b->len;) {
    size_t len = 1;
    uint8_t c = b->data[i];
    if (c >= 0xC2)
      len = c <= 0xDF ? 2 : c <= 0xEF ? 3 : c <= 0xF4 ? 4 : 1;
    if (i + len <= b->len && utf8_ok(b->data + i, len)) {
      i += len;
      continue;
    }
    b->data[i++] = '?';
  }
}

static const char *string_in(yyjson_val *o, const char *key, size_t limit) {
  yyjson_val *v = yyjson_obj_get(o, key);
  if (!yyjson_is_str(v) || yyjson_get_len(v) > limit || strlen(yyjson_get_str(v)) != yyjson_get_len(v))
    return NULL;
  return yyjson_get_str(v);
}

/* A JSON list of NAME=value entries, as a NULL-terminated array of its strings. Free the array. */
static ext_pledge_status environment_in(yyjson_val *env, const char ***entries) {
  if (!yyjson_is_arr(env) || yyjson_arr_size(env) > 1024)
    return EXT_PLEDGE_INVALID;
  if (!(*entries = calloc(yyjson_arr_size(env) + 1, sizeof **entries)))
    return EXT_PLEDGE_NOMEM;
  for (size_t i = 0; i < yyjson_arr_size(env); i++) {
    yyjson_val *item = yyjson_arr_get(env, i);
    const char *e = yyjson_get_str(item);
    if (!e || strlen(e) != yyjson_get_len(item) || yyjson_get_len(item) > 32768 || !strchr(e, '=') ||
        e[0] == '=') {
      free(*entries);
      *entries = NULL;
      return EXT_PLEDGE_INVALID;
    }
    (*entries)[i] = e;
  }
  return EXT_PLEDGE_OK;
}

/* {"selection","arguments":[...],"values":{KEY:value},"command","real_command","project","profile"} */
static ext_pledge_status adapter_in(yyjson_val *a, ext_pledge_adapter_invocation *adapter,
                                    const char ***arguments, strv *values) {
  if (!yyjson_is_obj(a) || !EXT_FIELDS(a, "selection", "arguments", "values", "command", "real_command",
                                       "project", "profile"))
    return EXT_PLEDGE_INVALID;
  static const char *const keys[] = {"selection", "command", "real_command", "project", "profile"};
  const char **fields[] = {&adapter->selection, &adapter->command, &adapter->real_command, &adapter->project,
                           &adapter->profile};
  for (size_t i = 0; i < 5; i++)
    if (yyjson_obj_get(a, keys[i]) && !(*fields[i] = string_in(a, keys[i], 32768)))
      return EXT_PLEDGE_INVALID;
  yyjson_val *list = yyjson_obj_get(a, "arguments");
  if (list) {
    if (!yyjson_is_arr(list) || yyjson_arr_size(list) > MAX_ARGUMENTS)
      return EXT_PLEDGE_INVALID;
    if (!(*arguments = calloc(yyjson_arr_size(list) + 1, sizeof **arguments)))
      return EXT_PLEDGE_NOMEM;
    for (size_t i = 0; i < yyjson_arr_size(list); i++) {
      yyjson_val *item = yyjson_arr_get(list, i);
      if (!yyjson_is_str(item) || yyjson_get_len(item) > 32768 ||
          strlen(yyjson_get_str(item)) != yyjson_get_len(item))
        return EXT_PLEDGE_INVALID;
      (*arguments)[i] = yyjson_get_str(item);
    }
    adapter->arguments = *arguments;
  }
  yyjson_val *map = yyjson_obj_get(a, "values");
  if (map) {
    if (!yyjson_is_obj(map) || yyjson_obj_size(map) > MAX_VALUES)
      return EXT_PLEDGE_INVALID;
    yyjson_obj_iter it = yyjson_obj_iter_with(map);
    for (yyjson_val *k; (k = yyjson_obj_iter_next(&it));) {
      yyjson_val *v = yyjson_obj_iter_get_val(k);
      const char *key = yyjson_get_str(k);
      if (!yyjson_is_str(v) || yyjson_get_len(v) > 32768 || strlen(yyjson_get_str(v)) != yyjson_get_len(v) ||
          strlen(key) != yyjson_get_len(k) || strchr(key, '='))
        return EXT_PLEDGE_INVALID;
      char *entry = malloc(yyjson_get_len(k) + 2);
      if (!entry)
        return EXT_PLEDGE_NOMEM;
      memcpy(entry, key, yyjson_get_len(k));
      entry[yyjson_get_len(k)] = '=';
      entry[yyjson_get_len(k) + 1] = 0;
      int ok = strv_add(values, entry, yyjson_get_str(v));
      free(entry);
      if (!ok)
        return EXT_PLEDGE_NOMEM;
    }
    adapter->values = (const char *const *)values->items;
  }
  return EXT_PLEDGE_OK;
}

ext_pledge_status ext_interface_package_run(yyjson_val *in, char **out, size_t *out_len) {
  if (!EXT_FIELDS(in, "packages_root", "home", "id", "layout", "reviewed_digest", "trust", "contract",
                  "version", "protocol", "os", "arch", "operation", "environment", "adapter",
                  "temp_root", "timeout_ms", "max_stdout", "max_stderr", "stdin"))
    return EXT_PLEDGE_INVALID;
  ext_pledge_run_options o = {0};
  ext_pledge_store_layout layout;
  o.packages_root = string_in(in, "packages_root", 4096);
  o.home = string_in(in, "home", 4096);
  o.id = string_in(in, "id", 512);
  o.reviewed_digest = string_in(in, "reviewed_digest", 64);
  o.contract = string_in(in, "contract", 512);
  o.version = string_in(in, "version", 128);
  o.protocol = string_in(in, "protocol", 512);
  o.os = string_in(in, "os", 32);
  o.arch = string_in(in, "arch", 32);
  o.operation = string_in(in, "operation", 256);
  o.temp_root = string_in(in, "temp_root", 4096);
  ext_pledge_status s = ext_interface_store_layout(in, &layout);
  if (s)
    return s;
  if (yyjson_obj_get(in, "layout"))
    o.layout = &layout;
  yyjson_val *trust = yyjson_obj_get(in, "trust");
  if (trust) {
    if (!EXT_FIELDS(trust, "path", "scope"))
      return EXT_PLEDGE_INVALID;
    o.trust_path = string_in(trust, "path", 4096);
    o.trust_scope = string_in(trust, "scope", 256);
    if (!o.trust_path || !o.trust_scope)
      return EXT_PLEDGE_INVALID;
  }
  int64_t timeout = 0, max_stdout = 0, max_stderr = 0;
  if (!ext_int64(yyjson_obj_get(in, "timeout_ms"), &timeout) || timeout < 1 ||
      !ext_int64(yyjson_obj_get(in, "max_stdout"), &max_stdout) || max_stdout < 1 ||
      (yyjson_obj_get(in, "max_stderr") && (!ext_int64(yyjson_obj_get(in, "max_stderr"), &max_stderr) || max_stderr < 0)))
    return EXT_PLEDGE_INVALID;
  o.timeout_ms = timeout > MAX_TIMEOUT_MS ? 0 : (uint32_t)timeout;
  o.max_stdout = max_stdout > (int64_t)MAX_STDOUT ? 0 : (size_t)max_stdout;
  o.max_stderr = max_stderr > (int64_t)MAX_STDERR ? MAX_STDERR + 1 : (size_t)max_stderr;
  yyjson_val *stdin_val = yyjson_obj_get(in, "stdin");
  if (stdin_val) {
    if (!yyjson_is_str(stdin_val) || yyjson_get_len(stdin_val) > MAX_STDIN)
      return EXT_PLEDGE_INVALID;
    o.stdin_data = (const uint8_t *)yyjson_get_str(stdin_val);
    o.stdin_len = yyjson_get_len(stdin_val);
  }
  const char **entries = NULL;
  if ((s = environment_in(yyjson_obj_get(in, "environment"), &entries)))
    return s;
  o.environment = entries;
  ext_pledge_adapter_invocation adapter = {0};
  const char **arguments = NULL;
  strv values = {0};
  yyjson_val *a = yyjson_obj_get(in, "adapter");
  if (a) {
    s = adapter_in(a, &adapter, &arguments, &values);
    o.adapter = &adapter;
  }
  ext_pledge_run_result r;
  if (!s)
    s = ext_pledge_package_run(&o, &r);
  free(entries);
  free(arguments);
  strv_free(&values);
  if (s)
    return s;
  const char *state = r.state == EXT_PLEDGE_RUN_OK ? "ok" : r.state == EXT_PLEDGE_RUN_FAILED ? "failed"
                      : r.state == EXT_PLEDGE_RUN_TIMEOUT ? "timeout" : "too_large";
  if (r.state == EXT_PLEDGE_RUN_OK && !utf8_ok(r.out.data, r.out.len))
    state = "invalid_output";
  lossy(&r.err);
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *root = doc ? yyjson_mut_obj(doc) : NULL;
  int ok = root && yyjson_mut_obj_add_str(doc, root, "state", state) &&
           yyjson_mut_obj_add_int(doc, root, "exit", r.exit_code);
  if (ok && strcmp(state, "invalid_output"))
    ok = yyjson_mut_obj_add_strncpy(doc, root, "stdout", r.out.len ? (const char *)r.out.data : "", r.out.len) != 0;
  if (ok)
    ok = yyjson_mut_obj_add_strncpy(doc, root, "stderr", r.err.len ? (const char *)r.err.data : "", r.err.len) != 0;
  char *text = NULL;
  size_t n = 0;
  if (ok) {
    yyjson_mut_doc_set_root(doc, root);
    text = yyjson_mut_write(doc, 0, &n);
  }
  yyjson_mut_doc_free(doc);
  ext_pledge_run_result_free(&r);
  if (!text)
    return EXT_PLEDGE_NOMEM;
  *out = text;
  *out_len = n;
  return EXT_PLEDGE_OK;
}

static yyjson_mut_val *strings_out(yyjson_mut_doc *doc, const strv *v) {
  yyjson_mut_val *list = yyjson_mut_arr(doc);
  for (size_t i = 0; list && i < v->len; i++)
    if (!yyjson_mut_arr_add_strcpy(doc, list, v->items[i]))
      return NULL;
  return list;
}

ext_pledge_status ext_interface_adapter_invocation(yyjson_val *in, char **out, size_t *out_len) {
  if (!EXT_FIELDS(in, "executable", "id", "version", "operation", "environment", "adapter"))
    return EXT_PLEDGE_INVALID;
  ext_pledge_run_options o = {0};
  const char *executable = string_in(in, "executable", 4096);
  o.id = string_in(in, "id", 512);
  o.version = string_in(in, "version", 128);
  o.operation = string_in(in, "operation", 256);
  o.protocol = "ext.adapter/";
  if (!executable || !*executable || !o.id || !*o.id || !o.version || !o.operation || !*o.operation ||
      !yyjson_obj_get(in, "adapter"))
    return EXT_PLEDGE_INVALID;
  const char **entries = NULL, **arguments = NULL;
  strv values = {0};
  ext_pledge_adapter_invocation adapter = {0};
  ext_pledge_status s = environment_in(yyjson_obj_get(in, "environment"), &entries);
  if (!s)
    s = adapter_in(yyjson_obj_get(in, "adapter"), &adapter, &arguments, &values);
  o.environment = entries;
  o.adapter = &adapter;
  if (!s && (count(adapter.arguments) > MAX_ARGUMENTS || count(adapter.values) > MAX_VALUES))
    s = EXT_PLEDGE_INVALID;
  invocation v = {0};
  if (!s)
    s = invocation_of(&o, executable, &v);
  free(entries);
  free(arguments);
  strv_free(&values);
  if (s)
    return s;
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *root = doc ? yyjson_mut_obj(doc) : NULL, *argv = NULL, *env = NULL;
  int ok = root && (argv = strings_out(doc, &v.argv)) && (env = strings_out(doc, &v.env)) &&
           yyjson_mut_obj_add_strcpy(doc, root, "program", v.program) &&
           yyjson_mut_obj_add_val(doc, root, "arguments", argv) && yyjson_mut_obj_add_val(doc, root, "environment", env);
  char *text = NULL;
  size_t n = 0;
  if (ok) {
    yyjson_mut_doc_set_root(doc, root);
    text = yyjson_mut_write(doc, 0, &n);
  }
  yyjson_mut_doc_free(doc);
  invocation_free(&v);
  if (!text)
    return EXT_PLEDGE_NOMEM;
  *out = text;
  *out_len = n;
  return EXT_PLEDGE_OK;
}

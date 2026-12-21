/* Running one installed package's command (ext_pledge_package_run, package_run.c): review and
 * trust, the private copy, the exact environment, no input, bounds on time and output, and
 * clean-up. POSIX shell scripts stand in for adapters; Windows runs the same through the
 * library interface in the CI cells that have a shell. */
#include "ext_pledge_host.h"
#include "fs.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
int main(void) { return 0; }
#else
#include <unistd.h>

static void hex(const uint8_t digest[32], char out[65]) {
  const char digits[] = "0123456789abcdef";
  for (size_t i = 0; i < 32; i++) {
    out[2 * i] = digits[digest[i] >> 4];
    out[2 * i + 1] = digits[digest[i] & 15];
  }
  out[64] = 0;
}
static char *join(const char *base, const char *leaf) {
  char *path = malloc(strlen(base) + strlen(leaf) + 2);
  assert(path);
  snprintf(path, strlen(base) + strlen(leaf) + 2, "%s/%s", base, leaf);
  return path;
}
static char *make_dir(const char *parent, const char *name) {
  char *path = join(parent, name);
  assert(ext_fs_make_root(path) == EXT_PLEDGE_OK);
  return path;
}

static const char *protocol = "example/1";

/* A package at dir with one argv entrypoint whose file is the script. */
static void package(const char *dir, const char *id, const char *runtime, const char *script) {
  ext_fs *fs = NULL;
  assert(ext_fs_open(dir, &fs) == EXT_PLEDGE_OK);
  assert(ext_fs_write_file(fs, "bin/run", (const uint8_t *)script, strlen(script), 1) == EXT_PLEDGE_OK);
  uint8_t raw[32];
  char sum[65], manifest[2048];
  assert(ext_pledge_sha256((const uint8_t *)script, strlen(script), raw) == EXT_PLEDGE_OK);
  hex(raw, sum);
  int n = snprintf(manifest, sizeof manifest,
                   "{\"apiVersion\":\"ext.io/v1\",\"kind\":\"package\","
                   "\"identity\":{\"id\":\"%s\",\"revision\":\"1\"},"
                   "\"contracts\":[{\"name\":\"example\",\"version\":\"v1\",\"operations\":[{\"name\":\"run\"}]}],"
                   "\"artifacts\":[{\"name\":\"run\",\"path\":\"bin/run\",\"sha256\":\"%s\"}],"
                   "\"entrypoints\":[{\"name\":\"main\",\"runtime\":\"%s\",\"artifact\":\"run\","
                   "\"protocols\":[\"%s\"]}]}",
                   id, sum, runtime, protocol);
  assert(n > 0 && (size_t)n < sizeof manifest);
  assert(ext_fs_write_file(fs, "plugin.json", (const uint8_t *)manifest, (size_t)n, 0) == EXT_PLEDGE_OK);
  ext_fs_close(fs);
}

static const char *env[] = {"FOO=bar", "PATH=/usr/bin:/bin", NULL};

typedef struct {
  char *root, *home, *packages, *temp, *trust;
} world;

static void install(const world *w, const char *id, const char *runtime, const char *script) {
  char *source = make_dir(w->root, "source");
  ext_fs *fs = NULL;
  assert(ext_fs_open(source, &fs) == EXT_PLEDGE_OK);
  ext_fs_remove_all(fs, "bin");
  ext_fs_remove_all(fs, "plugin.json");
  ext_fs_close(fs);
  package(source, id, runtime, script);
  ext_pledge_store *store = NULL;
  assert(ext_pledge_store_open(w->packages, NULL, &store) == EXT_PLEDGE_OK);
  ext_pledge_buffer manifest = {0};
  ext_pledge_status s = ext_pledge_store_replace(store, source, 0, &manifest);
  assert(s == EXT_PLEDGE_OK);
  ext_pledge_buffer_free(&manifest);
  ext_pledge_store_close(store);
  free(source);
}
static void approve(const world *w, const char *id) {
  uint8_t raw[32];
  assert(ext_pledge_store_digest(w->packages, id, raw) == EXT_PLEDGE_OK);
  assert(ext_pledge_trust_record(w->trust, "example/v1", id, raw) == EXT_PLEDGE_OK);
}
static ext_pledge_run_options options(const world *w, const char *id) {
  ext_pledge_run_options o = {0};
  o.packages_root = w->packages;
  o.home = w->home;
  o.id = id;
  o.trust_path = w->trust;
  o.trust_scope = "example/v1";
  o.contract = "example";
  o.version = "v1";
  o.protocol = "example/1";
  o.operation = "inventory";
  o.environment = env;
  o.temp_root = w->temp;
  o.timeout_ms = 10000;
  o.max_stdout = 4096;
  o.max_stderr = 256;
  return o;
}
static size_t entries(const char *dir) {
  ext_fs *fs = NULL;
  ext_fs_entry *list = NULL;
  size_t n = 0;
  assert(ext_fs_open(dir, &fs) == EXT_PLEDGE_OK);
  assert(ext_fs_list(fs, "", &list, &n) == EXT_PLEDGE_OK);
  ext_fs_list_free(list, n);
  ext_fs_close(fs);
  return n;
}
static int same(const ext_pledge_buffer *b, const char *want) {
  return b->len == strlen(want) && (!b->len || !memcmp(b->data, want, b->len));
}

int main(void) {
  char base[] = "/tmp/ext-package-run-XXXXXX";
  assert(mkdtemp(base));
  world w;
  w.root = strdup(base);
  w.home = make_dir(base, "home");
  w.packages = make_dir(base, "packages");
  w.temp = make_dir(base, "temp");
  w.trust = join(w.home, ".package-trust.json");

  install(&w, "example/ok", "argv",
          "#!/bin/sh\nprintf 'hello %s %s' \"$1\" \"$FOO\"; [ -z \"$HOME\" ] || printf ' home'; cat; echo warn >&2\n");
  ext_pledge_run_result r;
  ext_pledge_run_options o = options(&w, "example/ok");
  /* nothing is approved yet: the package does not run */
  assert(ext_pledge_package_run(&o, &r) == EXT_PLEDGE_DENIED);
  approve(&w, "example/ok");
  assert(ext_pledge_package_run(&o, &r) == EXT_PLEDGE_OK);
  assert(r.state == EXT_PLEDGE_RUN_OK && r.exit_code == 0);
  if (!same(&r.out, "hello inventory bar"))
    fprintf(stderr, "stdout: [%.*s] stderr: [%.*s]\n", (int)r.out.len, (const char *)r.out.data, (int)r.err.len, (const char *)r.err.data);
  assert(same(&r.out, "hello inventory bar")); /* the environment is exactly what was given; stdin is empty */
  assert(same(&r.err, "warn\n"));
  ext_pledge_run_result_free(&r);
  assert(entries(w.temp) == 0); /* the private copy is gone */

  /* optional bounded stdin reaches the command and closes cleanly */
  {
    const char *payload = " {\"claims\":true}";
    ext_pledge_run_options with_in = o;
    with_in.stdin_data = (const uint8_t *)payload;
    with_in.stdin_len = strlen(payload);
    assert(ext_pledge_package_run(&with_in, &r) == EXT_PLEDGE_OK);
    assert(r.state == EXT_PLEDGE_RUN_OK && r.exit_code == 0);
    assert(same(&r.out, "hello inventory bar {\"claims\":true}"));
    ext_pledge_run_result_free(&r);
  }

  /* a digest that is not the installed one is refused even for a trusted package */
  ext_pledge_run_options pinned = o;
  pinned.trust_path = NULL;
  pinned.trust_scope = NULL;
  pinned.reviewed_digest = "0000000000000000000000000000000000000000000000000000000000000000";
  assert(ext_pledge_package_run(&pinned, &r) == EXT_PLEDGE_MISMATCH);
  ext_pledge_run_options neither = o;
  neither.trust_path = NULL;
  assert(ext_pledge_package_run(&neither, &r) == EXT_PLEDGE_INVALID);

  install(&w, "example/fail", "argv", "#!/bin/sh\necho partial; exit 3\n");
  approve(&w, "example/fail");
  o = options(&w, "example/fail");
  assert(ext_pledge_package_run(&o, &r) == EXT_PLEDGE_OK);
  assert(r.state == EXT_PLEDGE_RUN_FAILED && r.exit_code == 3 && same(&r.out, "partial\n"));
  ext_pledge_run_result_free(&r);

  /* a command that outlives its time is killed with what it started */
  install(&w, "example/slow", "argv", "#!/bin/sh\nsleep 30 &\nsleep 30\n");
  approve(&w, "example/slow");
  o = options(&w, "example/slow");
  o.timeout_ms = 300;
  time_t started = time(NULL);
  assert(ext_pledge_package_run(&o, &r) == EXT_PLEDGE_OK);
  assert(r.state == EXT_PLEDGE_RUN_TIMEOUT && r.exit_code == -1);
  assert(time(NULL) - started < 10);
  ext_pledge_run_result_free(&r);

  install(&w, "example/big", "argv", "#!/bin/sh\nwhile :; do echo 0123456789abcdef0123456789abcdef; done\n");
  approve(&w, "example/big");
  o = options(&w, "example/big");
  o.max_stdout = 1000;
  assert(ext_pledge_package_run(&o, &r) == EXT_PLEDGE_OK);
  assert(r.state == EXT_PLEDGE_RUN_TOO_LARGE && r.out.len <= 1000);
  ext_pledge_run_result_free(&r);

  /* only a command runs: an entrypoint of another runtime is not started */
  install(&w, "example/wasm", "wasm", "#!/bin/sh\necho no\n");
  approve(&w, "example/wasm");
  o = options(&w, "example/wasm");
  assert(ext_pledge_package_run(&o, &r) == EXT_PLEDGE_UNSUPPORTED);

  /* a package changed after it was approved is not trusted any more */
  {
    char *bin = join(w.packages, "example%2fok/bin/run");
    FILE *f = fopen(bin, "ab");
    assert(f);
    fputs("# changed\n", f);
    fclose(f);
    free(bin);
    o = options(&w, "example/ok");
    ext_pledge_status s = ext_pledge_package_run(&o, &r);
    assert(s != EXT_PLEDGE_OK);
  }
  assert(entries(w.temp) == 0);

  /* an adapter invocation: the arguments and the environment its contract lays down */
  {
    protocol = "ext.adapter/2.0";
    install(&w, "example/adapter", "argv",
            "#!/bin/sh\nfor a in \"$@\"; do printf '%s|' \"$a\"; done\n"
            "printf 'api=%s name=%s cmd=%s real=%s proj=%s prof=%s v=%s old=%s keep=%s' \"$EXT_ADAPTER_API\" "
            "\"$EXT_ADAPTER_NAME\" \"$EXT_ADAPTER_COMMAND\" \"$EXT_ADAPTER_REAL_COMMAND\" \"$EXT_PROJECT_DIR\" "
            "\"$EXT_PROFILE\" \"$EXT_ADAPTER_VALUE_TOKEN\" \"$EXT_ADAPTER_VALUE_OLD\" \"$KEEP\"\n");
    protocol = "example/1";
    approve(&w, "example/adapter");
    static const char *inherited[] = {"KEEP=1", "EXT_ADAPTER_VALUE_OLD=x", "EXT_PROFILE=stale",
                                      "EXT_ADAPTER_NAME=other", "PATH=/usr/bin:/bin", NULL};
    static const char *args[] = {"a b", "c", NULL};
    static const char *values[] = {"token=t", NULL};
    ext_pledge_adapter_invocation a = {0};
    a.selection = "sel";
    a.arguments = args;
    a.values = values;
    a.project = "/p";
    a.profile = "dev";
    o = options(&w, "example/adapter");
    o.protocol = "ext.adapter/2.0";
    o.environment = inherited;
    o.adapter = &a;
    o.operation = "share";
    assert(ext_pledge_package_run(&o, &r) == EXT_PLEDGE_OK && r.state == EXT_PLEDGE_RUN_OK);
    const char *want = "share|sel|--|a b|c|api=v1 name=example/adapter cmd=example/adapter real= proj=/p prof=dev "
                       "v=t old= keep=1";
    if (!same(&r.out, want))
      fprintf(stderr, "stdout: [%.*s]\n", (int)r.out.len, (const char *)r.out.data);
    assert(same(&r.out, want));
    ext_pledge_run_result_free(&r);
    struct {
      const char *operation, *selection, *want;
    } layouts[] = {
        {"share", NULL, "share|--|a b|c|"},
        {"validate", NULL, "validate||"},
        {"doctor", "s", "doctor|s|"},
        {"programs", "s", "programs|a b|c|"},
        {"list", "s", "list|"},
        {"inventory", NULL, "inventory|"},
    };
    a.command = "alias";
    a.real_command = "/usr/bin/real";
    for (size_t i = 0; i < sizeof layouts / sizeof *layouts; i++) {
      o.operation = layouts[i].operation;
      a.selection = layouts[i].selection;
      assert(ext_pledge_package_run(&o, &r) == EXT_PLEDGE_OK && r.state == EXT_PLEDGE_RUN_OK);
      size_t n = strlen(layouts[i].want);
      if (r.out.len < n || memcmp(r.out.data, layouts[i].want, n) || !strstr((const char *)r.out.data, "cmd=alias real=/usr/bin/real"))
        fprintf(stderr, "%s: [%.*s]\n", layouts[i].operation, (int)r.out.len, (const char *)r.out.data);
      assert(r.out.len >= n && !memcmp(r.out.data, layouts[i].want, n));
      ext_pledge_run_result_free(&r);
    }
    /* a key that is no name, or one given twice, is refused; so is an adapter of another protocol */
    static const char *bad_key[] = {"a-b=1", NULL}, *twice[] = {"Token=1", "token=2", NULL};
    a.values = bad_key;
    assert(ext_pledge_package_run(&o, &r) == EXT_PLEDGE_INVALID);
    a.values = twice;
    assert(ext_pledge_package_run(&o, &r) == EXT_PLEDGE_INVALID);
    a.values = values;
    o.protocol = "example/1";
    assert(ext_pledge_package_run(&o, &r) == EXT_PLEDGE_INVALID);
    assert(entries(w.temp) == 0);

    char json[4096];
    char *out = NULL;
    size_t n = 0;
    snprintf(json, sizeof json,
             "{\"packages_root\":\"%s\",\"home\":\"%s\",\"id\":\"example/adapter\",\"trust\":{\"path\":\"%s\",\"scope\":\"example/v1\"},"
             "\"contract\":\"example\",\"version\":\"v1\",\"protocol\":\"ext.adapter/2.0\",\"operation\":\"get\","
             "\"environment\":[\"KEEP=2\"],\"adapter\":{\"selection\":\"\",\"arguments\":[\"x\"],\"values\":{\"token\":\"j\"},"
             "\"project\":\"/q\"},\"temp_root\":\"%s\",\"timeout_ms\":5000,\"max_stdout\":1024}",
             w.packages, w.home, w.trust, w.temp);
    assert(ext_pledge_call(0, "package_run", json, strlen(json), &out, &n) == EXT_PLEDGE_OK);
    if (!strstr(out, "\"stdout\":\"get||--|x|api=v1 name=example/adapter cmd=example/adapter real= proj=/q prof= v=j old= keep=2\""))
      fprintf(stderr, "%s\n", out);
    assert(strstr(out, "\"stdout\":\"get||--|x|api=v1 name=example/adapter cmd=example/adapter real= proj=/q prof= v=j old= keep=2\""));
    ext_pledge_buffer b = {(uint8_t *)out, n};
    ext_pledge_buffer_free(&b);
    /* the same invocation, described for a host that starts it itself */
    const char *describe = "{\"executable\":\"/a/run\",\"id\":\"example/adapter\",\"version\":\"2.0\","
                           "\"operation\":\"share\",\"environment\":[\"KEEP=1\",\"EXT_PROFILE=old\"],"
                           "\"adapter\":{\"selection\":\"s\",\"arguments\":[\"x\"],\"values\":{\"k\":\"v\"},\"command\":\"c\"}}";
    assert(ext_pledge_call(0, "adapter_invocation", describe, strlen(describe), &out, &n) == EXT_PLEDGE_OK);
    const char *want_invocation =
        "{\"program\":\"/a/run\",\"arguments\":[\"/a/run\",\"share\",\"s\",\"--\",\"x\"],"
        "\"environment\":[\"KEEP=1\",\"EXT_ADAPTER_API=2.0\",\"EXT_ADAPTER_NAME=example/adapter\","
        "\"EXT_ADAPTER_COMMAND=c\",\"EXT_ADAPTER_REAL_COMMAND=\",\"EXT_PROJECT_DIR=\",\"EXT_PROFILE=\","
        "\"EXT_ADAPTER_VALUE_K=v\"]}";
    if (strcmp(out, want_invocation))
      fprintf(stderr, "%s\n", out);
    assert(!strcmp(out, want_invocation));
    b = (ext_pledge_buffer){(uint8_t *)out, n};
    ext_pledge_buffer_free(&b);
    const char *no_adapter = "{\"executable\":\"/a/run\",\"id\":\"a\",\"version\":\"2.0\",\"operation\":\"x\",\"environment\":[]}";
    assert(ext_pledge_call(0, "adapter_invocation", no_adapter, strlen(no_adapter), &out, &n) == EXT_PLEDGE_INVALID);
    const char *bad = "{\"adapter\":{\"unknown\":1}}";
    assert(ext_pledge_call(0, "package_run", bad, strlen(bad), &out, &n) == EXT_PLEDGE_INVALID);
  }

  /* the same through the library interface */
  {
    char json[4096];
    char *out = NULL;
    size_t n = 0;
    snprintf(json, sizeof json,
             "{\"packages_root\":\"%s\",\"home\":\"%s\",\"id\":\"example/fail\",\"trust\":{\"path\":\"%s\",\"scope\":\"example/v1\"},"
             "\"contract\":\"example\",\"version\":\"v1\",\"protocol\":\"example/1\",\"operation\":\"x\","
             "\"environment\":[\"A=b\"],\"temp_root\":\"%s\",\"timeout_ms\":5000,\"max_stdout\":1024}",
             w.packages, w.home, w.trust, w.temp);
    assert(ext_pledge_call(0, "package_run", json, strlen(json), &out, &n) == EXT_PLEDGE_OK);
    assert(strstr(out, "\"state\":\"failed\"") && strstr(out, "\"exit\":3") && strstr(out, "\"stdout\":\"partial\\n\""));
    ext_pledge_buffer b = {(uint8_t *)out, n};
    ext_pledge_buffer_free(&b);
    const char *bad = "{\"packages_root\":\"x\"}";
    assert(ext_pledge_call(0, "package_run", bad, strlen(bad), &out, &n) == EXT_PLEDGE_INVALID);
  }
  free(w.root);
  free(w.home);
  free(w.packages);
  free(w.temp);
  free(w.trust);
  printf("package run tests passed\n");
  return 0;
}
#endif

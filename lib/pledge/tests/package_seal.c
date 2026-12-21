/* Sealing a package template for one target (ext_pledge_package_seal, package_seal.c): target
 * filtering, digests, stamping, the revision rules, refusals, and the canonical form the default
 * revision covers. */
#include "ext_pledge_host.h"
#include "fs.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <process.h>
#define getpid _getpid
#else
#include <unistd.h>
#endif

static void hex(const uint8_t digest[32], char out[65]) {
  const char digits[] = "0123456789abcdef";
  for (size_t i = 0; i < 32; i++) {
    out[2 * i] = digits[digest[i] >> 4];
    out[2 * i + 1] = digits[digest[i] & 15];
  }
  out[64] = 0;
}
static void sha(const char *s, size_t n, char out[65]) {
  uint8_t raw[32];
  assert(ext_pledge_sha256((const uint8_t *)s, n, raw) == EXT_PLEDGE_OK);
  hex(raw, out);
}

static char root[1024];
static int serial;

/* A fresh directory holding the given files (path, contents pairs, NULL-terminated). */
static void files(const char *const *pairs) {
  const char *tmp = getenv("TMPDIR");
  if (!tmp || !*tmp)
    tmp = getenv("TEMP");
  snprintf(root, sizeof root, "%s/ext-seal-%ld-%d", tmp && *tmp ? tmp : "/tmp", (long)getpid(), serial++);
  assert(ext_fs_make_root(root) == EXT_PLEDGE_OK);
  ext_fs *fs = NULL;
  assert(ext_fs_open(root, &fs) == EXT_PLEDGE_OK);
  for (; pairs[0]; pairs += 2)
    assert(ext_fs_write_file(fs, pairs[0], (const uint8_t *)pairs[1], strlen(pairs[1]), 0) == EXT_PLEDGE_OK);
  ext_fs_close(fs);
}

static ext_pledge_status seal(const char *manifest, const char *manifest_path, const char *os,
                              const char *arch, ext_pledge_buffer *out) {
  return ext_pledge_package_seal((const uint8_t *)manifest, strlen(manifest), root, manifest_path, os, arch, out);
}

#define HEAD "{\"apiVersion\":\"ext.io/v1\",\"kind\":\"package\",\"identity\":{\"id\":\"example\",\"revision\":\"\"}," \
             "\"contracts\":[{\"name\":\"example\",\"version\":\"v1\",\"operations\":[{\"name\":\"run\"}]}],"

static void filters_digests_and_stamps(void) {
  const char *const tree[] = {"bin/run", "#!/bin/sh\n", "share/a.txt", "a", "share/b.txt", "b", "win.exe", "MZ", NULL};
  files(tree);
  const char *manifest = HEAD
      "\"artifacts\":[{\"name\":\"run\",\"path\":\"bin/run\"},"
      "{\"name\":\"share\",\"path\":\"share\",\"kind\":\"tree\"},"
      "{\"name\":\"win\",\"path\":\"win.exe\",\"os\":\"windows\"}],"
      "\"entrypoints\":[{\"name\":\"main\",\"runtime\":\"argv\",\"artifact\":\"run\",\"protocols\":[\"example/1\"]},"
      "{\"name\":\"main.windows\",\"runtime\":\"argv\",\"artifact\":\"win\",\"protocols\":[\"example/1\"]}],"
      "\"metadata\":{\"z.example/v1\":{\"n\":1},\"a.example/v1\":{\"s\":\"<&>\"}}}";
  ext_pledge_buffer out = {0};
  assert(seal(manifest, NULL, "linux", "amd64", &out) == EXT_PLEDGE_OK);
  char run[65], share[65], expected[4096];
  sha("#!/bin/sh\n", 10, run);
  uint8_t raw[32];
  assert(ext_pledge_artifact_digest(root, "share", 1, raw) == EXT_PLEDGE_OK);
  hex(raw, share);
  /* The Windows artifact and its entrypoint are gone; the sole entrypoint's digest is the revision. */
  snprintf(expected, sizeof expected,
           "{\"apiVersion\":\"ext.io/v1\","
           "\"artifacts\":[{\"name\":\"run\",\"path\":\"bin/run\",\"sha256\":\"%s\",\"os\":\"linux\",\"arch\":\"amd64\"},"
           "{\"name\":\"share\",\"path\":\"share\",\"kind\":\"tree\",\"sha256\":\"%s\",\"os\":\"linux\",\"arch\":\"amd64\"}],"
           "\"entrypoints\":[{\"name\":\"main\",\"runtime\":\"argv\",\"artifact\":\"run\",\"protocols\":[\"example/1\"]}],"
           "\"metadata\":{\"a.example/v1\":{\"s\":\"\\u003c\\u0026\\u003e\"},\"z.example/v1\":{\"n\":1}},"
           "\"kind\":\"package\",\"identity\":{\"id\":\"example\",\"revision\":\"%s\"},"
           "\"contracts\":[{\"name\":\"example\",\"version\":\"v1\",\"operations\":[{\"name\":\"run\"}]}]}",
           run, share, run);
  if (out.len != strlen(expected) || memcmp(out.data, expected, out.len)) {
    fprintf(stderr, "sealed:\n%.*s\nwant:\n%s\n", (int)out.len, (const char *)out.data, expected);
    assert(0);
  }
  /* The sealed manifest seals to itself. */
  char again[4096];
  snprintf(again, sizeof again, "%.*s", (int)out.len, (const char *)out.data);
  ext_pledge_buffer twice = {0};
  assert(seal(again, NULL, "linux", "amd64", &twice) == EXT_PLEDGE_OK);
  assert(twice.len == out.len && !memcmp(twice.data, out.data, out.len));
  ext_pledge_buffer_free(&twice);
  /* And it verifies against the directory. */
  assert(ext_pledge_package_verify(out.data, out.len, root) == EXT_PLEDGE_OK);
  ext_pledge_buffer_free(&out);
  /* For Windows the Windows artifact stays and both entrypoints do, so the revision covers the
   * canonical manifest as sealed so far: the output with an empty revision. */
  assert(seal(manifest, NULL, "windows", "arm64", &out) == EXT_PLEDGE_OK);
  char text[4096];
  snprintf(text, sizeof text, "%.*s", (int)out.len, (const char *)out.data);
  char *at = strstr(text, "\"revision\":\"");
  assert(at);
  at += strlen("\"revision\":\"");
  char revision[65];
  memcpy(revision, at, 64);
  revision[64] = 0;
  memmove(at, at + 64, strlen(at + 64) + 1);
  char covered[65];
  sha(text, strlen(text), covered);
  assert(!strcmp(revision, covered));
  assert(strstr(text, "\"os\":\"windows\",\"arch\":\"arm64\""));
  ext_pledge_buffer_free(&out);
}

static void refusals(void) {
  const char *const tree[] = {"bin/run", "x", "conf/ext.json", "{}", NULL};
  files(tree);
  ext_pledge_buffer out = {0};
  char wrong[1024];
  snprintf(wrong, sizeof wrong, HEAD "\"artifacts\":[{\"name\":\"run\",\"path\":\"bin/run\",\"sha256\":\"%064d\"}]}", 0);
  assert(seal(wrong, NULL, "linux", "amd64", &out) == EXT_PLEDGE_MISMATCH);
  assert(!out.data);
  /* An artifact may not be, or hold, the manifest. */
  assert(seal(HEAD "\"artifacts\":[{\"name\":\"m\",\"path\":\"EXT.json\"}]}", NULL, "linux", "amd64", &out) ==
         EXT_PLEDGE_INVALID);
  assert(seal(HEAD "\"artifacts\":[{\"name\":\"c\",\"path\":\"conf\",\"kind\":\"tree\"}]}", "conf/ext.json", "linux",
              "amd64", &out) == EXT_PLEDGE_INVALID);
  /* A missing artifact, a bad target and a template that can never seal. */
  assert(seal(HEAD "\"artifacts\":[{\"name\":\"gone\",\"path\":\"bin/gone\"}]}", NULL, "linux", "amd64", &out) !=
         EXT_PLEDGE_OK);
  assert(seal(HEAD "\"artifacts\":[]}", NULL, "Linux", "amd64", &out) == EXT_PLEDGE_INVALID);
  assert(seal(HEAD "\"artifacts\":[]}", NULL, "linux", "", &out) == EXT_PLEDGE_INVALID);
  assert(seal("{\"apiVersion\":\"ext.io/v1\"}", NULL, "linux", "amd64", &out) == EXT_PLEDGE_INVALID);
  assert(seal(HEAD "\"artifacts\":[],\"unknown\":1}", NULL, "linux", "amd64", &out) == EXT_PLEDGE_INVALID);
#ifndef _WIN32
  /* A symbolic link is never followed. */
  char link[1100];
  snprintf(link, sizeof link, "%s/bin/link", root);
  assert(symlink("run", link) == 0);
  assert(seal(HEAD "\"artifacts\":[{\"name\":\"l\",\"path\":\"bin/link\"}]}", NULL, "linux", "amd64", &out) !=
         EXT_PLEDGE_OK);
#endif
  assert(!out.data);
}

/* Targets may give their artifacts the same name or path: the template is checked for one target. */
static void per_target(void) {
  const char *const tree[] = {"tool", "unix", "tool.exe", "MZ", NULL};
  files(tree);
  const char *manifest = HEAD
      "\"artifacts\":[{\"name\":\"exe\",\"path\":\"tool\",\"os\":\"darwin\"},"
      "{\"name\":\"exe\",\"path\":\"tool\",\"os\":\"linux\"},"
      "{\"name\":\"exe\",\"path\":\"tool.exe\",\"os\":\"windows\"}],"
      "\"entrypoints\":[{\"name\":\"main\",\"runtime\":\"process\",\"artifact\":\"exe\",\"protocols\":[\"ext.io.pc/v1\"]}]}";
  ext_pledge_buffer out = {0};
  char unix_sum[65], windows_sum[65], want[256];
  sha("unix", 4, unix_sum);
  sha("MZ", 2, windows_sum);
  assert(seal(manifest, NULL, "linux", "arm64", &out) == EXT_PLEDGE_OK);
  snprintf(want, sizeof want, "\"artifacts\":[{\"name\":\"exe\",\"path\":\"tool\",\"sha256\":\"%s\",\"os\":\"linux\",\"arch\":\"arm64\"}]",
           unix_sum);
  assert(strstr((const char *)out.data, want) && strstr((const char *)out.data, unix_sum));
  ext_pledge_buffer_free(&out);
  assert(seal(manifest, NULL, "windows", "amd64", &out) == EXT_PLEDGE_OK);
  snprintf(want, sizeof want, "\"path\":\"tool.exe\",\"sha256\":\"%s\",\"os\":\"windows\"", windows_sum);
  assert(strstr((const char *)out.data, want) && !strstr((const char *)out.data, "\"path\":\"tool\","));
  ext_pledge_buffer_free(&out);
  /* Nothing runs on a target the template does not name. */
  assert(seal(manifest, NULL, "freebsd", "amd64", &out) == EXT_PLEDGE_UNSUPPORTED);
  /* The template for a target, read from no disk. */
  assert(ext_pledge_package_template((const uint8_t *)manifest, strlen(manifest), "darwin", "arm64", &out) ==
         EXT_PLEDGE_OK);
  const char *darwin = "\"artifacts\":[{\"name\":\"exe\",\"path\":\"tool\",\"sha256\":\"\",\"os\":\"darwin\"}]";
  assert(strstr((const char *)out.data, darwin));
  ext_pledge_buffer_free(&out);
  assert(ext_pledge_package_template((const uint8_t *)manifest, strlen(manifest), "plan9", "amd64", &out) ==
         EXT_PLEDGE_UNSUPPORTED);
  /* Within one target a name is still declared once. */
  const char *twice = HEAD "\"artifacts\":[{\"name\":\"exe\",\"path\":\"a\"},{\"name\":\"exe\",\"path\":\"b\",\"os\":\"linux\"}]}";
  assert(ext_pledge_package_template((const uint8_t *)twice, strlen(twice), "linux", "amd64", &out) == EXT_PLEDGE_INVALID);
  assert(ext_pledge_package_template((const uint8_t *)twice, strlen(twice), "darwin", "amd64", &out) == EXT_PLEDGE_OK);
  ext_pledge_buffer_free(&out);
  char input[2048];
  int n = snprintf(input, sizeof input, "{\"os\":\"windows\",\"arch\":\"arm64\",\"manifest\":%s}", manifest);
  assert(n > 0 && (size_t)n < sizeof input);
  char *text = NULL;
  size_t len = 0;
  assert(ext_pledge_call(0, "package_template", input, (size_t)n, &text, &len) == EXT_PLEDGE_OK);
  assert(strstr(text, "\"path\":\"tool.exe\"") && !strstr(text, "\"path\":\"tool\","));
  ext_pledge_free(text);
}

/* With no target nothing is dropped or stamped: a portable package. */
static void portable(void) {
  const char *const tree[] = {"a.py", "a", "vendor/b.py", "b", NULL};
  files(tree);
  const char *manifest = HEAD
      "\"artifacts\":[{\"name\":\"a.py\",\"path\":\"a.py\"},{\"name\":\"vendor\",\"path\":\"vendor\",\"kind\":\"tree\"}]}";
  ext_pledge_buffer out = {0};
  assert(seal(manifest, NULL, "", "", &out) == EXT_PLEDGE_OK);
  char a[65], want[256];
  sha("a", 1, a);
  snprintf(want, sizeof want, "{\"name\":\"a.py\",\"path\":\"a.py\",\"sha256\":\"%s\"}", a);
  assert(strstr((const char *)out.data, want) && !strstr((const char *)out.data, "\"os\""));
  ext_pledge_buffer_free(&out);
  assert(seal(manifest, NULL, "linux", "", &out) == EXT_PLEDGE_INVALID);
  assert(seal(manifest, NULL, "", "amd64", &out) == EXT_PLEDGE_INVALID);
}

/* The library interface reaches the same operation. */
static void interface(void) {
  const char *const tree[] = {"run", "x", NULL};
  files(tree);
  /* The root goes into JSON: a Windows path's backslashes are escaped. */
  char escaped[2 * sizeof root];
  size_t e = 0;
  for (const char *p = root; *p; p++) {
    if (*p == '\\' || *p == '"') escaped[e++] = '\\';
    escaped[e++] = *p;
  }
  escaped[e] = '\0';
  char input[4096];
  int n = snprintf(input, sizeof input,
                   "{\"root\":\"%s\",\"os\":\"linux\",\"arch\":\"arm64\",\"manifest\":" HEAD
                   "\"artifacts\":[{\"name\":\"run\",\"path\":\"run\"}]}}",
                   escaped);
  assert(n > 0 && (size_t)n < sizeof input);
  char *out = NULL;
  size_t len = 0;
  assert(ext_pledge_call(0, "package_seal", input, (size_t)n, &out, &len) == EXT_PLEDGE_OK);
  char x[65], want[128];
  sha("x", 1, x);
  snprintf(want, sizeof want, "\"sha256\":\"%s\",\"os\":\"linux\",\"arch\":\"arm64\"", x);
  assert(strstr(out, want));
  ext_pledge_free(out);
  const char *missing = "{\"root\":\"/\",\"os\":\"linux\",\"arch\":\"arm64\"}";
  assert(ext_pledge_call(0, "package_seal", missing, strlen(missing), &out, &len) == EXT_PLEDGE_INVALID);
}

int main(void) {
  filters_digests_and_stamps();
  refusals();
  per_target();
  portable();
  interface();
  puts("package_seal ok");
  return 0;
}

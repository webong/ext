/* Shared resolve fixtures and end-to-end store resolve workflow through the
 * public C ledger interface. */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "ext_ledger.h"
#include "json.h"
#include "recorder.h"
#include "testutil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check(int ok, const char *ctx, const char *what) {
  if (!ok) {
    fprintf(stderr, "FAIL %s: %s\n", ctx, what);
    failures++;
  }
}

static lj_value *call_op(uint64_t handle, const char *op, lj_value *in,
                         const char *want, const char *name) {
  lj_buf b = {0};
  lj_write(&b, in);
  char *out = NULL;
  size_t len = 0;
  int rc = ext_ledger_call(handle, op, b.ptr, b.len, &out, &len);
  lj_buf_free(&b);
  lj_free(in);
  if (strcmp(ext_ledger_code_name(rc), want)) {
    fprintf(stderr, "FAIL %s: %s got %s want %s\n", name, op,
            ext_ledger_code_name(rc), want);
    failures++;
  }
  lj_value *v = out ? lj_parse(out, len, NULL) : NULL;
  ext_ledger_free(out);
  return v;
}

static lj_value *reverse_array(const lj_value *arr) {
  lj_value *rev = lj_new(LJ_ARRAY);
  for (size_t i = arr->u.array.len; i > 0; i--)
    lj_array_push(rev, lj_clone(arr->u.array.items[i - 1]));
  return rev;
}

static void check_case(const lj_value *tc, int reversed) {
  const char *id = rec_field(tc, "id");
  char label[256];
  snprintf(label, sizeof label, "%s%s", id, reversed ? " (reversed)" : "");

  lj_value *in = rec_obj();
  rec_set(in, "requirement", lj_clone(lj_get(tc, "requirement")));
  rec_set(in, "policy", lj_clone(lj_get(tc, "policy")));
  rec_set(in, "claims",
          reversed ? reverse_array(lj_get(tc, "claims"))
                   : lj_clone(lj_get(tc, "claims")));

  lj_value *got = call_op(0, "resolve_select", in, "ok", label);
  const lj_value *exp = lj_get(tc, "expected");
  check(got != NULL, label, "got response");
  if (!got)
    return;

  check(lj_equal(lj_get(got, "status"), lj_get(exp, "status")), label,
        "status mismatch");
  check(lj_equal(lj_get(got, "chosen"), lj_get(exp, "chosen")), label,
        "chosen mismatch");
  check(lj_equal(lj_get(got, "rule"), lj_get(exp, "rule")), label,
        "rule mismatch");
  check(lj_equal(lj_get(got, "effects"), lj_get(exp, "effects")), label,
        "effects mismatch");

  const lj_value *exp_binding = lj_get(exp, "binding");
  if (exp_binding)
    check(lj_equal(lj_get(got, "binding"), exp_binding), label,
          "binding mismatch");

  const lj_value *exp_excluded = lj_get(exp, "excluded");
  if (exp_excluded) {
    check(lj_equal(lj_get(got, "excluded"), exp_excluded), label,
          "excluded mismatch");
  } else {
    lj_value *empty = rec_obj();
    check(lj_equal(lj_get(got, "excluded"), empty), label,
          "expected empty excluded");
    lj_free(empty);
  }
  lj_free(got);
}

#if !defined(_WIN32) && !defined(EXT_LEDGER_PORTABLE)
static void write_exec(const char *path) {
  FILE *f = fopen(path, "wb");
  if (!f)
    return;
  fputs("#!/bin/sh\nexit 0\n", f);
  fclose(f);
  chmod(path, 0755);
}

static void store_workflow(void) {
  /* Namespace rules */
  lj_value *in = rec_obj();
  rec_set(in, "adapter", rec_str("java"));
  lj_value *ns = call_op(0, "claims_namespace", in, "ok", "claims_namespace");
  check(ns && !strcmp(rec_field(ns, "namespace"), "ext.capability.java"),
        "workflow", "plain capability namespace");
  lj_free(ns);

  in = rec_obj();
  rec_set(in, "adapter", rec_str("my_java"));
  ns = call_op(0, "claims_namespace", in, "ok", "claims_namespace hashed");
  check(ns && !strncmp(rec_field(ns, "namespace"), "ext.capability.x-", 17) &&
            strlen(rec_field(ns, "namespace")) == 15 + 2 + 32,
        "workflow", "hashed capability namespace");
  lj_free(ns);

  /* Open memory store */
  const char *cfg = "{\"object\":\"store\",\"backend\":\"memory\"}";
  uint64_t store = 0;
  check(ext_ledger_open(cfg, strlen(cfg), &store) == 0 && store != 0,
        "workflow", "open memory store");
  if (!store)
    return;

  /* Create synthetic tool tree on disk for live verification */
  char *root = temp_path("resolve");
  check(root != NULL && mkdir(root, 0755) == 0, "workflow", "mkdir temp root");
  if (!root) {
    ext_ledger_close(store);
    return;
  }
  char jdk_root[512], jdk_home[512], jdk_bin[512], java_p[512], javac_p[512];
  char xcode_dev[512], xcode_usr[512], xcode_bin[512], xcodebuild_p[512];
  char ndk27[512], ndk28[512];
  snprintf(jdk_root, sizeof jdk_root, "%s/openjdk17", root);
  snprintf(jdk_home, sizeof jdk_home, "%s/openjdk17/Home", root);
  snprintf(jdk_bin, sizeof jdk_bin, "%s/openjdk17/bin", root);
  snprintf(java_p, sizeof java_p, "%s/openjdk17/bin/java", root);
  snprintf(javac_p, sizeof javac_p, "%s/openjdk17/bin/javac", root);
  mkdir(jdk_root, 0755);
  mkdir(jdk_home, 0755);
  mkdir(jdk_bin, 0755);
  write_exec(java_p);
  write_exec(javac_p);

  snprintf(xcode_dev, sizeof xcode_dev, "%s/Xcode", root);
  snprintf(xcode_usr, sizeof xcode_usr, "%s/Xcode/usr", root);
  snprintf(xcode_bin, sizeof xcode_bin, "%s/Xcode/usr/bin", root);
  snprintf(xcodebuild_p, sizeof xcodebuild_p, "%s/Xcode/usr/bin/xcodebuild", root);
  mkdir(xcode_dev, 0755);
  mkdir(xcode_usr, 0755);
  mkdir(xcode_bin, 0755);
  write_exec(xcodebuild_p);

  snprintf(ndk27, sizeof ndk27, "%s/ndk-27.2.12479018", root);
  snprintf(ndk28, sizeof ndk28, "%s/ndk-28.0.13004108", root);
  mkdir(ndk27, 0755);
  mkdir(ndk28, 0755);

  /* Record inventory for homebrew, xcode, android */
  char buf[4096];
  snprintf(buf, sizeof buf,
           "{\"installer\":\"homebrew\",\"run\":{\"status\":\"ok\",\"at\":\"2026-12-21T00:00:00Z\"},"
           "\"report\":{\"version\":1,\"scopes\":[{\"id\":\"prefix\",\"kind\":\"system\","
           "\"location\":\"%s\",\"coverage\":{\"state\":\"complete\"},\"observed_at\":\"2026-12-21T00:00:00Z\"}],"
           "\"installations\":[{\"id\":\"formula/openjdk@17\",\"scope\":\"prefix\",\"kind\":\"formula\","
           "\"package\":\"openjdk@17\",\"version\":\"17.0.13\",\"programs\":[\"%s\",\"%s\"],"
           "\"attributes\":{\"linked\":false,\"root\":\"%s\"}}],\"instances\":[]}}",
           root, java_p, javac_p, jdk_root);
  lj_free(call_op(store, "inventory_record", lj_parse(buf, strlen(buf), NULL),
                  "ok", "record homebrew inventory"));

  snprintf(buf, sizeof buf,
           "{\"installer\":\"xcode\",\"run\":{\"status\":\"ok\",\"at\":\"2026-12-21T00:00:00Z\"},"
           "\"report\":{\"version\":1,\"scopes\":[{\"id\":\"apps\",\"kind\":\"system\","
           "\"location\":\"%s\",\"coverage\":{\"state\":\"complete\"},\"observed_at\":\"2026-12-21T00:00:00Z\"}],"
           "\"installations\":[{\"id\":\"xcode/16.2\",\"scope\":\"apps\",\"kind\":\"runtime\","
           "\"package\":\"Xcode\",\"version\":\"16.2\",\"programs\":[\"%s\"],"
           "\"attributes\":{\"root\":\"%s\"}}],\"instances\":[]}}",
           root, xcodebuild_p, xcode_dev);
  lj_free(call_op(store, "inventory_record", lj_parse(buf, strlen(buf), NULL),
                  "ok", "record xcode inventory"));

  snprintf(buf, sizeof buf,
           "{\"installer\":\"android\",\"run\":{\"status\":\"ok\",\"at\":\"2026-12-21T00:00:00Z\"},"
           "\"report\":{\"version\":1,\"scopes\":[{\"id\":\"sdk\",\"kind\":\"user\","
           "\"location\":\"%s\",\"coverage\":{\"state\":\"complete\"},\"observed_at\":\"2026-12-21T00:00:00Z\"}],"
           "\"installations\":["
           "{\"id\":\"ndk;27.2.12479018\",\"scope\":\"sdk\",\"kind\":\"platform\",\"package\":\"ndk\",\"version\":\"27.2.12479018\",\"attributes\":{\"root\":\"%s\"}},"
           "{\"id\":\"ndk;28.0.13004108\",\"scope\":\"sdk\",\"kind\":\"platform\",\"package\":\"ndk\",\"version\":\"28.0.13004108\",\"attributes\":{\"root\":\"%s\"}}"
           "],\"instances\":[]}}",
           root, ndk27, ndk28);
  lj_free(call_op(store, "inventory_record", lj_parse(buf, strlen(buf), NULL),
                  "ok", "record android inventory"));

  /* Read resolve_inventory to get installation vertex IDs */
  lj_value *inv = call_op(store, "resolve_inventory", rec_obj(), "ok",
                          "resolve_inventory");
  check(inv && lj_get(inv, "installations")->u.array.len == 4, "workflow",
        "4 installations in resolve_inventory");
  char id_jdk[65] = "", id_xcode[65] = "", id_ndk27[65] = "",
       id_ndk28[65] = "";
  if (inv) {
    lj_value *items = lj_get(inv, "installations");
    for (size_t i = 0; i < items->u.array.len; i++) {
      lj_value *it = items->u.array.items[i];
      if (!strcmp(rec_field(it, "id"), "formula/openjdk@17"))
        snprintf(id_jdk, sizeof id_jdk, "%s", rec_field(it, "vertex_id"));
      if (!strcmp(rec_field(it, "id"), "xcode/16.2"))
        snprintf(id_xcode, sizeof id_xcode, "%s", rec_field(it, "vertex_id"));
      if (!strcmp(rec_field(it, "id"), "ndk;27.2.12479018"))
        snprintf(id_ndk27, sizeof id_ndk27, "%s", rec_field(it, "vertex_id"));
      if (!strcmp(rec_field(it, "id"), "ndk;28.0.13004108"))
        snprintf(id_ndk28, sizeof id_ndk28, "%s", rec_field(it, "vertex_id"));
    }
  }
  lj_free(inv);
  check(*id_jdk && *id_xcode && *id_ndk27 && *id_ndk28, "workflow",
        "found all 4 vertex ids");

  /* Record claims with {root} template expansion */
  snprintf(buf, sizeof buf,
           "{\"adapter\":\"java\",\"run\":{\"status\":\"ok\",\"at\":\"2026-12-21T00:01:00Z\"},"
           "\"report\":{\"version\":1,\"coverage\":{\"state\":\"complete\"},\"observed_at\":\"2026-12-21T00:01:00Z\","
           "\"claims\":[{\"id\":\"openjdk17\",\"installation\":\"%s\",\"capability\":\"jdk\",\"version\":\"17.0.13\","
           "\"binding\":{\"env\":{\"JAVA_HOME\":\"{root}/Home\"},\"path\":[\"{root}/bin\"],"
           "\"programs\":{\"java\":\"{root}/bin/java\",\"javac\":\"{root}/bin/javac\"}}}]}}",
           id_jdk);
  lj_free(call_op(store, "claims_record", lj_parse(buf, strlen(buf), NULL),
                  "ok", "record java claims"));

  snprintf(buf, sizeof buf,
           "{\"adapter\":\"xcode\",\"run\":{\"status\":\"ok\",\"at\":\"2026-12-21T00:01:00Z\"},"
           "\"report\":{\"version\":1,\"coverage\":{\"state\":\"complete\"},\"observed_at\":\"2026-12-21T00:01:00Z\","
           "\"claims\":[{\"id\":\"xcode-16\",\"installation\":\"%s\",\"capability\":\"xcode\",\"version\":\"16.2\","
           "\"binding\":{\"env\":{\"DEVELOPER_DIR\":\"{root}\"},\"path\":[],"
           "\"programs\":{\"xcodebuild\":\"{root}/usr/bin/xcodebuild\"}}}]}}",
           id_xcode);
  lj_free(call_op(store, "claims_record", lj_parse(buf, strlen(buf), NULL),
                  "ok", "record xcode claims"));

  snprintf(buf, sizeof buf,
           "{\"adapter\":\"android\",\"run\":{\"status\":\"ok\",\"at\":\"2026-12-21T00:01:00Z\"},"
           "\"report\":{\"version\":1,\"coverage\":{\"state\":\"complete\"},\"observed_at\":\"2026-12-21T00:01:00Z\","
           "\"claims\":["
           "{\"id\":\"ndk-27\",\"installation\":\"%s\",\"capability\":\"android-ndk\",\"version\":\"27.2.12479018\","
           "\"binding\":{\"env\":{\"ANDROID_NDK_ROOT\":\"{root}\"},\"path\":[],\"programs\":{}}},"
           "{\"id\":\"ndk-28\",\"installation\":\"%s\",\"capability\":\"android-ndk\",\"version\":\"28.0.13004108\","
           "\"binding\":{\"env\":{\"ANDROID_NDK_ROOT\":\"{root}\"},\"path\":[],\"programs\":{}}}"
           "]}}",
           id_ndk27, id_ndk28);
  lj_free(call_op(store, "claims_record", lj_parse(buf, strlen(buf), NULL),
                  "ok", "record android claims"));

  /* Verify claims_view */
  in = rec_obj();
  rec_set(in, "adapter", rec_str("java"));
  lj_value *cv = call_op(store, "claims_view", in, "ok", "claims_view java");
  check(cv && lj_get(cv, "scanned")->u.boolean &&
            lj_get(cv, "claims")->u.array.len == 1,
        "workflow", "claims_view sees java claim");
  lj_free(cv);

  /* Check store cursor before resolve to prove resolve is read-only */
  lj_value *chg_in = rec_obj();
  rec_set(chg_in, "limit", rec_num(100));
  lj_value *changes_before = call_op(store, "changes", chg_in, "ok",
                                     "changes before resolve");

  /* Case 1: keg-only JDK >= 17 */
  const char *q1 = "{\"requirement\":{\"capability\":\"jdk\",\"constraint\":\">=17\"}}";
  lj_value *r1 = call_op(store, "resolve", lj_parse(q1, strlen(q1), NULL), "ok",
                         "resolve jdk>=17");
  check(r1 && !strcmp(rec_field(r1, "status"), "resolved") &&
            !strcmp(rec_field(r1, "chosen"), "java:openjdk17") &&
            !strcmp(rec_field(lj_get(lj_get(r1, "binding"), "env"), "JAVA_HOME"),
                    jdk_home),
        "workflow", "keg-only jdk resolved with expanded JAVA_HOME");
  lj_free(r1);

  /* Case 2: xcode with xcodebuild */
  const char *q2 = "{\"requirement\":{\"capability\":\"xcode\",\"constraint\":\">=16.2\",\"programs\":[\"xcodebuild\"]}}";
  lj_value *r2 = call_op(store, "resolve", lj_parse(q2, strlen(q2), NULL), "ok",
                         "resolve xcode");
  check(r2 && !strcmp(rec_field(r2, "status"), "resolved") &&
            !strcmp(rec_field(lj_get(lj_get(r2, "binding"), "env"),
                              "DEVELOPER_DIR"),
                    xcode_dev),
        "workflow", "xcode resolved with expanded DEVELOPER_DIR");
  lj_free(r2);

  /* Case 3: exact NDK 27.2.12479018 beside 28 */
  const char *q3 = "{\"requirement\":{\"capability\":\"android-ndk\",\"constraint\":\"=27.2.12479018\"}}";
  lj_value *r3 = call_op(store, "resolve", lj_parse(q3, strlen(q3), NULL), "ok",
                         "resolve exact ndk");
  check(r3 && !strcmp(rec_field(r3, "status"), "resolved") &&
            !strcmp(rec_field(r3, "chosen"), "android:ndk-27") &&
            !strcmp(rec_field(lj_get(lj_get(r3, "binding"), "env"),
                              "ANDROID_NDK_ROOT"),
                    ndk27),
        "workflow", "exact ndk 27.2.12479018 resolved");
  lj_free(r3);

  /* Case 4: remove javac on disk -> live verification rejects claim without deleting it */
  unlink(javac_p);
  lj_value *r4 = call_op(store, "resolve", lj_parse(q1, strlen(q1), NULL), "ok",
                         "resolve after javac removed");
  check(r4 && !strcmp(rec_field(r4, "status"), "unsatisfied") &&
            !strcmp(rec_field(lj_get(r4, "excluded"), "java:openjdk17"),
                    "path-missing"),
        "workflow", "live path check catches deleted program");
  lj_free(r4);

  /* Claim is still retained in ledger, and store had zero writes from resolve */
  chg_in = rec_obj();
  rec_set(chg_in, "limit", rec_num(100));
  lj_value *changes_after = call_op(store, "changes", chg_in, "ok",
                                    "changes after resolve");
  check(lj_equal(changes_before, changes_after), "workflow",
        "resolve performs zero store writes");
  lj_free(changes_before);
  lj_free(changes_after);

  /* Case 5: failed claims run keeps previous claims */
  const char *fail_run =
      "{\"adapter\":\"java\",\"report\":null,\"run\":{\"status\":\"failed\",\"code\":\"timeout\",\"at\":\"2026-12-21T00:02:00Z\"}}";
  lj_free(call_op(store, "claims_record",
                  lj_parse(fail_run, strlen(fail_run), NULL), "ok",
                  "failed claims run"));
  in = rec_obj();
  rec_set(in, "adapter", rec_str("java"));
  cv = call_op(store, "claims_view", in, "ok", "claims_view after failure");
  check(cv && lj_get(cv, "claims")->u.array.len == 1 &&
            !strcmp(rec_field(lj_get(cv, "last_run"), "code"), "timeout"),
        "workflow", "failed claims run retains claims");
  lj_free(cv);

  /* Clean up temp files */
  unlink(java_p);
  unlink(xcodebuild_p);
  rmdir(jdk_bin);
  rmdir(jdk_home);
  rmdir(jdk_root);
  rmdir(xcode_bin);
  rmdir(xcode_usr);
  rmdir(xcode_dev);
  rmdir(ndk27);
  rmdir(ndk28);
  rmdir(root);
  free(root);
  ext_ledger_close(store);
}

static void run_range_and_prerelease_tests(void) {
  /* Pure resolve_select tests for extended ranges (>=, <, ^, ~) and SemVer prereleases. */
  const char *claims =
      "["
      "{\"id\":\"c17\",\"installation\":\"i17\",\"installer\":\"homebrew\",\"scope_kind\":\"system\",\"capability\":\"jdk\",\"version\":\"17.0.13\",\"coverage\":\"complete\",\"installation_present\":true,\"paths_valid\":true,\"binding\":{},\"linked\":false},"
      "{\"id\":\"c21\",\"installation\":\"i21\",\"installer\":\"homebrew\",\"scope_kind\":\"system\",\"capability\":\"jdk\",\"version\":\"21.0.4\",\"coverage\":\"complete\",\"installation_present\":true,\"paths_valid\":true,\"binding\":{},\"linked\":false},"
      "{\"id\":\"c22a2\",\"installation\":\"i22a2\",\"installer\":\"homebrew\",\"scope_kind\":\"system\",\"capability\":\"jdk\",\"version\":\"22.0.0-alpha.2\",\"coverage\":\"complete\",\"installation_present\":true,\"paths_valid\":true,\"binding\":{},\"linked\":false},"
      "{\"id\":\"c22a10\",\"installation\":\"i22a10\",\"installer\":\"homebrew\",\"scope_kind\":\"system\",\"capability\":\"jdk\",\"version\":\"22.0.0-alpha.10\",\"coverage\":\"complete\",\"installation_present\":true,\"paths_valid\":true,\"binding\":{},\"linked\":false},"
      "{\"id\":\"c22rc1\",\"installation\":\"i22rc1\",\"installer\":\"homebrew\",\"scope_kind\":\"system\",\"capability\":\"jdk\",\"version\":\"22.0.0-rc.1\",\"coverage\":\"complete\",\"installation_present\":true,\"paths_valid\":true,\"binding\":{},\"linked\":false}"
      "]";
  char buf[4096];

  /* >=17 excludes prereleases (picks 21.0.4, NOT 22.0.0-rc.1). */
  snprintf(buf, sizeof buf,
           "{\"requirement\":{\"capability\":\"jdk\",\"constraint\":\">=17\"},\"claims\":%s}",
           claims);
  lj_value *r = call_op(0, "resolve_select", lj_parse(buf, strlen(buf), NULL), "ok", "ge-excludes-pre");
  check(r && !strcmp(rec_field(r, "chosen"), "c21"), "range", ">=17 excludes prereleases");
  lj_free(r);

  /* >=17,<21 picks 17.0.13. */
  snprintf(buf, sizeof buf,
           "{\"requirement\":{\"capability\":\"jdk\",\"constraint\":\">=17,<21\"},\"claims\":%s}",
           claims);
  r = call_op(0, "resolve_select", lj_parse(buf, strlen(buf), NULL), "ok", "bounded-range");
  check(r && !strcmp(rec_field(r, "chosen"), "c17"), "range", ">=17,<21 picks 17.0.13");
  lj_free(r);

  /* ^17.0.0 matches 17.0.13 and excludes 21.0.4. */
  snprintf(buf, sizeof buf,
           "{\"requirement\":{\"capability\":\"jdk\",\"constraint\":\"^17.0.0\"},\"claims\":%s}",
           claims);
  r = call_op(0, "resolve_select", lj_parse(buf, strlen(buf), NULL), "ok", "caret-range");
  check(r && !strcmp(rec_field(r, "chosen"), "c17"), "range", "^17.0.0 picks 17.0.13");
  lj_free(r);

  /* ~21.0.1 matches 21.0.4 and excludes 17.0.13. */
  snprintf(buf, sizeof buf,
           "{\"requirement\":{\"capability\":\"jdk\",\"constraint\":\"~21.0.1\"},\"claims\":%s}",
           claims);
  r = call_op(0, "resolve_select", lj_parse(buf, strlen(buf), NULL), "ok", "tilde-range");
  check(r && !strcmp(rec_field(r, "chosen"), "c21"), "range", "~21.0.1 picks 21.0.4");
  lj_free(r);

  /* Explicit prerelease constraint >=22.0.0-alpha.1 picks highest prerelease (22.0.0-rc.1 > alpha.10 > alpha.2). */
  snprintf(buf, sizeof buf,
           "{\"requirement\":{\"capability\":\"jdk\",\"constraint\":\">=22.0.0-alpha.1\"},\"claims\":%s}",
           claims);
  r = call_op(0, "resolve_select", lj_parse(buf, strlen(buf), NULL), "ok", "prerelease-range");
  check(r && !strcmp(rec_field(r, "chosen"), "c22rc1"), "range", ">=22.0.0-alpha.1 picks 22.0.0-rc.1");
  lj_free(r);

  /* Bounded prerelease range >=22.0.0-alpha.1,<22.0.0-rc.1 picks alpha.10 over alpha.2 (numeric compare). */
  snprintf(buf, sizeof buf,
           "{\"requirement\":{\"capability\":\"jdk\",\"constraint\":\">=22.0.0-alpha.1,<22.0.0-rc.1\"},\"claims\":%s}",
           claims);
  r = call_op(0, "resolve_select", lj_parse(buf, strlen(buf), NULL), "ok", "prerelease-numeric");
  check(r && !strcmp(rec_field(r, "chosen"), "c22a10"), "range", "alpha.10 > alpha.2");
  lj_free(r);
}
#endif

int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
  FILE *file = fopen(argv[1], "rb");
  if (!file)
    return 2;
  fseek(file, 0, SEEK_END);
  long size = ftell(file);
  rewind(file);
  char *data = malloc((size_t)size);
  if (!data) {
    fclose(file);
    return 2;
  }
  if (fread(data, 1, (size_t)size, file) != (size_t)size) {
    free(data);
    fclose(file);
    return 2;
  }
  fclose(file);
  lj_value *fixtures = lj_parse(data, (size_t)size, NULL);
  free(data);
  if (!fixtures)
    return 2;

  lj_value *cases = lj_get(fixtures, "cases");
  check(cases && cases->type == LJ_ARRAY && cases->u.array.len > 0, "fixtures",
        "loaded cases");
  for (size_t i = 0; cases && i < cases->u.array.len; i++) {
    check_case(cases->u.array.items[i], 0);
    check_case(cases->u.array.items[i], 1);
  }

#if !defined(_WIN32) && !defined(EXT_LEDGER_PORTABLE)
  store_workflow();
  run_range_and_prerelease_tests();
#endif

  lj_free(fixtures);
  if (failures) {
    fprintf(stderr, "%d failure(s)\n", failures);
    return 1;
  }
  printf("resolve fixtures and workflow passed\n");
  return 0;
}

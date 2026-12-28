/* ext.govern: binding and rule validation against the fixtures, then binding,
 * rules and drift over a memory store. */
#include "ext_ledger.h"
#include "json.h"
#include "recorder.h"
#include "testutil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32) && !defined(EXT_LEDGER_PORTABLE)
#include <sys/stat.h>
#endif

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (!(cond)) {                                                             \
      fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
      exit(1);                                                                 \
    }                                                                          \
  } while (0)

static char *call_json(uint64_t h, const char *op, const char *in, int expect_rc) {
  char *out = NULL;
  size_t len = 0;
  int rc = ext_ledger_call(h, op, in, strlen(in), &out, &len);
  if (rc != expect_rc) {
    fprintf(stderr, "%s %s: got rc=%d (%s), want %d (%s)\n", op, in, rc,
            ext_ledger_code_name(rc), expect_rc, ext_ledger_code_name(expect_rc));
    exit(1);
  }
  return out;
}

static void call_ok(uint64_t h, const char *op, const char *in) {
  ext_ledger_free(call_json(h, op, in, EXT_LEDGER_OK));
}

static lj_value *call_value(uint64_t h, const char *op, const char *in) {
  char *out = call_json(h, op, in, EXT_LEDGER_OK);
  lj_value *v = lj_parse(out, strlen(out), NULL);
  ext_ledger_free(out);
  CHECK(v);
  return v;
}

static void validate_cases(const lj_value *root, const char *list, const char *field,
                           const char *op) {
  const lj_value *cases = lj_get(root, list);
  CHECK(cases && cases->type == LJ_ARRAY && cases->u.array.len > 0);
  for (size_t i = 0; i < cases->u.array.len; i++) {
    const lj_value *tc = cases->u.array.items[i];
    int want = lj_get(tc, "valid")->u.boolean;
    lj_buf b = {0};
    lj_buf_puts(&b, "{\"");
    lj_buf_puts(&b, field);
    lj_buf_puts(&b, "\":");
    lj_write(&b, lj_get(tc, field));
    lj_buf_putc(&b, '}');
    char *in = lj_buf_take(&b, NULL);
    char *out = NULL;
    size_t len = 0;
    int rc = ext_ledger_call(0, op, in, strlen(in), &out, &len);
    if (rc != (want ? EXT_LEDGER_OK : EXT_LEDGER_INVALID)) {
      fprintf(stderr, "%s case %s: got %s\n", list, rec_field(tc, "name"),
              ext_ledger_code_name(rc));
      exit(1);
    }
    ext_ledger_free(out);
    free(in);
  }
}

/* Records homebrew's inventory: openjdk@17 at version, or nothing if version is NULL. */
static void homebrew(uint64_t store, const char *version, const char *root) {
  char buf[2048];
  char inst[1024] = "";
  if (version)
    snprintf(inst, sizeof inst,
             "{\"id\":\"openjdk@17\",\"scope\":\"system\",\"kind\":\"runtime\","
             "\"package\":\"openjdk@17\",\"version\":\"%s\"%s%s%s}",
             version, root ? ",\"attributes\":{\"root\":\"" : "", root ? root : "",
             root ? "\"}" : "");
  snprintf(buf, sizeof buf,
           "{\"installer\":\"homebrew\",\"report\":{\"version\":1,\"all_scopes\":true,"
           "\"scopes\":[{\"id\":\"system\",\"kind\":\"system\",\"location\":\"/opt/homebrew\","
           "\"coverage\":{\"state\":\"complete\"},\"observed_at\":\"2026-12-23T12:01:00Z\"}],"
           "\"installations\":[%s],\"instances\":[]},"
           "\"run\":{\"status\":\"ok\",\"at\":\"2026-12-23T12:01:00Z\"}}",
           inst);
  call_ok(store, "inventory_record", buf);
}

static void bind_to(uint64_t store, const char *consumer, const char *claim, const char *installation,
                    const char *version, int pinned, const char *constraint, int expect_rc) {
  char buf[1024], c[300] = "";
  if (constraint)
    snprintf(c, sizeof c, "\"constraint\":\"%s\",", constraint);
  snprintf(buf, sizeof buf,
           "{\"binding\":{\"consumer\":\"%s\",\"capability\":\"jdk\",%s"
           "\"claim_id\":\"%s\",\"installation\":\"%s\",\"installer\":\"homebrew\","
           "\"version\":\"%s\",\"pinned\":%s,\"bound_at\":\"2026-12-23T12:00:00Z\"}}",
           consumer, c, claim, installation, version, pinned ? "true" : "false");
  ext_ledger_free(call_json(store, "govern_bind", buf, expect_rc));
}

/* The drift item for consumer, from a fresh govern_drift; the report goes to *report. */
static const lj_value *drift_item(uint64_t store, const char *consumer, lj_value **report) {
  *report = call_value(store, "govern_drift", "{}");
  const lj_value *items = lj_get(*report, "items");
  for (size_t i = 0; items && i < items->u.array.len; i++)
    if (!strcmp(rec_field(items->u.array.items[i], "consumer"), consumer))
      return items->u.array.items[i];
  fprintf(stderr, "no drift item for %s\n", consumer);
  exit(1);
}

static void expect_drift(uint64_t store, const char *consumer, const char *status,
                         const char *reason, const char *paths) {
  lj_value *report = NULL;
  const lj_value *item = drift_item(store, consumer, &report);
  if (strcmp(rec_field(item, "status"), status) || strcmp(rec_field(item, "reason"), reason) ||
      (paths && strcmp(rec_field(item, "paths"), paths))) {
    lj_buf b = {0};
    lj_write(&b, item);
    char *text = lj_buf_take(&b, NULL);
    fprintf(stderr, "%s: want status=%s reason=%s paths=%s, got %s\n", consumer, status, reason,
            paths ? paths : "(any)", text);
    exit(1);
  }
  lj_free(report);
}

static double number(const lj_value *v, const char *key) {
  const lj_value *n = lj_get(v, key);
  CHECK(n && n->type == LJ_NUMBER);
  return n->u.number;
}

/* A store whose ext.govern was registered at version 1 keeps its bindings. */
static void schema_upgrade(void) {
  const char *cfg = "{\"object\":\"store\",\"backend\":\"memory\"}";
  uint64_t store = 0;
  CHECK(ext_ledger_open(cfg, strlen(cfg), &store) == EXT_LEDGER_OK);
  call_ok(store, "register",
          "{\"schema\":{\"namespace\":\"ext.govern\",\"version\":\"1\","
          "\"kinds\":[\"ext.govern/binding\"],\"relationships\":[]}}");
  bind_to(store, "repo/old", "java:openjdk17", "openjdk@17", "17.0.13", 1, NULL, EXT_LEDGER_OK);
  lj_value *ns = call_value(0, "govern_namespace", "{}");
  CHECK(!strcmp(rec_field(lj_get(ns, "schema"), "version"), "2"));
  lj_free(ns);
  /* The upgraded store takes rules, which version 1 had no kind for. */
  call_ok(store, "govern_rule_set",
          "{\"rule\":{\"consumer\":\"*\",\"capability\":\"jdk\",\"require_pin\":true,"
          "\"set_at\":\"2026-12-28T12:00:00Z\"}}");
  lj_value *list = call_value(store, "govern_bindings", "{}");
  const lj_value *bindings = lj_get(list, "bindings");
  CHECK(bindings && bindings->u.array.len == 1 &&
        !strcmp(rec_field(bindings->u.array.items[0], "consumer"), "repo/old"));
  lj_free(list);
  CHECK(ext_ledger_close(store) == EXT_LEDGER_OK);
}

/* Pins, constraints and rules, against inventory only (no claims recorded, so
 * the live path check has nothing to compare and reports "unchecked"). */
static void pins_and_rules(void) {
  const char *cfg = "{\"object\":\"store\",\"backend\":\"memory\"}";
  uint64_t store = 0;
  CHECK(ext_ledger_open(cfg, strlen(cfg), &store) == EXT_LEDGER_OK);

  bind_to(store, "repo/pinned", "java:openjdk17", "openjdk@17", "17.0.13", 1, ">=17,<22", EXT_LEDGER_OK);
  bind_to(store, "repo/loose", "java:openjdk17", "openjdk@17", "17.0.13", 0, ">=17,<18", EXT_LEDGER_OK);

  /* Before homebrew is scanned: unscanned, which is not drift. */
  expect_drift(store, "repo/pinned", "unscanned", "installer-not-scanned", "unchecked");
  lj_value *report = call_value(store, "govern_drift", "{}");
  CHECK(!strcmp(rec_field(report, "status"), "ok") && number(report, "unscanned") == 2);
  lj_free(report);

  homebrew(store, "17.0.13", NULL);
  expect_drift(store, "repo/pinned", "ok", "", "unchecked");
  expect_drift(store, "repo/loose", "ok", "", "unchecked");

  /* An update inside the loose binding's constraint: the pin is broken, the loose one followed. */
  homebrew(store, "17.0.14", NULL);
  expect_drift(store, "repo/pinned", "drifted", "version-changed", NULL);
  expect_drift(store, "repo/loose", "updated", "version-changed", NULL);
  report = call_value(store, "govern_drift", "{\"consumer\":\"repo/loose\"}");
  CHECK(!strcmp(rec_field(report, "status"), "ok") && number(report, "updated") == 1 &&
        number(report, "total") == 1);
  lj_free(report);

  /* A rule for everyone that requires a pin: an unpinned bind is refused, and the
   * recorded loose binding now drifts. A pinned bind is still allowed. */
  call_ok(store, "govern_rule_set",
          "{\"rule\":{\"consumer\":\"*\",\"capability\":\"jdk\",\"require_pin\":true,"
          "\"set_at\":\"2026-12-28T12:00:00Z\"}}");
  bind_to(store, "repo/new", "java:openjdk17", "openjdk@17", "17.0.14", 0, NULL, EXT_LEDGER_DENIED);
  bind_to(store, "repo/new", "java:openjdk17", "openjdk@17", "17.0.14", 1, NULL, EXT_LEDGER_OK);
  expect_drift(store, "repo/loose", "drifted", "pin-required", NULL);
  expect_drift(store, "repo/new", "ok", "", NULL);
  report = NULL;
  const lj_value *item = drift_item(store, "repo/loose", &report);
  const lj_value *violations = lj_get(item, "violations");
  CHECK(violations && violations->u.array.len == 1 &&
        !strcmp(rec_field(violations->u.array.items[0], "consumer"), "*"));
  lj_free(report);

  /* The rules that apply to a consumer and capability include the "*" rule. */
  lj_value *rules = call_value(store, "govern_rules",
                               "{\"consumer\":\"repo/other\",\"capability\":\"jdk\"}");
  CHECK(lj_get(rules, "rules")->u.array.len == 1);
  lj_free(rules);
  rules = call_value(store, "govern_rules", "{\"capability\":\"xcode\"}");
  CHECK(lj_get(rules, "rules")->u.array.len == 0);
  lj_free(rules);

  /* A rule with a constraint for one consumer: its pinned binding at 17.0.14 breaks it. */
  call_ok(store, "govern_rule_set",
          "{\"rule\":{\"consumer\":\"repo/new\",\"capability\":\"jdk\",\"constraint\":\"<17.0.14\","
          "\"set_at\":\"2026-12-28T12:00:00Z\"}}");
  expect_drift(store, "repo/new", "drifted", "rule-constraint-violated", NULL);
  call_ok(store, "govern_rule_unset", "{\"consumer\":\"repo/new\",\"capability\":\"jdk\"}");
  call_ok(store, "govern_rule_unset", "{\"consumer\":\"*\",\"capability\":\"jdk\"}");
  expect_drift(store, "repo/loose", "updated", "version-changed", NULL);
  expect_drift(store, "repo/new", "ok", "", NULL);

  /* Out of the loose binding's own constraint. */
  homebrew(store, "18.0.1", NULL);
  expect_drift(store, "repo/loose", "drifted", "constraint-violated", NULL);

  /* Removed: missing, for every binding. */
  homebrew(store, NULL, NULL);
  expect_drift(store, "repo/pinned", "missing", "installation-removed", NULL);
  report = call_value(store, "govern_drift", "{}");
  CHECK(!strcmp(rec_field(report, "status"), "drifted") && number(report, "missing") == 3);
  lj_free(report);

  /* Unbind clears them. */
  call_ok(store, "govern_unbind", "{\"consumer\":\"repo/pinned\",\"capability\":\"jdk\"}");
  call_ok(store, "govern_unbind", "{\"consumer\":\"repo/loose\",\"capability\":\"jdk\"}");
  call_ok(store, "govern_unbind", "{\"consumer\":\"repo/new\",\"capability\":\"jdk\"}");
  char *after = call_json(store, "govern_bindings", "{}", EXT_LEDGER_OK);
  CHECK(strstr(after, "\"bindings\":[]"));
  ext_ledger_free(after);
  CHECK(ext_ledger_close(store) == EXT_LEDGER_OK);
}

#if !defined(_WIN32) && !defined(EXT_LEDGER_PORTABLE)
static void write_exec(const char *path) {
  FILE *f = fopen(path, "wb");
  CHECK(f);
  fputs("#!/bin/sh\nexit 0\n", f);
  fclose(f);
  chmod(path, 0755);
}

/* The claim a binding was made from is checked against the filesystem. */
static void live_paths(void) {
  char *root = temp_path("govern");
  char bin[1200], java[1300];
  CHECK(mkdir(root, 0755) == 0);
  snprintf(bin, sizeof bin, "%s/bin", root);
  CHECK(mkdir(bin, 0755) == 0);
  snprintf(java, sizeof java, "%s/java", bin);
  write_exec(java);

  const char *cfg = "{\"object\":\"store\",\"backend\":\"memory\"}";
  uint64_t store = 0;
  CHECK(ext_ledger_open(cfg, strlen(cfg), &store) == EXT_LEDGER_OK);
  homebrew(store, "17.0.13", root);

  lj_value *inv = call_value(store, "resolve_inventory", "{}");
  const lj_value *insts = lj_get(inv, "installations");
  CHECK(insts && insts->u.array.len == 1);
  char vertex[65];
  snprintf(vertex, sizeof vertex, "%s", rec_field(insts->u.array.items[0], "vertex_id"));
  lj_free(inv);

  char buf[2048];
  snprintf(buf, sizeof buf,
           "{\"adapter\":\"java\",\"run\":{\"status\":\"ok\",\"at\":\"2026-12-23T12:01:00Z\"},"
           "\"report\":{\"version\":1,\"coverage\":{\"state\":\"complete\"},"
           "\"observed_at\":\"2026-12-23T12:01:00Z\",\"claims\":[{\"id\":\"openjdk17\","
           "\"installation\":\"%s\",\"capability\":\"jdk\",\"version\":\"17.0.13\","
           "\"binding\":{\"env\":{\"JAVA_HOME\":\"{root}\"},\"path\":[\"{root}/bin\"],"
           "\"programs\":{\"java\":\"{root}/bin/java\"}}}]}}",
           vertex);
  call_ok(store, "claims_record", buf);

  bind_to(store, "repo/live", "java:openjdk17", vertex, "17.0.13", 1, NULL, EXT_LEDGER_OK);
  bind_to(store, "repo/stale", "java:openjdk11", vertex, "17.0.13", 1, NULL, EXT_LEDGER_OK);
  bind_to(store, "repo/other", "sdkman:openjdk17", vertex, "17.0.13", 1, NULL, EXT_LEDGER_OK);
  expect_drift(store, "repo/live", "ok", "", "ok");
  /* The java adapter recorded claims, but not this one. */
  expect_drift(store, "repo/stale", "drifted", "claim-missing", "unclaimed");
  /* sdkman recorded no claims at all: nothing to check against. */
  expect_drift(store, "repo/other", "ok", "", "unchecked");

  /* The program goes away while the inventory still lists the installation. */
  CHECK(remove(java) == 0);
  expect_drift(store, "repo/live", "drifted", "path-missing", "missing");

  CHECK(ext_ledger_close(store) == EXT_LEDGER_OK);
  rmdir(bin);
  rmdir(root);
  free(root);
}
#endif

int main(int argc, char **argv) {
  CHECK(argc == 2);
  size_t len = 0;
  char *raw = read_file(argv[1], &len);
  CHECK(raw);
  lj_value *root = lj_parse(raw, len, NULL);
  free(raw);
  CHECK(root);
  validate_cases(root, "bindings", "binding", "govern_validate_binding");
  validate_cases(root, "rules", "rule", "govern_validate_rule");
  lj_free(root);

  schema_upgrade();
  pins_and_rules();
#if !defined(_WIN32) && !defined(EXT_LEDGER_PORTABLE)
  live_paths();
#endif
  puts("govern ledger checks passed");
  return 0;
}

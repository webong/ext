#include "ext_ledger.h"
#include "json.h"
#include "testutil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    fprintf(stderr, "%s: got rc=%d (%s), want %d (%s)\n", op, rc,
            ext_ledger_code_name(rc), expect_rc, ext_ledger_code_name(expect_rc));
    exit(1);
  }
  return out;
}

int main(int argc, char **argv) {
  (void)argc;
  CHECK(argc == 2);
  size_t len = 0;
  char *raw = read_file(argv[1], &len);
  CHECK(raw);
  lj_value *root = lj_parse(raw, len, NULL);
  free(raw);
  CHECK(root);

  /* Validate binding fixtures on handle 0. */
  const lj_value *bindings = lj_get(root, "bindings");
  CHECK(bindings && bindings->type == LJ_ARRAY && bindings->u.array.len > 0);
  for (size_t i = 0; i < bindings->u.array.len; i++) {
    const lj_value *tc = bindings->u.array.items[i];
    int want = lj_get(tc, "valid")->u.boolean;
    lj_buf b = {0};
    lj_buf_puts(&b, "{\"binding\":");
    lj_write(&b, lj_get(tc, "binding"));
    lj_buf_putc(&b, '}');
    char *in = lj_buf_take(&b, NULL);
    char *out = call_json(0, "govern_validate_binding", in,
                          want ? EXT_LEDGER_OK : EXT_LEDGER_INVALID);
    ext_ledger_free(out);
    free(in);
  }

  /* Open memory store and test bind -> unscanned -> ok -> version drift -> missing -> unbind. */
  const char *open_cfg = "{\"object\":\"store\",\"backend\":\"memory\"}";
  uint64_t store = 0;
  CHECK(ext_ledger_open(open_cfg, strlen(open_cfg), &store) == EXT_LEDGER_OK);

  const char *bind_req =
      "{\"binding\":{\"consumer\":\"repo/app\",\"capability\":\"jdk\","
      "\"constraint\":\">=17,<22\",\"claim_id\":\"java:openjdk17\","
      "\"installation\":\"openjdk@17\",\"installer\":\"homebrew\","
      "\"version\":\"17.0.13\",\"pinned\":true,\"bound_at\":\"2026-12-23T12:00:00Z\"}}";
  ext_ledger_free(call_json(store, "govern_bind", bind_req, EXT_LEDGER_OK));

  /* Before homebrew is scanned -> unscanned. */
  char *d0 = call_json(store, "govern_drift", "{}", EXT_LEDGER_OK);
  CHECK(strstr(d0, "\"unscanned\":1") && strstr(d0, "\"installer-not-scanned\""));
  ext_ledger_free(d0);

  /* Record homebrew inventory with openjdk@17 at 17.0.13 -> ok (no drift). */
  const char *inv_ok =
      "{\"installer\":\"homebrew\",\"report\":{\"version\":1,\"all_scopes\":true,"
      "\"scopes\":[{\"id\":\"system\",\"kind\":\"system\",\"location\":\"/opt/homebrew\","
      "\"coverage\":{\"state\":\"complete\"},\"observed_at\":\"2026-12-23T12:01:00Z\"}],"
      "\"installations\":[{\"id\":\"openjdk@17\",\"scope\":\"system\",\"kind\":\"runtime\","
      "\"package\":\"openjdk@17\",\"version\":\"17.0.13\"}],"
      "\"instances\":[]},\"run\":{\"status\":\"ok\",\"at\":\"2026-12-23T12:01:00Z\"}}";
  ext_ledger_free(call_json(store, "inventory_record", inv_ok, EXT_LEDGER_OK));

  char *d1 = call_json(store, "govern_drift", "{}", EXT_LEDGER_OK);
  CHECK(strstr(d1, "\"status\":\"ok\"") && strstr(d1, "\"ok\":1") && strstr(d1, "\"drifted\":0"));
  ext_ledger_free(d1);

  /* Homebrew updates openjdk@17 to 17.0.14 -> version-changed drift! */
  const char *inv_drift =
      "{\"installer\":\"homebrew\",\"report\":{\"version\":1,\"all_scopes\":true,"
      "\"scopes\":[{\"id\":\"system\",\"kind\":\"system\",\"location\":\"/opt/homebrew\","
      "\"coverage\":{\"state\":\"complete\"},\"observed_at\":\"2026-12-23T12:02:00Z\"}],"
      "\"installations\":[{\"id\":\"openjdk@17\",\"scope\":\"system\",\"kind\":\"runtime\","
      "\"package\":\"openjdk@17\",\"version\":\"17.0.14\"}],"
      "\"instances\":[]},\"run\":{\"status\":\"ok\",\"at\":\"2026-12-23T12:02:00Z\"}}";
  ext_ledger_free(call_json(store, "inventory_record", inv_drift, EXT_LEDGER_OK));

  char *d2 = call_json(store, "govern_drift", "{}", EXT_LEDGER_OK);
  CHECK(strstr(d2, "\"status\":\"drifted\"") && strstr(d2, "\"drifted\":1") &&
        strstr(d2, "\"version-changed\"") && strstr(d2, "\"17.0.14\""));
  ext_ledger_free(d2);

  /* Homebrew removes openjdk@17 -> missing! */
  const char *inv_missing =
      "{\"installer\":\"homebrew\",\"report\":{\"version\":1,\"all_scopes\":true,"
      "\"scopes\":[{\"id\":\"system\",\"kind\":\"system\",\"location\":\"/opt/homebrew\","
      "\"coverage\":{\"state\":\"complete\"},\"observed_at\":\"2026-12-23T12:03:00Z\"}],"
      "\"installations\":[],\"instances\":[]},"
      "\"run\":{\"status\":\"ok\",\"at\":\"2026-12-23T12:03:00Z\"}}";
  ext_ledger_free(call_json(store, "inventory_record", inv_missing, EXT_LEDGER_OK));

  char *d3 = call_json(store, "govern_drift", "{}", EXT_LEDGER_OK);
  CHECK(strstr(d3, "\"status\":\"drifted\"") && strstr(d3, "\"missing\":1") &&
        strstr(d3, "\"installation-removed\""));
  ext_ledger_free(d3);

  /* Unbind clears it. */
  ext_ledger_free(call_json(store, "govern_unbind",
                            "{\"consumer\":\"repo/app\",\"capability\":\"jdk\"}", EXT_LEDGER_OK));
  char *b_after = call_json(store, "govern_bindings", "{}", EXT_LEDGER_OK);
  CHECK(strstr(b_after, "\"bindings\":[]"));
  ext_ledger_free(b_after);

  CHECK(ext_ledger_close(store) == EXT_LEDGER_OK);
  lj_free(root);
  puts("govern ledger checks passed");
  return 0;
}

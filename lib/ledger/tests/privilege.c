#include "ext_ledger.h"
#include "json.h"
#include "testutil.h"
#include <assert.h>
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

  /* Validate all intent fixtures via handle 0. */
  const lj_value *intents = lj_get(root, "intents");
  CHECK(intents && intents->type == LJ_ARRAY && intents->u.array.len > 0);
  for (size_t i = 0; i < intents->u.array.len; i++) {
    const lj_value *tc = intents->u.array.items[i];
    int want = lj_get(tc, "valid")->u.boolean;
    lj_buf b = {0};
    lj_buf_puts(&b, "{\"intent\":");
    lj_write(&b, lj_get(tc, "intent"));
    lj_buf_putc(&b, '}');
    char *in = lj_buf_take(&b, NULL);
    char *out = call_json(0, "privilege_validate_intent", in,
                          want ? EXT_LEDGER_OK : EXT_LEDGER_INVALID);
    ext_ledger_free(out);
    free(in);
  }

  /* Validate all outcome fixtures via handle 0. */
  const lj_value *outcomes = lj_get(root, "outcomes");
  CHECK(outcomes && outcomes->type == LJ_ARRAY && outcomes->u.array.len > 0);
  for (size_t i = 0; i < outcomes->u.array.len; i++) {
    const lj_value *tc = outcomes->u.array.items[i];
    int want = lj_get(tc, "valid")->u.boolean;
    lj_buf b = {0};
    lj_buf_puts(&b, "{\"outcome\":");
    lj_write(&b, lj_get(tc, "outcome"));
    lj_buf_putc(&b, '}');
    char *in = lj_buf_take(&b, NULL);
    char *out = call_json(0, "privilege_validate_outcome", in,
                          want ? EXT_LEDGER_OK : EXT_LEDGER_INVALID);
    ext_ledger_free(out);
    free(in);
  }

  /* Open an in-memory store and test the full intent -> outcome -> view lifecycle. */
  const char *open_cfg = "{\"object\":\"store\",\"backend\":\"memory\"}";
  uint64_t store = 0;
  CHECK(ext_ledger_open(open_cfg, strlen(open_cfg), &store) == EXT_LEDGER_OK);

  /* Outcome without a prior intent is rejected as not_found. */
  const char *orphan_outcome =
      "{\"outcome\":{\"intent_id\":\"call-missing\",\"exit_status\":0,"
      "\"duration_ms\":5,\"result_code\":\"ok\",\"time\":\"2026-12-23T12:00:01Z\"}}";
  ext_ledger_free(call_json(store, "privilege_record_outcome", orphan_outcome,
                            EXT_LEDGER_NOT_FOUND));

  /* Record intent before asking OS. */
  const char *intent1 =
      "{\"intent\":{\"id\":\"call-001\",\"package\":\"homebrew/brew\","
      "\"digest\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\","
      "\"operation\":\"install\","
      "\"arguments_digest\":\"abcdef0123456789abcdef0123456789abcdef0123456789abcdef0123456789\","
      "\"grant\":\"g1\",\"user\":\"alice\",\"product\":\"ext\","
      "\"time\":\"2026-12-23T12:00:00Z\"}}";
  ext_ledger_free(call_json(store, "privilege_record_intent", intent1, EXT_LEDGER_OK));

  /* Record declined OS prompt as outcome. */
  const char *outcome1 =
      "{\"outcome\":{\"intent_id\":\"call-001\",\"exit_status\":-1,"
      "\"duration_ms\":850,\"result_code\":\"declined\","
      "\"time\":\"2026-12-23T12:00:01Z\"}}";
  ext_ledger_free(call_json(store, "privilege_record_outcome", outcome1, EXT_LEDGER_OK));

  /* Record a second intent with no outcome yet (e.g. crashed mid-call). */
  const char *intent2 =
      "{\"intent\":{\"id\":\"call-002\",\"package\":\"xcode/clt\","
      "\"digest\":\"1111111111111111111111111111111111111111111111111111111111111111\","
      "\"operation\":\"install\","
      "\"arguments_digest\":\"2222222222222222222222222222222222222222222222222222222222222222\","
      "\"grant\":\"g2\",\"user\":\"alice\",\"product\":\"ctx\","
      "\"time\":\"2026-12-23T12:05:00Z\"}}";
  ext_ledger_free(call_json(store, "privilege_record_intent", intent2, EXT_LEDGER_OK));

  /* View all records and filtered by package. */
  char *all = call_json(store, "privilege_view", "{}", EXT_LEDGER_OK);
  CHECK(strstr(all, "\"call-001\"") && strstr(all, "\"declined\"") &&
        strstr(all, "\"call-002\""));
  ext_ledger_free(all);

  char *filtered = call_json(store, "privilege_view", "{\"package\":\"homebrew/brew\"}",
                             EXT_LEDGER_OK);
  CHECK(strstr(filtered, "\"call-001\"") && !strstr(filtered, "\"call-002\""));
  ext_ledger_free(filtered);

  CHECK(ext_ledger_close(store) == EXT_LEDGER_OK);
  lj_free(root);
  puts("privilege ledger checks passed");
  return 0;
}

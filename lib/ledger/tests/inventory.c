/* Shared inventory fixtures through the public C interface, without a Go host.
 */
#include "ext_ledger.h"
#include "json.h"
#include "recorder.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int failures;
static lj_value *invoke(const char *op, const lj_value *in, const char *want,
                        const char *name) {
  lj_buf b = {0};
  lj_write(&b, in);
  char *out = NULL;
  size_t len = 0;
  int rc = ext_ledger_call(0, op, b.ptr, b.len, &out, &len);
  lj_buf_free(&b);
  if (strcmp(ext_ledger_code_name(rc), want)) {
    fprintf(stderr, "%s: %s got %s want %s\n", name, op,
            ext_ledger_code_name(rc), want);
    failures++;
  }
  lj_value *v = out ? lj_parse(out, len, NULL) : NULL;
  ext_ledger_free(out);
  return v;
}
static int str_cmp(const void *a, const void *b) {
  return strcmp((*(lj_value *const *)a)->u.string.ptr,
                (*(lj_value *const *)b)->u.string.ptr);
}
static lj_value *state(const lj_value *snapshot) {
  lj_value *result = rec_obj(), *scopes = rec_obj(),
           *vertices = lj_get(snapshot, "vertices");
  rec_set(result, "scopes", scopes);
  for (size_t i = 0; vertices && i < vertices->u.array.len; i++) {
    lj_value *v = vertices->u.array.items[i], *attrs = lj_get(v, "attributes");
    const char *kind = rec_field(v, "kind");
    if (strcmp(kind, "test.inventory/scope"))
      continue;
    lj_value *sc = rec_obj();
    rec_set(sc, "coverage",
            lj_clone(lj_get(lj_get(attrs, "coverage"), "state")));
    rec_set(sc, "observed_at", lj_clone(lj_get(attrs, "observed_at")));
    rec_set(sc, "installations", rec_obj());
    rec_set(sc, "instances", lj_new(LJ_ARRAY));
    rec_set(scopes, rec_field(attrs, "id"), sc);
  }
  for (size_t i = 0; vertices && i < vertices->u.array.len; i++) {
    lj_value *v = vertices->u.array.items[i], *attrs = lj_get(v, "attributes"),
             *sc = lj_get(scopes, rec_field(attrs, "scope"));
    const char *kind = rec_field(v, "kind");
    if (!sc)
      continue;
    if (!strcmp(kind, "test.inventory/installation"))
      rec_set(lj_get(sc, "installations"), rec_field(attrs, "id"),
              rec_str(rec_field(attrs, "version")));
    if (!strcmp(kind, "test.inventory/instance"))
      lj_array_push(lj_get(sc, "instances"), rec_str(rec_field(attrs, "id")));
  }
  for (size_t i = 0; i < scopes->u.object.len; i++) {
    lj_value *ids = lj_get(scopes->u.object.members[i].value, "instances");
    if (ids->u.array.len > 1)
      qsort(ids->u.array.items, ids->u.array.len, sizeof(lj_value *), str_cmp);
  }
  return result;
}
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
  lj_value *cases = lj_get(fixtures, "reports");
  for (size_t i = 0; i < cases->u.array.len; i++) {
    lj_value *tc = cases->u.array.items[i], *in = rec_obj();
    rec_set(in, "report", lj_clone(lj_get(tc, "report")));
    const char *code = rec_field(tc, "code");
    lj_free(invoke("inventory_validate", in, *code ? code : "ok",
                   rec_field(tc, "name")));
    lj_free(in);
  }
  cases = lj_get(fixtures, "keys");
  for (size_t i = 0; i < cases->u.array.len; i++) {
    lj_value *tc = cases->u.array.items[i],
             *value = invoke("inventory_key", tc, "ok", rec_field(tc, "name"));
    if (!lj_equal(value, lj_get(tc, "key"))) {
      fprintf(stderr, "key mismatch: %s\n", rec_field(tc, "name"));
      failures++;
    }
    lj_free(value);
  }
  cases = lj_get(fixtures, "publication");
  for (size_t i = 0; i < cases->u.array.len; i++) {
    lj_value *tc = cases->u.array.items[i], *steps = lj_get(tc, "steps");
    lj_value *snapshot = rec_obj();
    rec_set(snapshot, "namespace", rec_str("test.inventory"));
    rec_set(snapshot, "revision", rec_num(0));
    rec_set(snapshot, "vertices", lj_new(LJ_ARRAY));
    rec_set(snapshot, "edges", lj_new(LJ_ARRAY));
    for (size_t j = 0; j < steps->u.array.len; j++) {
      lj_value *step = steps->u.array.items[j], *in = rec_obj(),
               *run = rec_obj();
      const char *code = rec_field(step, "code");
      rec_set(in, "namespace", rec_str("test.inventory"));
      rec_set(in, "installer", rec_str("fixture"));
      rec_set(in, "snapshot", lj_clone(snapshot));
      rec_set(run, "status", rec_str(*code ? "failed" : "ok"));
      rec_set(run, "at", rec_str("2026-12-03T12:00:00Z"));
      if (*code)
        rec_set(run, "code", rec_str(code));
      rec_set(in, "run", run);
      if (!*code)
        rec_set(in, "report", lj_clone(lj_get(step, "report")));
      lj_value *next =
          invoke("inventory_plan", in, "ok", rec_field(tc, "name"));
      lj_free(in);
      if (!next)
        break;
      lj_value *actual = state(next);
      if (!lj_equal(actual, lj_get(step, "state"))) {
        fprintf(stderr, "publication mismatch: %s step %zu\n",
                rec_field(tc, "name"), j);
        failures++;
      }
      lj_free(actual);
      lj_free(snapshot);
      snapshot = next;
    }
    lj_free(snapshot);
  }
  lj_free(fixtures);
  return failures ? 1 : 0;
}

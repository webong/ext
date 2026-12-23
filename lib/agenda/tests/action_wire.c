#include "ext_agenda.h"
#include "yyjson.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *slurp(const char *path, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (!f) {
    fprintf(stderr, "cannot open %s\n", path);
    exit(2);
  }
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  rewind(f);
  char *buf = malloc((size_t)n + 1);
  if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
    fprintf(stderr, "cannot read %s\n", path);
    exit(2);
  }
  buf[n] = '\0';
  fclose(f);
  *out_len = (size_t)n;
  return buf;
}

int main(int argc, char **argv) {
  if (argc != 2) {
    fprintf(stderr, "usage: agenda_action_wire <cases.json>\n");
    return 2;
  }
  size_t len = 0;
  char *raw = slurp(argv[1], &len);
  yyjson_doc *doc = yyjson_read(raw, len, 0);
  free(raw);
  if (!doc) {
    fprintf(stderr, "invalid JSON in %s\n", argv[1]);
    return 1;
  }
  yyjson_val *cases = yyjson_obj_get(yyjson_doc_get_root(doc), "cases");
  if (!yyjson_is_arr(cases) || yyjson_arr_size(cases) == 0) {
    fprintf(stderr, "no cases in %s\n", argv[1]);
    return 1;
  }
  size_t i, n, checked = 0;
  yyjson_val *c;
  yyjson_arr_foreach(cases, i, n, c) {
    const char *name = yyjson_get_str(yyjson_obj_get(c, "name"));
    const char *kind = yyjson_get_str(yyjson_obj_get(c, "kind"));
    int want = yyjson_get_bool(yyjson_obj_get(c, "valid"));
    yyjson_mut_doc *req = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_obj(req);
    yyjson_mut_doc_set_root(req, root);
    yyjson_mut_obj_add_str(req, root, "kind", kind);
    yyjson_mut_obj_add_val(req, root, "message",
                           yyjson_val_mut_copy(req, yyjson_obj_get(c, "input")));
    size_t req_len = 0;
    char *req_json = yyjson_mut_write(req, 0, &req_len);
    yyjson_mut_doc_free(req);

    char *out = NULL;
    size_t out_len = 0;
    int rc = ext_agenda_call(0, "action_validate", req_json, req_len, &out, &out_len);
    free(req_json);
    ext_agenda_free(out);

    int got_valid = (rc == EXT_AGENDA_OK);
    if (got_valid != want) {
      fprintf(stderr, "case \"%s\" (%s): got valid=%d (rc=%d), want valid=%d\n",
              name ? name : "?", kind ? kind : "?", got_valid, rc, want);
      yyjson_doc_free(doc);
      return 1;
    }
    checked++;
  }
  yyjson_doc_free(doc);
  printf("%zu ext.action/v1 wire fixture cases passed\n", checked);
  return 0;
}

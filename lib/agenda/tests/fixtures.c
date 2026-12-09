/* Runs Agenda's language-neutral contract through the public C interface. */
#include "ext_agenda.h"
#include "yyjson.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void require(int condition, const char *name, const char *why) {
  if (condition) return;
  fprintf(stderr, "%s: %s\n", name, why);
  exit(1);
}

static const char *str(yyjson_val *obj, const char *key) {
  return yyjson_get_str(yyjson_obj_get(obj, key));
}

static yyjson_doc *read_fixture(const char *dir, const char *file) {
  size_t len = strlen(dir) + strlen(file) + 2;
  char *path = malloc(len);
  require(path != NULL, file, "cannot allocate fixture path");
  snprintf(path, len, "%s/%s", dir, file);
  yyjson_doc *doc = yyjson_read_file(path, 0, NULL, NULL);
  require(doc != NULL, path, "cannot read JSON fixture");
  free(path);
  return doc;
}

/* Assert requested object properties. Arrays are compared in order. */
static int contains(yyjson_val *actual, yyjson_val *expected) {
  if (!actual || !expected) return 0;
  if (yyjson_is_obj(expected)) {
    if (!yyjson_is_obj(actual)) return 0;
    size_t i, count;
    yyjson_val *key, *value;
    yyjson_obj_foreach(expected, i, count, key, value) {
      if (!contains(yyjson_obj_getn(actual, yyjson_get_str(key), yyjson_get_len(key)), value)) return 0;
    }
    return 1;
  }
  return yyjson_equals(actual, expected);
}

static void show(yyjson_val *value) {
  char *text = value ? yyjson_val_write(value, YYJSON_WRITE_PRETTY, NULL) : NULL;
  fprintf(stderr, "%s\n", text ? text : "<missing>");
  free(text);
}

static void expect_records(const char *name, yyjson_val *actual, yyjson_val *expected) {
  if (!expected) return;
  require(yyjson_is_arr(expected), name, "expected records must be an array");
  size_t i, count;
  yyjson_val *record;
  yyjson_arr_foreach(expected, i, count, record) {
    size_t j, total;
    yyjson_val *candidate;
    int matched = 0;
    yyjson_arr_foreach(actual, j, total, candidate) {
      if (contains(candidate, record)) {
        matched = 1;
        break;
      }
    }
    if (!matched) {
      fprintf(stderr, "%s: expected graph record\n", name);
      show(record);
      fprintf(stderr, "in records\n");
      show(actual);
      exit(1);
    }
  }
}

static yyjson_doc *call_case(yyjson_val *test, yyjson_mut_doc *snapshot) {
  const char *name = str(test, "name");
  const char *op = str(test, "operation");
  const char *want_code = str(test, "code");
  const char *raw = str(test, "raw");
  require(name && op, "fixture", "call needs a name and operation");

  char *input_text = NULL;
  size_t input_len;
  if (raw) {
    input_len = yyjson_get_len(yyjson_obj_get(test, "raw"));
  } else {
    yyjson_mut_doc *input_doc = yyjson_mut_doc_new(NULL);
    require(input_doc != NULL, name, "cannot allocate input");
    yyjson_mut_val *input = yyjson_val_mut_copy(input_doc, yyjson_obj_get(test, "input"));
    require(yyjson_mut_is_obj(input), name, "fixture input must be an object");
    if (snapshot) {
      yyjson_mut_val *copy = yyjson_mut_val_mut_copy(input_doc, yyjson_mut_doc_get_root(snapshot));
      require(yyjson_mut_obj_add_val(input_doc, input, "snapshot", copy), name, "cannot insert snapshot");
    }
    yyjson_mut_doc_set_root(input_doc, input);
    input_text = yyjson_mut_write(input_doc, 0, &input_len);
    yyjson_mut_doc_free(input_doc);
    require(input_text != NULL, name, "cannot write input JSON");
  }
  char *output = NULL;
  size_t output_len = 0;
  int code = ext_agenda_call(0, op, raw ? raw : input_text, input_len, &output, &output_len);
  free(input_text);
  if (want_code) {
    const char *code_name = ext_agenda_code_name(code);
    if (!code || !code_name || strcmp(code_name, want_code)) {
      fprintf(stderr, "%s: expected %s, got %s (%d)\n", name, want_code, code_name ? code_name : "<unnamed>", code);
      exit(1);
    }
    require(!output && !output_len, name, "error produced result bytes");
    return NULL;
  }
  if (code) {
    fprintf(stderr, "%s: unexpected error %s (%d)\n", name, ext_agenda_code_name(code), code);
    exit(1);
  }
  yyjson_doc *doc = yyjson_read(output, output_len, 0);
  ext_agenda_free(output);
  require(doc != NULL, name, "output is not JSON");
  yyjson_val *result = yyjson_doc_get_root(doc);
  yyjson_val *expected = yyjson_obj_get(test, "expect");
  if (expected && !yyjson_equals(expected, result)) {
    fprintf(stderr, "%s: expected\n", name);
    show(expected);
    fprintf(stderr, "got\n");
    show(result);
    exit(1);
  }
  yyjson_val *reply = yyjson_obj_get(test, "reply");
  if (reply && !contains(result, reply)) {
    fprintf(stderr, "%s: expected response properties\n", name);
    show(reply);
    fprintf(stderr, "in response\n");
    show(result);
    exit(1);
  }
  yyjson_val *transaction = yyjson_obj_get(result, "transaction");
  expect_records(name, yyjson_obj_get(transaction, "vertices"), yyjson_obj_get(test, "vertices"));
  expect_records(name, yyjson_obj_get(transaction, "edges"), yyjson_obj_get(test, "edges"));
  expect_records(name, yyjson_obj_get(transaction, "delete_vertices"), yyjson_obj_get(test, "delete_vertices"));
  expect_records(name, yyjson_obj_get(transaction, "delete_edges"), yyjson_obj_get(test, "delete_edges"));
  yyjson_val *absent = yyjson_obj_get(test, "omit_vertices");
  size_t i, count;
  yyjson_val *id;
  yyjson_arr_foreach(absent, i, count, id) {
    size_t j, total;
    yyjson_val *vertex;
    yyjson_arr_foreach(yyjson_obj_get(transaction, "vertices"), j, total, vertex) {
      if (yyjson_equals(id, yyjson_obj_get(vertex, "id"))) {
        fprintf(stderr, "%s: unexpected graph vertex %s\n", name, yyjson_get_str(id));
        exit(1);
      }
    }
  }
  return doc;
}

static size_t find_id(yyjson_mut_val *records, const char *id) {
  size_t i, count;
  yyjson_mut_val *record;
  yyjson_mut_arr_foreach(records, i, count, record) {
    if (yyjson_mut_equals_str(yyjson_mut_obj_get(record, "id"), id)) return i;
  }
  return yyjson_mut_arr_size(records);
}

/* Project committed upserts into the next fixture snapshot. The integration
 * test uses the real Ledger store to check the same wire format. */
static void apply_transaction(const char *name, yyjson_mut_doc *snapshot, yyjson_val *tx) {
  if (yyjson_is_null(tx)) return;
  yyjson_mut_val *root = yyjson_mut_doc_get_root(snapshot);
  yyjson_mut_val *revision = yyjson_mut_obj_get(root, "revision");
  yyjson_mut_val *cursor = yyjson_mut_obj_get(root, "cursor");
  yyjson_val *expected = yyjson_obj_get(tx, "expected_revision");
  require(yyjson_is_obj(tx) && yyjson_equals_str(yyjson_obj_get(tx, "namespace"), EXT_AGENDA_NAMESPACE),
          name, "transaction must target the workflow namespace");
  require(yyjson_is_uint(expected) && yyjson_get_uint(expected) == yyjson_mut_get_uint(revision),
          name, "transaction must use the snapshot's revision");
  /* Remove edges before vertices, as the store requires no dangling edge. */
  const char *const deletions[][2] = {{"delete_edges", "edges"}, {"delete_vertices", "vertices"}};
  for (size_t g = 0; g < 2; g++) {
    yyjson_mut_val *records = yyjson_mut_obj_get(root, deletions[g][1]);
    size_t i, count;
    yyjson_val *ref;
    yyjson_arr_foreach(yyjson_obj_get(tx, deletions[g][0]), i, count, ref) {
      const char *id = str(ref, "id");
      require(id && yyjson_equals_str(yyjson_obj_get(ref, "namespace"), EXT_AGENDA_NAMESPACE), name,
              "deletion needs the workflow namespace and an ID");
      size_t at = find_id(records, id);
      require(at < yyjson_mut_arr_size(records), name, "deletion of a missing graph record");
      require(yyjson_mut_arr_remove(records, at) != NULL, name, "cannot remove graph record");
    }
  }
  yyjson_mut_val *remaining = yyjson_mut_obj_get(root, "edges");
  yyjson_mut_val *vertices = yyjson_mut_obj_get(root, "vertices");
  size_t edge_index, edge_count;
  yyjson_mut_val *kept;
  yyjson_mut_arr_foreach(remaining, edge_index, edge_count, kept) {
    const char *from = yyjson_mut_get_str(yyjson_mut_obj_get(kept, "from"));
    const char *to = yyjson_mut_get_str(yyjson_mut_obj_get(kept, "to"));
    require(from && to && find_id(vertices, from) < yyjson_mut_arr_size(vertices) &&
            find_id(vertices, to) < yyjson_mut_arr_size(vertices), name, "deletion left a dangling edge");
  }

  const char *const groups[] = {"vertices", "edges"};
  for (size_t g = 0; g < sizeof(groups) / sizeof(groups[0]); g++) {
    yyjson_mut_val *records = yyjson_mut_obj_get(root, groups[g]);
    size_t i, count;
    yyjson_val *row;
    yyjson_arr_foreach(yyjson_obj_get(tx, groups[g]), i, count, row) {
      const char *id = str(row, "id");
      require(id && *id, name, "graph record needs an ID");
      size_t at = find_id(records, id);
      yyjson_mut_val *copy = yyjson_val_mut_copy(snapshot, row);
      require(copy != NULL, name, "cannot copy graph record");
      if (at == yyjson_mut_arr_size(records)) {
        require(yyjson_mut_arr_append(records, copy), name, "cannot insert graph record");
      } else {
        require(yyjson_mut_arr_replace(records, at, copy) != NULL, name, "cannot replace graph record");
      }
      if (g == 1) {
        yyjson_mut_val *vertices = yyjson_mut_obj_get(root, "vertices");
        const char *from = str(row, "from"), *to = str(row, "to");
        require(from && to && find_id(vertices, from) < yyjson_mut_arr_size(vertices) &&
                find_id(vertices, to) < yyjson_mut_arr_size(vertices), name, "edge has a missing endpoint");
      }
    }
  }
  require(yyjson_mut_set_uint(revision, yyjson_get_uint(expected) + 1) &&
          yyjson_mut_set_uint(cursor, yyjson_mut_get_uint(cursor) + 1), name, "cannot advance snapshot revision");
}

int main(int argc, char **argv) {
  require(argc == 3, "agenda_fixtures", "usage: agenda_fixtures <testdata/v1> <interface.json>");
  yyjson_doc *fixtures = read_fixture(argv[1], "cases.json");
  yyjson_doc *schema = read_fixture(argv[1], "schema.json");
  yyjson_doc *interface = yyjson_read_file(argv[2], 0, NULL, NULL);
  require(interface != NULL, argv[2], "cannot read ABI description");
  yyjson_val *root = yyjson_doc_get_root(fixtures);
  yyjson_val *abi = yyjson_obj_get(root, "abi_version");
  require(yyjson_is_uint(abi) && yyjson_get_uint(abi) == ext_agenda_abi_version() &&
          yyjson_get_uint(abi) == EXT_AGENDA_ABI_VERSION &&
          yyjson_equals(abi, yyjson_obj_get(yyjson_doc_get_root(interface), "abi_version")),
          "agenda_fixtures", "fixture, public header, interface and library must agree on the ABI version");
  yyjson_val *checks = yyjson_obj_get(root, "checks");
  yyjson_val *flows = yyjson_obj_get(root, "flows");
  require(yyjson_arr_size(checks) && yyjson_arr_size(flows), "cases.json", "empty fixture set");
  size_t i, count, checked = 0;
  yyjson_val *test;
  yyjson_arr_foreach(checks, i, count, test) {
    yyjson_doc *result = call_case(test, NULL);
    const char *op = str(test, "operation");
    if (result && (!strcmp(op, "schema") || !strcmp(op, "describe"))) {
      yyjson_doc *source = !strcmp(op, "schema") ? schema : interface;
      require(yyjson_equals(yyjson_doc_get_root(source), yyjson_doc_get_root(result)),
              str(test, "name"), "does not match checked-in source");
    }
    yyjson_doc_free(result);
    checked++;
  }
  yyjson_arr_foreach(flows, i, count, test) {
    const char *name = str(test, "name");
    yyjson_val *steps = yyjson_obj_get(test, "steps");
    require(name && yyjson_arr_size(steps), "cases.json", "flow needs a name and steps");
    yyjson_mut_doc *snapshot = yyjson_mut_doc_new(NULL);
    require(snapshot != NULL, name, "cannot allocate snapshot");
    yyjson_mut_val *initial = yyjson_val_mut_copy(snapshot, yyjson_obj_get(root, "initial_snapshot"));
    require(yyjson_mut_is_obj(initial), name, "initial_snapshot must be an object");
    yyjson_mut_doc_set_root(snapshot, initial);
    size_t j, total;
    yyjson_val *step;
    yyjson_arr_foreach(steps, j, total, step) {
      yyjson_doc *result = call_case(step, snapshot);
      if (result && !strcmp(str(step, "operation"), "transition")) {
        apply_transaction(str(step, "name"), snapshot, yyjson_obj_get(yyjson_doc_get_root(result), "transaction"));
      }
      yyjson_doc_free(result);
      checked++;
    }
    yyjson_mut_doc_free(snapshot);
  }
  yyjson_doc *actions = read_fixture(argv[1], "action-cases.json");
  yyjson_val *action_checks = yyjson_obj_get(yyjson_doc_get_root(actions), "checks");
  require(yyjson_arr_size(action_checks), "action-cases.json", "empty fixture set");
  yyjson_arr_foreach(action_checks, i, count, test) {
    yyjson_doc_free(call_case(test, NULL));
    checked++;
  }
  yyjson_doc_free(actions);
  yyjson_doc_free(interface);
  yyjson_doc_free(schema);
  yyjson_doc_free(fixtures);
  printf("%zu Agenda fixture calls passed\n", checked);
  return 0;
}

#include "condition.h"
#include "ext_agenda.h"

#include <stdio.h>

#define MAX_CONDITION_DEPTH 32u
#define MAX_CONDITION_NODES 256u
#define MAX_CONDITION_CHILDREN 64u
#define MAX_CONDITION_PATH (MAX_CONDITION_DEPTH * sizeof("/all/63"))
#define MAX_EXPRESSION_BYTES 8192u
#define MAX_RULE_FIELDS 64u
#define MAX_RULES_PER_FIELD 16u
#define MAX_RULE_BYTES 1024u

typedef enum { LEAF, ALL, ANY, NOT, MULTIPLE } condition_kind;
typedef enum { MATCHED, NOT_MATCHED, CONDITION_ERROR, NEEDS_DRIVER } condition_outcome;

static const char *const operator_names[] = {NULL, "all", "any", "not"};
static const char *const outcome_names[] = {"matched", "not_matched", "error", "needs_driver"};

typedef struct {
  yyjson_val *outcomes;
  size_t remaining;
  size_t known_leaves;
  yyjson_val *needed;
  size_t needed_path_len;
  char path[MAX_CONDITION_PATH + 1];
} evaluation;

static condition_kind read_operator(yyjson_val *node, yyjson_val **children) {
  condition_kind kind = LEAF;
  for (condition_kind candidate = ALL; candidate <= NOT; ++candidate) {
    yyjson_val *value = yyjson_obj_get(node, operator_names[candidate]);
    if (!value) continue;
    if (kind != LEAF) return MULTIPLE;
    kind = candidate;
    *children = value;
  }
  return kind;
}

static bool lowercase(char c) {
  return c >= 'a' && c <= 'z';
}

static bool valid_syntax(yyjson_val *value) {
  const char *name = yyjson_get_str(value);
  size_t len = yyjson_get_len(value);
  if (!name || !len || !lowercase(name[0])) return false;
  for (size_t i = 1; i < len; ++i) {
    char c = name[i];
    if (!lowercase(c) && (c < '0' || c > '9') && c != '-' && c != '_') return false;
  }
  for (condition_kind kind = ALL; kind <= NOT; ++kind) {
    if (yyjson_equals_str(value, operator_names[kind])) return false;
  }
  return true;
}

static bool valid_expression(yyjson_val *value) {
  const char *text = yyjson_get_str(value);
  size_t len = yyjson_get_len(value);
  if (!text || !len || len > MAX_EXPRESSION_BYTES) return false;
  for (size_t i = 0; i < len; ++i) {
    char c = text[i];
    if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\v' && c != '\0') return true;
  }
  return false;
}

static bool valid_rule_list(yyjson_val *value) {
  if (yyjson_is_arr(value)) {
    size_t len = yyjson_arr_size(value);
    if (!len || len > MAX_RULES_PER_FIELD) return false;
    yyjson_val *rule;
    size_t i, n;
    yyjson_arr_foreach(value, i, n, rule) {
      if (!yyjson_is_str(rule) || !yyjson_get_len(rule) || yyjson_get_len(rule) > MAX_RULE_BYTES) return false;
    }
    return true;
  }
  const char *text = yyjson_get_str(value);
  if (!text) return false;
  size_t len = yyjson_get_len(value), start = 0, count = 0;
  for (size_t i = 0; i <= len; ++i) {
    if (i != len && text[i] != '|') continue;
    if (i == start || i - start > MAX_RULE_BYTES || ++count > MAX_RULES_PER_FIELD) return false;
    start = i + 1;
  }
  return true;
}

static bool valid_rules(yyjson_val *value) {
  /* PHP serializes the empty associative rules map as an empty array. */
  if (yyjson_is_arr(value)) return yyjson_arr_size(value) == 0;
  if (!yyjson_is_obj(value) || yyjson_obj_size(value) > MAX_RULE_FIELDS) return false;
  yyjson_val *key, *rules;
  size_t i, n;
  yyjson_obj_foreach(value, i, n, key, rules) {
    if (!yyjson_get_len(key) || !valid_rule_list(rules)) return false;
  }
  return true;
}

static bool valid_leaf(yyjson_val *node, bool has_version) {
  yyjson_val *syntax = yyjson_obj_get(node, "syntax");
  yyjson_val *rules = yyjson_obj_get(node, "rules");
  if (!syntax || yyjson_equals_str(syntax, "rules")) {
    size_t fields = 1u + (syntax != NULL) + has_version;
    return yyjson_obj_size(node) == fields && valid_rules(rules);
  }
  if (yyjson_equals_str(syntax, "jq")) {
    return yyjson_obj_size(node) == 2u + has_version && valid_expression(yyjson_obj_get(node, "expression"));
  }
  return valid_syntax(syntax);
}

static condition_outcome read_outcome(yyjson_val *value) {
  for (condition_outcome outcome = MATCHED; outcome < NEEDS_DRIVER; ++outcome) {
    if (yyjson_equals_str(value, outcome_names[outcome])) return outcome;
  }
  return NEEDS_DRIVER;
}

static size_t child_path(evaluation *eval, size_t len, condition_kind kind, size_t index) {
  /* Every segment fits in seven bytes. Validation bounds the depth and the
   * largest index before either traversal reaches this helper. */
  if (kind == NOT) return len + (size_t)snprintf(eval->path + len, sizeof eval->path - len, "/not");
  return len + (size_t)snprintf(eval->path + len, sizeof eval->path - len, "/%s/%zu", operator_names[kind], index);
}

static int validate_node(yyjson_val *node, evaluation *eval, size_t depth, size_t path_len) {
  if (depth > MAX_CONDITION_DEPTH || !eval->remaining) return EXT_AGENDA_TOO_LARGE;
  --eval->remaining;
  if (!yyjson_is_obj(node)) return EXT_AGENDA_INVALID;
  yyjson_val *version = yyjson_obj_get(node, "version");
  if (version && !yyjson_equals_str(version, "v1")) return EXT_AGENDA_INVALID;
  yyjson_val *children = NULL;
  condition_kind kind = read_operator(node, &children);
  if (kind == LEAF) {
    if (!valid_leaf(node, version != NULL)) return EXT_AGENDA_INVALID;
    yyjson_val *supplied = yyjson_obj_getn(eval->outcomes, eval->path, path_len);
    if (supplied) {
      if (read_outcome(supplied) == NEEDS_DRIVER) return EXT_AGENDA_INVALID;
      ++eval->known_leaves;
    }
    return EXT_AGENDA_OK;
  }
  if (kind == MULTIPLE || yyjson_obj_size(node) != 1u + (version != NULL)) return EXT_AGENDA_INVALID;
  if (kind == NOT) return validate_node(children, eval, depth + 1, child_path(eval, path_len, kind, 0));
  size_t count = yyjson_arr_size(children);
  if (!count || count > MAX_CONDITION_CHILDREN) return EXT_AGENDA_INVALID;
  size_t index, total;
  yyjson_val *child;
  yyjson_arr_foreach(children, index, total, child) {
    int status = validate_node(child, eval, depth + 1, child_path(eval, path_len, kind, index));
    if (status) return status;
  }
  return EXT_AGENDA_OK;
}

int agenda_validate_condition(yyjson_val *condition) {
  evaluation eval = {.remaining = MAX_CONDITION_NODES};
  return validate_node(condition, &eval, 0, 0);
}

static condition_outcome evaluate_node(yyjson_val *node, evaluation *eval, size_t path_len) {
  yyjson_val *children = NULL;
  condition_kind kind = read_operator(node, &children);
  if (kind == LEAF) {
    condition_outcome result = read_outcome(yyjson_obj_getn(eval->outcomes, eval->path, path_len));
    if (result == NEEDS_DRIVER) {
      eval->needed = node;
      eval->needed_path_len = path_len;
    }
    return result;
  }
  if (kind == NOT) {
    condition_outcome result = evaluate_node(children, eval, child_path(eval, path_len, kind, 0));
    if (result == MATCHED) return NOT_MATCHED;
    if (result == NOT_MATCHED) return MATCHED;
    return result;
  }

  condition_outcome short_circuit = kind == ALL ? NOT_MATCHED : MATCHED;
  size_t index, count;
  yyjson_val *child;
  yyjson_arr_foreach(children, index, count, child) {
    condition_outcome result = evaluate_node(child, eval, child_path(eval, path_len, kind, index));
    if (result == short_circuit || result == CONDITION_ERROR || result == NEEDS_DRIVER) return result;
  }
  return kind == ALL ? MATCHED : NOT_MATCHED;
}

int agenda_evaluate_bound(yyjson_val *condition, yyjson_val *outcomes, yyjson_mut_doc *doc, yyjson_mut_val *out) {
  if (outcomes && !yyjson_is_obj(outcomes)) return EXT_AGENDA_INVALID;
  if (yyjson_obj_size(outcomes) > MAX_CONDITION_NODES) return EXT_AGENDA_TOO_LARGE;
  evaluation eval = {.outcomes = outcomes, .remaining = MAX_CONDITION_NODES};
  int status = validate_node(condition, &eval, 0, 0);
  if (status) return status;
  /* Only actual leaf paths may supply an outcome. This also rejects paths
   * inside a leaf's driver-specific payload. */
  if (eval.known_leaves != yyjson_obj_size(outcomes)) return EXT_AGENDA_INVALID;

  condition_outcome result = evaluate_node(condition, &eval, 0);
  if (!yyjson_mut_obj_add_str(doc, out, "outcome", outcome_names[result])) return EXT_AGENDA_IO;
  if (result == NEEDS_DRIVER &&
      (!yyjson_mut_obj_add_strncpy(doc, out, "path", eval.path, eval.needed_path_len) ||
       !yyjson_mut_obj_add_val(doc, out, "condition", yyjson_val_mut_copy(doc, eval.needed)))) return EXT_AGENDA_IO;
  return EXT_AGENDA_OK;
}

int agenda_evaluate_condition(yyjson_val *input, yyjson_mut_doc *doc, yyjson_mut_val *out) {
  yyjson_val *condition = yyjson_obj_get(input, "condition");
  yyjson_val *outcomes = yyjson_obj_get(input, "outcomes");
  if (!condition || yyjson_obj_size(input) != 1u + (outcomes != NULL)) return EXT_AGENDA_INVALID;
  return agenda_evaluate_bound(condition, outcomes, doc, out);
}

#include "ext_agenda.h"
#include "condition.h"
#include "action.h"
#include "dataflow.h"
#include "sha256.h"
#include "yyjson.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NS EXT_AGENDA_NAMESPACE
/* Keep persisted digests and child run IDs stable across graph namespace changes. */
#define HASH_DOMAIN "ext.agenda"
#define MAX_INPUT_BYTES (8u * 1024u * 1024u)
#define MAX_RECORDS 16384u
#define MAX_STEPS 64u
#define MAX_COMPONENT 64u
#define MAX_VALUE_BYTES (256u * 1024u)
#define ID_SIZE 384

extern const char ext_agenda_description[];
extern const size_t ext_agenda_description_len;
extern const char ext_agenda_schema[];
extern const size_t ext_agenda_schema_len;

typedef struct {
  const char *id;
  const char *label;
  const char *contract;
  const char *operation;
  const char *signal;
  const char *child_definition_id;
  const char *child_version;
  yyjson_val *bindings;
  yyjson_val *metadata;
  bool child_await;
  bool critical;
  bool retriable;
  bool retry_enabled;
  bool retry_idempotent;
  uint32_t max_attempts;
  uint64_t backoff_seconds;
  bool requires[MAX_STEPS];
  uint8_t requires_order[MAX_STEPS];
  size_t requires_count;
} step;

typedef struct {
  const char *id;
  const char *version;
  yyjson_val *metadata;
  step steps[MAX_STEPS];
  uint8_t execution_order[MAX_STEPS];
  size_t count;
  char digest[65];
} definition;

typedef struct {
  uint64_t revision;
  yyjson_val *vertices;
  yyjson_val *edges;
} snapshot;

typedef enum { ABSENT, PENDING, WAITING, CLAIMED, DEFERRED, UNKNOWN, SUCCEEDED, SKIPPED, FAILED } work_state;
static const char *const work_names[] = {NULL, "pending", "waiting", "claimed", "deferred", "unknown",
                                         "succeeded", "skipped", "failed"};

typedef struct {
  work_state state;
  const char *claim;
  const char *result_ref;
  const char *error_code;
  const char *message;
  const char *error;
  yyjson_val *output;
  yyjson_val *metadata;
  yyjson_val *previous_metadata;
  uint32_t attempt;
  bool retriable;
  uint64_t next_retry_at;
  uint64_t deadline_at;
  bool deadline_completes;
} work;

typedef struct {
  const char *id;
  bool explicit_dispatch;
  bool cancelled;
  definition def;
  work items[MAX_STEPS];
} run;

typedef enum { START, ADVANCE, CLAIM, COMPLETE, SIGNAL, TIMEOUT, CANCEL, RETIRE } event_kind;
static const char *const event_names[] = {"start", "advance", "claim", "complete", "signal", "timeout", "cancel", "retire"};
typedef struct {
  event_kind kind;
  const char *id;
  const char *run_id;
  const char *definition_id;
  const char *step_id;
  const char *work_id;
  const char *claim;
  const char *signal;
  const char *package_ns;
  const char *package_id;
  const char *result_ref;
  const char *message;
  const char *error;
  yyjson_val *output;
  yyjson_val *metadata;
  yyjson_val *context;
  yyjson_val *guard_outcomes;
  uint32_t attempt;
  uint64_t now;
  uint64_t deadline_at;
  uint64_t next_retry_at;
  bool retriable;
  bool has_retriable;
  bool deadline_completes;
  work_state outcome;
  char digest[65];
} event;

typedef struct {
  yyjson_mut_doc *doc;
  yyjson_mut_val *vertices;
  yyjson_mut_val *edges;
  bool failed;
  bool too_large;
} output;

static const char *string(yyjson_val *v, size_t max) {
  const char *s = yyjson_get_str(v);
  size_t len = yyjson_get_len(v);
  return s && len && len <= max && !memchr(s, 0, len) ? s : NULL;
}

static const char *text(yyjson_val *v, const char *key, size_t max) {
  return string(yyjson_obj_get(v, key), max);
}

static bool ascii_alnum(char c) {
  return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static bool starts_with_marker(const char *s, const char *marker) {
  for (; *marker; ++s, ++marker) {
    char c = *s;
    if (c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
    if (c != *marker) return false;
  }
  return true;
}

/* All external strings projected into graph attributes must also satisfy
 * the Ext graph rules for value markers. */
static bool graph_text(const char *s) {
  return s && !starts_with_marker(s, "secret-value:") && !starts_with_marker(s, "private-key:");
}

static bool optional_message(yyjson_val *obj, const char *name, const char **out) {
  yyjson_val *value = yyjson_obj_get(obj, name);
  *out = yyjson_get_str(value);
  return !value || yyjson_is_null(value) || (graph_text(*out) && yyjson_get_len(value) <= 4096 &&
                                            !memchr(*out, 0, yyjson_get_len(value)));
}

static bool graph_payload(yyjson_val *value) {
  if (!agenda_graph_value(value)) return false;
  size_t len;
  char *bytes = yyjson_val_write(value, 0, &len);
  if (!bytes) return false;
  free(bytes);
  /* A vertex may contain both output and metadata, plus its fixed fields. */
  return len <= MAX_VALUE_BYTES;
}

static bool component(const char *s) {
  if (!s || !*s || strlen(s) > MAX_COMPONENT) return false;
  for (; *s; ++s) {
    if (!ascii_alnum(*s) && *s != '.' && *s != '_' && *s != '-') return false;
  }
  return true;
}

static bool graph_namespace(const char *s) {
  if (!s || !ascii_alnum(*s) || strstr(s, "//")) return false;
  for (; *s; ++s) {
    if (!ascii_alnum(*s) && *s != '.' && *s != '_' && *s != '-' && *s != '/') return false;
  }
  return true;
}

/* JSON object keys are unique at every level. Limit nesting before walking a
 * host-supplied snapshot and bound the duplicate-key scan per object. */
static int check_json(yyjson_val *v, unsigned depth) {
  if (depth > 80) return EXT_AGENDA_TOO_LARGE;
  size_t i, count;
  yyjson_val *item;
  if (yyjson_is_obj(v)) {
    if (yyjson_obj_size(v) > 256) return EXT_AGENDA_TOO_LARGE;
    yyjson_val *value;
    yyjson_obj_foreach(v, i, count, item, value) {
      const char *key = yyjson_get_str(item);
      size_t len = yyjson_get_len(item);
      if (memchr(key, 0, len) || yyjson_obj_getn(v, key, len) != value) return EXT_AGENDA_INVALID;
      int rc = check_json(value, depth + 1);
      if (rc) return rc;
    }
  } else if (yyjson_is_arr(v)) {
    if (yyjson_arr_size(v) > MAX_RECORDS) return EXT_AGENDA_TOO_LARGE;
    yyjson_arr_foreach(v, i, count, item) {
      int rc = check_json(item, depth + 1);
      if (rc) return rc;
    }
  }
  return EXT_AGENDA_OK;
}

static bool fields(yyjson_val *v, const char *const allowed[]) {
  if (!yyjson_is_obj(v)) return false;
  yyjson_obj_iter iter = yyjson_obj_iter_with(v);
  yyjson_val *key;
  while ((key = yyjson_obj_iter_next(&iter))) {
    size_t i = 0;
    while (allowed[i] && !yyjson_equals_str(key, allowed[i])) ++i;
    if (!allowed[i]) return false;
  }
  return true;
}

#define FIELDS(v, ...) fields((v), (const char *const[]){__VA_ARGS__, NULL})

/* Each ID component has been validated before assembly. All callers supply
 * at most four components, plus the fixed prefix. */
static void id(char out[ID_SIZE], const char *kind, const char *a, const char *b, const char *c, const char *d) {
  (void)snprintf(out, ID_SIZE, "%s/%s%s%s%s%s%s%s", kind, a,
                 b ? "/" : "", b ? b : "", c ? "/" : "", c ? c : "", d ? "/" : "", d ? d : "");
}

static void hash_text(ext_hash *hash, const char *s) {
  if (!s) s = "";
  ext_hash_update(hash, (const uint8_t *)s, strlen(s) + 1);
}

static void hash_finish(ext_hash *hash, char out[65]) {
  uint8_t bytes[32];
  ext_hash_finish(hash, bytes);
  ext_hash_hex(bytes, out);
}

static void hash_uint(ext_hash *hash, uint64_t number) {
  uint8_t bytes[8];
  for (size_t i = 0; i < sizeof(bytes); ++i) {
    bytes[i] = (uint8_t)(number & 255);
    number >>= 8;
  }
  ext_hash_update(hash, bytes, sizeof(bytes));
}

/* Graph attributes pass through Ledger's JSON number model. Use exactly
 * representable epoch values and counters when they participate in decisions. */
static bool optional_uint(yyjson_val *object, const char *key, uint64_t max, uint64_t *out) {
  yyjson_val *value = yyjson_obj_get(object, key);
  if (!value) {
    *out = 0;
    return true;
  }
  if (!yyjson_is_uint(value) || yyjson_get_uint(value) > max) return false;
  *out = yyjson_get_uint(value);
  return true;
}

#define MAX_GRAPH_INT UINT64_C(9007199254740991)

static size_t step_index(const definition *def, const char *step_id) {
  for (size_t i = 0; i < def->count; ++i) {
    if (!strcmp(def->steps[i].id, step_id)) return i;
  }
  return def->count;
}

static bool read_step(yyjson_val *value, const char *id_key, step *s) {
  s->id = text(value, id_key, MAX_COMPONENT);
  if (!component(s->id)) return false;
  yyjson_val *label = yyjson_obj_get(value, "label");
  if (label && (!yyjson_is_str(label) || yyjson_get_len(label) > 1024 || !agenda_graph_value(label))) return false;
  s->label = label ? yyjson_get_str(label) : s->id;
  s->metadata = yyjson_obj_get(value, "metadata");
  if (s->metadata && (!yyjson_is_obj(s->metadata) || !graph_payload(s->metadata))) return false;
  s->bindings = yyjson_obj_get(value, "input");
  if (s->bindings && !graph_payload(s->bindings)) return false;
  yyjson_val *critical = yyjson_obj_get(value, "critical");
  yyjson_val *retriable = yyjson_obj_get(value, "retriable");
  if ((critical && !yyjson_is_bool(critical)) || (retriable && !yyjson_is_bool(retriable))) return false;
  s->critical = !critical || yyjson_get_bool(critical);
  s->retriable = yyjson_get_bool(retriable);

  yyjson_val *policy = yyjson_obj_get(value, "retry_policy");
  if (policy && !yyjson_is_null(policy)) {
    if (!FIELDS(policy, "enabled", "idempotent", "max_attempts", "backoff_seconds")) return false;
    yyjson_val *enabled = yyjson_obj_get(policy, "enabled");
    yyjson_val *idempotent = yyjson_obj_get(policy, "idempotent");
    yyjson_val *attempts = yyjson_obj_get(policy, "max_attempts");
    yyjson_val *backoff = yyjson_obj_get(policy, "backoff_seconds");
    uint64_t max = attempts ? yyjson_get_uint(attempts) : 3;
    uint64_t seconds = yyjson_get_uint(backoff);
    if ((enabled && !yyjson_is_bool(enabled)) || (idempotent && !yyjson_is_bool(idempotent)) ||
        (attempts && !yyjson_is_uint(attempts)) || !max || max > UINT32_MAX ||
        (backoff && !yyjson_is_uint(backoff)) || seconds > UINT64_C(9007199254740991)) return false;
    s->retry_enabled = !enabled || yyjson_get_bool(enabled);
    s->retry_idempotent = !idempotent || yyjson_get_bool(idempotent);
    s->max_attempts = (uint32_t)max;
    s->backoff_seconds = seconds;
  }

  yyjson_val *kind = yyjson_obj_get(value, "kind");
  yyjson_val *child = yyjson_obj_get(value, "child");
  if (yyjson_equals_str(kind, "invoke")) {
    s->contract = text(value, "contract", 255);
    s->operation = text(value, "operation", 128);
    return graph_text(s->contract) && graph_text(s->operation) && !child && !yyjson_obj_get(value, "signal");
  }
  if (yyjson_obj_get(value, "contract") || yyjson_obj_get(value, "operation")) return false;
  if (yyjson_equals_str(kind, "child")) {
    if (!FIELDS(child, "definition_id", "version", "await") || yyjson_obj_get(value, "signal")) return false;
    yyjson_val *await = yyjson_obj_get(child, "await");
    s->child_definition_id = text(child, "definition_id", MAX_COMPONENT);
    s->child_version = text(child, "version", MAX_COMPONENT);
    s->child_await = !await || yyjson_get_bool(await);
    return component(s->child_definition_id) && component(s->child_version) && (!await || yyjson_is_bool(await));
  }
  if (!yyjson_equals_str(kind, "wait") || child) return false;
  s->signal = text(value, "signal", MAX_COMPONENT);
  return component(s->signal);
}

typedef enum { STEP_UNVISITED, STEP_VISITING, STEP_VISITED } step_visit;

static bool visit_step(definition *def, size_t index, step_visit visits[MAX_STEPS], size_t *count) {
  if (visits[index] != STEP_UNVISITED) return visits[index] == STEP_VISITED;
  visits[index] = STEP_VISITING;
  const step *s = &def->steps[index];
  for (size_t i = 0; i < s->requires_count; ++i)
    if (!visit_step(def, s->requires_order[i], visits, count)) return false;
  visits[index] = STEP_VISITED;
  def->execution_order[(*count)++] = (uint8_t)index;
  return true;
}

static const char *finish_definition(definition *def) {
  /* Visit prerequisites first, retaining declaration order within each list. */
  step_visit visits[MAX_STEPS] = {STEP_UNVISITED};
  size_t count = 0;
  for (size_t i = 0; i < def->count; ++i)
    if (!visit_step(def, i, visits, &count)) return "cycle";

  ext_hash hash;
  ext_hash_init(&hash);
  hash_text(&hash, HASH_DOMAIN "/definition/1");
  hash_text(&hash, def->id);
  hash_text(&hash, def->version);
  agenda_hash_json(&hash, yyjson_obj_size(def->metadata) ? def->metadata : NULL);
  for (size_t i = 0; i < def->count; ++i) {
    const step *s = &def->steps[i];
    hash_text(&hash, s->id);
    hash_text(&hash, s->label);
    hash_text(&hash, s->contract);
    hash_text(&hash, s->operation);
    hash_text(&hash, s->signal);
    hash_text(&hash, s->child_definition_id);
    hash_text(&hash, s->child_version);
    hash_uint(&hash, s->child_await);
    agenda_hash_json(&hash, s->bindings);
    agenda_hash_json(&hash, yyjson_obj_size(s->metadata) ? s->metadata : NULL);
    char flags[64];
    snprintf(flags, sizeof flags, "%d/%d/%d/%d/%llu/%llu", s->critical, s->retriable,
             s->retry_enabled, s->retry_idempotent, (unsigned long long)s->max_attempts,
             (unsigned long long)s->backoff_seconds);
    hash_text(&hash, flags);
    for (size_t j = 0; j < s->requires_count; ++j)
      hash_text(&hash, def->steps[s->requires_order[j]].id);
    hash_text(&hash, NULL);
  }
  hash_finish(&hash, def->digest);
  return NULL;
}

static const char *parse_definition(yyjson_val *value, definition *def) {
  def->id = text(value, "id", MAX_COMPONENT);
  def->version = text(value, "version", MAX_COMPONENT);
  def->metadata = yyjson_obj_get(value, "metadata");
  yyjson_val *steps = yyjson_obj_get(value, "steps");
  if (!FIELDS(value, "id", "version", "steps", "metadata") || !component(def->id) || !component(def->version) ||
      !yyjson_is_arr(steps) || (def->metadata && (!yyjson_is_obj(def->metadata) || !graph_payload(def->metadata))))
    return "invalid_definition";
  def->count = yyjson_arr_size(steps);
  if (def->count > MAX_STEPS) return "too_large";

  size_t i, count;
  yyjson_val *item;
  yyjson_arr_foreach(steps, i, count, item) {
    if (!FIELDS(item, "id", "kind", "contract", "operation", "signal", "child", "requires", "critical", "retriable",
                "retry_policy", "input", "label", "metadata") ||
        !read_step(item, "id", &def->steps[i])) return "invalid_definition";
    for (size_t j = 0; j < i; ++j)
      if (!strcmp(def->steps[i].id, def->steps[j].id)) return "duplicate_step";
  }

  yyjson_arr_foreach(steps, i, count, item) {
    step *s = &def->steps[i];
    yyjson_val *deps = yyjson_obj_get(item, "requires");
    if (deps && !yyjson_is_arr(deps)) return "invalid_definition";
    if (agenda_validate_bindings(def->steps[i].bindings, deps)) return "invalid_binding";
    yyjson_val *guard = yyjson_obj_get(def->steps[i].metadata, "when");
    if (guard && agenda_validate_condition(guard)) return "invalid_condition";
    if (yyjson_arr_size(deps) > MAX_STEPS) return "too_large";
    size_t j, n;
    yyjson_val *dependency;
    yyjson_arr_foreach(deps, j, n, dependency) {
      const char *other = string(dependency, MAX_COMPONENT);
      if (!component(other)) return "invalid_definition";
      size_t pos = step_index(def, other);
      if (pos == def->count) return "missing_prerequisite";
      if (s->requires[pos]) return "duplicate_prerequisite";
      s->requires[pos] = true;
      s->requires_order[s->requires_count++] = (uint8_t)pos;
    }
  }
  return finish_definition(def);
}

static bool read_snapshot(yyjson_val *input, snapshot *s) {
  yyjson_val *revision = yyjson_obj_get(input, "revision");
  s->vertices = yyjson_obj_get(input, "vertices");
  s->edges = yyjson_obj_get(input, "edges");
  if (!yyjson_equals_str(yyjson_obj_get(input, "namespace"), NS) || !yyjson_is_uint(revision) ||
      !yyjson_is_arr(s->vertices) || !yyjson_is_arr(s->edges)) return false;
  s->revision = yyjson_get_uint(revision);
  return true;
}

static yyjson_val *record(yyjson_val *entries, const char *record_id) {
  size_t i, count;
  yyjson_val *v;
  yyjson_arr_foreach(entries, i, count, v) {
    if (yyjson_equals_str(yyjson_obj_get(v, "id"), record_id)) return v;
  }
  return NULL;
}

static yyjson_val *attributes(yyjson_val *vertex, const char *kind) {
  if (!yyjson_equals_str(yyjson_obj_get(vertex, "kind"), kind)) return NULL;
  yyjson_val *attrs = yyjson_obj_get(vertex, "attributes");
  return yyjson_is_obj(attrs) ? attrs : NULL;
}

static bool edge_type(yyjson_val *edge, const char *type, const char *from, const char *to) {
  return yyjson_equals_str(yyjson_obj_get(edge, "type"), type) &&
         yyjson_equals_str(yyjson_obj_get(edge, "from"), from) &&
         yyjson_equals_str(yyjson_obj_get(edge, "to"), to);
}

static int load_definition(const snapshot *s, definition *def) {
  char definition_id[ID_SIZE];
  id(definition_id, "definition", def->id, def->version, NULL, NULL);
  yyjson_val *vertex = record(s->vertices, definition_id);
  if (!vertex) return EXT_AGENDA_NOT_FOUND;
  yyjson_val *attrs = attributes(vertex, NS "/definition");
  def->metadata = yyjson_obj_get(attrs, "metadata");
  const char *digest = text(attrs, "digest", 64);
  if (!digest || !yyjson_equals_str(yyjson_obj_get(attrs, "definition_id"), def->id) ||
      !yyjson_equals_str(yyjson_obj_get(attrs, "version"), def->version) ||
      (def->metadata && (!yyjson_is_obj(def->metadata) || !agenda_graph_value(def->metadata)))) return EXT_AGENDA_INVALID;

  size_t i, count;
  yyjson_val *edge;
  bool positions[MAX_STEPS][MAX_STEPS] = {{false}};
  yyjson_arr_foreach(s->edges, i, count, edge) {
    if (!yyjson_equals_str(yyjson_obj_get(edge, "type"), NS "/has-step") ||
        !yyjson_equals_str(yyjson_obj_get(edge, "from"), definition_id)) continue;
    const char *target = text(edge, "to", ID_SIZE - 1);
    if (!target || def->count == MAX_STEPS) return EXT_AGENDA_INVALID;
    yyjson_val *step_attrs = attributes(record(s->vertices, target), NS "/step");
    yyjson_val *position = yyjson_obj_get(step_attrs, "position");
    if (!yyjson_is_uint(position) || yyjson_get_uint(position) >= MAX_STEPS) return EXT_AGENDA_INVALID;
    step *item = &def->steps[yyjson_get_uint(position)];
    if (item->id || !read_step(step_attrs, "step_id", item)) return EXT_AGENDA_INVALID;
    ++def->count;
    char step_id[ID_SIZE];
    id(step_id, "step", def->id, def->version, item->id, NULL);
    if (strcmp(step_id, target)) return EXT_AGENDA_INVALID;
  }

  char step_ids[MAX_STEPS][ID_SIZE];
  for (i = 0; i < def->count; ++i) {
    if (!def->steps[i].id) return EXT_AGENDA_INVALID;
    for (size_t j = 0; j < i; ++j)
      if (!strcmp(def->steps[i].id, def->steps[j].id)) return EXT_AGENDA_INVALID;
    id(step_ids[i], "step", def->id, def->version, def->steps[i].id, NULL);
  }
  yyjson_arr_foreach(s->edges, i, count, edge) {
    if (!yyjson_equals_str(yyjson_obj_get(edge, "type"), NS "/requires")) continue;
    yyjson_val *from = yyjson_obj_get(edge, "from"), *to = yyjson_obj_get(edge, "to");
    size_t child = 0;
    while (child < def->count && !yyjson_equals_str(from, step_ids[child])) ++child;
    if (child == def->count) continue;
    size_t parent = 0;
    while (parent < def->count && !yyjson_equals_str(to, step_ids[parent])) ++parent;
    step *item = &def->steps[child];
    yyjson_val *position = yyjson_obj_get(yyjson_obj_get(edge, "attributes"), "position");
    uint64_t slot = yyjson_get_uint(position);
    if (parent == def->count || item->requires[parent] || !yyjson_is_uint(position) ||
        slot >= MAX_STEPS || positions[child][slot]) return EXT_AGENDA_INVALID;
    item->requires[parent] = true;
    item->requires_order[slot] = (uint8_t)parent;
    ++item->requires_count;
    positions[child][slot] = true;
  }
  for (i = 0; i < def->count; ++i)
    for (size_t j = 0; j < def->steps[i].requires_count; ++j)
      if (!positions[i][j]) return EXT_AGENDA_INVALID;
  if (finish_definition(def) || strcmp(def->digest, digest)) return EXT_AGENDA_INVALID;
  return EXT_AGENDA_OK;
}

static work_state parse_state(yyjson_val *value) {
  for (size_t i = PENDING; i <= FAILED; ++i)
    if (yyjson_equals_str(value, work_names[i])) return (work_state)i;
  return ABSENT;
}

/* An unstarted step can never run once a prerequisite failed without a retry,
 * directly or through another such step. Prerequisites precede their
 * dependents in the execution order. */
static void mark_unreachable(const run *r, bool unreachable[MAX_STEPS]) {
  for (size_t pos = 0; pos < r->def.count; ++pos) {
    size_t i = r->def.execution_order[pos];
    unreachable[i] = false;
    if (r->items[i].state != ABSENT) continue;
    for (size_t j = 0; j < r->def.count && !unreachable[i]; ++j) {
      const work *w = &r->items[j];
      unreachable[i] = r->def.steps[i].requires[j] && ((w->state == FAILED && !w->retriable) || unreachable[j]);
    }
  }
}

static const char *run_state(const run *r) {
  if (r->cancelled) return "cancelled";
  bool pending = false, critical_failure = false, retry = false;
  bool unreachable[MAX_STEPS];
  mark_unreachable(r, unreachable);
  for (size_t i = 0; i < r->def.count; ++i) {
    const work *w = &r->items[i];
    if (w->state == UNKNOWN) return "blocked";
    if (w->state == FAILED) {
      critical_failure |= r->def.steps[i].critical;
      retry |= w->retriable;
    } else if (unreachable[i]) {
      /* An optional step that cannot run is finished; a required one fails the run. */
      critical_failure |= r->def.steps[i].critical;
    } else if (w->state != SUCCEEDED && w->state != SKIPPED) {
      pending = true;
    }
  }
  if (critical_failure) return retry ? "attention" : (r->explicit_dispatch ? "blocked" : "failed");
  return pending ? "running" : "completed";
}

static bool satisfies(work_state state) {
  return state == SUCCEEDED || state == SKIPPED;
}

static int load_run(const snapshot *s, run *r) {
  char run_id[ID_SIZE], link[ID_SIZE], def_id[ID_SIZE];
  id(run_id, "run", r->id, NULL, NULL, NULL);
  yyjson_val *vertex = record(s->vertices, run_id);
  if (!vertex) return EXT_AGENDA_NOT_FOUND;
  yyjson_val *attrs = attributes(vertex, NS "/run");
  r->def.id = text(attrs, "definition_id", MAX_COMPONENT);
  r->def.version = text(attrs, "version", MAX_COMPONENT);
  yyjson_val *mode = yyjson_obj_get(attrs, "dispatch");
  r->explicit_dispatch = yyjson_equals_str(mode, "explicit");
  r->cancelled = yyjson_equals_str(yyjson_obj_get(attrs, "state"), "cancelled");
  if (!component(r->def.id) || !component(r->def.version) ||
      (mode && !r->explicit_dispatch) ||
      !yyjson_equals_str(yyjson_obj_get(attrs, "run_id"), r->id)) return EXT_AGENDA_INVALID;
  id(def_id, "definition", r->def.id, r->def.version, NULL, NULL);
  id(link, "instance-of", r->id, NULL, NULL, NULL);
  if (!edge_type(record(s->edges, link), NS "/instance-of", run_id, def_id) ||
      load_definition(s, &r->def) ||
      !yyjson_equals_str(yyjson_obj_get(attrs, "digest"), r->def.digest)) return EXT_AGENDA_INVALID;

  size_t active = 0;
  for (size_t i = 0; i < r->def.count; ++i) {
    const step *step = &r->def.steps[i];
    char work_id[ID_SIZE], step_id[ID_SIZE];
    id(work_id, "work", r->id, step->id, NULL, NULL);
    yyjson_val *item = record(s->vertices, work_id);
    if (!item) continue;
    yyjson_val *a = attributes(item, NS "/work");
    id(link, "has-work", r->id, step->id, NULL, NULL);
    if (!edge_type(record(s->edges, link), NS "/has-work", run_id, work_id)) return EXT_AGENDA_INVALID;
    id(step_id, "step", r->def.id, r->def.version, step->id, NULL);
    id(link, "executes", r->id, step->id, NULL, NULL);
    if (!edge_type(record(s->edges, link), NS "/executes", work_id, step_id)) return EXT_AGENDA_INVALID;
    work *w = &r->items[i];
    w->state = parse_state(yyjson_obj_get(a, "state"));
    w->claim = text(a, "claim_id", MAX_COMPONENT);
    w->result_ref = text(a, "result_ref", 1024);
    w->error_code = text(a, "error_code", MAX_COMPONENT);
    w->output = yyjson_obj_get(a, "output");
    w->metadata = yyjson_obj_get(a, "metadata");
    yyjson_val *retry = yyjson_obj_get(a, "retriable");
    yyjson_val *deadline_outcome = yyjson_obj_get(a, "deadline_outcome");
    uint64_t attempt;
    if (!optional_message(a, "message", &w->message) || !optional_message(a, "error", &w->error) ||
        (w->metadata && (!yyjson_is_obj(w->metadata) || !agenda_graph_value(w->metadata))) ||
        !optional_uint(a, "attempt", UINT32_MAX, &attempt) ||
        !optional_uint(a, "next_retry_at", MAX_GRAPH_INT, &w->next_retry_at) ||
        !optional_uint(a, "deadline_at", MAX_GRAPH_INT, &w->deadline_at) ||
        (retry && !yyjson_is_bool(retry)) ||
        (deadline_outcome && (!w->deadline_at || !yyjson_equals_str(deadline_outcome, "succeeded"))))
      return EXT_AGENDA_INVALID;
    w->attempt = (uint32_t)attempt;
    w->retriable = yyjson_get_bool(retry);
    w->deadline_completes = deadline_outcome != NULL;
    if (!w->state || (yyjson_obj_get(a, "result_ref") && !graph_text(w->result_ref)) ||
        (w->output && (w->state != SUCCEEDED || !agenda_graph_value(w->output))) ||
        (yyjson_obj_get(a, "error_code") && (w->state != FAILED || !component(w->error_code))) ||
        ((w->retriable || w->next_retry_at) && w->state != FAILED) ||
        (w->deadline_at && w->state != WAITING && w->state != DEFERRED) ||
        !yyjson_equals_str(yyjson_obj_get(a, "run_id"), r->id) ||
        !yyjson_equals_str(yyjson_obj_get(a, "step_id"), step->id)) return EXT_AGENDA_INVALID;
    if (step->signal) {
      if (!w->attempt || yyjson_obj_get(a, "claim_id") || (w->state != WAITING && !satisfies(w->state) && w->state != FAILED) ||
          !yyjson_equals_str(yyjson_obj_get(a, "signal"), step->signal)) return EXT_AGENDA_INVALID;
    } else if (w->state == WAITING || (w->state == PENDING ? yyjson_obj_get(a, "claim_id") != NULL :
                                                                        (!w->attempt || !component(w->claim))) ||
               (step->contract && (!yyjson_equals_str(yyjson_obj_get(a, "contract"), step->contract) ||
                                  !yyjson_equals_str(yyjson_obj_get(a, "operation"), step->operation))) ||
               (step->child_definition_id &&
                (!yyjson_equals_str(yyjson_obj_get(a, "child_definition_id"), step->child_definition_id) ||
                 !yyjson_equals_str(yyjson_obj_get(a, "child_version"), step->child_version)))) {
      return EXT_AGENDA_INVALID;
    }
    if (w->state < SUCCEEDED) ++active;
  }
  for (size_t i = 0; i < r->def.count; ++i)
    if (r->items[i].state)
      for (size_t j = 0; j < r->def.count; ++j)
        if (r->def.steps[i].requires[j] && !satisfies(r->items[j].state)) return EXT_AGENDA_INVALID;
  if ((!r->explicit_dispatch && active > 1) ||
      !yyjson_equals_str(yyjson_obj_get(attrs, "state"), run_state(r))) return EXT_AGENDA_INVALID;
  return EXT_AGENDA_OK;
}

static bool is_ready(const run *r, size_t i, uint64_t now) {
  const work *w = &r->items[i];
  if (w->state && (w->state != FAILED || !w->retriable || now < w->next_retry_at)) return false;
  for (size_t j = 0; j < r->def.count; ++j)
    if (r->def.steps[i].requires[j] && !satisfies(r->items[j].state)) return false;
  return true;
}

static bool can_advance(const run *r) {
  if (r->cancelled || !strcmp(run_state(r), "completed")) return false;
  for (size_t i = 0; i < r->def.count; ++i)
    if (r->items[i].state == UNKNOWN) return false;
  return true;
}

static bool read_timing(yyjson_val *value, event *e) {
  if (!optional_uint(value, "now", MAX_GRAPH_INT, &e->now) ||
      !optional_uint(value, "deadline_at", MAX_GRAPH_INT, &e->deadline_at)) return false;
  yyjson_val *deadline_outcome = yyjson_obj_get(value, "deadline_outcome");
  if (deadline_outcome && (!e->deadline_at || !yyjson_equals_str(deadline_outcome, "succeeded"))) return false;
  e->deadline_completes = deadline_outcome != NULL;
  return true;
}

static bool read_work_id(yyjson_val *value, event *e) {
  e->work_id = text(value, "work_id", ID_SIZE - 1);
  char prefix[ID_SIZE];
  id(prefix, "work", e->run_id, "", NULL, NULL);
  size_t len = strlen(prefix);
  if (!e->work_id || strncmp(e->work_id, prefix, len) || !component(e->work_id + len)) return false;
  e->step_id = e->work_id + len;
  uint64_t attempt;
  if (!optional_uint(value, "attempt", UINT32_MAX, &attempt) ||
      (yyjson_obj_get(value, "attempt") && !attempt)) return false;
  e->attempt = attempt ? (uint32_t)attempt : 1;
  return true;
}

static bool read_outcome(yyjson_val *value, event *e) {
  e->outcome = parse_state(yyjson_obj_get(value, "outcome"));
  if (e->outcome != SUCCEEDED && e->outcome != SKIPPED && e->outcome != FAILED &&
      e->outcome != DEFERRED && (e->kind != COMPLETE || e->outcome != UNKNOWN)) return false;
  if (!read_timing(value, e) || (e->deadline_at && e->outcome != DEFERRED)) return false;
  yyjson_val *retry = yyjson_obj_get(value, "retriable");
  if (retry && (!yyjson_is_bool(retry) || e->outcome != FAILED)) return false;
  e->has_retriable = retry != NULL;
  e->retriable = yyjson_get_bool(retry);
  e->result_ref = text(value, "result_ref", 1024);
  e->output = yyjson_obj_get(value, "output");
  e->metadata = yyjson_obj_get(value, "metadata");
  e->definition_id = text(value, "definition_id", MAX_COMPONENT);
  if (yyjson_obj_get(value, "definition_id") && !component(e->definition_id)) return false;
  if (e->output && (e->outcome != SUCCEEDED || !graph_payload(e->output))) return false;
  if (e->metadata && (!yyjson_is_obj(e->metadata) || !graph_payload(e->metadata))) return false;
  if (!optional_message(value, "message", &e->message) || !optional_message(value, "error", &e->error) ||
      !optional_uint(value, "next_retry_at", MAX_GRAPH_INT, &e->next_retry_at)) return false;
  if (e->next_retry_at && e->outcome != FAILED) return false;
  return !yyjson_obj_get(value, "result_ref") || graph_text(e->result_ref);
}

static int parse_event(yyjson_val *value, event *e, run *r) {
  size_t kind = 0;
  yyjson_val *tag = yyjson_obj_get(value, "kind");
  while (kind < sizeof(event_names) / sizeof(event_names[0]) && !yyjson_equals_str(tag, event_names[kind])) ++kind;
  if (kind == sizeof(event_names) / sizeof(event_names[0])) return EXT_AGENDA_INVALID;
  e->kind = (event_kind)kind;
  e->id = text(value, "id", MAX_COMPONENT);
  e->run_id = r->id = text(value, "run_id", MAX_COMPONENT);
  if (!component(e->id) || !component(r->id)) return EXT_AGENDA_INVALID;

  switch (e->kind) {
    case START: {
      if (!FIELDS(value, "kind", "id", "run_id", "definition", "dispatch")) return EXT_AGENDA_INVALID;
      yyjson_val *dispatch = yyjson_obj_get(value, "dispatch");
      r->explicit_dispatch = yyjson_equals_str(dispatch, "explicit");
      if (dispatch && !r->explicit_dispatch) return EXT_AGENDA_INVALID;
      const char *diagnostic = parse_definition(yyjson_obj_get(value, "definition"), &r->def);
      if (diagnostic) return !strcmp(diagnostic, "too_large") ? EXT_AGENDA_TOO_LARGE : EXT_AGENDA_INVALID;
      break;
    }
    case ADVANCE:
      e->step_id = text(value, "step_id", MAX_COMPONENT);
      if (!FIELDS(value, "kind", "id", "run_id", "step_id", "now", "deadline_at", "deadline_outcome") ||
          !component(e->step_id) || !read_timing(value, e)) return EXT_AGENDA_INVALID;
      break;
    case CLAIM: {
      if (!FIELDS(value, "kind", "id", "run_id", "work_id", "claim_id", "attempt", "package", "context", "guard_outcomes") ||
          !read_work_id(value, e)) return EXT_AGENDA_INVALID;
      e->claim = text(value, "claim_id", MAX_COMPONENT);
      e->context = yyjson_obj_get(value, "context");
      e->guard_outcomes = yyjson_obj_get(value, "guard_outcomes");
      if (!component(e->claim)) return EXT_AGENDA_INVALID;
      if (e->guard_outcomes && !yyjson_is_obj(e->guard_outcomes)) return EXT_AGENDA_INVALID;
      yyjson_val *package = yyjson_obj_get(value, "package");
      if (package) {
        e->package_ns = text(package, "namespace", 255);
        e->package_id = text(package, "id", 1024);
        if (!FIELDS(package, "namespace", "id") || !graph_namespace(e->package_ns) || !graph_text(e->package_id))
          return EXT_AGENDA_INVALID;
      }
      break;
    }
    case COMPLETE:
      e->claim = text(value, "claim_id", MAX_COMPONENT);
      if (!FIELDS(value, "kind", "id", "run_id", "definition_id", "work_id", "claim_id", "attempt", "outcome", "result_ref",
                  "now", "deadline_at", "deadline_outcome", "retriable", "output", "metadata", "message", "error", "next_retry_at") ||
          !component(e->claim) || !read_work_id(value, e) || !read_outcome(value, e)) return EXT_AGENDA_INVALID;
      break;
    case SIGNAL:
      e->signal = text(value, "signal", MAX_COMPONENT);
      if (!FIELDS(value, "kind", "id", "run_id", "definition_id", "work_id", "signal", "attempt", "outcome", "result_ref",
                  "now", "deadline_at", "deadline_outcome", "retriable", "output", "metadata", "message", "error", "next_retry_at") ||
          !component(e->signal) || !read_work_id(value, e) || !read_outcome(value, e)) return EXT_AGENDA_INVALID;
      break;
    case TIMEOUT:
      if (!FIELDS(value, "kind", "id", "run_id", "work_id", "attempt", "now") ||
          !read_work_id(value, e) || !read_timing(value, e) || !e->now) return EXT_AGENDA_INVALID;
      break;
    case CANCEL:
    case RETIRE:
      if (!FIELDS(value, "kind", "id", "run_id")) return EXT_AGENDA_INVALID;
      break;
  }
  ext_hash hash;
  ext_hash_init(&hash);
  hash_text(&hash, HASH_DOMAIN "/event/1");
  hash_text(&hash, event_names[kind]);
  hash_text(&hash, e->id);
  hash_text(&hash, e->run_id);
  hash_text(&hash, e->definition_id);
  hash_text(&hash, r->def.digest);
  hash_text(&hash, e->step_id);
  hash_text(&hash, e->work_id);
  hash_text(&hash, e->claim);
  hash_text(&hash, e->signal);
  hash_text(&hash, e->package_ns);
  hash_text(&hash, e->package_id);
  hash_text(&hash, work_names[e->outcome]);
  hash_text(&hash, e->result_ref);
  hash_text(&hash, e->message);
  hash_text(&hash, e->error);
  agenda_hash_json(&hash, e->output);
  agenda_hash_json(&hash, e->metadata);
  agenda_hash_json(&hash, e->guard_outcomes);
  /* A replayed claim rebuilds its invocation, so it must carry the same context. */
  if (e->kind == CLAIM) agenda_hash_json(&hash, e->context);
  hash_uint(&hash, e->attempt);
  hash_uint(&hash, e->now);
  hash_uint(&hash, e->deadline_at);
  hash_uint(&hash, e->next_retry_at);
  hash_uint(&hash, e->has_retriable ? 1u + e->retriable : 0u);
  hash_uint(&hash, e->deadline_completes);
  hash_uint(&hash, r->explicit_dispatch);
  hash_finish(&hash, e->digest);
  return EXT_AGENDA_OK;
}

static void put(output *o, yyjson_mut_val *obj, const char *key, const char *value) {
  if (value && !yyjson_mut_obj_add_strcpy(o->doc, obj, key, value)) o->failed = true;
}

static void put_value(output *o, yyjson_mut_val *obj, const char *key, yyjson_val *value) {
  if (value && !yyjson_mut_obj_add_val(o->doc, obj, key, yyjson_val_mut_copy(o->doc, value))) o->failed = true;
}

static yyjson_mut_val *vertex(output *o, const char *vertex_id, const char *kind) {
  yyjson_mut_val *v = yyjson_mut_arr_add_obj(o->doc, o->vertices);
  put(o, v, "id", vertex_id);
  put(o, v, "kind", kind);
  yyjson_mut_val *a = yyjson_mut_obj_add_obj(o->doc, v, "attributes");
  if (!a) o->failed = true;
  return a;
}

static void edge(output *o, const char *edge_id, const char *type, const char *from, const char *to) {
  yyjson_mut_val *v = yyjson_mut_arr_add_obj(o->doc, o->edges);
  put(o, v, "id", edge_id);
  put(o, v, "type", type);
  put(o, v, "from", from);
  put(o, v, "to", to);
}

static void write_definition(output *o, const definition *def, const char *def_id) {
  yyjson_mut_val *a = vertex(o, def_id, NS "/definition");
  put(o, a, "definition_id", def->id);
  put(o, a, "version", def->version);
  put(o, a, "digest", def->digest);
  put_value(o, a, "metadata", def->metadata);
  for (size_t i = 0; i < def->count; ++i) {
    const step *s = &def->steps[i];
    char step_id[ID_SIZE], link[ID_SIZE];
    id(step_id, "step", def->id, def->version, s->id, NULL);
    a = vertex(o, step_id, NS "/step");
    put(o, a, "step_id", s->id);
    put(o, a, "label", s->label);
    put(o, a, "kind", s->signal ? "wait" : (s->child_definition_id ? "child" : "invoke"));
    put(o, a, "signal", s->signal);
    put(o, a, "contract", s->contract);
    put(o, a, "operation", s->operation);
    put_value(o, a, "input", s->bindings);
    put_value(o, a, "metadata", s->metadata);
    if (s->child_definition_id) {
      yyjson_mut_val *child = yyjson_mut_obj_add_obj(o->doc, a, "child");
      put(o, child, "definition_id", s->child_definition_id);
      put(o, child, "version", s->child_version);
      if (!child || !yyjson_mut_obj_add_bool(o->doc, child, "await", s->child_await)) o->failed = true;
    }
    if (!yyjson_mut_obj_add_uint(o->doc, a, "position", i) ||
        !yyjson_mut_obj_add_bool(o->doc, a, "critical", s->critical) ||
        !yyjson_mut_obj_add_bool(o->doc, a, "retriable", s->retriable)) o->failed = true;
    if (s->max_attempts) {
      yyjson_mut_val *policy = yyjson_mut_obj_add_obj(o->doc, a, "retry_policy");
      if (!policy || !yyjson_mut_obj_add_bool(o->doc, policy, "enabled", s->retry_enabled) ||
          !yyjson_mut_obj_add_bool(o->doc, policy, "idempotent", s->retry_idempotent) ||
          !yyjson_mut_obj_add_uint(o->doc, policy, "max_attempts", s->max_attempts) ||
          !yyjson_mut_obj_add_uint(o->doc, policy, "backoff_seconds", s->backoff_seconds)) o->failed = true;
    }
    id(link, "has-step", def->id, def->version, s->id, NULL);
    edge(o, link, NS "/has-step", def_id, step_id);
    for (size_t j = 0; j < s->requires_count; ++j) {
      char target[ID_SIZE];
      const char *prerequisite = def->steps[s->requires_order[j]].id;
      id(target, "step", def->id, def->version, prerequisite, NULL);
      id(link, "requires", def->id, def->version, s->id, prerequisite);
      edge(o, link, NS "/requires", step_id, target);
      if (!o->failed) {
        yyjson_mut_val *entry = yyjson_mut_arr_get_last(o->edges);
        yyjson_mut_val *attrs = yyjson_mut_obj_add_obj(o->doc, entry, "attributes");
        if (!attrs || !yyjson_mut_obj_add_uint(o->doc, attrs, "position", j)) o->failed = true;
      }
    }
  }
}

static void write_run(output *o, const run *r, const char *run_id) {
  yyjson_mut_val *a = vertex(o, run_id, NS "/run");
  put(o, a, "run_id", r->id);
  put(o, a, "definition_id", r->def.id);
  put(o, a, "version", r->def.version);
  put(o, a, "digest", r->def.digest);
  put(o, a, "state", run_state(r));
  if (r->explicit_dispatch) put(o, a, "dispatch", "explicit");
}

static void write_metadata(output *o, yyjson_mut_val *a, const work *w) {
  if (!w->previous_metadata) {
    put_value(o, a, "metadata", w->metadata);
    return;
  }
  yyjson_mut_val *merged = yyjson_mut_obj_add_obj(o->doc, a, "metadata");
  if (!merged) o->failed = true;
  size_t i, count;
  yyjson_val *key, *value;
  yyjson_obj_foreach(w->previous_metadata, i, count, key, value) {
    const char *name = yyjson_get_str(key);
    if (!yyjson_obj_get(w->metadata, name)) put_value(o, merged, name, value);
  }
  yyjson_obj_foreach(w->metadata, i, count, key, value)
    put_value(o, merged, yyjson_get_str(key), value);
  if (!o->failed) {
    size_t len;
    char *bytes = yyjson_mut_val_write(merged, 0, &len);
    if (!bytes) o->failed = true;
    else if (len > MAX_VALUE_BYTES || yyjson_mut_obj_size(merged) > 256) o->too_large = true;
    free(bytes);
  }
}

static void child_run_id(const run *r, const step *s, uint32_t attempt, char digest[65]) {
  ext_hash hash;
  ext_hash_init(&hash);
  hash_text(&hash, HASH_DOMAIN "/child/1");
  hash_text(&hash, r->id);
  hash_text(&hash, s->id);
  hash_uint(&hash, attempt);
  hash_finish(&hash, digest);
}

static void write_work(output *o, const run *r, size_t i, const char *work_id) {
  const work *w = &r->items[i];
  const step *s = &r->def.steps[i];
  yyjson_mut_val *a = vertex(o, work_id, NS "/work");
  put(o, a, "run_id", r->id);
  put(o, a, "step_id", s->id);
  put(o, a, "state", work_names[w->state]);
  put(o, a, "claim_id", w->claim);
  put(o, a, "result_ref", w->result_ref);
  put(o, a, "error_code", w->error_code);
  put(o, a, "message", w->message);
  put(o, a, "error", w->error);
  put_value(o, a, "output", w->output);
  write_metadata(o, a, w);
  if (w->attempt && !yyjson_mut_obj_add_uint(o->doc, a, "attempt", w->attempt)) o->failed = true;
  if (w->retriable && !yyjson_mut_obj_add_true(o->doc, a, "retriable")) o->failed = true;
  if (w->next_retry_at && !yyjson_mut_obj_add_uint(o->doc, a, "next_retry_at", w->next_retry_at)) o->failed = true;
  if (w->deadline_at && !yyjson_mut_obj_add_uint(o->doc, a, "deadline_at", w->deadline_at)) o->failed = true;
  if (w->deadline_completes) put(o, a, "deadline_outcome", "succeeded");
  put(o, a, "contract", s->contract);
  put(o, a, "operation", s->operation);
  put(o, a, "signal", s->signal);
  if (s->child_definition_id) {
    put(o, a, "child_definition_id", s->child_definition_id);
    put(o, a, "child_version", s->child_version);
    if (w->attempt) {
      char child[65];
      child_run_id(r, s, w->attempt, child);
      put(o, a, "child_run_id", child);
    }
  }
}

static void stage_work(output *o, run *r, size_t i, const char *run_id, const event *e) {
  const step *s = &r->def.steps[i];
  work *w = &r->items[i];
  bool existed = w->state != ABSENT;
  uint32_t attempt = w->attempt;
  *w = (work){.state = s->signal ? WAITING : PENDING, .attempt = attempt};
  if (s->signal) {
    ++w->attempt;
    if (e) {
      w->deadline_at = e->deadline_at;
      w->deadline_completes = e->deadline_completes;
    }
  }

  char work_id[ID_SIZE], step_id[ID_SIZE], link[ID_SIZE];
  id(work_id, "work", r->id, s->id, NULL, NULL);
  write_work(o, r, i, work_id);
  if (existed) return;
  id(step_id, "step", r->def.id, r->def.version, s->id, NULL);
  id(link, "has-work", r->id, s->id, NULL, NULL);
  edge(o, link, NS "/has-work", run_id, work_id);
  id(link, "executes", r->id, s->id, NULL, NULL);
  edge(o, link, NS "/executes", work_id, step_id);
}

static bool has_active_work(const run *r) {
  for (size_t i = 0; i < r->def.count; ++i)
    if (r->items[i].state > ABSENT && r->items[i].state < SUCCEEDED) return true;
  return false;
}

static void stage_next(output *o, run *r, const char *run_id) {
  if (r->explicit_dispatch || !can_advance(r) || has_active_work(r)) return;
  for (size_t i = 0; i < r->def.count; ++i)
    if (r->items[i].state == FAILED && r->def.steps[i].critical) return;
  for (size_t pos = 0; pos < r->def.count; ++pos) {
    size_t i = r->def.execution_order[pos];
    if (r->items[i].state == ABSENT && is_ready(r, i, 0)) {
      stage_work(o, r, i, run_id, NULL);
      return;
    }
  }
}

static bool can_retry(const step *s, uint32_t attempts, const event *e) {
  if (attempts == UINT32_MAX || (e->has_retriable && !e->retriable)) return false;
  if (s->max_attempts) return s->retry_enabled && s->retry_idempotent && attempts < s->max_attempts;
  return e->has_retriable ? e->retriable : s->retriable;
}

static int finish_work(work *w, const step *s, const event *e) {
  w->retriable = e->outcome == FAILED && can_retry(s, w->attempt, e);
  uint64_t delay = s->max_attempts ? s->backoff_seconds : 0;
  if (w->retriable && delay && (!e->now || delay > MAX_GRAPH_INT - e->now)) return EXT_AGENDA_INVALID;
  uint64_t policy_time = e->now + delay;
  w->next_retry_at = w->retriable ? (e->next_retry_at > policy_time ? e->next_retry_at : policy_time) : 0;
  w->state = e->kind == SIGNAL && e->outcome == DEFERRED ? WAITING : e->outcome;
  w->result_ref = e->result_ref;
  w->message = e->message;
  w->error = e->error;
  w->output = e->output;
  w->previous_metadata = e->outcome == DEFERRED ? w->metadata : NULL;
  w->metadata = e->metadata;
  if (e->outcome != DEFERRED || e->deadline_at) {
    w->deadline_at = e->deadline_at;
    w->deadline_completes = e->deadline_completes;
  }
  return EXT_AGENDA_OK;
}

static int update_work(run *r, const event *e, size_t i) {
  work *w = &r->items[i];
  switch (e->kind) {
    case CLAIM:
      if (w->state != PENDING || w->attempt == UINT32_MAX || e->attempt != w->attempt + 1)
        return EXT_AGENDA_CHANGED;
      w->state = CLAIMED;
      w->attempt = e->attempt;
      w->claim = e->claim;
      return EXT_AGENDA_OK;
    case COMPLETE:
      if ((w->state != CLAIMED && w->state != DEFERRED &&
           (w->state != UNKNOWN || e->outcome == UNKNOWN || e->outcome == DEFERRED)) ||
          e->attempt != w->attempt || strcmp(w->claim, e->claim)) return EXT_AGENDA_CHANGED;
      return finish_work(w, &r->def.steps[i], e);
    case SIGNAL:
      if (w->state != WAITING || e->attempt != w->attempt ||
          strcmp(r->def.steps[i].signal, e->signal)) return EXT_AGENDA_CHANGED;
      return finish_work(w, &r->def.steps[i], e);
    case TIMEOUT:
      if ((w->state != WAITING && w->state != DEFERRED) || e->attempt != w->attempt ||
          !w->deadline_at || e->now < w->deadline_at) return EXT_AGENDA_CHANGED;
      w->state = w->deadline_completes ? SUCCEEDED : FAILED;
      w->message = NULL;
      w->error = w->deadline_completes ? NULL : "Wait deadline exceeded.";
      w->deadline_at = 0;
      w->deadline_completes = false;
      return EXT_AGENDA_OK;
    default:
      return EXT_AGENDA_INVALID;
  }
}

static yyjson_val *prior_output(const char *name, size_t len, void *data) {
  run *r = data;
  for (size_t i = 0; i < r->def.count; ++i) {
    const char *id = r->def.steps[i].id;
    if (strlen(id) == len && !memcmp(id, name, len)) return r->items[i].output;
  }
  return NULL;
}

static int prepare_invocation(run *r, const event *e, size_t i, yyjson_mut_val *root, output *o, bool *needs_driver) {
  const step *s = &r->def.steps[i];
  yyjson_val *guard = yyjson_obj_get(s->metadata, "when");
  if (e->guard_outcomes && !guard) return EXT_AGENDA_INVALID;
  if (!yyjson_obj_size(s->bindings) && !guard && !s->child_definition_id) return EXT_AGENDA_OK;
  yyjson_mut_val *invocation = yyjson_mut_obj_add_obj(o->doc, root, "invocation");
  if (!invocation) return EXT_AGENDA_IO;
  int rc = agenda_resolve_bound(s->bindings, e->context, prior_output, r, o->doc, invocation);
  if (rc) return rc;
  work *w = &r->items[i];
  if (yyjson_mut_obj_get(invocation, "error")) {
    w->state = FAILED;
    w->error_code = "unresolved_required_input";
    return EXT_AGENDA_OK;
  }
  if (guard) {
    yyjson_mut_val *condition = yyjson_mut_obj_add_obj(o->doc, invocation, "condition");
    if (!condition) return EXT_AGENDA_IO;
    rc = agenda_evaluate_bound(guard, e->guard_outcomes, o->doc, condition);
    if (rc) return rc;
    const char *outcome = yyjson_mut_get_str(yyjson_mut_obj_get(condition, "outcome"));
    if (!outcome) return EXT_AGENDA_INVALID;
    if (!strcmp(outcome, "needs_driver")) {
      *needs_driver = true;
      return EXT_AGENDA_OK;
    }
    if (!strcmp(outcome, "not_matched")) {
      w->state = SKIPPED;
      w->message = "Step condition did not match.";
      return EXT_AGENDA_OK;
    }
    if (!strcmp(outcome, "error")) {
      w->state = FAILED;
      w->error_code = "condition_failed";
      return EXT_AGENDA_OK;
    }
    if (strcmp(outcome, "matched")) return EXT_AGENDA_INVALID;
  }
  if (s->child_definition_id) {
    char digest[65];
    child_run_id(r, s, e->attempt, digest);
    yyjson_mut_val *child = yyjson_mut_obj_add_obj(o->doc, invocation, "child");
    put(o, child, "child_run_id", digest);
    put(o, child, "child_flow_key", s->child_definition_id);
    put(o, child, "child_version", s->child_version);
    put(o, child, "parent_flow_key", r->def.id);
    put(o, child, "parent_run_id", r->id);
    put(o, child, "parent_step_id", s->id);
    if (!yyjson_mut_obj_add_uint(o->doc, child, "parent_attempt", e->attempt) ||
        !yyjson_mut_obj_add_bool(o->doc, child, "await", s->child_await)) return EXT_AGENDA_IO;
  }
  return o->failed ? EXT_AGENDA_IO : EXT_AGENDA_OK;
}

static bool fits_records(yyjson_val *existing, yyjson_mut_val *changed) {
  size_t count = yyjson_arr_size(existing);
  size_t i, n;
  yyjson_mut_val *item;
  yyjson_mut_arr_foreach(changed, i, n, item) {
    const char *name = yyjson_mut_get_str(yyjson_mut_obj_get(item, "id"));
    if (!name || (!record(existing, name) && ++count > MAX_RECORDS)) return false;
  }
  return true;
}

static bool callback_capacity(const snapshot *s, const run *r) {
  size_t i, n, callbacks = 0;
  yyjson_val *item;
  yyjson_arr_foreach(s->vertices, i, n, item) {
    yyjson_val *a = attributes(item, NS "/event");
    if (!yyjson_equals_str(yyjson_obj_get(a, "run_id"), r->id)) continue;
    yyjson_val *kind = yyjson_obj_get(a, "kind");
    if ((yyjson_equals_str(kind, "complete") || yyjson_equals_str(kind, "signal")) && ++callbacks >= 1024)
      return false;
  }
  return true;
}

static bool in_flight(work_state state) {
  return state == CLAIMED || state == DEFERRED || state == UNKNOWN;
}

/* Whether a record ID is <kind>/<run> or <kind>/<run>/... for one of kinds.
 * Run IDs and the other components contain no slash. */
static bool run_record(const char *record_id, const char *const kinds[], const char *run_id) {
  size_t n = strlen(run_id);
  for (size_t i = 0; kinds[i]; ++i) {
    size_t k = strlen(kinds[i]);
    if (!strncmp(record_id, kinds[i], k) && record_id[k] == '/' && !strncmp(record_id + k + 1, run_id, n) &&
        (record_id[k + 1 + n] == '\0' || record_id[k + 1 + n] == '/')) return true;
  }
  return false;
}

static int delete_records(output *o, yyjson_mut_val *tx, const char *key, yyjson_val *records,
                          const char *const kinds[], const char *run_id) {
  yyjson_mut_val *list = yyjson_mut_obj_add_arr(o->doc, tx, key);
  if (!list) return EXT_AGENDA_IO;
  size_t i, count;
  yyjson_val *item;
  yyjson_arr_foreach(records, i, count, item) {
    const char *record_id = text(item, "id", ID_SIZE - 1);
    if (!record_id || !run_record(record_id, kinds, run_id)) continue;
    yyjson_mut_val *ref = yyjson_mut_arr_add_obj(o->doc, list);
    put(o, ref, "namespace", NS);
    put(o, ref, "id", record_id);
    if (!ref) o->failed = true;
  }
  return o->failed ? EXT_AGENDA_IO : EXT_AGENDA_OK;
}

/* Retirement removes a finished run's records and keeps the shared definition.
 * The store's change history retains what was removed. */
static int retire_run(const snapshot *s, const run *r, output *o, yyjson_mut_val *tx) {
  static const char *const vertices[] = {"run", "work", "event", "package-ref", NULL};
  static const char *const edges[] = {"instance-of", "has-work", "executes", "has-event", "invokes", NULL};
  int rc = delete_records(o, tx, "delete_vertices", s->vertices, vertices, r->id);
  return rc ? rc : delete_records(o, tx, "delete_edges", s->edges, edges, r->id);
}

static int transition(yyjson_val *input, yyjson_mut_val *root, output *o) {
  snapshot s;
  if (!FIELDS(input, "snapshot", "event") || !read_snapshot(yyjson_obj_get(input, "snapshot"), &s))
    return EXT_AGENDA_INVALID;
  run r = {0};
  event e = {0};
  int rc = parse_event(yyjson_obj_get(input, "event"), &e, &r);
  if (rc) return rc;

  size_t changed = 0;
  bool callback = e.kind == COMPLETE || e.kind == SIGNAL || e.kind == TIMEOUT;
  if (e.kind != START) {
    rc = load_run(&s, &r);
    if (rc) return rc;
    if (e.definition_id && strcmp(e.definition_id, r.def.id)) return EXT_AGENDA_CHANGED;
    if (e.step_id) {
      changed = step_index(&r.def, e.step_id);
      if (changed == r.def.count || (e.work_id && !r.items[changed].state)) return EXT_AGENDA_NOT_FOUND;
      if (callback && e.attempt != r.items[changed].attempt) return EXT_AGENDA_CHANGED;
    }
    /* A cancelled run takes no new work, but the outcome of a claim already
     * dispatched is still recorded. */
    if (r.cancelled && e.kind != CANCEL && e.kind != RETIRE &&
        !((e.kind == COMPLETE || e.kind == TIMEOUT) && in_flight(r.items[changed].state)))
      return EXT_AGENDA_CHANGED;
  }

  char event_id[ID_SIZE], run_id[ID_SIZE], def_id[ID_SIZE], link[ID_SIZE];
  if (r.explicit_dispatch && callback) {
    char attempt[16];
    (void)snprintf(attempt, sizeof(attempt), "%lu", (unsigned long)e.attempt);
    id(event_id, "event", r.id, e.step_id, attempt, e.id);
    id(link, "has-event", r.id, e.step_id, attempt, e.id);
  } else {
    id(event_id, "event", r.id, e.id, NULL, NULL);
    id(link, "has-event", r.id, e.id, NULL, NULL);
  }
  id(run_id, "run", r.id, NULL, NULL, NULL);
  yyjson_val *previous = record(s.vertices, event_id);
  if (previous) {
    yyjson_val *a = attributes(previous, NS "/event");
    if (!attributes(record(s.vertices, run_id), NS "/run") ||
        !edge_type(record(s.edges, link), NS "/has-event", run_id, event_id) ||
        !yyjson_equals_str(yyjson_obj_get(a, "run_id"), r.id) ||
        !yyjson_equals_str(yyjson_obj_get(a, "event_id"), e.id)) return EXT_AGENDA_INVALID;
    if (!yyjson_equals_str(yyjson_obj_get(a, "digest"), e.digest)) return EXT_AGENDA_EXISTS;
    if (!yyjson_mut_obj_add_null(o->doc, root, "transaction")) return EXT_AGENDA_IO;
    /* A host that committed a claim and stopped before dispatch gets the same
     * invocation back while the claim is still current. */
    const work *w = &r.items[changed];
    if (e.kind == CLAIM && w->state == CLAIMED && w->attempt == e.attempt && !strcmp(w->claim, e.claim)) {
      bool needs_driver = false;
      return prepare_invocation(&r, &e, changed, root, o, &needs_driver);
    }
    return EXT_AGENDA_OK;
  }
  if ((e.kind == COMPLETE || e.kind == SIGNAL) && !callback_capacity(&s, &r)) return EXT_AGENDA_TOO_LARGE;

  bool new_definition = false;
  if (e.kind == START) {
    if (record(s.vertices, run_id)) return EXT_AGENDA_EXISTS;
    definition existing = {.id = r.def.id, .version = r.def.version};
    rc = load_definition(&s, &existing);
    if (rc == EXT_AGENDA_NOT_FOUND) new_definition = true;
    else if (rc) return rc;
    else if (strcmp(existing.digest, r.def.digest)) return EXT_AGENDA_EXISTS;
  } else if (e.kind == CANCEL) {
    if (!strcmp(run_state(&r), "completed")) return EXT_AGENDA_CHANGED;
    r.cancelled = true;
  } else if (e.kind == RETIRE) {
    const char *state = run_state(&r);
    if (strcmp(state, "completed") && strcmp(state, "failed") && strcmp(state, "cancelled")) return EXT_AGENDA_CHANGED;
    for (size_t i = 0; i < r.def.count; ++i)
      if (in_flight(r.items[i].state)) return EXT_AGENDA_CHANGED;
  } else if (e.kind == ADVANCE) {
    if (!can_advance(&r) || (!r.explicit_dispatch && has_active_work(&r)) || !is_ready(&r, changed, e.now))
      return EXT_AGENDA_CHANGED;
    if (e.deadline_at && !r.def.steps[changed].signal) return EXT_AGENDA_INVALID;
  } else {
    rc = update_work(&r, &e, changed);
    if (rc) return rc;
    if (e.kind == CLAIM) {
      bool needs_driver = false;
      rc = prepare_invocation(&r, &e, changed, root, o, &needs_driver);
      if (rc) return rc;
      if (needs_driver) return yyjson_mut_obj_add_null(o->doc, root, "transaction") ? EXT_AGENDA_OK : EXT_AGENDA_IO;
    }
  }

  yyjson_mut_val *tx = yyjson_mut_obj_add_obj(o->doc, root, "transaction");
  put(o, tx, "namespace", NS);
  if (!yyjson_mut_obj_add_uint(o->doc, tx, "expected_revision", s.revision)) o->failed = true;
  put(o, tx, "idempotency_key", event_id);
  o->vertices = yyjson_mut_obj_add_arr(o->doc, tx, "vertices");
  o->edges = yyjson_mut_obj_add_arr(o->doc, tx, "edges");
  if (!o->vertices || !o->edges) return EXT_AGENDA_IO;
  if (e.kind == RETIRE) return retire_run(&s, &r, o, tx);

  char relation[ID_SIZE];
  if (e.kind == START) {
    id(def_id, "definition", r.def.id, r.def.version, NULL, NULL);
    if (new_definition) write_definition(o, &r.def, def_id);
    id(relation, "instance-of", r.id, NULL, NULL, NULL);
    edge(o, relation, NS "/instance-of", run_id, def_id);
  } else if (e.kind == ADVANCE) {
    stage_work(o, &r, changed, run_id, &e);
  } else if (e.work_id) {
    write_work(o, &r, changed, e.work_id);
    if (e.package_id && r.items[changed].state == CLAIMED) {
      char ref[ID_SIZE];
      const char *step = r.def.steps[changed].id;
      id(ref, "package-ref", r.id, step, NULL, NULL);
      yyjson_mut_val *a = vertex(o, ref, NS "/package-ref");
      yyjson_mut_val *reference = yyjson_mut_obj_add_obj(o->doc, a, "reference");
      put(o, reference, "namespace", e.package_ns);
      put(o, reference, "id", e.package_id);
      id(relation, "invokes", r.id, step, NULL, NULL);
      edge(o, relation, NS "/invokes", e.work_id, ref);
    }
  }

  stage_next(o, &r, run_id);
  write_run(o, &r, run_id);
  yyjson_mut_val *a = vertex(o, event_id, NS "/event");
  put(o, a, "event_id", e.id);
  put(o, a, "run_id", r.id);
  put(o, a, "kind", event_names[e.kind]);
  put(o, a, "digest", e.digest);
  if (e.step_id) put(o, a, "step_id", e.step_id);
  if (e.attempt && !yyjson_mut_obj_add_uint(o->doc, a, "attempt", e.attempt)) o->failed = true;
  edge(o, link, NS "/has-event", run_id, event_id);
  if (o->failed) return EXT_AGENDA_IO;
  if (o->too_large) return EXT_AGENDA_TOO_LARGE;
  if (!fits_records(s.vertices, o->vertices) || !fits_records(s.edges, o->edges)) return EXT_AGENDA_TOO_LARGE;
  return EXT_AGENDA_OK;
}

static int ready(yyjson_val *input, yyjson_mut_val *root, output *o) {
  snapshot s;
  run r = {0};
  uint64_t now;
  r.id = text(input, "run_id", MAX_COMPONENT);
  if (!FIELDS(input, "snapshot", "run_id", "now", "definition") || !component(r.id) ||
      !read_snapshot(yyjson_obj_get(input, "snapshot"), &s) ||
      !optional_uint(input, "now", MAX_GRAPH_INT, &now)) return EXT_AGENDA_INVALID;
  int rc = load_run(&s, &r);
  if (rc) return rc;
  yyjson_val *assertion = yyjson_obj_get(input, "definition");
  if (assertion) {
    definition supplied = {0};
    if (parse_definition(assertion, &supplied)) return EXT_AGENDA_INVALID;
    if (strcmp(supplied.digest, r.def.digest)) return EXT_AGENDA_CHANGED;
  }
  yyjson_mut_val *steps = yyjson_mut_obj_add_arr(o->doc, root, "steps");
  if (!steps) return EXT_AGENDA_IO;
  if (can_advance(&r) && (r.explicit_dispatch || strcmp(run_state(&r), "failed")))
    for (size_t pos = 0; pos < r.def.count; ++pos) {
      size_t i = r.def.execution_order[pos];
      if (is_ready(&r, i, now) && !yyjson_mut_arr_add_strcpy(o->doc, steps, r.def.steps[i].id)) return EXT_AGENDA_IO;
    }
  return EXT_AGENDA_OK;
}

static int validate(yyjson_val *input, yyjson_mut_val *root, output *o) {
  if (!FIELDS(input, "definition") || !yyjson_obj_get(input, "definition")) return EXT_AGENDA_INVALID;
  definition def = {0};
  const char *diagnostic = parse_definition(yyjson_obj_get(input, "definition"), &def);
  if (!yyjson_mut_obj_add_bool(o->doc, root, "valid", diagnostic == NULL)) return EXT_AGENDA_IO;
  put(o, root, "diagnostic", diagnostic);
  return o->failed ? EXT_AGENDA_IO : EXT_AGENDA_OK;
}

uint32_t ext_agenda_abi_version(void) {
  return EXT_AGENDA_ABI_VERSION;
}

int ext_agenda_open(const char *config, size_t len, uint64_t *handle) {
  if (!config || !len || !handle) return EXT_AGENDA_INVALID;
  *handle = 0;
  return EXT_AGENDA_UNSUPPORTED;
}

int ext_agenda_close(uint64_t handle) {
  return handle ? EXT_AGENDA_NOT_FOUND : EXT_AGENDA_UNSUPPORTED;
}

const char *ext_agenda_code_name(int code) {
  static const char *const names[] = {"ok", "invalid", "not_found", "changed", "exists", "denied", "too_large",
      "expired", "unsupported", "unavailable", "busy", "canceled", "timeout", "io"};
  return code >= 0 && (size_t)code < sizeof(names) / sizeof(names[0]) ? names[code] : "";
}

void ext_agenda_free(void *p) {
  free(p);
}

static int copy_json(const char *bytes, size_t len, char **out, size_t *out_len) {
  char *copy = malloc(len + 1);
  if (!copy) return EXT_AGENDA_IO;
  memcpy(copy, bytes, len);
  copy[len] = 0;
  *out = copy;
  *out_len = len;
  return EXT_AGENDA_OK;
}

int ext_agenda_call(uint64_t handle, const char *op, const char *input, size_t len, char **out, size_t *out_len) {
  if (!out || !out_len) return EXT_AGENDA_INVALID;
  *out = NULL;
  *out_len = 0;
  if (handle) return EXT_AGENDA_NOT_FOUND;
  if (!op || (!input && len)) return EXT_AGENDA_INVALID;
  if (len > MAX_INPUT_BYTES) return EXT_AGENDA_TOO_LARGE;
  if (!len) {
    input = "{}";
    len = 2;
  }

  yyjson_read_err error;
  yyjson_doc *doc = yyjson_read_opts((char *)(void *)input, len, 0, NULL, &error);
  if (!doc) return error.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION ? EXT_AGENDA_IO : EXT_AGENDA_INVALID;
  yyjson_val *value = yyjson_doc_get_root(doc);
  int rc = yyjson_is_obj(value) ? check_json(value, 0) : EXT_AGENDA_INVALID;
  if (rc == EXT_AGENDA_OK && (!strcmp(op, "describe") || !strcmp(op, "schema"))) {
    if (yyjson_obj_size(value)) rc = EXT_AGENDA_INVALID;
    else if (!strcmp(op, "describe")) rc = copy_json(ext_agenda_description, ext_agenda_description_len, out, out_len);
    else rc = copy_json(ext_agenda_schema, ext_agenda_schema_len, out, out_len);
  } else if (rc == EXT_AGENDA_OK) {
    output o = {.doc = yyjson_mut_doc_new(NULL)};
    yyjson_mut_val *root = yyjson_mut_obj(o.doc);
    if (!root) rc = EXT_AGENDA_IO;
    else {
      yyjson_mut_doc_set_root(o.doc, root);
      if (!strcmp(op, "validate")) rc = validate(value, root, &o);
      else if (!strcmp(op, "resolve_inputs")) rc = agenda_resolve_inputs(value, o.doc, root);
      else if (!strcmp(op, "evaluate_condition")) rc = agenda_evaluate_condition(value, o.doc, root);
      else if (!strncmp(op, "action_", 7) || !strcmp(op, "claim_dispatch")) rc = agenda_action(op, value, o.doc, root);
      else if (!strcmp(op, "ready")) rc = ready(value, root, &o);
      else if (!strcmp(op, "transition")) rc = transition(value, root, &o);
      else rc = EXT_AGENDA_UNSUPPORTED;
      if (rc == EXT_AGENDA_OK && !(*out = yyjson_mut_write(o.doc, 0, out_len))) rc = EXT_AGENDA_IO;
    }
    yyjson_mut_doc_free(o.doc);
  }
  yyjson_doc_free(doc);
  return rc;
}

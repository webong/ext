/* Stateless approved-action decisions. Hosts authenticate approvers, commit
 * graph transactions, validate inventory and invoke operations.
 * Nothing in this module runs processes or owns native installer policy. */
#include "action.h"
#include "ext_agenda.h"
#include "sha256.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GET(v, k) yyjson_obj_get((v), (k))
#define EQ(v, k, s) yyjson_equals_str(GET(v, k), (s))
#define API "ext.action/v1"
/* The adapter exchanges are ext.io/v1 envelopes naming the ext.action/v1
 * capability; the approved plan record keeps apiVersion ext.action/v1. */
#define ENVELOPE "ext.io/v1"

typedef struct field {
  const char *name;
  char kind;
  const struct field *children;
  bool optional;
} field;
static const field source_fields[] = {{"path", 's', NULL, true},
                                      {"url", 's', NULL, true},
                                      {"sha256", 's', NULL, false},
                                      {NULL, 0, NULL, false}};
/* source and args are omitted when absent (or args is empty), as the Go
 * Proposal wire type omits them, so an install's digest is unchanged. */
static const field intent_fields[] = {
    {"action", 's', NULL, false},         {"scope", 's', NULL, false},
    {"package", 's', NULL, false},        {"version", 's', NULL, false},
    {"source", 'o', source_fields, true}, {"args", 'a', NULL, true},
    {NULL, 0, NULL, false}};
static const field expected_fields[] = {{"id", 's', NULL, false},
                                        {"scope", 's', NULL, false},
                                        {"package", 's', NULL, false},
                                        {"version", 's', NULL, false},
                                        {NULL, 0, NULL, false}};
static const field plan_fields[] = {{"apiVersion", 's', NULL, false},
                                    {"intent", 'o', intent_fields, false},
                                    {"summary", 's', NULL, false},
                                    {"precondition", 's', NULL, false},
                                    {"expected", 'o', expected_fields, false},
                                    {"privilege", 's', NULL, false},
                                    {NULL, 0, NULL, false}};
static const field identity_fields[] = {{"id", 's', NULL, false},
                                        {"revision", 's', NULL, false},
                                        {"version", 's', NULL, true},
                                        {NULL, 0, NULL, false}};
static const field selection_fields[] = {
    {"installer", 's', NULL, false},
    {"identity", 'o', identity_fields, false},
    {"digests", 'm', NULL, false},
    {NULL, 0, NULL, false}};
static const field proposal_fields[] = {
    {"run", 's', NULL, false},
    {"adapter", 'o', selection_fields, false},
    {"inventory_revision", 'u', NULL, false},
    {"plan", 'o', plan_fields, false},
    {NULL, 0, NULL, false}};

static bool text(yyjson_val *v, bool empty) {
  const char *s = yyjson_get_str(v);
  size_t n = yyjson_get_len(v);
  if (!s || (!empty && !n) || n > 4096)
    return false;
  for (size_t i = 0; i < n; i++)
    if (!s[i] || s[i] == '\r' || s[i] == '\n')
      return false;
  return true;
}
static bool hex_string(yyjson_val *v, size_t n) {
  const char *s = yyjson_get_str(v);
  if (!s || yyjson_get_len(v) != n)
    return false;
  for (size_t i = 0; i < n; i++)
    if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
      return false;
  return true;
}
static int key_compare(const void *a, const void *b) {
  return strcmp(yyjson_get_str(*(yyjson_val *const *)a),
                yyjson_get_str(*(yyjson_val *const *)b));
}
/* The field order and escaping preserve the digest produced by the original
 * Go Proposal wire type. This encoding is now defined by this C profile. */
static yyjson_mut_val *ordered(yyjson_mut_doc *doc, yyjson_val *value,
                               const field *fields, int *rc) {
  if (!yyjson_is_obj(value)) {
    *rc = EXT_AGENDA_INVALID;
    return NULL;
  }
  size_t i, n;
  yyjson_val *k, *v;
  yyjson_obj_foreach(value, i, n, k, v) {
    size_t j = 0;
    while (fields[j].name && !yyjson_equals_str(k, fields[j].name))
      j++;
    if (!fields[j].name) {
      *rc = EXT_AGENDA_INVALID;
      return NULL;
    }
  }
  yyjson_mut_val *out = yyjson_mut_obj(doc);
  if (!out) {
    *rc = EXT_AGENDA_IO;
    return NULL;
  }
  for (size_t j = 0; fields[j].name; j++) {
    const field *f = &fields[j];
    v = GET(value, f->name);
    if (f->optional && (!v || yyjson_is_null(v) || yyjson_equals_str(v, "") ||
                        (f->kind == 'a' && yyjson_is_arr(v) && !yyjson_arr_size(v))))
      continue;
    yyjson_mut_val *child = NULL;
    if (f->kind == 'o')
      child = ordered(doc, v, f->children, rc);
    else if (f->kind == 'a') {
      size_t q, count;
      yyjson_val *item;
      if (!yyjson_is_arr(v))
        *rc = EXT_AGENDA_INVALID;
      else {
        yyjson_arr_foreach(v, q, count, item) {
          if (!text(item, true))
            *rc = EXT_AGENDA_INVALID;
        }
      }
      if (!*rc)
        child = yyjson_val_mut_copy(doc, v);
    } else if (f->kind == 's') {
      if (!text(v, true))
        *rc = EXT_AGENDA_INVALID;
      else
        child = yyjson_val_mut_copy(doc, v);
    } else if (f->kind == 'u') {
      if (!yyjson_is_uint(v))
        *rc = EXT_AGENDA_INVALID;
      else
        child = yyjson_val_mut_copy(doc, v);
    } else {
      if (!yyjson_is_obj(v) || !yyjson_obj_size(v) ||
          yyjson_obj_size(v) > 256) {
        *rc = EXT_AGENDA_INVALID;
        return NULL;
      }
      yyjson_val *keys[256], *mk, *mv;
      size_t q, count;
      yyjson_obj_foreach(v, q, count, mk, mv) {
        if (!text(mk, false) || !hex_string(mv, 64)) {
          *rc = EXT_AGENDA_INVALID;
          return NULL;
        }
        keys[q] = mk;
      }
      qsort(keys, yyjson_obj_size(v), sizeof(keys[0]), key_compare);
      child = yyjson_mut_obj(doc);
      if (!child) {
        *rc = EXT_AGENDA_IO;
        return NULL;
      }
      for (q = 0; q < yyjson_obj_size(v); q++)
        if (!yyjson_mut_obj_add(
                child, yyjson_val_mut_copy(doc, keys[q]),
                yyjson_val_mut_copy(doc, GET(v, yyjson_get_str(keys[q]))))) {
          *rc = EXT_AGENDA_IO;
          return NULL;
        }
    }
    if (*rc)
      return NULL;
    if (!child || !yyjson_mut_obj_add_val(doc, out, f->name, child)) {
      *rc = EXT_AGENDA_IO;
      return NULL;
    }
  }
  return out;
}
static int proposal_digest(yyjson_val *p, char digest[65]) {
  yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
  if (!doc)
    return EXT_AGENDA_IO;
  int rc = 0;
  yyjson_mut_val *root = ordered(doc, p, proposal_fields, &rc);
  if (rc) {
    yyjson_mut_doc_free(doc);
    return rc;
  }
  yyjson_mut_doc_set_root(doc, root);
  size_t len;
  char *bytes = yyjson_mut_write(doc, 0, &len);
  yyjson_mut_doc_free(doc);
  if (!bytes)
    return EXT_AGENDA_IO;
  ext_hash h;
  ext_hash_init(&h);
  for (size_t i = 0; i < len; i++) {
    /* Normalize actual JSON escapes, not literal backslash-u text. */
    if (bytes[i] == '\\' && i + 1 < len) {
      size_t width = bytes[i + 1] == 'u' ? 6 : 2;
      if (i + width > len) {
        free(bytes);
        return EXT_AGENDA_INVALID;
      }
      char encoded[6];
      memcpy(encoded, bytes + i, width);
      if (width == 6)
        for (size_t j = 2; j < 6; j++)
          if (encoded[j] >= 'A' && encoded[j] <= 'F')
            encoded[j] += 'a' - 'A';
      ext_hash_update(&h, (const uint8_t *)encoded, width);
      i += width - 1;
      continue;
    }
    const char *escape = NULL;
    switch (bytes[i]) {
    case '<':
      escape = "\\u003c";
      break;
    case '>':
      escape = "\\u003e";
      break;
    case '&':
      escape = "\\u0026";
      break;
    default:
      break;
    }
    if (i + 2 < len && (unsigned char)bytes[i] == 0xe2 &&
        (unsigned char)bytes[i + 1] == 0x80 &&
        ((unsigned char)bytes[i + 2] == 0xa8 ||
         (unsigned char)bytes[i + 2] == 0xa9)) {
      escape = (unsigned char)bytes[i + 2] == 0xa8 ? "\\u2028" : "\\u2029";
      i += 2;
    }
    if (escape)
      ext_hash_update(&h, (const uint8_t *)escape, 6);
    else
      ext_hash_update(&h, (const uint8_t *)&bytes[i], 1);
  }
  uint8_t raw[32];
  ext_hash_finish(&h, raw);
  ext_hash_hex(raw, digest);
  free(bytes);
  return 0;
}
static bool abs_path(yyjson_val *v) {
  const char *path = yyjson_get_str(v);
  size_t n = yyjson_get_len(v);
  return text(v, false) && n <= 1024 &&
         (path[0] == '/' || (n >= 2 && path[0] == '\\' && path[1] == '\\') ||
          (n >= 3 && (path[0] | 32) >= 'a' && (path[0] | 32) <= 'z' &&
           path[1] == ':' && (path[2] == '/' || path[2] == '\\')));
}
static bool has_only_fields(yyjson_val *v, const char *const *names, size_t n) {
  if (!yyjson_is_obj(v))
    return false;
  size_t i, m;
  yyjson_val *k, *val;
  yyjson_obj_foreach(v, i, m, k, val) {
    size_t j = 0;
    for (; j < n; j++)
      if (yyjson_equals_str(k, names[j]))
        break;
    if (j == n)
      return false;
  }
  return true;
}
static bool https_url(yyjson_val *v) {
  if (!yyjson_is_str(v))
    return false;
  size_t n = yyjson_get_len(v);
  const char *s = yyjson_get_str(v);
  if (n <= 8 || n > 2048 || memcmp(s, "https://", 8) != 0)
    return false;
  if (s[8] == '/' || s[8] == ' ' || s[8] == '\t')
    return false;
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c <= 32 || c == 127)
      return false;
  }
  return true;
}
static bool source_valid(yyjson_val *src) {
  static const char *const keys[] = {"path", "url", "sha256"};
  if (!has_only_fields(src, keys, 3) || !hex_string(GET(src, "sha256"), 64))
    return false;
  yyjson_val *path = GET(src, "path"), *url = GET(src, "url");
  bool has_path = path && !yyjson_is_null(path) && !(yyjson_is_str(path) && !yyjson_get_len(path));
  bool has_url = url && !yyjson_is_null(url) && !(yyjson_is_str(url) && !yyjson_get_len(url));
  if (has_path == has_url)
    return false;
  return has_path ? abs_path(path) : https_url(url);
}
static bool present(yyjson_val *v) {
  return v && !yyjson_is_null(v);
}
/* Run arguments are passed to the installed program as given, never through a
 * shell: at most 256 strings of at most 1024 bytes, without NUL or newlines. */
static bool args_valid(yyjson_val *args) {
  if (!yyjson_is_arr(args) || yyjson_arr_size(args) > 256)
    return false;
  size_t i, n;
  yyjson_val *a;
  yyjson_arr_foreach(args, i, n, a) {
    if (!text(a, true) || yyjson_get_len(a) > 1024)
      return false;
  }
  return true;
}
/* The action decides which inputs an intent carries:
 *   install, update: a pinned source (the exact artifact for the version);
 *   remove:          neither source nor args (the exact installed version);
 *   run:             optional args (the exact installed version to run). */
static bool intent_rules(yyjson_val *intent) {
  if (!yyjson_is_obj(intent) || !text(GET(intent, "scope"), false) ||
      !text(GET(intent, "package"), false) || !text(GET(intent, "version"), false))
    return false;
  yyjson_val *source = GET(intent, "source"), *args = GET(intent, "args");
  bool sourced = EQ(intent, "action", "install") || EQ(intent, "action", "update");
  if (!sourced && !EQ(intent, "action", "remove") && !EQ(intent, "action", "run"))
    return false;
  if (sourced ? !source_valid(source) : present(source))
    return false;
  /* An empty args array means no args, as in the Go wire type. */
  if (present(args) && (!args_valid(args) ||
                        (yyjson_arr_size(args) && !EQ(intent, "action", "run"))))
    return false;
  return yyjson_get_len(GET(intent, "scope")) <= 1024 &&
         yyjson_get_len(GET(intent, "package")) <= 1024 &&
         yyjson_get_len(GET(intent, "version")) <= 1024;
}
static bool intent_valid(yyjson_val *intent) {
  static const char *const keys[] = {"action", "scope", "package", "version", "source", "args"};
  return has_only_fields(intent, keys, 6) && intent_rules(intent);
}
/* An exact inventory identity whose scope, package and version are the
 * intent's: what verification must find (or, for remove, not find). */
static bool expected_valid(yyjson_val *expected, yyjson_val *intent) {
  static const char *const keys[] = {"id", "scope", "package", "version"};
  if (!has_only_fields(expected, keys, 4) || !text(GET(expected, "id"), false) ||
      yyjson_get_len(GET(expected, "id")) > 1024)
    return false;
  const char *names[] = {"scope", "package", "version"};
  for (size_t i = 0; i < 3; i++)
    if (!yyjson_equals(GET(intent, names[i]), GET(expected, names[i])))
      return false;
  return true;
}
static bool bounded_text(yyjson_val *v) {
  return text(v, false) && yyjson_get_len(v) <= 1024;
}
static bool plan_valid(yyjson_val *plan) {
  static const char *const pkeys[] = {"apiVersion", "intent", "summary", "precondition", "expected", "privilege"};
  yyjson_val *intent = GET(plan, "intent");
  if (!has_only_fields(plan, pkeys, 6) || !EQ(plan, "apiVersion", API) ||
      !intent_valid(intent) || !expected_valid(GET(plan, "expected"), intent) ||
      !bounded_text(GET(plan, "summary")) || !bounded_text(GET(plan, "precondition")))
    return false;
  return EQ(plan, "privilege", "none") || EQ(plan, "privilege", "elevated");
}
/* An ext.action/v1 request: the intent as the envelope's capability data.
 * prepare carries only the intent; execute and verify also carry the approved
 * plan's precondition and expected installation and the committed claim.
 * execute's source is the host's private local snapshot. */
static bool request_valid(yyjson_val *msg, const char *verb) {
  static const char *const keys[] = {"apiVersion", "kind", "verb", "capability", "claim", "data"};
  static const char *const dkeys[] = {"action", "scope",   "package",      "version",
                                      "source", "args",    "precondition", "expected"};
  yyjson_val *data = GET(msg, "data"), *claim = GET(msg, "claim");
  if (!has_only_fields(msg, keys, 6) || !EQ(msg, "apiVersion", ENVELOPE) ||
      !EQ(msg, "kind", "request") || !EQ(msg, "verb", verb) ||
      !EQ(msg, "capability", API) || !has_only_fields(data, dkeys, 8) ||
      !intent_rules(data))
    return false;
  yyjson_val *pre = GET(data, "precondition"), *expected = GET(data, "expected");
  if (!strcmp(verb, "prepare"))
    return !present(claim) && !present(pre) && !present(expected);
  if (!bounded_text(claim) || !bounded_text(pre) || !expected_valid(expected, data))
    return false;
  yyjson_val *source = GET(data, "source");
  return strcmp(verb, "execute") || !present(source) || present(GET(source, "path"));
}
static bool response_head(yyjson_val *msg, const char *verb, const char *const *keys,
                          size_t n) {
  return has_only_fields(msg, keys, n) && EQ(msg, "apiVersion", ENVELOPE) &&
         EQ(msg, "kind", "response") && EQ(msg, "verb", verb);
}
/* A prepare response is ok with the plan's precondition, expected
 * installation, privilege (none when omitted) and data.summary, or
 * unsupported or unknown with nothing else. */
static bool prepared_valid(yyjson_val *msg) {
  static const char *const keys[] = {"apiVersion",   "kind",     "verb", "outcome",
                                     "precondition", "expected", "privilege", "data"};
  static const char *const skeys[] = {"summary"};
  if (!response_head(msg, "prepare", keys, 8))
    return false;
  yyjson_val *pre = GET(msg, "precondition"), *expected = GET(msg, "expected"),
             *priv = GET(msg, "privilege"), *data = GET(msg, "data");
  if (!EQ(msg, "outcome", "ok"))
    return (EQ(msg, "outcome", "unsupported") || EQ(msg, "outcome", "unknown")) &&
           !present(pre) && !present(expected) && !present(priv) && !present(data);
  static const char *const ekeys[] = {"id", "scope", "package", "version"};
  if (!bounded_text(pre) || !has_only_fields(expected, ekeys, 4) ||
      !has_only_fields(data, skeys, 1) || !bounded_text(GET(data, "summary")))
    return false;
  for (size_t i = 0; i < 4; i++)
    if (!bounded_text(GET(expected, ekeys[i])))
      return false;
  return !present(priv) || EQ(msg, "privilege", "none") || EQ(msg, "privilege", "elevated");
}
/* A run's exit status as the OS reports it: a signed 32-bit code (Windows
 * reports it unsigned, so the unsigned 32-bit range is accepted too). */
static bool exit_code_valid(yyjson_val *code) {
  if (yyjson_is_uint(code))
    return yyjson_get_uint(code) <= UINT32_MAX;
  return yyjson_is_sint(code) && yyjson_get_sint(code) >= INT32_MIN;
}
static bool execution_valid(yyjson_val *msg) {
  static const char *const keys[] = {"apiVersion", "kind", "verb", "outcome", "data"};
  static const char *const dkeys[] = {"exit_code"};
  yyjson_val *data = GET(msg, "data");
  if (!response_head(msg, "execute", keys, 5) ||
      (present(data) && (!has_only_fields(data, dkeys, 1) ||
                         (present(GET(data, "exit_code")) &&
                          !exit_code_valid(GET(data, "exit_code"))))))
    return false;
  return EQ(msg, "outcome", "applied") || EQ(msg, "outcome", "not_applied") ||
         EQ(msg, "outcome", "unknown");
}
/* A verify response carries its inventory report as evidence; satisfied
 * needs one. The report's own scopes carry coverage, so the envelope's
 * coverage field is not used. */
static bool verification_valid(yyjson_val *msg) {
  static const char *const keys[] = {"apiVersion", "kind", "verb", "outcome", "evidence"};
  static const char *const ekeys[] = {"inventory"};
  if (!response_head(msg, "verify", keys, 5))
    return false;
  if (!EQ(msg, "outcome", "satisfied") && !EQ(msg, "outcome", "not_satisfied") &&
      !EQ(msg, "outcome", "unknown"))
    return false;
  yyjson_val *ev = GET(msg, "evidence"), *inv = GET(ev, "inventory");
  if (present(ev) && !has_only_fields(ev, ekeys, 1))
    return false;
  if (!present(inv))
    return !EQ(msg, "outcome", "satisfied");
  return yyjson_is_obj(inv) && yyjson_is_uint(GET(inv, "version")) &&
         yyjson_get_uint(GET(inv, "version")) == 1 &&
         !yyjson_is_true(GET(inv, "all_scopes"));
}
/* Validates an ext.action/v1 message: the approved plan record, or one of the
 * ext.io/v1 adapter exchanges, named by verb and direction. */
static int validate_envelope(yyjson_val *input) {
  yyjson_val *kind = GET(input, "kind"), *msg = GET(input, "message");
  bool ok = false;
  if (!yyjson_is_str(kind) || !yyjson_is_obj(msg))
    return EXT_AGENDA_INVALID;
  if (yyjson_equals_str(kind, "plan"))
    ok = plan_valid(msg);
  else if (yyjson_equals_str(kind, "prepare-request"))
    ok = request_valid(msg, "prepare");
  else if (yyjson_equals_str(kind, "execute-request"))
    ok = request_valid(msg, "execute");
  else if (yyjson_equals_str(kind, "verify-request"))
    ok = request_valid(msg, "verify");
  else if (yyjson_equals_str(kind, "prepare-response"))
    ok = prepared_valid(msg);
  else if (yyjson_equals_str(kind, "execute-response"))
    ok = execution_valid(msg);
  else if (yyjson_equals_str(kind, "verify-response"))
    ok = verification_valid(msg);
  return ok ? 0 : EXT_AGENDA_INVALID;
}
static int proposal(yyjson_val *p, char digest[65]) {
  int rc = proposal_digest(p, digest);
  if (rc)
    return rc;
  yyjson_val *adapter = GET(p, "adapter");
  if (!hex_string(GET(p, "run"), 32) || !plan_valid(GET(p, "plan")) ||
      !text(GET(adapter, "installer"), false) ||
      !text(GET(GET(adapter, "identity"), "id"), false))
    return EXT_AGENDA_INVALID;
  return 0;
}
static int next(yyjson_mut_doc *doc, yyjson_mut_val *out, const char *value,
                bool resolve) {
  return yyjson_mut_obj_add_str(doc, out, "next", value) &&
                 yyjson_mut_obj_add_bool(doc, out, "resolve_execution", resolve)
             ? 0
             : EXT_AGENDA_IO;
}
static int claim_guard(yyjson_val *input) {
  yyjson_val *tx = GET(input, "transaction"), *commit = GET(input, "commit");
  if (!yyjson_is_obj(tx) || !yyjson_is_obj(commit) ||
      !yyjson_is_false(GET(commit, "replayed")))
    return EXT_AGENDA_BUSY;
  if (!text(GET(tx, "namespace"), false) ||
      !yyjson_equals(GET(tx, "namespace"), GET(commit, "namespace")) ||
      !yyjson_is_uint(GET(commit, "revision")) ||
      !yyjson_is_uint(GET(tx, "expected_revision")) ||
      yyjson_get_uint(GET(commit, "revision")) <=
          yyjson_get_uint(GET(tx, "expected_revision")))
    return EXT_AGENDA_CHANGED;
  yyjson_val *workid = GET(input, "work_id"), *claim = GET(input, "claim_id"),
             *attempt = GET(input, "attempt");
  if (!text(workid, false) || !text(claim, false) || !yyjson_is_uint(attempt) ||
      !yyjson_get_uint(attempt))
    return EXT_AGENDA_INVALID;
  size_t i, n;
  yyjson_val *v;
  yyjson_arr_foreach(GET(tx, "vertices"), i, n, v) {
    yyjson_val *a = GET(v, "attributes");
    if (yyjson_equals(GET(v, "id"), workid) && EQ(a, "state", "claimed") &&
        yyjson_equals(GET(a, "claim_id"), claim) &&
        yyjson_equals(GET(a, "attempt"), attempt))
      return 0;
  }
  return EXT_AGENDA_DENIED;
}
int agenda_action(const char *op, yyjson_val *input, yyjson_mut_doc *doc,
                  yyjson_mut_val *out) {
  if (!strcmp(op, "claim_dispatch"))
    return claim_guard(input);
  if (!strcmp(op, "action_validate"))
    return validate_envelope(input);
  if (strcmp(op, "action_proposal") && strcmp(op, "action_approve") &&
      strcmp(op, "action_recheck") && strcmp(op, "action_admit") &&
      strcmp(op, "action_verify"))
    return EXT_AGENDA_UNSUPPORTED;
  yyjson_val *p = GET(input, "proposal"), *plan = GET(p, "plan");
  char digest[65];
  int rc = proposal(p, digest);
  if (rc)
    return rc;
  if (!strcmp(op, "action_proposal")) {
    yyjson_val *intent = GET(input, "intent");
    if (intent && !yyjson_equals(intent, GET(plan, "intent")))
      return EXT_AGENDA_CHANGED;
    return yyjson_mut_obj_add_strcpy(doc, out, "digest", digest)
               ? 0
               : EXT_AGENDA_IO;
  }
  if (!strcmp(op, "action_approve"))
    return yyjson_equals_str(GET(input, "digest"), digest) ? 0
                                                           : EXT_AGENDA_DENIED;
  if (!strcmp(op, "action_recheck"))
    return yyjson_equals(GET(input, "plan"), plan) ? 0 : EXT_AGENDA_CHANGED;
  if (!strcmp(op, "action_admit")) {
    yyjson_val *approval = GET(input, "approval"), *work = GET(input, "work"),
               *resume = GET(input, "resume"), *granted = GET(input, "privilege_granted");
    if (!yyjson_is_bool(resume) || (granted && !yyjson_is_bool(granted)))
      return EXT_AGENDA_INVALID;
    bool priv_ok = EQ(plan, "privilege", "none") ||
                   (EQ(plan, "privilege", "elevated") && yyjson_is_true(granted));
    if (!EQ(approval, "state", "succeeded") ||
        !yyjson_equals_str(GET(approval, "output"), digest) || !priv_ok)
      return EXT_AGENDA_DENIED;
    if (!yyjson_equals(GET(input, "selection"), GET(p, "adapter")))
      return EXT_AGENDA_CHANGED;
    if (EQ(work, "state", "pending"))
      return yyjson_get_bool(resume) ? EXT_AGENDA_BUSY
                                     : next(doc, out, "prepare", true);
    if (EQ(work, "state", "succeeded"))
      return next(doc, out, "verify", false);
    if (!EQ(work, "state", "claimed") && !EQ(work, "state", "unknown"))
      return EXT_AGENDA_INVALID;
    if (!yyjson_get_bool(resume))
      return EXT_AGENDA_BUSY;
    char claim[64];
    snprintf(claim, sizeof claim, "%s-execute-1",
             yyjson_get_str(GET(p, "run")));
    if (!yyjson_equals_str(GET(work, "claim_id"), claim) ||
        !yyjson_is_uint(GET(work, "attempt")) ||
        yyjson_get_uint(GET(work, "attempt")) != 1)
      return EXT_AGENDA_CHANGED;
    return next(doc, out, EQ(work, "state", "claimed") ? "recover" : "verify",
                true);
  }
  if (!strcmp(op, "action_verify")) {
    yyjson_val *e = GET(input, "evidence"), *r = GET(GET(e, "evidence"), "inventory"),
               *expected = GET(plan, "expected");
    if (!verification_valid(e) || !EQ(e, "outcome", "satisfied") ||
        (!yyjson_is_uint(GET(r, "version")) ||
         yyjson_get_uint(GET(r, "version")) != 1) ||
        yyjson_is_true(GET(r, "all_scopes")) ||
        !yyjson_is_arr(GET(r, "scopes")) ||
        yyjson_arr_size(GET(r, "scopes")) != 1)
      return EXT_AGENDA_BUSY;
    yyjson_val *scope = yyjson_arr_get_first(GET(r, "scopes"));
    if (!yyjson_equals(GET(scope, "id"), GET(expected, "scope")) ||
        !EQ(GET(scope, "coverage"), "state", "complete"))
      return EXT_AGENDA_BUSY;
    /* A removal is proven by the expected installation's absence from a
     * complete scope; every other action by its presence. */
    bool want_present = !EQ(GET(plan, "intent"), "action", "remove");
    bool found = false;
    size_t i, n;
    yyjson_val *v;
    yyjson_arr_foreach(GET(r, "installations"), i, n, v) {
      if (yyjson_equals(GET(v, "id"), GET(expected, "id")) &&
          yyjson_equals(GET(v, "scope"), GET(expected, "scope")) &&
          yyjson_equals(GET(v, "package"), GET(expected, "package")) &&
          yyjson_equals(GET(v, "version"), GET(expected, "version")))
        found = true;
    }
    return found == want_present ? next(doc, out, "publish", false) : EXT_AGENDA_BUSY;
  }
  return EXT_AGENDA_UNSUPPORTED;
}

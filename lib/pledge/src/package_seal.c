/* Sealing a package template for one target (ext_pledge_package_seal in ext_pledge_host.h), and the
 * canonical form of a package manifest the default revision covers. Sealing reads the artifacts
 * where they are and writes nothing: staging the files and writing the sealed manifest stay with
 * the caller. */
#include "package_seal.h"
#include "services.h"
#include "sha256.h"
#include "wire.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the canonical form ---- */

/* The manifest as the package manifest orders its fields, compact, HTML-safe (<, >, & and
 * U+2028/9 as \u escapes) and with control characters escaped in lower-case hexadecimal: the
 * bytes encoding/json writes for the same manifest. Absent optional fields are left out. */
typedef struct {
  char *data;
  size_t len, cap;
  int failed;
} text;

static void put(text *t, const char *s, size_t n) {
  if (t->failed)
    return;
  if (n > SIZE_MAX - t->len - 1) {
    t->failed = 1;
    return;
  }
  if (t->len + n + 1 > t->cap) {
    size_t cap = t->cap ? t->cap : 256;
    while (cap < t->len + n + 1)
      cap = cap > SIZE_MAX / 2 ? t->len + n + 1 : cap * 2;
    char *grown = realloc(t->data, cap);
    if (!grown) {
      t->failed = 1;
      return;
    }
    t->data = grown, t->cap = cap;
  }
  memcpy(t->data + t->len, s, n);
  t->len += n;
  t->data[t->len] = 0;
}
static void putz(text *t, const char *s) { put(t, s, strlen(s)); }

static void quote(text *t, const char *s, size_t n) {
  putz(t, "\"");
  for (size_t i = 0; i < n; i++) {
    unsigned char c = (unsigned char)s[i];
    char buf[8];
    switch (c) {
    case '"': putz(t, "\\\""); break;
    case '\\': putz(t, "\\\\"); break;
    case '\n': putz(t, "\\n"); break;
    case '\r': putz(t, "\\r"); break;
    case '\t': putz(t, "\\t"); break;
    case '\b': putz(t, "\\b"); break;
    case '\f': putz(t, "\\f"); break;
    case '<': putz(t, "\\u003c"); break;
    case '>': putz(t, "\\u003e"); break;
    case '&': putz(t, "\\u0026"); break;
    default:
      if (c < 0x20) {
        snprintf(buf, sizeof buf, "\\u%04x", c);
        putz(t, buf);
      } else if (c == 0xE2 && i + 2 < n && (unsigned char)s[i + 1] == 0x80 &&
                 ((unsigned char)s[i + 2] == 0xA8 || (unsigned char)s[i + 2] == 0xA9)) {
        putz(t, (unsigned char)s[i + 2] == 0xA8 ? "\\u2028" : "\\u2029");
        i += 2;
      } else {
        put(t, (const char *)&s[i], 1);
      }
    }
  }
  putz(t, "\"");
}

static void value(text *t, yyjson_val *v) {
  size_t i, n;
  yyjson_val *k, *e;
  char buf[48], *end;
  switch (v ? yyjson_get_type(v) : YYJSON_TYPE_NULL) {
  case YYJSON_TYPE_NULL: putz(t, "null"); break;
  case YYJSON_TYPE_BOOL: putz(t, yyjson_get_bool(v) ? "true" : "false"); break;
  case YYJSON_TYPE_NUM:
    if ((end = yyjson_write_number(v, buf)))
      put(t, buf, (size_t)(end - buf));
    else
      t->failed = 1;
    break;
  case YYJSON_TYPE_RAW: put(t, yyjson_get_raw(v), yyjson_get_len(v)); break; /* a number as read */
  case YYJSON_TYPE_STR: quote(t, yyjson_get_str(v), yyjson_get_len(v)); break;
  case YYJSON_TYPE_ARR:
    putz(t, "[");
    yyjson_arr_foreach(v, i, n, e) {
      if (i)
        putz(t, ",");
      value(t, e);
    }
    putz(t, "]");
    break;
  case YYJSON_TYPE_OBJ:
    putz(t, "{");
    yyjson_obj_foreach(v, i, n, k, e) {
      if (i)
        putz(t, ",");
      quote(t, yyjson_get_str(k), yyjson_get_len(k));
      putz(t, ":");
      value(t, e);
    }
    putz(t, "}");
    break;
  default: t->failed = 1;
  }
}

static const char *str_of(yyjson_val *o, const char *key) {
  const char *s = yyjson_get_str(yyjson_obj_get(o, key));
  return s ? s : "";
}
static int filled(yyjson_val *o, const char *key) { return *str_of(o, key) != 0; }
static int nonempty(yyjson_val *a) { return yyjson_is_arr(a) && yyjson_arr_size(a) > 0; }

/* One object being written: key opens a field after a comma when one came before. */
typedef struct {
  text *t;
  int fields;
} object;
static object open_object(text *t) {
  putz(t, "{");
  return (object){t, 0};
}
static void key(object *o, const char *name) {
  if (o->fields++)
    putz(o->t, ",");
  quote(o->t, name, strlen(name));
  putz(o->t, ":");
}
static void close_object(object *o) { putz(o->t, "}"); }
static void field_str(object *o, const char *name, const char *s) {
  key(o, name);
  quote(o->t, s, strlen(s));
}
static void field_opt(object *o, yyjson_val *from, const char *name) {
  if (filled(from, name))
    field_str(o, name, str_of(from, name));
}

static void identity_wire(text *t, yyjson_val *id) {
  object o = open_object(t);
  field_str(&o, "id", str_of(id, "id"));
  field_str(&o, "revision", str_of(id, "revision"));
  field_opt(&o, id, "version");
  close_object(&o);
}
static void contract_ref(text *t, yyjson_val *c) {
  object o = open_object(t);
  field_str(&o, "name", str_of(c, "name"));
  field_str(&o, "version", str_of(c, "version"));
  close_object(&o);
}
static void artifact_wire(text *t, yyjson_val *a) {
  object o = open_object(t);
  field_str(&o, "name", str_of(a, "name"));
  field_str(&o, "path", str_of(a, "path"));
  field_opt(&o, a, "kind");
  field_str(&o, "sha256", str_of(a, "sha256"));
  field_opt(&o, a, "os");
  field_opt(&o, a, "arch");
  close_object(&o);
}
static void raw_array(object *o, yyjson_val *from, const char *name) {
  yyjson_val *v = yyjson_obj_get(from, name);
  key(o, name);
  if (yyjson_is_arr(v))
    value(o->t, v);
  else
    putz(o->t, "[]");
}
static void entrypoint_wire(text *t, yyjson_val *e) {
  object o = open_object(t);
  field_str(&o, "name", str_of(e, "name"));
  field_str(&o, "runtime", str_of(e, "runtime"));
  field_str(&o, "artifact", str_of(e, "artifact"));
  raw_array(&o, e, "protocols");
  field_opt(&o, e, "transport");
  close_object(&o);
}
static void dependency_wire(text *t, yyjson_val *d) {
  object o = open_object(t);
  field_opt(&o, d, "os");
  field_opt(&o, d, "arch");
  field_opt(&o, d, "provider");
  key(&o, "contract");
  contract_ref(t, yyjson_obj_get(d, "contract"));
  field_str(&o, "operation", str_of(d, "operation"));
  if (yyjson_is_obj(yyjson_obj_get(d, "identity"))) {
    key(&o, "identity");
    identity_wire(t, yyjson_obj_get(d, "identity"));
  }
  close_object(&o);
}
static void asset_wire(text *t, yyjson_val *a) {
  object o = open_object(t);
  field_str(&o, "artifact", str_of(a, "artifact"));
  field_str(&o, "kind", str_of(a, "kind"));
  field_opt(&o, a, "locale");
  close_object(&o);
}
static void shared_wire(text *t, yyjson_val *s) {
  object o = open_object(t);
  field_str(&o, "name", str_of(s, "name"));
  raw_array(&o, s, "versions");
  close_object(&o);
}
static void capability_req_wire(text *t, yyjson_val *r) {
  object o = open_object(t);
  field_str(&o, "capability", str_of(r, "capability"));
  field_opt(&o, r, "constraint");
  if (nonempty(yyjson_obj_get(r, "programs")))
    raw_array(&o, r, "programs");
  field_opt(&o, r, "os");
  field_opt(&o, r, "arch");
  close_object(&o);
}
static void payload_wire(text *t, yyjson_val *p) {
  object o = open_object(t);
  key(&o, "contract");
  contract_ref(t, yyjson_obj_get(p, "contract"));
  field_str(&o, "operation", str_of(p, "operation"));
  for (int i = 0; i < 2; i++) {
    const char *name = i ? "output" : "input";
    if (yyjson_is_obj(yyjson_obj_get(p, name))) {
      key(&o, name);
      value(t, yyjson_obj_get(p, name));
    }
  }
  close_object(&o);
}
static void contracts_wire(text *t, yyjson_val *contracts) {
  size_t i, n, j, m;
  yyjson_val *c, *op;
  putz(t, "[");
  yyjson_arr_foreach(contracts, i, n, c) {
    if (i)
      putz(t, ",");
    object o = open_object(t);
    field_str(&o, "name", str_of(c, "name"));
    field_str(&o, "version", str_of(c, "version"));
    key(&o, "operations");
    putz(t, "[");
    yyjson_arr_foreach(yyjson_obj_get(c, "operations"), j, m, op) {
      if (j)
        putz(t, ",");
      object w = open_object(t);
      key(&w, "name");
      value(t, yyjson_obj_get(op, "name"));
      if (filled(op, "surface")) {
        key(&w, "surface");
        value(t, yyjson_obj_get(op, "surface"));
      }
      if (yyjson_get_bool(yyjson_obj_get(op, "progress"))) {
        key(&w, "progress");
        putz(t, "true");
      }
      if (yyjson_equals_str(yyjson_obj_get(op, "privilege"), "elevated")) {
        field_str(&w, "privilege", "elevated");
      }
      close_object(&w);
    }
    putz(t, "]");
    close_object(&o);
  }
  putz(t, "]");
}
static void list_wire(object *o, yyjson_val *m, const char *name, void (*one)(text *, yyjson_val *),
                      int always) {
  yyjson_val *list = yyjson_obj_get(m, name), *item;
  size_t i, n;
  if (!always && !nonempty(list))
    return;
  key(o, name);
  putz(o->t, "[");
  yyjson_arr_foreach(list, i, n, item) {
    if (i)
      putz(o->t, ",");
    one(o->t, item);
  }
  putz(o->t, "]");
}

static int by_key(const void *a, const void *b) {
  return strcmp(yyjson_get_str(*(yyjson_val *const *)a), yyjson_get_str(*(yyjson_val *const *)b));
}

static void manifest_wire(text *t, yyjson_val *m) {
  object o = open_object(t);
  field_str(&o, "apiVersion", str_of(m, "apiVersion"));
  field_opt(&o, m, "license");
  list_wire(&o, m, "artifacts", artifact_wire, 1);
  list_wire(&o, m, "entrypoints", entrypoint_wire, 0);
  list_wire(&o, m, "requires", dependency_wire, 0);
  if (yyjson_is_obj(yyjson_obj_get(m, "configuration"))) {
    key(&o, "configuration");
    value(t, yyjson_obj_get(m, "configuration"));
  }
  list_wire(&o, m, "payloads", payload_wire, 0);
  list_wire(&o, m, "assets", asset_wire, 0);
  list_wire(&o, m, "sharedDependencies", shared_wire, 0);
  list_wire(&o, m, "capabilityRequirements", capability_req_wire, 0);
  yyjson_val *metadata = yyjson_obj_get(m, "metadata");
  size_t count = yyjson_obj_size(metadata);
  if (yyjson_is_obj(metadata) && count) {
    /* Metadata keys in byte order, as encoding/json writes a map. */
    yyjson_val **keys = calloc(count, sizeof *keys), *k, *v;
    size_t i, n;
    if (!keys) {
      t->failed = 1;
    } else {
      yyjson_obj_foreach(metadata, i, n, k, v) keys[i] = k;
      qsort(keys, count, sizeof *keys, by_key);
      key(&o, "metadata");
      putz(t, "{");
      for (i = 0; i < count; i++) {
        if (i)
          putz(t, ",");
        quote(t, yyjson_get_str(keys[i]), yyjson_get_len(keys[i]));
        putz(t, ":");
        value(t, yyjson_obj_get(metadata, yyjson_get_str(keys[i])));
      }
      putz(t, "}");
      free(keys);
    }
  }
  field_str(&o, "kind", "package");
  key(&o, "identity");
  identity_wire(t, yyjson_obj_get(m, "identity"));
  key(&o, "contracts");
  contracts_wire(t, yyjson_obj_get(m, "contracts"));
  if (nonempty(yyjson_obj_get(m, "reverse"))) {
    key(&o, "reverse");
    contracts_wire(t, yyjson_obj_get(m, "reverse"));
  }
  close_object(&o);
}

ext_pledge_status ext_manifest_canonical(yyjson_val *m, ext_pledge_buffer *out) {
  text t = {0};
  manifest_wire(&t, m);
  if (t.failed) {
    free(t.data);
    return EXT_PLEDGE_NOMEM;
  }
  out->data = (uint8_t *)t.data, out->len = t.len;
  return EXT_PLEDGE_OK;
}

/* ---- sealing ---- */

/* A target is os and arch, both [a-z0-9][a-z0-9_]*, or both empty for a portable package. */
static int target_name(const char *s) {
  if (!s || !((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9')))
    return 0;
  for (; *s; s++)
    if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '_'))
      return 0;
  return 1;
}

static int target(const char *os, const char *arch) {
  return os && arch && ((!*os && !*arch) || (target_name(os) && target_name(arch)));
}

static int set_str(yyjson_mut_doc *d, yyjson_mut_val *obj, const char *name, const char *s) {
  yyjson_mut_obj_remove_key(obj, name);
  return yyjson_mut_obj_add_strcpy(d, obj, name, s);
}

static const char *mut_str(yyjson_mut_val *o, const char *key) {
  const char *s = yyjson_mut_get_str(yyjson_mut_obj_get(o, key));
  return s ? s : "";
}

/* The template, checked as sealed with placeholders for what sealing fills in, so a template
 * that can never seal fails before any artifact is read. */
static ext_pledge_status template_valid(yyjson_val *m) {
  static const char zero[] =
      "0000000000000000000000000000000000000000000000000000000000000000";
  yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *c = d ? yyjson_val_mut_copy(d, m) : NULL;
  if (!c) {
    yyjson_mut_doc_free(d);
    return EXT_PLEDGE_NOMEM;
  }
  yyjson_mut_doc_set_root(d, c);
  yyjson_mut_val *id = yyjson_mut_obj_get(c, "identity"), *a;
  int ok = 1;
  if (yyjson_mut_is_obj(id) && !*mut_str(id, "revision"))
    ok = set_str(d, id, "revision", zero);
  size_t i, n;
  yyjson_mut_arr_foreach(yyjson_mut_obj_get(c, "artifacts"), i, n, a) {
    if (ok && yyjson_mut_is_obj(a) && !*mut_str(a, "sha256"))
      ok = set_str(d, a, "sha256", zero);
  }
  yyjson_doc *check = ok ? yyjson_mut_doc_imut_copy(d, NULL) : NULL;
  ext_pledge_status s = check ? ext_manifest_valid(yyjson_doc_get_root(check)) : EXT_PLEDGE_NOMEM;
  yyjson_doc_free(check);
  yyjson_mut_doc_free(d);
  return s;
}

static int kept(yyjson_mut_val *names, const char *name) {
  size_t i, n;
  yyjson_mut_val *v;
  yyjson_mut_arr_foreach(names, i, n, v) if (!strcmp(yyjson_mut_get_str(v), name)) return 1;
  return 0;
}

/* Keeps the entries of the list that use a kept artifact. */
static int filter_users(yyjson_mut_doc *d, yyjson_mut_val *m, const char *name, yyjson_mut_val *names) {
  yyjson_mut_val *list = yyjson_mut_obj_get(m, name), *out = yyjson_mut_arr(d), *e;
  if (!out)
    return 0;
  size_t i, n;
  yyjson_mut_arr_foreach(list, i, n, e) {
    if (kept(names, mut_str(e, "artifact")) && !yyjson_mut_arr_append(out, yyjson_mut_val_mut_copy(d, e)))
      return 0;
  }
  yyjson_mut_obj_remove_key(m, name);
  return yyjson_mut_obj_add_val(d, m, name, out);
}

/* The template for one target: artifacts that name another os or arch are dropped with the
 * entrypoints and assets that use them, so targets may give their artifacts the same name or path.
 * What is left is checked as sealing will leave it, with placeholders for the digests and the
 * revision, and must still run something on the target when the template has entrypoints. */
static ext_pledge_status for_target(yyjson_val *template, const char *os, const char *arch,
                                    yyjson_mut_doc **out) {
  *out = NULL;
  yyjson_mut_doc *d = yyjson_mut_doc_new(NULL);
  yyjson_mut_val *m = d ? yyjson_val_mut_copy(d, template) : NULL;
  yyjson_mut_val *artifacts = d ? yyjson_mut_arr(d) : NULL, *names = d ? yyjson_mut_arr(d) : NULL;
  if (!m || !artifacts || !names) {
    yyjson_mut_doc_free(d);
    return EXT_PLEDGE_NOMEM;
  }
  yyjson_mut_doc_set_root(d, m);
  size_t i, n;
  yyjson_val *a;
  yyjson_arr_foreach(yyjson_obj_get(template, "artifacts"), i, n, a) {
    if (*os && ((filled(a, "os") && strcmp(str_of(a, "os"), os)) ||
                (filled(a, "arch") && strcmp(str_of(a, "arch"), arch))))
      continue;
    if (!yyjson_mut_arr_append(artifacts, yyjson_val_mut_copy(d, a)) ||
        !yyjson_mut_arr_add_strcpy(d, names, str_of(a, "name"))) {
      yyjson_mut_doc_free(d);
      return EXT_PLEDGE_NOMEM;
    }
  }
  if (yyjson_obj_get(template, "artifacts")) {
    yyjson_mut_obj_remove_key(m, "artifacts");
    if (!yyjson_mut_obj_add_val(d, m, "artifacts", artifacts)) {
      yyjson_mut_doc_free(d);
      return EXT_PLEDGE_NOMEM;
    }
  }
  if ((yyjson_obj_get(template, "entrypoints") && !filter_users(d, m, "entrypoints", names)) ||
      (yyjson_obj_get(template, "assets") && !filter_users(d, m, "assets", names))) {
    yyjson_mut_doc_free(d);
    return EXT_PLEDGE_NOMEM;
  }
  ext_pledge_status s = EXT_PLEDGE_OK;
  if (nonempty(yyjson_obj_get(template, "entrypoints")) && !yyjson_mut_arr_size(yyjson_mut_obj_get(m, "entrypoints")))
    s = EXT_PLEDGE_UNSUPPORTED; /* nothing in the template runs on this target */
  yyjson_doc *check = s ? NULL : yyjson_mut_doc_imut_copy(d, NULL);
  if (!s)
    s = check ? template_valid(yyjson_doc_get_root(check)) : EXT_PLEDGE_NOMEM;
  yyjson_doc_free(check);
  if (s) {
    yyjson_mut_doc_free(d);
    return s;
  }
  *out = d;
  return EXT_PLEDGE_OK;
}

static ext_pledge_status seal(yyjson_val *template, const char *root, const char *manifest_path,
                              const char *os, const char *arch, ext_pledge_buffer *sealed) {
  yyjson_mut_doc *d = NULL;
  ext_pledge_status s = for_target(template, os, arch, &d);
  if (s)
    return s;
  yyjson_mut_val *m = yyjson_mut_doc_get_root(d);
  yyjson_mut_val *artifacts = yyjson_mut_obj_get(m, "artifacts");
  yyjson_doc *done = NULL;
  ext_pledge_buffer wire = {0};
  size_t i, n;
  yyjson_mut_val *a;
  yyjson_mut_arr_foreach(artifacts, i, n, a) {
    const char *path = mut_str(a, "path");
    int tree = !strcmp(mut_str(a, "kind"), "tree");
    if (ext_path_fold_equal(manifest_path, path) || (tree && ext_path_fold_tree_contains(path, manifest_path))) {
      s = EXT_PLEDGE_INVALID; /* the artifact is, or holds, the manifest */
      goto out;
    }
    uint8_t sum[32];
    char hex[65];
    if ((s = ext_pledge_artifact_digest(root, path, tree, sum)))
      goto out;
    ext_hash_hex(sum, hex);
    if (*mut_str(a, "sha256") && strcmp(mut_str(a, "sha256"), hex)) {
      s = EXT_PLEDGE_MISMATCH; /* a digest the template gives is never replaced */
      goto out;
    }
    /* A package is sealed for one target, and a registry files it under that target, so an
     * artifact that names none is recorded as the target's; a portable package records none. */
    if (!set_str(d, a, "sha256", hex) || (*os && !*mut_str(a, "os") && !set_str(d, a, "os", os)) ||
        (*arch && !*mut_str(a, "arch") && !set_str(d, a, "arch", arch))) {
      s = EXT_PLEDGE_NOMEM;
      goto out;
    }
  }
  yyjson_mut_val *identity = yyjson_mut_obj_get(m, "identity");
  if (!*mut_str(identity, "revision")) {
    yyjson_mut_val *entrypoints = yyjson_mut_obj_get(m, "entrypoints"), *e;
    char revision[65] = "";
    if (yyjson_mut_arr_size(entrypoints) == 1) {
      /* A package with one entrypoint is identified by the digest of what it runs. */
      const char *artifact = mut_str(yyjson_mut_arr_get_first(entrypoints), "artifact");
      yyjson_mut_arr_foreach(artifacts, i, n, e) if (!strcmp(mut_str(e, "name"), artifact))
          snprintf(revision, sizeof revision, "%s", mut_str(e, "sha256"));
    } else {
      /* Otherwise by the manifest as sealed so far, its empty revision included. */
      yyjson_doc *sofar = yyjson_mut_doc_imut_copy(d, NULL);
      ext_pledge_buffer b = {0};
      s = sofar ? ext_manifest_canonical(yyjson_doc_get_root(sofar), &b) : EXT_PLEDGE_NOMEM;
      yyjson_doc_free(sofar);
      if (s)
        goto out;
      uint8_t sum[32];
      ext_hash h;
      ext_hash_init(&h);
      ext_hash_update(&h, b.data, b.len);
      ext_hash_finish(&h, sum);
      ext_hash_hex(sum, revision);
      ext_pledge_buffer_free(&b);
    }
    if (!set_str(d, identity, "revision", revision)) {
      s = EXT_PLEDGE_NOMEM;
      goto out;
    }
  }
  if (!(done = yyjson_mut_doc_imut_copy(d, NULL))) {
    s = EXT_PLEDGE_NOMEM;
    goto out;
  }
  yyjson_val *result = yyjson_doc_get_root(done);
  if ((s = ext_manifest_valid(result)) || (s = ext_manifest_canonical(result, &wire)))
    goto out;
  *sealed = wire;
  wire = (ext_pledge_buffer){0};
out:
  ext_pledge_buffer_free(&wire);
  yyjson_doc_free(done);
  yyjson_mut_doc_free(d);
  return s;
}

ext_pledge_status ext_pledge_package_seal(const uint8_t *manifest, size_t len, const char *root,
                                          const char *manifest_path, const char *os,
                                          const char *arch, ext_pledge_buffer *sealed) {
  if (!sealed)
    return EXT_PLEDGE_INVALID;
  *sealed = (ext_pledge_buffer){0};
  if (!manifest_path)
    manifest_path = "ext.json";
  if (!manifest || !root || !target(os, arch) ||
      !ext_portable_path(manifest_path, strlen(manifest_path)))
    return EXT_PLEDGE_INVALID;
  yyjson_doc *doc = ext_parse(manifest, len);
  if (!doc)
    return EXT_PLEDGE_INVALID;
  yyjson_val *m = yyjson_doc_get_root(doc);
  ext_pledge_status s = yyjson_is_obj(m) ? seal(m, root, manifest_path, os, arch, sealed) : EXT_PLEDGE_INVALID;
  yyjson_doc_free(doc);
  return s;
}

ext_pledge_status ext_pledge_package_template(const uint8_t *manifest, size_t len, const char *os,
                                              const char *arch, ext_pledge_buffer *out) {
  if (!out)
    return EXT_PLEDGE_INVALID;
  *out = (ext_pledge_buffer){0};
  if (!manifest || !target(os, arch))
    return EXT_PLEDGE_INVALID;
  yyjson_doc *doc = ext_parse(manifest, len);
  yyjson_val *m = yyjson_doc_get_root(doc);
  if (!yyjson_is_obj(m)) {
    yyjson_doc_free(doc);
    return EXT_PLEDGE_INVALID;
  }
  yyjson_mut_doc *d = NULL;
  ext_pledge_status s = for_target(m, os, arch, &d);
  yyjson_doc_free(doc);
  if (s)
    return s;
  yyjson_doc *done = yyjson_mut_doc_imut_copy(d, NULL);
  yyjson_mut_doc_free(d);
  s = done ? ext_manifest_canonical(yyjson_doc_get_root(done), out) : EXT_PLEDGE_NOMEM;
  yyjson_doc_free(done);
  return s;
}

/* ---- the library interface: package_template and package_seal ---- */

/* Hands a buffer to the library interface as a NUL-terminated string. */
static ext_pledge_status hand_out(ext_pledge_buffer *b, char **out, size_t *out_len) {
  char *copy = malloc(b->len + 1);
  if (!copy) {
    ext_pledge_buffer_free(b);
    return EXT_PLEDGE_NOMEM;
  }
  memcpy(copy, b->data, b->len);
  copy[b->len] = 0;
  *out = copy, *out_len = b->len;
  ext_pledge_buffer_free(b);
  return EXT_PLEDGE_OK;
}

ext_pledge_status ext_interface_package_template(yyjson_val *in, char **out, size_t *out_len) {
  yyjson_val *manifest = yyjson_obj_get(in, "manifest");
  if (!yyjson_is_obj(manifest))
    return EXT_PLEDGE_INVALID;
  size_t n = 0;
  char *m = yyjson_val_write(manifest, 0, &n);
  if (!m)
    return EXT_PLEDGE_NOMEM;
  ext_pledge_buffer b = {0};
  ext_pledge_status s = ext_pledge_package_template((const uint8_t *)m, n, yyjson_get_str(yyjson_obj_get(in, "os")),
                                                    yyjson_get_str(yyjson_obj_get(in, "arch")), &b);
  free(m);
  return s ? s : hand_out(&b, out, out_len);
}


ext_pledge_status ext_interface_package_seal(yyjson_val *in, char **out, size_t *out_len) {
  yyjson_val *manifest = yyjson_obj_get(in, "manifest");
  const char *root = yyjson_get_str(yyjson_obj_get(in, "root"));
  yyjson_val *path = yyjson_obj_get(in, "manifest_path");
  if (!yyjson_is_obj(manifest) || !root || (path && !yyjson_is_str(path)))
    return EXT_PLEDGE_INVALID;
  size_t n = 0;
  char *m = yyjson_val_write(manifest, 0, &n);
  if (!m)
    return EXT_PLEDGE_NOMEM;
  ext_pledge_buffer b = {0};
  ext_pledge_status s = ext_pledge_package_seal((const uint8_t *)m, n, root, yyjson_get_str(path),
                                                yyjson_get_str(yyjson_obj_get(in, "os")),
                                                yyjson_get_str(yyjson_obj_get(in, "arch")), &b);
  free(m);
  return s ? s : hand_out(&b, out, out_len);
}

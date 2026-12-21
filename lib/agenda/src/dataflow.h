#ifndef EXT_AGENDA_DATAFLOW_H
#define EXT_AGENDA_DATAFLOW_H

#include "sha256.h"
#include "yyjson.h"

/* A missing bindings map declares no inputs. Output bindings must name a
 * direct dependency in depends_on. Returns an ext_agenda_code. */
int agenda_validate_bindings(yyjson_val *bindings, yyjson_val *depends_on);

/* A valid request answers with input and diagnostics. A required miss also
 * answers with an error and a null input so there is nothing to dispatch. */
int agenda_resolve_inputs(yyjson_val *input, yyjson_mut_doc *doc, yyjson_mut_val *output);

/* As above, obtaining prior output from the caller for each binding.
 * The callback returns NULL for an absent value or a JSON value (including null). */
int agenda_resolve_bound(yyjson_val *bindings, yyjson_val *context,
                         yyjson_val *(*output_for)(const char *, size_t, void *), void *data,
                         yyjson_mut_doc *doc, yyjson_mut_val *output);

/* Checks a JSON value before embedding it in Ext graph attributes. */
bool agenda_graph_value(yyjson_val *value);

/* Hashes bounded JSON with unique object keys. A missing value and JSON null
 * are distinct. Numbers use the Ext graph binary64 value domain. */
void agenda_hash_json(ext_hash *hash, yyjson_val *value);

#endif

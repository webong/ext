#ifndef EXT_AGENDA_CONDITION_H
#define EXT_AGENDA_CONDITION_H

#include "yyjson.h"

/* Validate the complete condition structure. Driver-specific compilation and
 * authorization belong to the host. Returns an ext_agenda_code. */
int agenda_validate_condition(yyjson_val *condition);

/* Evaluate composition using supplied leaf outcomes. If a needed leaf has no
 * outcome yet, return its document and its JSON Pointer from the condition root. */
int agenda_evaluate_bound(yyjson_val *condition, yyjson_val *outcomes, yyjson_mut_doc *doc, yyjson_mut_val *out);
int agenda_evaluate_condition(yyjson_val *input, yyjson_mut_doc *doc, yyjson_mut_val *out);

#endif

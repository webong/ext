#ifndef EXT_LEDGER_PRIVILEGE_H
#define EXT_LEDGER_PRIVILEGE_H
#include "ext_ledger.h"
#include "json.h"

/* Library-level privilege operations (handle 0):
 *   privilege_namespace, privilege_validate_intent, privilege_validate_outcome */
int ll_privilege_operation(const ext_ledger_context *ctx, const char *operation,
                           const lj_value *input, char **out, size_t *out_len);

/* Store-level privilege operations:
 *   privilege_record_intent, privilege_record_outcome, privilege_view */
int ll_privilege_store_operation(ext_ledger_store *store,
                                 const ext_ledger_context *ctx,
                                 const char *operation, const lj_value *input,
                                 char **out, size_t *out_len);
#endif

#ifndef EXT_LEDGER_RESOLVE_H
#define EXT_LEDGER_RESOLVE_H
#include "ext_ledger.h"
#include "json.h"

/* Library-level claim & resolve operations (handle 0):
 *   claims_namespace, claims_validate, claims_plan, resolve_select */
int ll_resolve_operation(const ext_ledger_context *ctx, const char *operation,
                         const lj_value *input, char **out, size_t *out_len);

/* Store-level claim & resolve operations:
 *   claims_record, claims_view, resolve_inventory, resolve */
int ll_resolve_store_operation(ext_ledger_store *store,
                               const ext_ledger_context *ctx,
                               const char *operation, const lj_value *input,
                               char **out, size_t *out_len);
#endif

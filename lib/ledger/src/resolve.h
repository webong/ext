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

/* Whether version satisfies constraint, in resolve's constraint grammar:
 * 1 if it does (an empty constraint is satisfied), 0 if it does not, -1 if the
 * constraint is not valid. */
int ll_version_satisfies(const char *version, const char *constraint);
#endif

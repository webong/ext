#ifndef EXT_LEDGER_GOVERN_H
#define EXT_LEDGER_GOVERN_H
#include "ext_ledger.h"
#include "json.h"

/* Library-level govern operations (handle 0):
 *   govern_namespace, govern_validate_binding */
int ll_govern_operation(const ext_ledger_context *ctx, const char *operation,
                        const lj_value *input, char **out, size_t *out_len);

/* Store-level govern operations:
 *   govern_bind, govern_unbind, govern_bindings, govern_drift */
int ll_govern_store_operation(ext_ledger_store *store,
                              const ext_ledger_context *ctx,
                              const char *operation, const lj_value *input,
                              char **out, size_t *out_len);
#endif

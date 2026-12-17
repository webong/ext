#ifndef EXT_LEDGER_INVENTORY_H
#define EXT_LEDGER_INVENTORY_H
#include "ext_ledger.h"
#include "json.h"
int ll_inventory_operation(const ext_ledger_context *ctx, const char *operation,
                           const lj_value *input, char **out, size_t *out_len);
/* inventory_record and inventory_view over a store: the whole workflow of one
 * installer's namespace (register, read, plan, revision-checked commit). */
int ll_inventory_store_operation(ext_ledger_store *store,
                                 const ext_ledger_context *ctx, const char *operation,
                                 const lj_value *input, char **out, size_t *out_len);
#endif

/* A shared library with Ext linked in statically. Only ext_embed_check is exported. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ext_agenda.h"
#include "ext_ledger.h"
#include "ext_pledge_host.h"

typedef struct {
  const void *ledger_code_name;
  const void *agenda_code_name;
  const void *pledge_abi_version;
} ext_embed_functions;

/* Uses each embedded library and reports the addresses its calls bind to, so the
 * caller can tell them from the copies in Ext's own shared libraries. */
__attribute__((visibility("default"))) const char *ext_embed_check(ext_embed_functions *bound) {
  ext_ledger_store *store = NULL;
  if (ext_ledger_store_open_memory(NULL, &store) != EXT_LEDGER_OK || store == NULL) return "ledger: open memory store";
  ext_ledger_store_close(store);
  const char *name = ext_ledger_code_name(EXT_LEDGER_OK);
  if (name == NULL || strlen(name) == 0) return "ledger: code name";
  if (ext_agenda_abi_version() != EXT_AGENDA_ABI_VERSION) return "agenda: ABI version";
  name = ext_agenda_code_name(EXT_AGENDA_OK);
  if (name == NULL || strlen(name) == 0) return "agenda: code name";
  if (ext_pledge_host_abi_version() != EXT_PLEDGE_HOST_ABI_VERSION) return "pledge: ABI version";
  ext_pledge_cancel *cancel = NULL;
  if (ext_pledge_cancel_create(&cancel) != 0 || cancel == NULL) return "pledge: cancel token";
  ext_pledge_cancel_signal(cancel);
  int signaled = ext_pledge_cancel_is_signaled(cancel);
  ext_pledge_cancel_destroy(cancel);
  if (!signaled) return "pledge: cancel signal";
  bound->ledger_code_name = (const void *)(uintptr_t)&ext_ledger_code_name;
  bound->agenda_code_name = (const void *)(uintptr_t)&ext_agenda_code_name;
  bound->pledge_abi_version = (const void *)(uintptr_t)&ext_pledge_host_abi_version;
  return NULL;
}

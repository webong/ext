#include "ext_agenda.h"
#include <string.h>

int main(void) {
  char *schema = NULL;
  size_t size = 0;
  if (ext_agenda_abi_version() != EXT_AGENDA_ABI_VERSION) return 1;
  int rc = ext_agenda_call(0, "schema", NULL, 0, &schema, &size);
  int ok = rc == EXT_AGENDA_OK && size > 0 && schema && strstr(schema, EXT_AGENDA_NAMESPACE);
  ext_agenda_free(schema);
  return ok ? 0 : 1;
}

/* A guest behind the library interface (interface.c): the engine validates each request and frames
 * its response, and the binding answers the request as an event. */
#ifndef EXT_INTERFACE_GUEST_H
#define EXT_INTERFACE_GUEST_H
#include "interface_host.h"
typedef struct ext_interface_guest ext_interface_guest;
ext_pledge_status ext_interface_guest_open(yyjson_val *config, ext_interface_guest **out);
/* invoke honours the cancellation a submitted operation carries. */
ext_pledge_status ext_interface_guest_call(ext_interface_guest *, const char *op, yyjson_val *in,
                                           const ext_pledge_cancel *cancel, char **out, size_t *out_len);
/* shutdown wakes every request waiting for its answer; free runs once no call holds the guest. */
void ext_interface_guest_shutdown(ext_interface_guest *);
void ext_interface_guest_free(ext_interface_guest *);
/* The queue its requests wait in; interface.c watches its notifier. */
ext_interface_host *ext_interface_guest_events(ext_interface_guest *);
#endif

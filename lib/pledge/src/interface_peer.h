#ifndef EXT_INTERFACE_PEER_H
#define EXT_INTERFACE_PEER_H
#include "interface_host.h"
typedef struct ext_interface_peer ext_interface_peer;
ext_pledge_status ext_interface_peer_open(yyjson_val *, ext_interface_peer **);
ext_pledge_status ext_interface_peer_call(ext_interface_peer *, const char *,
                                          yyjson_val *, char **, size_t *);
void ext_interface_peer_shutdown(ext_interface_peer *);
void ext_interface_peer_free(ext_interface_peer *);
/* The queue its policy events wait in; interface.c watches its notifier. */
ext_interface_host *ext_interface_peer_events(ext_interface_peer *);
#endif

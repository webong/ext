#ifndef EXT_EGRESS_H
#define EXT_EGRESS_H
/* The egress proxy of a grant whose network is "proxy" (docs/adr-sandboxing.md, section 6): an HTTP proxy
 * that connects to the hosts the grant names and to nothing else. It exists for one confined launch and
 * ends with it. A driver leaves the program no other way out and gives this the socket it listens on. */
#include "ext_socket.h"
#include "wire.h"

typedef struct ext_egress ext_egress;
/* hosts is the grant's network.hosts, already checked. listener is a listening TCP socket, which this takes
 * in every case. */
ext_pledge_status ext_egress_open(yyjson_val *hosts, ext_socket listener, ext_egress **out);
/* Ends every connection. A name still being looked up keeps a thread of its own until the lookup ends. */
void ext_egress_close(ext_egress *);
#endif

/* Streams on a host (interface_stream.c) take the guest's `ready` calls of ext.stream.signal/v2. The
 * host answers such a call where it reads it: no hook runs, and none is needed. */
#ifndef EXT_HOST_SIGNAL_H
#define EXT_HOST_SIGNAL_H
#include "ext_pledge_host.h"

typedef struct ext_host_listener {
  struct ext_host_listener *next;
  /* The id of a stream that has something to read, or NULL once the host is closed. The host is
   * locked: return at once and do not call it. */
  void (*notify)(void *user, const char *id);
  void *user;
} ext_host_listener;
void ext_host_listen(ext_pledge_host *, ext_host_listener *);
void ext_host_unlisten(ext_pledge_host *, ext_host_listener *);
/* Whether the guest declares `ready`, over a backend that carries calls to the host. */
int ext_host_signals(ext_pledge_host *);
#endif

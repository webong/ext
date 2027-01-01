#ifndef EXT_HOST_COMMAND_H
#define EXT_HOST_COMMAND_H
#include "ext_pledge_host.h"
ext_pledge_status ext_host_command_config(ext_pledge_host *,
                                          const intptr_t standard[3],
                                          const int *, size_t);
/* Gives a socket backend's socket back to the caller; nothing on another host. */
void ext_host_disown(ext_pledge_host *);
ext_pledge_status ext_host_command_exit(ext_pledge_host *, int *);
/* Whether the backend is the engine's own shared library one: its guest runs in this process. */
int ext_backend_is_library(const ext_pledge_backend_extension_context *);
#endif

#ifndef EXT_HOST_COMMAND_H
#define EXT_HOST_COMMAND_H
#include "ext_pledge_host.h"
ext_pledge_status ext_host_command_config(ext_pledge_host *,
                                          const intptr_t standard[3],
                                          const int *, size_t);
ext_pledge_status ext_host_command_exit(ext_pledge_host *, int *);
#endif

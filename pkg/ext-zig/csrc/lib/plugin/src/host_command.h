#ifndef EXT_HOST_COMMAND_H
#define EXT_HOST_COMMAND_H
#include "ext_plugin_host.h"
ext_plugin_status ext_host_command_config(ext_plugin_host *,
                                          const intptr_t standard[3],
                                          const int *, size_t);
ext_plugin_status ext_host_command_exit(ext_plugin_host *, int *);
#endif

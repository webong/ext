#ifndef EXT_EXECUTION_PROCESSES_H
#define EXT_EXECUTION_PROCESSES_H
#include "interface_host.h"
typedef struct ext_execution_processes ext_execution_processes;
ext_execution_processes *ext_execution_processes_new(void);
void ext_execution_processes_shutdown(ext_execution_processes *);
void ext_execution_processes_free(ext_execution_processes *);
ext_plugin_status ext_execution_processes_call(ext_execution_processes *,
                                               const char *, yyjson_val *,
                                               char **, size_t *);
#endif

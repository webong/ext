#ifndef EXT_COMMAND_SOCKET_H
#define EXT_COMMAND_SOCKET_H
#include "ext_plugin_host.h"
#include <stddef.h>
typedef struct ext_command_socket ext_command_socket;
ext_plugin_status ext_command_socket_open(char *const *environment,
                                          ext_command_socket **out);
char *const *ext_command_socket_environment(ext_command_socket *c);
ext_plugin_status ext_command_socket_wait(ext_command_socket *c, int write,
                                          int timeout);
ptrdiff_t ext_command_socket_read(ext_command_socket *c, uint8_t *p, size_t n);
ptrdiff_t ext_command_socket_write(ext_command_socket *c, const uint8_t *p,
                                   size_t n);
void ext_command_socket_kill(ext_command_socket *c);
void ext_command_socket_destroy(ext_command_socket *c);
#endif

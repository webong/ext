#ifndef EXT_COMMAND_SOCKET_H
#define EXT_COMMAND_SOCKET_H
#include "ext_pledge_host.h"
#include <stddef.h>
typedef struct ext_command_socket ext_command_socket;
ext_pledge_status ext_command_socket_open(char *const *environment,
                                          ext_command_socket **out);
/* A connected stream socket the caller opened, taken over as if its peer had
 * authenticated: the caller vouches for who is at the other end. The caller keeps
 * the socket when this fails. */
ext_pledge_status ext_command_socket_adopt(intptr_t socket,
                                           ext_command_socket **out);
/* Gives an adopted socket back: destroy then leaves it open. */
void ext_command_socket_disown(ext_command_socket *c);
char *const *ext_command_socket_environment(ext_command_socket *c);
ext_pledge_status ext_command_socket_wait(ext_command_socket *c, int write,
                                          int timeout);
ptrdiff_t ext_command_socket_read(ext_command_socket *c, uint8_t *p, size_t n);
ptrdiff_t ext_command_socket_write(ext_command_socket *c, const uint8_t *p,
                                   size_t n);
void ext_command_socket_kill(ext_command_socket *c);
void ext_command_socket_destroy(ext_command_socket *c);
#endif

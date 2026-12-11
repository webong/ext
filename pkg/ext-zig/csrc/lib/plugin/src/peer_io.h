#ifndef EXT_PEER_IO_H
#define EXT_PEER_IO_H
#include "ext_plugin_host.h"
#include <stdint.h>
typedef int (*ext_peer_canceled)(void *);
typedef struct {
  char path[16];
  char session[257];
  int status;
  char *body;
  size_t length;
} ext_peer_message;
ext_plugin_status ext_peer_listen(char **directory, char **path, int *fd);
ext_plugin_status ext_peer_accept(int listener, int *fd);
ext_plugin_status ext_peer_connect(const char *path, int64_t until,
                                   ext_peer_canceled, void *, int *fd);
ext_plugin_status ext_peer_receive(int fd, int response, int64_t until,
                                   ext_peer_canceled, void *,
                                   ext_peer_message *);
ext_plugin_status ext_peer_send(int fd, const char *path, const char *session,
                                int status, const char *body, size_t length,
                                int64_t until, ext_peer_canceled, void *);
#endif

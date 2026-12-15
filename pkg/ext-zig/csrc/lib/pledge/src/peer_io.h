#ifndef EXT_PEER_IO_H
#define EXT_PEER_IO_H
#include "ext_pledge_host.h"
#include <stdint.h>
#if (defined(__linux__) || defined(__APPLE__) || defined(_WIN32)) &&            \
    !defined(EXT_PEER_UNSUPPORTED)
#define EXT_PEER_SUPPORTED
#endif
#ifdef _WIN32
typedef void *ext_peer_handle;
#define EXT_PEER_INVALID NULL
#else
typedef int ext_peer_handle;
#define EXT_PEER_INVALID (-1)
#endif
typedef struct ext_peer_listener ext_peer_listener;
typedef int (*ext_peer_canceled)(void *);
typedef struct {
  char path[16];
  char session[257];
  int status;
  char *body;
  size_t length;
} ext_peer_message;
int ext_peer_endpoint_valid(const char *endpoint);
ext_pledge_status ext_peer_listen(ext_peer_listener **);
const char *ext_peer_endpoint(ext_peer_listener *);
void ext_peer_unlisten(ext_peer_listener *);
ext_pledge_status ext_peer_accept(ext_peer_listener *, ext_peer_handle *);
ext_pledge_status ext_peer_connect(const char *path, int64_t until,
                                   ext_peer_canceled, void *, ext_peer_handle *);
void ext_peer_close(ext_peer_handle);
void ext_peer_finish(ext_peer_handle, int64_t until, ext_peer_canceled, void *);
ext_pledge_status ext_peer_transfer(ext_peer_handle, char *, size_t, int write,
                                    int64_t until, ext_peer_canceled, void *);
ext_pledge_status ext_peer_receive(ext_peer_handle, int response, int64_t until,
                                   ext_peer_canceled, void *,
                                   ext_peer_message *);
ext_pledge_status ext_peer_send(ext_peer_handle, const char *path, const char *session,
                                int status, const char *body, size_t length,
                                int64_t until, ext_peer_canceled, void *);
#endif

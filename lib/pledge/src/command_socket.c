/* Private command protocol channel. Standard streams belong to the command.
 * The existing EXT_COMMAND_ADDR/TOKEN handshake is unchanged. No ambient
 * address or token is accepted from the embedding host's environment. */
#define _POSIX_C_SOURCE 200809L
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET socket_t;
#define BAD INVALID_SOCKET
#define close_socket closesocket
#define SHUT_BOTH SD_BOTH
#define env_prefix _strnicmp
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int socket_t;
#define BAD (-1)
#define close_socket close
#define SHUT_BOTH SHUT_RDWR
#define env_prefix strncmp
#endif
#include "command_socket.h"
#include "platform.h"
#include "progress.h"
#include "sync.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct ext_command_socket {
  socket_t listener, socket;
  pthread_mutex_t mu;
  int stopped, authenticated;
  char token[65], supplied[65];
  size_t received;
  int64_t accepted_at;
  char **environment;
};
static int nonblocking(socket_t fd) {
#ifdef _WIN32
  u_long yes = 1;
  return ioctlsocket(fd, FIONBIO, &yes) == 0 &&
         SetHandleInformation((HANDLE)fd, HANDLE_FLAG_INHERIT, 0);
#else
  if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ||
      fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) < 0)
    return 0;
#ifdef SO_NOSIGPIPE
  int yes = 1;
  if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof yes))
    return 0;
#endif
  return 1;
#endif
}
static int again(void) {
#ifdef _WIN32
  int e = WSAGetLastError();
  return e == WSAEWOULDBLOCK || e == WSAEINTR;
#else
  return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
#endif
}
/* Waits for fd. ext_command_socket_kill shuts the socket down, which ends a
 * POSIX poll at once, so it waits the caller's whole timeout there; Windows
 * keeps the bounded slices. */
static int ready_socket(socket_t fd, int write, int timeout) {
#ifdef _WIN32
  if (timeout < 0 || timeout > 50)
    timeout = 50;
  fd_set reads, writes;
  FD_ZERO(&reads);
  FD_ZERO(&writes);
  if (write)
    FD_SET(fd, &writes);
  else
    FD_SET(fd, &reads);
  struct timeval tv = {timeout / 1000, (timeout % 1000) * 1000};
  return select(0, &reads, &writes, NULL, &tv);
#else
  struct pollfd p = {fd, write ? POLLOUT : POLLIN, 0};
  return poll(&p, 1, timeout);
#endif
}
ext_pledge_status ext_command_socket_open(char *const *env,
                                          ext_command_socket **out) {
#ifdef _WIN32
  WSADATA data;
  if (WSAStartup(MAKEWORD(2, 2), &data))
    return EXT_PLEDGE_IO;
#endif
  ext_command_socket *c = calloc(1, sizeof *c);
  if (!c) {
#ifdef _WIN32
    WSACleanup();
#endif
    return EXT_PLEDGE_NOMEM;
  }
  c->listener = c->socket = BAD;
  if (pthread_mutex_init(&c->mu, NULL)) {
    free(c);
#ifdef _WIN32
    WSACleanup();
#endif
    return EXT_PLEDGE_IO;
  }
  unsigned char secret[32];
  if (ext_random_bytes(secret, sizeof secret))
    goto fail;
  const char *hex = "0123456789abcdef";
  for (size_t i = 0; i < sizeof secret; i++) {
    c->token[2 * i] = hex[secret[i] >> 4];
    c->token[2 * i + 1] = hex[secret[i] & 15];
  }
  c->listener = socket(AF_INET, SOCK_STREAM, 0);
  if (c->listener == BAD || !nonblocking(c->listener))
    goto fail;
  struct sockaddr_in address;
  memset(&address, 0, sizeof address);
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(0x7f000001u);
  if (bind(c->listener, (struct sockaddr *)&address, sizeof address) ||
      listen(c->listener, 8))
    goto fail;
#ifdef _WIN32
  int size = sizeof address;
#else
  socklen_t size = sizeof address;
#endif
  if (getsockname(c->listener, (struct sockaddr *)&address, &size))
    goto fail;
  size_t count = 0;
  while (env && env[count])
    count++;
  c->environment = calloc(count + 3, sizeof(char *));
  if (!c->environment)
    goto fail;
  size_t n = 0;
  for (size_t i = 0; i < count; i++) {
    if (!env_prefix(env[i], "EXT_COMMAND_ADDR=", 17) ||
        !env_prefix(env[i], "EXT_COMMAND_TOKEN=", 18))
      continue;
    c->environment[n] = strdup(env[i]);
    if (!c->environment[n++])
      goto fail;
  }
  char value[128];
  snprintf(value, sizeof value, "EXT_COMMAND_ADDR=127.0.0.1:%u",
           (unsigned)ntohs(address.sin_port));
  c->environment[n] = strdup(value);
  if (!c->environment[n++])
    goto fail;
  snprintf(value, sizeof value, "EXT_COMMAND_TOKEN=%s", c->token);
  c->environment[n] = strdup(value);
  if (!c->environment[n])
    goto fail;
  *out = c;
  return EXT_PLEDGE_OK;
fail:
  ext_command_socket_destroy(c);
  return EXT_PLEDGE_IO;
}
static int not_connected(void) {
#ifdef _WIN32
  return WSAGetLastError() == WSAENOTCONN;
#else
  return errno == ENOTCONN;
#endif
}
ext_pledge_status ext_command_socket_adopt(intptr_t socket,
                                           ext_command_socket **out) {
#ifdef _WIN32
  WSADATA data;
  if (WSAStartup(MAKEWORD(2, 2), &data))
    return EXT_PLEDGE_IO;
#endif
  socket_t fd = (socket_t)socket;
  int type = 0;
#ifdef _WIN32
  int size = sizeof type;
#else
  socklen_t size = sizeof type;
#endif
  ext_command_socket *c = NULL;
  ext_pledge_status status = EXT_PLEDGE_INVALID;
  if (getsockopt(fd, SOL_SOCKET, SO_TYPE, (void *)&type, &size) ||
      type != SOCK_STREAM)
    goto fail;
  /* A peer that has already left is for the handshake to find; some systems
   * then name no peer either, with another error. */
  struct sockaddr_storage peer;
  size = sizeof peer;
  if (getpeername(fd, (struct sockaddr *)&peer, &size) && not_connected())
    goto fail;
  status = EXT_PLEDGE_NOMEM;
  if (!(c = calloc(1, sizeof *c)))
    goto fail;
  status = EXT_PLEDGE_IO;
  if (!nonblocking(fd) || pthread_mutex_init(&c->mu, NULL))
    goto fail;
  c->listener = BAD;
  c->socket = fd;
  c->authenticated = 1;
  *out = c;
  return EXT_PLEDGE_OK;
fail:
  free(c);
#ifdef _WIN32
  WSACleanup();
#endif
  return status;
}
void ext_command_socket_disown(ext_command_socket *c) {
  pthread_mutex_lock(&c->mu);
  c->stopped = 1;
  c->socket = BAD;
  pthread_mutex_unlock(&c->mu);
}
char *const *ext_command_socket_environment(ext_command_socket *c) {
  return c->environment;
}
ext_pledge_status ext_command_socket_wait(ext_command_socket *c, int write,
                                          int timeout) {
  pthread_mutex_lock(&c->mu);
  ext_pledge_status status = EXT_PLEDGE_TIMEOUT;
  if (c->stopped) {
    status = EXT_PLEDGE_CLOSED;
    goto done;
  }
  if (c->authenticated) {
    socket_t fd = c->socket;
    pthread_mutex_unlock(&c->mu);
    int ready = ready_socket(fd, write, timeout);
    return ready > 0               ? EXT_PLEDGE_OK
           : ready == 0 || again() ? EXT_PLEDGE_TIMEOUT
                                   : EXT_PLEDGE_IO;
  }
  /* Bounded polls allow cancellation and slow unauthenticated clients cannot
   * monopolize the deadline. Authentication consumes exactly its own bytes. */
  if (timeout < 0 || timeout > 50)
    timeout = 50;
  socket_t fd = c->socket == BAD ? c->listener : c->socket;
  int ready = ready_socket(fd, 0, timeout);
  if (ready < 0) {
    status = again() ? EXT_PLEDGE_TIMEOUT : EXT_PLEDGE_IO;
    goto done;
  }
  if (!ready)
    goto expire;
  if (c->authenticated) {
    status = EXT_PLEDGE_OK;
    goto done;
  }
  if (c->socket == BAD) {
    c->socket = accept(c->listener, NULL, NULL);
    if (c->socket != BAD && !nonblocking(c->socket)) {
      close_socket(c->socket);
      c->socket = BAD;
    }
    c->accepted_at = ext_mono_ns() / 1000000;
    c->received = 0;
    goto done;
  }
  int n =
      recv(c->socket, c->supplied + c->received, (int)(65 - c->received), 0);
  if (n > 0)
    c->received += (size_t)n;
  if (c->received == 65) {
    unsigned difference = (unsigned char)c->supplied[64] ^ '\n';
    for (size_t i = 0; i < 64; i++)
      difference |= (unsigned char)c->supplied[i] ^ (unsigned char)c->token[i];
    if (!difference) {
      c->authenticated = 1;
      close_socket(c->listener);
      c->listener = BAD;
      goto done;
    }
  }
  if ((n == 0) || (n < 0 && !again()) || c->received == 65) {
    close_socket(c->socket);
    c->socket = BAD;
  }
expire:
  if (!c->authenticated && c->socket != BAD &&
      ext_mono_ns() / 1000000 - c->accepted_at >= 1000) {
    close_socket(c->socket);
    c->socket = BAD;
  }
done:
  pthread_mutex_unlock(&c->mu);
  return status;
}
ptrdiff_t ext_command_socket_read(ext_command_socket *c, uint8_t *p, size_t n) {
  pthread_mutex_lock(&c->mu);
  int got =
      c->authenticated && !c->stopped
          ? recv(c->socket, (char *)p, (int)(n > INT_MAX ? INT_MAX : n), 0)
          : -1;
  ptrdiff_t result = c->stopped           ? -1
                     : !c->authenticated  ? 0
                     : got < 0 && again() ? 0
                     : got <= 0           ? -1
                                          : got;
  pthread_mutex_unlock(&c->mu);
  return result;
}
ptrdiff_t ext_command_socket_write(ext_command_socket *c, const uint8_t *p,
                                   size_t n) {
#ifdef MSG_NOSIGNAL
  int flags = MSG_NOSIGNAL;
#else
  int flags = 0;
#endif
  pthread_mutex_lock(&c->mu);
  int got = c->authenticated && !c->stopped
                ? send(c->socket, (const char *)p,
                       (int)(n > INT_MAX ? INT_MAX : n), flags)
                : -1;
  ptrdiff_t result = c->stopped           ? -1
                     : !c->authenticated  ? 0
                     : got < 0 && again() ? 0
                     : got <= 0           ? -1
                                          : got;
  pthread_mutex_unlock(&c->mu);
  return result;
}
void ext_command_socket_kill(ext_command_socket *c) {
  if (!c)
    return;
  pthread_mutex_lock(&c->mu);
  c->stopped = 1;
  if (c->socket != BAD)
    shutdown(c->socket, SHUT_BOTH);
  pthread_mutex_unlock(&c->mu);
}
void ext_command_socket_destroy(ext_command_socket *c) {
  if (!c)
    return;
  if (c->listener != BAD)
    close_socket(c->listener);
  if (c->socket != BAD)
    close_socket(c->socket);
  if (c->environment) {
    for (size_t i = 0; c->environment[i]; i++)
      free(c->environment[i]);
    free(c->environment);
  }
  pthread_mutex_destroy(&c->mu);
  free(c);
#ifdef _WIN32
  WSACleanup();
#endif
}

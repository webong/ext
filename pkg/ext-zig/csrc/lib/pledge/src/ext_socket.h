#ifndef EXT_SOCKET_H
#define EXT_SOCKET_H
/* The stream sockets of the egress proxy, over Winsock or POSIX. */
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET ext_socket;
#define BAD_SOCKET INVALID_SOCKET
#define close_socket closesocket
#else
#include <sys/socket.h>
#include <unistd.h>
typedef int ext_socket;
#define BAD_SOCKET (-1)
#define close_socket close
#endif
#endif

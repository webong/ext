#ifndef EXT_CHANNEL_H
#define EXT_CHANNEL_H
/* Internal platform layer under the host: one child process and the byte
 * stream to it, or a connected socket and no child. host.c owns the protocol, deadlines, cancellation and state;
 * a channel only spawns the child, moves bytes and kills or reaps it.
 * Implemented by channel_posix.c (socket pair, poll) and channel_win32.c
 * (anonymous pipes with a reader and a writer thread). */
#include "ext_pledge_host.h"
#include <stddef.h>
#include <stdint.h>

struct ext_sandbox;
typedef struct ext_channel ext_channel;
typedef struct {
  const char *path;         /* absolute path of a regular file */
  char *const *arguments;   /* NULL-terminated, argv[0] included */
  char *const *environment; /* NULL-terminated NAME=value entries */
  const char *directory;    /* working directory, NULL inherits */
  int capture_stderr;       /* retain the first stderr_limit bytes */
  size_t stderr_limit;
  int command; /* 1: command guest socket, 2: ordinary command, no handshake */
  intptr_t standard[3]; /* OS descriptors on POSIX, HANDLE values on Windows */
  /* A command that runs in a terminal the caller opened: on POSIX the program's side of it, which becomes
   * its three standard streams and the controlling terminal of a session it leads; on Windows an HPCON.
   * standard is then not used, and ending the command ends the whole session. 0 is none. */
  intptr_t terminal;
  const int *extra_fds;
  size_t extra_count;
  int external_liveness; /* launcher supplies a private parent-death monitor */
  int map_extra; /* map extra_fds to 3.. instead of retaining their numbers */
  int own_group; /* a guest (command 0) in its own process group, killed as one */
  /* Confines the child before it becomes the program; NULL runs it with the user's authority. Only for a
   * command or a guest in its own group, and its environment is the one above. EXT_PLEDGE_UNSUPPORTED
   * where no driver exists, EXT_PLEDGE_IO when the OS refuses: nothing runs unconfined. */
  const struct ext_sandbox *sandbox;
} ext_launch;

/* Whether path is absolute on this platform: begins with "/" on POSIX; a drive
 * letter and a separator ("C:\\", "C:/") or a UNC prefix on Windows. */
int ext_path_is_absolute(const char *path);
/* Spawns the child and sets up the stream. EXT_PLEDGE_IO on failure to start,
 * EXT_PLEDGE_INVALID for a path that is not a regular file,
 * EXT_PLEDGE_UNSUPPORTED for a working directory the platform cannot honor. */
ext_pledge_status ext_channel_open(const ext_launch *launch, ext_channel **out);
/* A channel over a connected stream socket and no child: kill shuts it down and
 * destroy closes it. The caller keeps the socket when this fails. */
ext_pledge_status ext_channel_adopt(intptr_t socket, ext_channel **out);
/* Gives the socket of ext_channel_adopt back, for destroy to leave it open. */
void ext_channel_disown(ext_channel *c);
/* EXT_PLEDGE_OK when the stream can be read (write == 0) or written (write !=
 * 0) without blocking, EXT_PLEDGE_TIMEOUT when timeout_ms passes first,
 * EXT_PLEDGE_IO on error or hangup. May return EXT_PLEDGE_TIMEOUT early;
 * callers loop against a deadline. */
ext_pledge_status ext_channel_wait(ext_channel *c, int write, int timeout_ms);
/* Nonblocking transfer: the byte count, 0 when it would block, -1 on error or
 * end of stream. */
ptrdiff_t ext_channel_read(ext_channel *c, uint8_t *buffer, size_t length);
ptrdiff_t ext_channel_write(ext_channel *c, const uint8_t *buffer,
                            size_t length);
/* The child sees end of input on its standard input; its output stays readable. */
void ext_channel_close_input(ext_channel *c);
/* Kills the child and unblocks waiters. Idempotent; callable from any thread.
 */
void ext_channel_kill(ext_channel *c);
/* Waits for a killed child to exit, leaving it to ext_channel_destroy to reap, so what it held
 * (a listening address, a lock) is free when this returns. Callable from any thread and more than
 * once, but not beside ext_channel_destroy. */
void ext_channel_wait_exit(ext_channel *c);
/* Kills if needed, reaps the child, stops helper threads and frees c. */
void ext_channel_destroy(ext_channel *c);
/* Locator only; the channel retains the child until destruction. */
uint64_t ext_channel_process_id(ext_channel *c);
/* Copies up to capacity bytes of the retained stderr; returns the retained
 * size. */
size_t ext_channel_stderr(ext_channel *c, uint8_t *buffer, size_t capacity);
/* Nonblocking exit observation: -1 while running, otherwise shell exit status.
 */
int ext_channel_exit_code(ext_channel *c);
#endif

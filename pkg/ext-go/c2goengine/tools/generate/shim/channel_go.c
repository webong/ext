/* Stands in for channel_posix.c and channel_win32.c in the host profile: the channel layer (one
   child process and the byte stream to it, channel.h) is written in Go, which points
   ext_channel_ops_table at its functions before the engine opens a host. A global the C reads, not a
   function the Go calls, because ccgo drops functions nothing in C refers to. */
#include "channel.h"

typedef struct {
  int (*is_absolute)(const char *);
  ext_pledge_status (*open)(const ext_launch *, ext_channel **);
  ext_pledge_status (*wait)(ext_channel *, int, int);
  ptrdiff_t (*read)(ext_channel *, uint8_t *, size_t);
  ptrdiff_t (*write)(ext_channel *, const uint8_t *, size_t);
  void (*kill)(ext_channel *);
  void (*wait_exit)(ext_channel *);
  void (*destroy)(ext_channel *);
  size_t (*stderr_copy)(ext_channel *, uint8_t *, size_t);
  uint64_t (*process_id)(ext_channel *);
  void (*close_input)(ext_channel *);
  int (*exit_code)(ext_channel *);
} ext_channel_ops;

const ext_channel_ops *ext_channel_ops_table;
#define ops (*ext_channel_ops_table)

int ext_path_is_absolute(const char *path) { return ops.is_absolute(path); }
ext_pledge_status ext_channel_open(const ext_launch *launch, ext_channel **out) {
  if (launch->command || launch->sandbox) return EXT_PLEDGE_UNSUPPORTED;
  return ops.open(launch, out);
}
/* The Go channel runs child processes only, so the socket backend is not in the translation. */
ext_pledge_status ext_channel_adopt(intptr_t socket, ext_channel **out) {
  (void)socket;
  (void)out;
  return EXT_PLEDGE_UNSUPPORTED;
}
void ext_channel_disown(ext_channel *c) { (void)c; }
ext_pledge_status ext_channel_wait(ext_channel *c, int write, int timeout_ms) {
  return ops.wait(c, write, timeout_ms);
}
ptrdiff_t ext_channel_read(ext_channel *c, uint8_t *buffer, size_t length) {
  return ops.read(c, buffer, length);
}
ptrdiff_t ext_channel_write(ext_channel *c, const uint8_t *buffer,
                            size_t length) {
  return ops.write(c, buffer, length);
}
void ext_channel_kill(ext_channel *c) { ops.kill(c); }
void ext_channel_wait_exit(ext_channel *c) { ops.wait_exit(c); }
void ext_channel_destroy(ext_channel *c) { ops.destroy(c); }
size_t ext_channel_stderr(ext_channel *c, uint8_t *buffer, size_t capacity) {
  return ops.stderr_copy(c, buffer, capacity);
}

uint64_t ext_channel_process_id(ext_channel *c) { return ops.process_id(c); }
void ext_channel_close_input(ext_channel *c) { ops.close_input(c); }

int ext_channel_exit_code(ext_channel *c) { return ops.exit_code(c); }

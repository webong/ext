#include "guest.h"

#include <errno.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

static bool all(int fd, char *data, size_t size, bool writing) {
  while (size) {
    /* The other side may be gone: that is an error here, not a SIGPIPE. */
    ssize_t n = writing ? send(fd, data, size, MSG_NOSIGNAL) : read(fd, data, size);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return false;
    data += n;
    size -= (size_t)n;
  }
  return true;
}

bool frame_write(int fd, uint32_t tag, const void *data, uint32_t size) {
  uint32_t head[2] = {tag, size};
  return all(fd, (char *)head, sizeof head, true) && all(fd, (char *)data, size, true);
}

bool frame_read(int fd, uint32_t *tag, char **data, uint32_t *size) {
  uint32_t head[2];
  *data = NULL;
  if (!all(fd, (char *)head, sizeof head, false) || !(*data = malloc((size_t)head[1] + 1))) return false;
  *tag = head[0];
  *size = head[1];
  (*data)[*size] = 0;
  if (all(fd, *data, *size, false)) return true;
  free(*data);
  *data = NULL;
  return false;
}

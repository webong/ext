#ifndef EXT_HANDSHAKE_H
#define EXT_HANDSHAKE_H
/* The guest ABI's handshake input (ext_pledge_guest.h): {"deadline":"<RFC 3339 UTC>"}, the
 * request the engine sends a backend's handshake. */
#include "platform.h"
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#define EXT_HANDSHAKE_REQUEST_BYTES 64
/* For a deadline wall_ms milliseconds after the Unix epoch. Returns the length written to out,
 * or 0 when the time cannot be written. */
static inline int ext_handshake_request(int64_t wall_ms, char out[EXT_HANDSHAKE_REQUEST_BYTES]) {
  char stamp[40];
  time_t seconds = (time_t)(wall_ms / 1000);
  struct tm t;
  ext_gmtime(&seconds, &t);
  if (!strftime(stamp, sizeof(stamp), "%Y-%m-%dT%H:%M:%S", &t))
    return 0;
  int n = snprintf(out, EXT_HANDSHAKE_REQUEST_BYTES, "{\"deadline\":\"%s.%03lldZ\"}", stamp,
                   (long long)(wall_ms % 1000));
  return n > 0 && n < EXT_HANDSHAKE_REQUEST_BYTES ? n : 0;
}
#endif

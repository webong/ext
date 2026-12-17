#ifndef EXT_PLEDGE_STREAM_H
#define EXT_PLEDGE_STREAM_H
#include "ext_pledge_host.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct ext_pledge_streams ext_pledge_streams;
typedef struct {
  uint32_t struct_size, capacity, max_age_ms;
  void *user;
  /* open gets a separate lifetime signal. Call cancellation applies during
   * open only; a successful stream outlives that call. Value ownership
   * transfers even on failure. Read emits exactly one {items:[...],done:bool}
   * JSON value. close must unblock read and may run concurrently with it.
   * release runs after close and all reads have joined. No callback may unwind
   * or reenter. */
  ext_pledge_status (*open)(void *, const ext_pledge_call_options *, const ext_pledge_cancel *,
                     const uint8_t *, size_t, void **);
  ext_pledge_status (*read)(void *, void *, const ext_pledge_call_options *,
                     const ext_pledge_cancel *, uint32_t limit, ext_pledge_emit, void *);
  ext_pledge_status (*close)(void *, void *);
  void (*release)(void *, void *);
} ext_pledge_stream_options;
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_streams_create(const ext_pledge_stream_options *,
                                           ext_pledge_streams **);
/* Scope is an authenticated subject supplied by the application, 1..256 bytes.
 * Never pass a caller-controlled claim without authorization. IDs are 24 random
 * bytes encoded as 48 lowercase hex characters. Open output is a JSON string.
 */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_streams_open(ext_pledge_streams *, const uint8_t *scope,
                                         size_t, const uint8_t *parameters,
                                         size_t, const ext_pledge_call_options *,
                                         ext_pledge_buffer *id);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_streams_read(ext_pledge_streams *, const uint8_t *scope,
                                         size_t, const char *id,
                                         uint64_t sequence, uint32_t limit,
                                         const ext_pledge_call_options *,
                                         ext_pledge_buffer *);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_streams_remove(ext_pledge_streams *, const uint8_t *scope,
                                           size_t, const char *id);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_streams_close(ext_pledge_streams *);
/* Requires close, all calls joined, no retained readers. EXT_PLEDGE_DRAINING means
 * asynchronous expiry cleanup is still in progress; retry after it completes.
 */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_streams_destroy(ext_pledge_streams *);
#ifdef __cplusplus
}
#endif
#endif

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

/* ext.stream/v2, the addon's side (docs/adr-event-streams.md). A set of event
 * streams that lose nothing: each keeps its items until the host acknowledges
 * them, so a read can be repeated, and takes input and a stop. The work behind
 * a stream is the application's. It writes items, takes input and finishes;
 * the set answers the host's calls. Every function here is safe to call from
 * any thread. */
typedef struct ext_pledge_event_streams ext_pledge_event_streams;
typedef struct ext_pledge_event_stream ext_pledge_event_stream;
#define EXT_PLEDGE_EVENT_MAX_BATCH 256u
#define EXT_PLEDGE_EVENT_MAX_BATCH_BYTES (1024u * 1024u)
#define EXT_PLEDGE_EVENT_MAX_WAIT_MS 1000u
#define EXT_PLEDGE_EVENT_WAIT_FOREVER UINT32_MAX
typedef struct {
  uint32_t struct_size;
  uint32_t capacity;   /* streams open at once, 1..1024; a finished one counts until closed */
  uint32_t max_items;  /* items a stream keeps unacknowledged; 0 is 1024 */
  uint32_t max_inputs; /* input a stream keeps until the work takes it; 0 is 64 */
  size_t max_bytes;    /* bytes of kept items, and separately of kept input; 0 is 4 MiB, at least 1 MiB */
  const char *lifetime; /* "session" (NULL), "process" or "durable": what the work outlives */
  void *user;
  /* Start the work of one stream and set *work. The stream may be written to
   * from now on, by any thread. On failure nothing may use it afterwards. */
  ext_pledge_status (*open)(void *user, const ext_pledge_call_options *, const uint8_t *parameters,
                            size_t, ext_pledge_event_stream *, void **work);
  /* NULL for a writer, whose work runs on a thread of its own and which must
   * call ext_pledge_event_stream_finish exactly once, even after a close.
   * Otherwise the stream is a reader: this is called, one call at a time,
   * while the host waits in a read with nothing kept. It writes up to limit
   * items and may finish, and returns within wait_ms, with nothing if nothing
   * came. A failure fails the stream. */
  ext_pledge_status (*read)(void *user, void *work, ext_pledge_event_stream *, uint32_t limit,
                            uint32_t wait_ms);
  /* Ask the work to end: called at most once, by a stop or a close, and
   * possibly while read runs. Optional; the work can also ask
   * ext_pledge_event_stream_stopping. */
  void (*stop)(void *user, void *work);
  /* The stream is closed and nothing uses the work any more. Optional. */
  void (*release)(void *user, void *work);
  /* A stream the host had read to its end has something again: the place to
   * call `ready` of ext.stream.signal/v2. Called on the thread that wrote. A
   * hint, and optional. */
  void (*ready)(void *user, const char *id);
} ext_pledge_event_stream_options;
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_event_streams_create(
    const ext_pledge_event_stream_options *, ext_pledge_event_streams **);
/* Answer one operation of ext.stream/v2: "open", "read", "send", "stop" or
 * "close". payload is the request's and *out the response's; free it with
 * ext_pledge_buffer_free. Scope is an authenticated subject, as for
 * ext_pledge_streams_open. ext_pledge_event_stream_error names a failure's
 * wire code. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_event_streams_call(
    ext_pledge_event_streams *, const uint8_t *scope, size_t scope_len, const char *operation,
    const uint8_t *payload, size_t, const ext_pledge_call_options *, ext_pledge_buffer *out);
/* The wire code of a status the call returned: "invalid", "denied",
 * "not_found", "stale" (EXT_PLEDGE_SEQUENCE) or "busy" (EXT_PLEDGE_CAPACITY).
 * NULL for a status that is not the contract's to report. */
EXT_PLEDGE_HOST_API const char *ext_pledge_event_stream_error(ext_pledge_status);
/* Close every stream and refuse new calls. Does not wait for the work. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_event_streams_close(ext_pledge_event_streams *);
/* Requires close and all calls joined. EXT_PLEDGE_DRAINING means a writer has
 * not finished yet; retry after it has. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_event_streams_destroy(ext_pledge_event_streams *);

/* The work's side of one stream. */
EXT_PLEDGE_HOST_API const char *ext_pledge_event_stream_id(const ext_pledge_event_stream *);
/* Add one item, any JSON value of up to 1 MiB as compact JSON and 60 levels.
 * At the limit this waits for the host to acknowledge items, up to wait_ms
 * (EXT_PLEDGE_EVENT_WAIT_FOREVER for as long as it takes), and then returns
 * EXT_PLEDGE_CAPACITY with nothing added. Inside a read callback it never
 * waits. EXT_PLEDGE_CLOSED after a close: the work should end. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_event_stream_write(
    ext_pledge_event_stream *, const uint8_t *value, size_t, uint32_t wait_ms);
/* Take the next input the host sent; free it with ext_pledge_buffer_free.
 * EXT_PLEDGE_TIMEOUT when none came within wait_ms, EXT_PLEDGE_CANCELED when
 * none is left and the host asked the work to stop, EXT_PLEDGE_CLOSED after a
 * close. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_event_stream_input(
    ext_pledge_event_stream *, uint32_t wait_ms, ext_pledge_buffer *value);
/* Whether the host stopped or closed the stream. */
EXT_PLEDGE_HOST_API int ext_pledge_event_stream_stopping(const ext_pledge_event_stream *);
/* The work has ended: failed when code is not NULL (1..64 bytes, with a
 * message of up to 4096), stopped when the host had asked, else done. A
 * writer may not use the stream afterwards. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_event_stream_finish(
    ext_pledge_event_stream *, const char *code, const char *message);
#ifdef __cplusplus
}
#endif
#endif

/* Host sessions behind the library interface (interface.c). */
#ifndef EXT_INTERFACE_HOST_H
#define EXT_INTERFACE_HOST_H
#include "ext_pledge_host.h"
#include "yyjson.h"
#include <stddef.h>

typedef struct ext_interface_host ext_interface_host;
ext_pledge_status ext_interface_host_open(yyjson_val *config, ext_interface_host **out);
ext_pledge_status ext_interface_host_call(ext_interface_host *h, const char *op, yyjson_val *in, char **out,
                                          size_t *out_len);
/* The same, with the cancellation a submitted operation carries (start, call, invoke and drain
 * honour it). */
ext_pledge_status ext_interface_host_call_cancel(ext_interface_host *h, const char *op, yyjson_val *in,
                                                 const ext_pledge_cancel *cancel, char **out, size_t *out_len);
/* The notifier readable while the host has events to take or is closing; interface.c shares it
 * for the host's submitted results. NULL if it could not be made. */
struct ext_notifier;
struct ext_notifier *ext_interface_host_notifier(ext_interface_host *h);
/* shutdown wakes every waiting callback and closes the session, so calls in flight return; free
 * runs once no call holds the host. */
void ext_interface_host_shutdown(ext_interface_host *h);
void ext_interface_host_free(ext_interface_host *h);
/* Pin an existing described host while another host's registry borrows it.
 * Closing its public handle still shuts it down; storage survives until release. */
ext_pledge_status ext_interface_host_borrow(yyjson_val *handle, ext_interface_host **out, void **token);
void ext_interface_host_release(void *token);
/* The session of a described host, NULL for a registry. */
ext_pledge_host *ext_interface_host_session(ext_interface_host *h);
/* Streams on a host (interface_stream.c) take the guest's `ready` calls of ext.stream.signal/v2, which
 * then raise no event: notify gets the stream's id, or NULL when the host closes. It is called with
 * the host locked, so it must return at once and not call the host. listen says whether the host is
 * known to pass such calls: it offers services, and its descriptor declares the operation. */
typedef struct ext_interface_ready {
  struct ext_interface_ready *next;
  void (*notify)(void *user, const char *id);
  void *user;
} ext_interface_ready;
int ext_interface_host_listen(ext_interface_host *h, ext_interface_ready *listener);
void ext_interface_host_unlisten(ext_interface_host *h, ext_interface_ready *listener);
/* A graph owns one event queue and borrows it for each contained host. */
ext_interface_host *ext_interface_events_new(void);
/* Ask application policy for a bounded JSON result, without exposing a host. */
ext_pledge_status ext_interface_events_request(ext_interface_host *events, const char *kind,
  const uint8_t *data, size_t len, uint32_t timeout_ms, char **out, size_t *out_len);
/* Ask the binding for an answer that is a payload or a public error (answer {ticket, payload} or
 * {ticket, error}), tagged with tag when it is a valid call tag. 1 when answered: *out is the
 * answer's JSON (free it) and *is_error says which; 0 when not answered within timeout_ms (0: the
 * event timeout), canceled, closing, or answered with allow. */
int ext_interface_events_ask(ext_interface_host *events, const char *kind, const char *tag, const uint8_t *data,
                             size_t len, uint32_t timeout_ms, const ext_pledge_cancel *cancel, int *is_error,
                             char **out, size_t *out_len);
/* The time an asked event waits by default (event_timeout_ms of the config, or 30000). */
void ext_interface_events_set_timeout(ext_interface_host *events, uint32_t timeout_ms);
void ext_interface_host_event_sink(ext_interface_host *host, ext_interface_host *sink,
                                  yyjson_val *consumer, yyjson_val *routes);
ext_pledge_status ext_interface_host_route_events(uint64_t handle, ext_interface_host *sink,
                                                  yyjson_val *consumer, yyjson_val *routes);
#endif

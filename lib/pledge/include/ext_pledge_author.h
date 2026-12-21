#ifndef EXT_PLEDGE_AUTHOR_H
#define EXT_PLEDGE_AUTHOR_H
#include "ext_pledge_host.h"
#ifdef __cplusplus
extern "C" {
#endif
typedef struct ext_pledge_guest ext_pledge_guest;
#define EXT_PLEDGE_GUEST_PAYLOAD 0u
#define EXT_PLEDGE_GUEST_PUBLIC_ERROR 1u
/* Emit exactly one payload JSON value or public RemoteError object. Engine
 * copies bytes immediately. Returning nonzero sanitizes the failure and
 * discards any emitted result. Never retain emit/sink or borrowed input. */
typedef ext_pledge_status (*ext_pledge_guest_emit)(void *sink, uint32_t kind,
                                     const uint8_t *data, size_t len);
typedef struct {
  uint32_t abi_version;
  uint32_t struct_size;
  const uint8_t *descriptor;
  size_t descriptor_len;
  uint32_t max_call_ms; /* zero defaults to 30000 */
  void *user;
  ext_pledge_status (*handle)(void *user, void *call_user, const uint8_t *request,
                       size_t len, uint32_t remaining_ms, ext_pledge_guest_emit emit,
                       void *sink);
} ext_pledge_guest_options;
/* Snapshots descriptor and callbacks. Caller owns user and callback code until
 * destroy; no callback runs during create. Invocation may be concurrent. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_guest_create(const ext_pledge_guest_options *,
                                         ext_pledge_guest **);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_guest_descriptor(ext_pledge_guest *, ext_pledge_buffer *);
/* timeout_ms independently bounds this call. Handler must cooperate; native
 * work cannot be forcibly interrupted. call_user is passed through unchanged
 * for binding-owned context/cancellation/tracing. It is borrowed for this call.
 */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_guest_invoke(ext_pledge_guest *, const uint8_t *, size_t,
                                         uint32_t timeout_ms, void *call_user,
                                         ext_pledge_buffer *);
/* Exactly one owner, only after all invocations have joined. */
EXT_PLEDGE_HOST_API void ext_pledge_guest_destroy(ext_pledge_guest *);
#ifdef __cplusplus
}
#endif
#endif

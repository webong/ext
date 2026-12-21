/* The guest object of the library interface: {"object":"guest","descriptor":{...},"max_call_ms"}. The engine's guest (ext_pledge_author.h) validates each request and frames
 * each response; the request itself is a "request" event, tagged with its invoke's tag, that the
 * binding answers with {ticket, payload} or {ticket, error} (a public error). A request not answered
 * within its time, or canceled, is a failed operation, as a handler that fails is. */
#include "interface_guest.h"
#include "ext_pledge_author.h"
#include "wire.h"
#include <stdlib.h>
#include <string.h>

struct ext_interface_guest {
  ext_pledge_guest *guest;
  ext_interface_host *events;
};

/* What one invoke hands its request: the call's tag and cancellation. */
typedef struct {
  const char *tag;
  const ext_pledge_cancel *cancel;
} guest_call;

static int uint32_in(yyjson_val *o, const char *key, uint32_t *out) {
  yyjson_val *v = yyjson_obj_get(o, key);
  int64_t n = 0;
  if (!v)
    return 1;
  if (!ext_int64(v, &n) || n < 0 || n > 0xffffffffLL)
    return 0;
  *out = (uint32_t)n;
  return 1;
}

static ext_pledge_status handle(void *user, void *call_user, const uint8_t *request, size_t len,
                                uint32_t remaining_ms, ext_pledge_guest_emit emit, void *sink) {
  ext_interface_guest *g = user;
  guest_call *c = call_user;
  int is_error = 0;
  char *answer = NULL;
  size_t n = 0;
  if (!ext_interface_events_ask(g->events, "request", c ? c->tag : NULL, request, len,
                                remaining_ms ? remaining_ms : 1, c ? c->cancel : NULL, &is_error, &answer, &n))
    return c && ext_pledge_cancel_is_signaled(c->cancel) ? EXT_PLEDGE_CANCELED : EXT_PLEDGE_TIMEOUT;
  ext_pledge_status s =
      emit(sink, is_error ? EXT_PLEDGE_GUEST_PUBLIC_ERROR : EXT_PLEDGE_GUEST_PAYLOAD, (const uint8_t *)answer, n);
  free(answer);
  return s;
}

ext_pledge_status ext_interface_guest_open(yyjson_val *config, ext_interface_guest **out) {
  *out = NULL;
  uint32_t max_call = 0;
  yyjson_val *descriptor = yyjson_obj_get(config, "descriptor");
  if (!yyjson_is_obj(descriptor) || !uint32_in(config, "max_call_ms", &max_call))
    return EXT_PLEDGE_INVALID;
  ext_interface_guest *g = calloc(1, sizeof *g);
  if (!g || !(g->events = ext_interface_events_new())) {
    free(g);
    return EXT_PLEDGE_NOMEM;
  }
  /* A request waits as long as its call allows (max_call_ms and the invoke's timeout_ms bound it),
   * not the event timeout a host's policy questions have. */
  ext_interface_events_set_timeout(g->events, 0xffffffffu);
  size_t n = 0;
  char *text = yyjson_val_write(descriptor, 0, &n);
  ext_pledge_status s = EXT_PLEDGE_NOMEM;
  if (text) {
    ext_pledge_guest_options o = {EXT_PLEDGE_HOST_ABI_VERSION, sizeof o, (const uint8_t *)text, n, max_call, g,
                                  handle};
    s = ext_pledge_guest_create(&o, &g->guest);
    free(text);
  }
  if (s) {
    ext_interface_guest_free(g);
    return s;
  }
  *out = g;
  return EXT_PLEDGE_OK;
}

static ext_pledge_status hand_out(ext_pledge_buffer *b, char **out, size_t *out_len) {
  char *copy = malloc(b->len + 1);
  if (!copy) {
    ext_pledge_buffer_free(b);
    return EXT_PLEDGE_NOMEM;
  }
  if (b->len)
    memcpy(copy, b->data, b->len);
  copy[b->len] = 0;
  *out = copy, *out_len = b->len;
  ext_pledge_buffer_free(b);
  return EXT_PLEDGE_OK;
}

ext_pledge_status ext_interface_guest_call(ext_interface_guest *g, const char *op, yyjson_val *in,
                                           const ext_pledge_cancel *cancel, char **out, size_t *out_len) {
  if (!strcmp(op, "events") || !strcmp(op, "answer") || !strcmp(op, "sequence"))
    return ext_interface_host_call(g->events, op, in, out, out_len);
  ext_pledge_buffer b = {0};
  if (!strcmp(op, "descriptor")) {
    ext_pledge_status s = ext_pledge_guest_descriptor(g->guest, &b);
    return s ? s : hand_out(&b, out, out_len);
  }
  if (!strcmp(op, "invoke")) {
    uint32_t timeout = 30000;
    yyjson_val *request = yyjson_obj_get(in, "request");
    yyjson_val *tag = yyjson_obj_get(in, "tag");
    if (!request || !uint32_in(in, "timeout_ms", &timeout) || (tag && !yyjson_is_str(tag)))
      return EXT_PLEDGE_INVALID;
    size_t n = 0;
    char *body = yyjson_val_write(request, 0, &n);
    if (!body)
      return EXT_PLEDGE_NOMEM;
    guest_call c = {yyjson_get_str(tag), cancel};
    ext_pledge_status s =
        ext_pledge_guest_invoke(g->guest, (const uint8_t *)body, n, timeout ? timeout : 1, &c, &b);
    free(body);
    if (!s && ext_pledge_cancel_is_signaled(cancel))
      s = EXT_PLEDGE_CANCELED;
    if (s) {
      ext_pledge_buffer_free(&b);
      return s;
    }
    return hand_out(&b, out, out_len);
  }
  return EXT_PLEDGE_UNSUPPORTED;
}

ext_interface_host *ext_interface_guest_events(ext_interface_guest *g) { return g->events; }

void ext_interface_guest_shutdown(ext_interface_guest *g) { ext_interface_host_shutdown(g->events); }

void ext_interface_guest_free(ext_interface_guest *g) {
  if (!g)
    return;
  if (g->events)
    ext_interface_host_shutdown(g->events);
  ext_pledge_guest_destroy(g->guest);
  if (g->events)
    ext_interface_host_free(g->events);
  free(g);
}

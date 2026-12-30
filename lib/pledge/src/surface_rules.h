#ifndef EXT_SURFACE_RULES_GUARD
#define EXT_SURFACE_RULES_GUARD
#include "ext_pledge_surface.h"
#include "yyjson.h"

#include <stdbool.h>

#define DESKTOP_CONTRACT "ext.system.surface.desktop"
#define SESSION_CONTRACT "ext.system.surface.session"
#define CONTROL_CONTRACT "ext.system.surface"
#define MEDIA_CONTRACT "ext.system.media"

/* As the public checks, on parsed values. *handle is the request's own text, or NULL. */
int ext_surface_request(const char *contract, const char *operation, yyjson_val *request, uint32_t flags,
                          const char **handle, const char **why);
int ext_surface_response(const char *operation, yyjson_val *request, yyjson_val *response, const char **why);
/* Whether value is a place with a size, in the contract's range. */
bool ext_surface_bounds(yyjson_val *value);

/* What a provider's callback writes, and what a call answers. */
struct ext_pledge_surface_reply {
  char *text;
  size_t len;
};
/* Writes message, or the document, which it frees. They return the code of the call. */
int ext_surface_fail(ext_pledge_surface_reply *reply, int code, const char *message);
int ext_surface_answer(ext_pledge_surface_reply *reply, yyjson_mut_doc *doc);
/* A callback's code, with message when it gave none. */
int ext_surface_settled(ext_pledge_surface_reply *reply, int code, const char *message);
int64_t ext_surface_now_ms(void);
#endif

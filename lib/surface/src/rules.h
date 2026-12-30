#ifndef EXT_SURFACE_RULES_H
#define EXT_SURFACE_RULES_H
#include "ext_surface.h"
#include "yyjson.h"

#define DESKTOP_CONTRACT "ext.system.surface.desktop"
#define SESSION_CONTRACT "ext.system.surface.session"
#define MEDIA_CONTRACT "ext.system.media"

/* As the public checks, on parsed values. *handle is the request's own text, or NULL. */
int surface_check_request(const char *contract, const char *operation, yyjson_val *request, uint32_t flags,
                          const char **handle, const char **why);
int surface_check_response(const char *operation, yyjson_val *request, yyjson_val *response, const char **why);
#endif

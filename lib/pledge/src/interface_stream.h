/* The host's side of one ext.stream/v2 stream behind the library interface (interface.c). */
#ifndef EXT_INTERFACE_STREAM_H
#define EXT_INTERFACE_STREAM_H
#include "ext_pledge_host.h"
#include "yyjson.h"
#include <stddef.h>

typedef struct ext_interface_stream ext_interface_stream;
/* host is NULL when config names one by its handle. */
ext_pledge_status ext_interface_stream_open(yyjson_val *config, ext_pledge_host *host, ext_interface_stream **out);
ext_pledge_status ext_interface_stream_call(ext_interface_stream *s, const char *op, yyjson_val *in,
                                            const ext_pledge_cancel *cancel, char **out, size_t *out_len);
/* shutdown makes a waiting read return; free runs once no call holds the stream. */
void ext_interface_stream_shutdown(ext_interface_stream *s);
void ext_interface_stream_free(ext_interface_stream *s);
#endif

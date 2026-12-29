#ifndef EXT_DESKTOP_GUEST_H
#define EXT_DESKTOP_GUEST_H
#include "ext_desktop.h"
#include "yyjson.h"

#include <stdint.h>

/* The guest process speaks ext.io.pc/v1 on its standard streams and runs one child per desktop,
 * because a process holds one desktop and is confined with it. A handle carries the desktop's
 * random prefix, which is how the guest finds the child for a call. */

enum { HANDLE_DESKTOP = 1, HANDLE_WINDOW, HANDLE_CAPTURE, HANDLE_MEDIA };
#define HANDLE_SIZE 37
void handle_write(char out[HANDLE_SIZE], uint64_t prefix, unsigned kind, uint64_t id);
bool handle_read(const char *text, uint64_t *prefix, unsigned *kind, uint64_t *id);

/* wire.c: the request rules of the three contracts. Returns NULL when payload is valid, else why it
 * is not. *handle is then the handle that names the call's desktop, or NULL for a call without one. */
extern bool wire_from_vm_host; /* the caller is the host of the VM this runs in */
const char *wire_check(const char *contract, const char *operation, yyjson_val *payload, const char **handle);
extern const char *const wire_events[5]; /* in the order of ext_desktop_event_kind's bits */

#define MAX_FRAME_PIXELS (64 << 20) /* what one desktop's frame may hold */
#define MAX_PNG_BYTES (16 << 20)
#define MEDIA_SAMPLE_BYTES 262144
#define MEDIA_DURATION_MS 300000
#define MEDIA_IDLE_MS 2000

/* isolate.c: puts this process, and all it starts, in its own user, mount, network and IPC
 * namespaces, with the user's session sockets out of reach and a private filesystem on runtime_dir.
 * Returns NULL, or what could not be done; the process must then not start anything. */
const char *isolate(const char *runtime_dir);

/* image.c. The caller frees *data. */
ext_desktop_status image_png(const ext_desktop_image *image, size_t max_bytes, uint8_t **data, size_t *size);
/* Scales the image down until it fits a media sample. */
ext_desktop_status image_jpeg(const ext_desktop_image *image, uint8_t **data, size_t *size, int *width, int *height);

/* frame.c: length-prefixed messages between the guest and a desktop's child. */
bool frame_write(int fd, uint32_t tag, const void *data, uint32_t size);
/* False at the end of the stream or on an error. The caller frees *data, which ends in a NUL. */
bool frame_read(int fd, uint32_t *tag, char **data, uint32_t *size);

/* desktop.c: serves one desktop on fd until destroy or the end of the stream. */
enum { REPLY_PAYLOAD, REPLY_ERROR };
void desktop_serve(int fd, uint64_t prefix, const char *runtime_dir, int width, int height, double scale);
/* The reply body of an error. The caller frees it. */
char *error_json(const char *code, const char *message);
void add_displays(yyjson_mut_doc *doc, yyjson_mut_val *object, int width, int height, double scale);
void add_features(yyjson_mut_doc *doc, yyjson_mut_val *object);
void add_handle(yyjson_mut_doc *doc, yyjson_mut_val *object, const char *key, uint64_t prefix, unsigned kind, uint64_t id);
#endif

/* What the Linux resource guests written in C share: ext.io.pc/v1 as JSON lines on the standard
 * streams, and the forms their answers take. CMakeLists.txt beside it is for add_subdirectory. */
#ifndef EXT_LINUX_GUEST_IO_H
#define EXT_LINUX_GUEST_IO_H
#include "ext_pledge_author.h"
#include "yyjson.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Where the answer of a call goes. A handler makes one from what it is given. */
struct sink {
  ext_pledge_guest_emit emit;
  void *to;
};
/* failed says that body is an error's, as error_json writes it. */
ext_pledge_status reply(struct sink *sink, bool failed, const char *body, size_t size);
ext_pledge_status refuse(struct sink *sink, const char *code, const char *message);
/* Frees doc. */
ext_pledge_status reply_doc(struct sink *sink, yyjson_mut_doc *doc);

/* The body of an error. The caller frees it. */
char *error_json(const char *code, const char *message);
/* Adds data in base64. */
void add_bytes(yyjson_mut_doc *doc, yyjson_mut_val *object, const char *key, const uint8_t *data, size_t size);

enum { IMAGE_OK, IMAGE_TOO_LARGE, IMAGE_FAILED };
/* The caller frees *data. Not in a build with EXT_GUEST_PNG off. */
int guest_png(const uint8_t *rgba, int width, int height, size_t max_bytes, uint8_t **data, size_t *size);

struct guest {
  const char *id, *version;
  const struct guest_contract {
    const char *name, *operations; /* names with a space between; an observation has a ? before it */
    const char *version;           /* NULL is v1 */
    int unmarked;                  /* its operations say no surface, as in the package's ext.json */
  } *contracts;
  size_t contract_count;
  uint32_t max_call_ms;
  ext_pledge_status (*handle)(void *user, void *call_user, const uint8_t *request, size_t length, uint32_t remaining,
                              ext_pledge_guest_emit emit, void *to);
  const struct guest_contract *signal; /* what guest_signal calls of the host; NULL is nothing */
};
/* Answers one call after another until the host closes the stream. Returns the exit code. */
int guest_serve(const struct guest *guest);
/* Calls the one operation of the guest's signal with payload, a JSON value, and drops the answer. From any
 * thread, while guest_serve runs. */
void guest_signal(const struct guest *guest, const char *payload);

/* The notices of what the program contains, which its "licenses" command prints. */
extern const char guest_licenses[];
#endif

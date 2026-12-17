/* Ext Agenda evaluates versioned step graphs and proposes Ext graph transactions. */
#ifndef EXT_AGENDA_H
#define EXT_AGENDA_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* EXT_AGENDA_STATIC exports nothing, so a shared library that links the static
 * library in keeps its API to itself and cannot clash with Ext's own copy. */
#if defined(EXT_AGENDA_STATIC)
#define EXT_AGENDA_API
#elif defined(_WIN32)
#ifdef EXT_AGENDA_BUILD
#define EXT_AGENDA_API __declspec(dllexport)
#else
#define EXT_AGENDA_API __declspec(dllimport)
#endif
#elif defined(__GNUC__)
#define EXT_AGENDA_API __attribute__((visibility("default")))
#else
#define EXT_AGENDA_API
#endif

#define EXT_AGENDA_ABI_VERSION 1u
#define EXT_AGENDA_NAMESPACE "ext.workflow"

/* The shared system code values used by the Ext graph store. */
typedef enum {
  EXT_AGENDA_OK = 0,
  EXT_AGENDA_INVALID = 1,
  EXT_AGENDA_NOT_FOUND = 2,
  EXT_AGENDA_CHANGED = 3,
  EXT_AGENDA_EXISTS = 4,
  EXT_AGENDA_DENIED = 5,
  EXT_AGENDA_TOO_LARGE = 6,
  EXT_AGENDA_EXPIRED = 7,
  EXT_AGENDA_UNSUPPORTED = 8,
  EXT_AGENDA_UNAVAILABLE = 9,
  EXT_AGENDA_BUSY = 10,
  EXT_AGENDA_CANCELED = 11,
  EXT_AGENDA_TIMEOUT = 12,
  EXT_AGENDA_IO = 13
} ext_agenda_code;

EXT_AGENDA_API uint32_t ext_agenda_abi_version(void);
EXT_AGENDA_API const char *ext_agenda_code_name(int code);

/* Call JSON operations through the library interface in interface.json.
 * Handle 0 provides describe, schema, validate, ready, resolve_inputs,
 * evaluate_condition and transition.
 * A successful call returns an allocated JSON buffer of *out_len bytes and a
 * terminating NUL. Release the buffer with ext_agenda_free from the same library. */
EXT_AGENDA_API int ext_agenda_open(const char *config, size_t len, uint64_t *handle);
EXT_AGENDA_API int ext_agenda_call(uint64_t handle, const char *op, const char *input, size_t len,
                                   char **out, size_t *out_len);
EXT_AGENDA_API int ext_agenda_close(uint64_t handle);
EXT_AGENDA_API void ext_agenda_free(void *p);

#ifdef __cplusplus
}
#endif

#endif

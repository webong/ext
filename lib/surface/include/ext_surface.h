/* Ext Surface holds the rules of Ext's desktop contracts and manages the desktops of a provider.
 *
 * A contract is named without its version, which is v1: "ext.system.surface.desktop",
 * "ext.system.surface.session", or "ext.system.media" as a desktop serves it. Requests and
 * answers are JSON objects in UTF-8. */
#ifndef EXT_SURFACE_H
#define EXT_SURFACE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* EXT_SURFACE_STATIC exports nothing, so a shared library that links the static library in keeps
 * its API to itself. */
#if defined(EXT_SURFACE_STATIC)
#define EXT_SURFACE_API
#elif defined(_WIN32)
#ifdef EXT_SURFACE_BUILD
#define EXT_SURFACE_API __declspec(dllexport)
#else
#define EXT_SURFACE_API __declspec(dllimport)
#endif
#elif defined(__GNUC__)
#define EXT_SURFACE_API __attribute__((visibility("default")))
#else
#define EXT_SURFACE_API
#endif

#define EXT_SURFACE_ABI_VERSION 1u

/* The error words of the desktop contract. */
typedef enum {
  EXT_SURFACE_OK = 0,
  EXT_SURFACE_INVALID = 1,
  EXT_SURFACE_STALE = 2,
  EXT_SURFACE_LIMIT = 3,
  EXT_SURFACE_DENIED = 4,
  EXT_SURFACE_UNSUPPORTED = 5,
  EXT_SURFACE_TIMEOUT = 6,
  EXT_SURFACE_UNAVAILABLE = 7,
  EXT_SURFACE_CANCELED = 8,
  EXT_SURFACE_NOT_FOCUSED = 9 /* of the session contract alone */
} ext_surface_code;

#define EXT_SURFACE_MAX_POINTS 8192
#define EXT_SURFACE_MAX_SCALE 4
#define EXT_SURFACE_MAX_DISPLAYS 16
#define EXT_SURFACE_MAX_CREATE_TIMEOUT_MS 600000
#define EXT_SURFACE_MAX_TIMEOUT_MS 30000
#define EXT_SURFACE_MAX_ARGS 256
#define EXT_SURFACE_MAX_ARG_BYTES 32768
#define EXT_SURFACE_MAX_ENV_NAMES 256
#define EXT_SURFACE_MAX_ENV_NAME_BYTES 256
#define EXT_SURFACE_MAX_WINDOWS 256
#define EXT_SURFACE_MAX_EVENTS 256
#define EXT_SURFACE_MAX_REGIONS 64
#define EXT_SURFACE_MAX_CURSOR_BYTES 256
#define EXT_SURFACE_MAX_PROCESS_START_ID_BYTES 256

EXT_SURFACE_API uint32_t ext_surface_abi_version(void);
/* The contract's word for a code, "ok" for EXT_SURFACE_OK and "unavailable" for one it does not know. */
EXT_SURFACE_API const char *ext_surface_code_name(int code);
/* The code of a contract's word, EXT_SURFACE_UNAVAILABLE for a word it does not know. */
EXT_SURFACE_API int ext_surface_code_of(const char *word);

/* A handle is a lowercase UUID. size counts the NUL. */
#define EXT_SURFACE_HANDLE_SIZE 37
EXT_SURFACE_API int ext_surface_is_handle(const char *text);

/* Accepts "values" in a launch: the values of the variables it names. Only the host of a VM sends
 * them, to the guest in it, because they are the host's to know. */
#define EXT_SURFACE_FROM_VM_HOST 1u

/* EXT_SURFACE_OK when request is a valid request of the operation, else EXT_SURFACE_INVALID, or
 * EXT_SURFACE_UNSUPPORTED for an operation the contract does not have. A field the contract does not
 * define is invalid. handle, when not NULL, takes the handle that says where the request goes (of a
 * desktop, a window or a media session), or "" when it names none. why, when not NULL, takes a
 * static explanation. */
EXT_SURFACE_API int ext_surface_check_request(const char *contract, const char *operation, const char *request,
                                              size_t len, uint32_t flags, char handle[EXT_SURFACE_HANDLE_SIZE],
                                              const char **why);
/* The same for an answer of the desktop contract to that request. An answer of the other two
 * contracts is EXT_SURFACE_UNSUPPORTED: this library does not check those. */
EXT_SURFACE_API int ext_surface_check_response(const char *contract, const char *operation, const char *request,
                                               size_t request_len, const char *response, size_t response_len,
                                               const char **why);

/* The desktops of a provider that opens each one in a machine, or a process, of its own, with a
 * guest inside that serves the three contracts. This holds what every such provider does alike:
 * the limit, the handles, which desktop a window or a media session belongs to, the lists that
 * join all desktops, and the time a call may take. The provider supplies the machine. */
typedef struct ext_surface_desktops ext_surface_desktops;

/* What a backend callback says: the answer's JSON when it returns EXT_SURFACE_OK, else a message for
 * the caller. A later write replaces an earlier one. */
typedef struct ext_surface_reply ext_surface_reply;
EXT_SURFACE_API void ext_surface_reply_write(ext_surface_reply *reply, const char *text, size_t len);

typedef struct {
  int32_t width, height; /* points */
  double scale;
} ext_surface_size;

/* Callbacks run on the thread of the call that needs them, never with a lock held, and several may
 * run at once. All but variable are required. They return an ext_surface_code. */
typedef struct {
  uint32_t struct_size;
  uint32_t max_desktops; /* at least 1 */
  /* What create reports as the boundary, such as "kernel"; NULL keeps what the guest reports. */
  const char *boundary;
  void *user;
  /* Starts a machine and connects to the guest in it. A failure leaves nothing running. */
  int (*open)(void *user, const ext_surface_size *size, int64_t within_ms, void **machine, ext_surface_reply *reply);
  /* Has the guest answer one call. It must return within within_ms. */
  int (*call)(void *user, void *machine, const char *contract, const char *operation, const char *request, size_t len,
              int64_t within_ms, ext_surface_reply *reply);
  /* Whether the guest can still be called. */
  int (*running)(void *user, void *machine);
  /* Ends the machine and returns once it has ended, also when a call to it is waiting. After a
   * failure it is called again when the caller tries again. */
  int (*stop)(void *user, void *machine, ext_surface_reply *reply);
  /* Frees what open made, after stop and the last call to it have returned. */
  void (*release)(void *user, void *machine);
  /* The value of a variable that a launch names, or NULL when it is not set. The text is copied at
   * once. With it a launch reaches the guest with "values" (EXT_SURFACE_FROM_VM_HOST). */
  const char *(*variable)(void *user, const char *name);
} ext_surface_desktops_options;

/* options and boundary are copied. */
EXT_SURFACE_API int ext_surface_desktops_create(const ext_surface_desktops_options *options, ext_surface_desktops **desktops);
/* Serves one call of the three contracts. *text is the answer, or the message of an error, NUL-terminated
 * and *text_len bytes long; free it with ext_surface_free. Calls may run at once. */
EXT_SURFACE_API int ext_surface_desktops_call(ext_surface_desktops *desktops, const char *contract, const char *operation,
                                              const char *request, size_t len, int64_t within_ms, char **text,
                                              size_t *text_len);
/* Stops every desktop and frees desktops. No call may be running or follow. */
EXT_SURFACE_API void ext_surface_desktops_destroy(ext_surface_desktops *desktops);
EXT_SURFACE_API void ext_surface_free(void *text);

#ifdef __cplusplus
}
#endif
#endif

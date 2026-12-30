/* The rules of Ext's desktop contracts, and the desktops of a provider (surface.md).
 *
 * A contract is named without its version, which is v1: "ext.system.surface.desktop",
 * "ext.system.surface.session", "ext.system.surface", or "ext.system.media" as a desktop serves it.
 * Requests and answers are JSON objects in UTF-8. */
#ifndef EXT_PLEDGE_SURFACE_HEADER
#define EXT_PLEDGE_SURFACE_HEADER

#include "ext_pledge_host.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The error words of the desktop contract. */
typedef enum {
  EXT_PLEDGE_SURFACE_OK = 0,
  EXT_PLEDGE_SURFACE_INVALID = 1,
  EXT_PLEDGE_SURFACE_STALE = 2,
  EXT_PLEDGE_SURFACE_LIMIT = 3,
  EXT_PLEDGE_SURFACE_DENIED = 4,
  EXT_PLEDGE_SURFACE_UNSUPPORTED = 5,
  EXT_PLEDGE_SURFACE_TIMEOUT = 6,
  EXT_PLEDGE_SURFACE_UNAVAILABLE = 7,
  EXT_PLEDGE_SURFACE_CANCELED = 8,
  EXT_PLEDGE_SURFACE_NOT_FOCUSED = 9 /* of the contracts that take input */
} ext_pledge_surface_code;

#define EXT_PLEDGE_SURFACE_MAX_POINTS 8192
#define EXT_PLEDGE_SURFACE_MAX_SCALE 4
#define EXT_PLEDGE_SURFACE_MAX_DISPLAYS 16
#define EXT_PLEDGE_SURFACE_MAX_CREATE_TIMEOUT_MS 600000
#define EXT_PLEDGE_SURFACE_MAX_TIMEOUT_MS 30000
#define EXT_PLEDGE_SURFACE_MAX_ARGS 256
#define EXT_PLEDGE_SURFACE_MAX_ARG_BYTES 32768
#define EXT_PLEDGE_SURFACE_MAX_ENV_NAMES 256
#define EXT_PLEDGE_SURFACE_MAX_ENV_NAME_BYTES 256
#define EXT_PLEDGE_SURFACE_MAX_WINDOWS 256
#define EXT_PLEDGE_SURFACE_MAX_EVENTS 256
#define EXT_PLEDGE_SURFACE_MAX_REGIONS 64
#define EXT_PLEDGE_SURFACE_MAX_CURSOR_BYTES 256
#define EXT_PLEDGE_SURFACE_MAX_PROCESS_START_ID_BYTES 256

/* The contract's word for a code, "ok" for EXT_PLEDGE_SURFACE_OK and "unavailable" for one it does not know. */
EXT_PLEDGE_HOST_API const char *ext_pledge_surface_code_name(int code);
/* The code of a contract's word, EXT_PLEDGE_SURFACE_UNAVAILABLE for a word it does not know. */
EXT_PLEDGE_HOST_API int ext_pledge_surface_code_of(const char *word);

/* A handle is a lowercase UUID. size counts the NUL. */
#define EXT_PLEDGE_SURFACE_HANDLE_SIZE 37
EXT_PLEDGE_HOST_API int ext_pledge_surface_is_handle(const char *text);

/* Accepts "values" in a launch: the values of the variables it names. Only the host of a VM sends
 * them, to the guest in it, because they are the host's to know. */
#define EXT_PLEDGE_SURFACE_FROM_VM_HOST 1u

/* EXT_PLEDGE_SURFACE_OK when request is a valid request of the operation, else EXT_PLEDGE_SURFACE_INVALID, or
 * EXT_PLEDGE_SURFACE_UNSUPPORTED for an operation the contract does not have. A field the contract does not
 * define is invalid. handle, when not NULL, takes the handle that says where the request goes (of a
 * desktop, a window or a media session), or "" when it names none. why, when not NULL, takes a
 * static explanation. */
EXT_PLEDGE_HOST_API int ext_pledge_surface_check_request(const char *contract, const char *operation, const char *request,
                                              size_t len, uint32_t flags, char handle[EXT_PLEDGE_SURFACE_HANDLE_SIZE],
                                              const char **why);
/* The same for an answer of the desktop contract to that request. An answer of the other
 * contracts is EXT_PLEDGE_SURFACE_UNSUPPORTED: this library does not check those. */
EXT_PLEDGE_HOST_API int ext_pledge_surface_check_response(const char *contract, const char *operation, const char *request,
                                               size_t request_len, const char *response, size_t response_len,
                                               const char **why);

/* The desktops of a provider that opens each one in a machine, or a process, of its own, with a
 * guest inside that serves the three contracts. This holds what every such provider does alike:
 * the limit, the handles, which desktop a window or a media session belongs to, the lists that
 * join all desktops, and the time a call may take. The provider supplies the machine. */
typedef struct ext_pledge_surface_desktops ext_pledge_surface_desktops;

/* What a backend callback says: the answer's JSON when it returns EXT_PLEDGE_SURFACE_OK, else a message for
 * the caller. A later write replaces an earlier one. */
typedef struct ext_pledge_surface_reply ext_pledge_surface_reply;
EXT_PLEDGE_HOST_API void ext_pledge_surface_reply_write(ext_pledge_surface_reply *reply, const char *text, size_t len);

typedef struct {
  int32_t width, height; /* points */
  double scale;
} ext_pledge_surface_size;

/* Callbacks run on the thread of the call that needs them, never with a lock held, and several may
 * run at once. All but variable are required. They return an ext_pledge_surface_code. */
typedef struct {
  uint32_t struct_size;
  uint32_t max_desktops; /* at least 1 */
  /* What create reports as the boundary, such as "kernel"; NULL keeps what the guest reports. */
  const char *boundary;
  void *user;
  /* Starts a machine and connects to the guest in it. A failure leaves nothing running. */
  int (*open)(void *user, const ext_pledge_surface_size *size, int64_t within_ms, void **machine, ext_pledge_surface_reply *reply);
  /* Has the guest answer one call. It must return within within_ms. */
  int (*call)(void *user, void *machine, const char *contract, const char *operation, const char *request, size_t len,
              int64_t within_ms, ext_pledge_surface_reply *reply);
  /* Whether the guest can still be called. */
  int (*running)(void *user, void *machine);
  /* Ends the machine and returns once it has ended, also when a call to it is waiting. After a
   * failure it is called again when the caller tries again. */
  int (*stop)(void *user, void *machine, ext_pledge_surface_reply *reply);
  /* Frees what open made, after stop and the last call to it have returned. */
  void (*release)(void *user, void *machine);
  /* The value of a variable that a launch names, or NULL when it is not set. The text is copied at
   * once. With it a launch reaches the guest with "values" (EXT_PLEDGE_SURFACE_FROM_VM_HOST). */
  const char *(*variable)(void *user, const char *name);
} ext_pledge_surface_desktops_options;

/* options and boundary are copied. */
EXT_PLEDGE_HOST_API int ext_pledge_surface_desktops_create(const ext_pledge_surface_desktops_options *options, ext_pledge_surface_desktops **desktops);
/* Serves one call of the three contracts. *text is the answer, or the message of an error, NUL-terminated
 * and *text_len bytes long; free it with ext_pledge_free. Calls may run at once. */
EXT_PLEDGE_HOST_API int ext_pledge_surface_desktops_call(ext_pledge_surface_desktops *desktops, const char *contract, const char *operation,
                                              const char *request, size_t len, int64_t within_ms, char **text,
                                              size_t *text_len);
/* Stops every desktop and frees desktops. No call may be running or follow. */
EXT_PLEDGE_HOST_API void ext_pledge_surface_desktops_destroy(ext_pledge_surface_desktops *desktops);

/* The desktop a person is already using, for a provider that can see its windows. No contract
 * operation makes or ends it: "attach" names it and "detach" lets go of the name. This holds what
 * every such provider does alike: the handles, what changed between two looks, the events a caller
 * has not had yet, and the wait for the next one. The provider only looks. */
typedef struct ext_pledge_surface_user ext_pledge_surface_user;

/* The most windows one look may report. */
#define EXT_PLEDGE_SURFACE_MAX_SEEN 4096

typedef struct {
  uint32_t struct_size;
  uint32_t interval_ms; /* between two looks while a wait has nothing to say; 0 is 100 */
  void *user;
  /* Writes what the desktop is now, as JSON: "displays" and "features" as describe answers them,
   * "windows" as windows answers them but without handles, and "focused", the id of the window that
   * has the keyboard, when that is known. windows holds every window that exists, with on_screen
   * false for one that can't be seen now, or that window counts as closed. It runs on the thread of
   * the call that needs it, never twice at once, and only while a call is waiting for it: nothing
   * watches the desktop between calls. It returns an ext_pledge_surface_code. */
  int (*observe)(void *user, int64_t within_ms, ext_pledge_surface_reply *reply);
} ext_pledge_surface_user_options;

/* options is copied. */
EXT_PLEDGE_HOST_API int ext_pledge_surface_user_create(const ext_pledge_surface_user_options *options, ext_pledge_surface_user **desktop);
/* Serves one call of the desktop contract, as ext_pledge_surface_desktops_call does. Calls may run at
 * once, so a detach ends a wait. */
EXT_PLEDGE_HOST_API int ext_pledge_surface_user_call(ext_pledge_surface_user *desktop, const char *contract, const char *operation,
                                          const char *request, size_t len, int64_t within_ms, char **text,
                                          size_t *text_len);
/* The id of the window that windows or wait named with handle, for a provider that also serves the
 * session contract: free *id with ext_pledge_free. EXT_PLEDGE_SURFACE_STALE when it names none. */
EXT_PLEDGE_HOST_API int ext_pledge_surface_user_window(ext_pledge_surface_user *desktop, const char *handle, char **id);
/* No call may be running or follow. The windows are left as they are. */
EXT_PLEDGE_HOST_API void ext_pledge_surface_user_destroy(ext_pledge_surface_user *desktop);

#ifdef __cplusplus
}
#endif
#endif

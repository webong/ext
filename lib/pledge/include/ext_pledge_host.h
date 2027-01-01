#ifndef EXT_PLEDGE_HOST_H
#define EXT_PLEDGE_HOST_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#if defined(EXT_PLEDGE_HOST_STATIC)
#define EXT_PLEDGE_HOST_API
#elif defined(_WIN32) && defined(EXT_PLEDGE_HOST_BUILD)
#define EXT_PLEDGE_HOST_API __declspec(dllexport)
#elif defined(_WIN32)
#define EXT_PLEDGE_HOST_API __declspec(dllimport)
#else
#define EXT_PLEDGE_HOST_API __attribute__((visibility("default")))
#endif
/* Experimental embedding ABI, independent of ext.io.pc/v1 and guest ABI v1.
 * No ABI stability commitment until the prototype is evaluated. */
#define EXT_PLEDGE_HOST_ABI_VERSION 2u
#define EXT_PLEDGE_HOST_MAX_FRAME (24u * 1024u * 1024u)
typedef struct ext_pledge_host ext_pledge_host;
typedef struct {
  uint8_t *data;
  size_t len;
} ext_pledge_buffer;
typedef int32_t ext_pledge_status;
enum {
  EXT_PLEDGE_OK,
  EXT_PLEDGE_INVALID,
  EXT_PLEDGE_DENIED,
  EXT_PLEDGE_MISMATCH,
  EXT_PLEDGE_UNSUPPORTED,
  EXT_PLEDGE_CLOSED,
  EXT_PLEDGE_TIMEOUT,
  EXT_PLEDGE_IO,
  EXT_PLEDGE_NOMEM,
  EXT_PLEDGE_DRAINING,
  EXT_PLEDGE_NOT_FOUND,
  EXT_PLEDGE_AMBIGUOUS,
  EXT_PLEDGE_CANCELED,
  EXT_PLEDGE_UPDATING,
  EXT_PLEDGE_CAPACITY,
  EXT_PLEDGE_SEQUENCE,
  /* The peer broke the framing rules: a frame that is not valid, one the call
   * did not allow (progress for a call that did not declare it), or one this
   * host does not know. The session is closed. */
  EXT_PLEDGE_PROTOCOL,
  /* A time has run out: an endpoint whose expiry is already past. */
  EXT_PLEDGE_EXPIRED,
  /* What was to be created is already there: a package already installed. */
  EXT_PLEDGE_EXISTS,
  /* A file or directory that is not there: a package source, its manifest or an
   * artifact it lists. Other failures to read are EXT_PLEDGE_IO. */
  EXT_PLEDGE_MISSING
};
typedef struct ext_pledge_cancel ext_pledge_cancel;
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_cancel_create(ext_pledge_cancel **out);
EXT_PLEDGE_HOST_API void ext_pledge_cancel_signal(ext_pledge_cancel *);
EXT_PLEDGE_HOST_API int ext_pledge_cancel_is_signaled(const ext_pledge_cancel *);
/* Free only after all calls and signal operations using it have joined. */
EXT_PLEDGE_HOST_API void ext_pledge_cancel_destroy(ext_pledge_cancel *);
typedef struct {
  uint32_t struct_size;
  uint32_t timeout_ms;
  const ext_pledge_cancel *cancel;
  void
      *value; /* borrowed binding-owned context; engine never dereferences it */
} ext_pledge_call_options;
/* Policies receive borrowed UTF-8 JSON; zero allows. They execute on the
 * calling thread, must return promptly, must not throw or reenter the same
 * host, and may not retain the borrowed bytes. user must live until destroy
 * returns. */
typedef int32_t (*ext_pledge_policy)(void *user, const uint8_t *json, size_t len);
typedef struct {
  uint32_t abi_version;
  uint32_t struct_size;
  const uint8_t *descriptor;
  size_t descriptor_len;
  ext_pledge_policy
      verify; /* before spawning; verify artifact in application policy */
  ext_pledge_policy authorize; /* validated request, before dispatch */
  void *user;
} ext_pledge_host_options;
typedef int32_t (*ext_pledge_context_policy)(void *, const ext_pledge_call_options *,
                                      const uint8_t *, size_t);
typedef void (*ext_pledge_observer)(void *, const ext_pledge_call_options *, const uint8_t *,
                             size_t);
typedef struct {
  uint32_t struct_size;
  void *user;
  ext_pledge_context_policy verify;
  ext_pledge_context_policy authorize;
  ext_pledge_observer observe;
} ext_pledge_host_hooks;
/* Configure once before start or any concurrent use. Optional contextual policy
 * hooks replace the corresponding legacy policy. Observer gets bounded metadata
 * only, never payloads or private error text; callbacks must not reenter. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_set_hooks(ext_pledge_host *, const ext_pledge_host_hooks *);
/* Backend configuration is independent of host selection and policy. Unknown
 * kinds return EXT_PLEDGE_UNSUPPORTED; new backends do not change ext_pledge_host_options. */
#define EXT_PLEDGE_BACKEND_JSONLINE_PROCESS 1u
typedef struct {
  const char *executable; /* absolute immutable verified path; no shell */
} ext_pledge_jsonline_process_options;
/* Explicit launch configuration. Arrays contain count elements (no sentinel
 * required). All strings/arrays are copied; the environment is never inherited.
 * Maximum 256 arguments (4096 bytes each), 256 NAME=value entries (8192 bytes
 * each, unique nonempty names). argv[0] is supplied by the engine. */
#define EXT_PLEDGE_BACKEND_JSONLINE_PROCESS_CONFIG 4u
typedef struct {
  uint32_t struct_size;
  const char *executable;
  const char *const *arguments;
  size_t argument_count;
  const char *const *environment;
  size_t environment_count;
} ext_pledge_jsonline_process_config;
/* Process launch with the options a host needs to run an installed package
 * (backend kind 5). Like kind 4, but also: working_directory (absolute path;
 * NULL inherits the host's), a bounded capture of the child's stderr
 * (stderr_bytes retained, 0 uses 4096; read it with ext_pledge_host_process_stderr),
 * and a scrubbed base environment of PATH taken from the host, to which the
 * environment entries are added (an entry named PATH replaces it). The
 * executable must be an absolute path to a regular file when the host starts.
 * Working directories need posix_spawn_file_actions_addchdir_np (macOS, glibc
 * 2.29 or later); elsewhere a launch with one returns EXT_PLEDGE_UNSUPPORTED. */
#define EXT_PLEDGE_BACKEND_JSONLINE_PROCESS_LAUNCH 5u
typedef struct {
  uint32_t struct_size;
  const char *executable;
  const char *const *arguments;
  size_t argument_count;
  const char *const *environment;
  size_t environment_count;
  const char *working_directory;
  uint32_t stderr_bytes;
} ext_pledge_jsonline_process_launch;
/* A guest at the other end of a stream socket that is already connected (backend kind 6):
 * one in a virtual machine, a container or another process the application started its own way.
 * It speaks ext.io.pc/v1 JSON lines as a child process does on its standard streams, and the
 * engine does all the rest as it does there. Who is at the other end is for the application to
 * know: the engine authenticates nobody. socket is a file descriptor (a SOCKET on Windows). The
 * host owns it from a successful ext_pledge_host_create, sets it nonblocking, shuts it down on
 * close and closes it on destroy; when create fails the caller still owns it. Not a connected
 * stream socket is EXT_PLEDGE_INVALID.
 *
 * With this backend the descriptor may be left out (descriptor_len 0), when the application
 * cannot know it before it has connected. The session then takes the one the guest answers the
 * handshake with, if it is valid, and the verify policy sees that one: after the handshake and
 * before any call. Until then no operation is known.
 *
 * EXT_PLEDGE_SOCKET_OWN_CLOCK says the guest's clock is not this machine's, as a virtual
 * machine's is not. The deadlines the engine writes then lie in the far future and those the
 * guest writes are ignored, so only the time a call was given here bounds it. */
#define EXT_PLEDGE_BACKEND_JSONLINE_SOCKET 6u
#define EXT_PLEDGE_SOCKET_OWN_CLOCK 1u
typedef struct {
  uint32_t struct_size;
  uint32_t flags;
  intptr_t socket;
} ext_pledge_jsonline_socket_options;
/* An extension returns one descriptor (connect) or response envelope (invoke)
 * through emit. emit copies bytes into engine-owned memory; call exactly once
 * on success, synchronously, and never retain emit/context or input pointers.
 * Returning an error after emit is allowed; the engine discards the result.
 * All callbacks must return a ext_pledge_status, must not unwind, and must not reenter
 * this host. close is the exception: it runs concurrently with connect/invoke
 * and must interrupt pending work. It runs once, including before connect.
 * release runs once at destroy, after all host calls have joined. Ownership of
 * user transfers only on successful ext_pledge_host_create. Code must remain loaded.
 * timeout_ms is remaining time, including queue and policy time. Native work
 * must cooperate; the engine cannot forcibly interrupt arbitrary native code.
 */
#define EXT_PLEDGE_BACKEND_EXTENSION 2u
#define EXT_PLEDGE_BACKEND_CONCURRENT 1u
/* The backend hands the engine the tagged frames it reads from its plugin, with
 * ext_pledge_host_backend_progress and ext_pledge_host_backend_reverse_admit (see below). Only
 * such a backend may serve a plugin that declares progress or reverse operations;
 * the engine refuses the others when the host is created. */
#define EXT_PLEDGE_BACKEND_FRAMES 4u
typedef ext_pledge_status (*ext_pledge_emit)(void *context, const uint8_t *data, size_t len);
typedef struct {
  uint32_t struct_size;
  uint32_t flags;
  void *user;
  ext_pledge_status (*connect)(void *user, uint32_t timeout_ms, ext_pledge_emit emit,
                        void *context);
  ext_pledge_status (*invoke)(void *user, const uint8_t *request, size_t len,
                       uint32_t timeout_ms, ext_pledge_emit emit, void *context);
  void (*close)(void *user);
  void (*release)(void *user);
} ext_pledge_backend_extension;
/* Context-aware extension; same ownership as ext_pledge_backend_extension.
 *
 * The handshake is sent one of two ways. With handshake set, the engine sends it: it calls
 * handshake, not connect, with the request it wrote, the guest ABI's handshake input
 * ({"deadline":"<RFC 3339 UTC>"}, the start's deadline), which the backend passes to its
 * plugin unchanged and answers with the plugin's descriptor through emit. A backend that sets
 * handshake may leave connect NULL. Without it, connect loads the plugin and makes the
 * handshake request itself. Either must be set; when both are, the engine calls handshake.
 *
 * handshake was added after the first version of this struct, and struct_size says which
 * version a backend fills in: EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT_V1_SIZE (no handshake, the
 * engine reads nothing after release) or sizeof. config_size is the caller's struct, either
 * size and at least struct_size, so a caller built against either version can pass what a
 * backend of either version filled in. Backends that write into a caller's struct (such as
 * ext_pledge_shared_library_backend_create) fill in only the first version, since a caller
 * built against it has no room for more. */
#define EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT 3u
typedef struct {
  uint32_t struct_size;
  uint32_t flags;
  void *user;
  ext_pledge_status (*connect)(void *, const ext_pledge_call_options *, ext_pledge_emit, void *);
  ext_pledge_status (*invoke)(void *, const uint8_t *, size_t,
                       const ext_pledge_call_options *, ext_pledge_emit, void *);
  void (*close)(void *);
  void (*release)(void *);
  ext_pledge_status (*handshake)(void *, const uint8_t *request, size_t len,
                          const ext_pledge_call_options *, ext_pledge_emit, void *);
} ext_pledge_backend_extension_context;
#define EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT_V1_SIZE \
  offsetof(ext_pledge_backend_extension_context, handshake)
typedef struct {
  uint32_t struct_size;
  uint32_t kind;
  const void *config;
  size_t config_size;
} ext_pledge_backend_options;
/* A guest built as a C ABI shared library (ext_pledge_guest.h): C, C++, Rust, Zig, Go
 * -buildmode=c-shared, Swift, or any code that exports the four ext_pledge_guest_*
 * functions. ext_pledge_shared_library_backend_create prepares a backend for
 * ext_pledge_host_create (kind EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT, config = out,
 * config_size = sizeof(*out)). It copies the path and loads nothing: the library
 * is loaded, its ABI version checked and a handle opened in connect, so after the
 * host's verify policy has approved the artifact, and the handshake follows.
 * Ownership of out->user passes to the host on a successful ext_pledge_host_create; if
 * that fails the caller must call out->release(out->user).
 *
 * path is an absolute UTF-8 path, at most 4096 bytes, to a verified library;
 * use an immutable, revision-specific artifact path. A library is loaded once
 * per canonical path and never unloaded, even when its ABI check fails, since
 * its initializers have already run. Calls are serialized per backend, with the
 * ABI's 24 MiB response capacity and no retry. A transport failure (a nonzero
 * ABI status or an impossible response length) ends the session. close cannot
 * interrupt native code: it refuses new calls, and the handle is closed in
 * release, after every call has returned. Native code runs in the host process
 * with its full access. Returns EXT_PLEDGE_INVALID for a malformed path, EXT_PLEDGE_NOMEM, or
 * EXT_PLEDGE_UNSUPPORTED where the platform cannot load libraries. */
typedef struct {
  uint32_t struct_size;
  const char *path;
} ext_pledge_shared_library_options;
EXT_PLEDGE_HOST_API ext_pledge_status
ext_pledge_shared_library_backend_create(const ext_pledge_shared_library_options *options,
                                  ext_pledge_backend_extension_context *out);
EXT_PLEDGE_HOST_API uint32_t ext_pledge_host_abi_version(void);
/* Copies backend configuration and descriptor. Does not execute guest code.
 * Both policies required. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_create(const ext_pledge_host_options *,
                                        const ext_pledge_backend_options *,
                                        ext_pledge_host **out);
/* Starts the selected backend. JSON-line process launches a child with
 * argv[0]=executable, empty environment and inherited
 * stderr. Handshake checks the full selection. One call, no retry.
 * timeout_ms: 1..UINT32_MAX. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_start(ext_pledge_host *, uint32_t timeout_ms);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_start_with_options(ext_pledge_host *,
                                                    const ext_pledge_call_options *);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_invoke_with_options(ext_pledge_host *,
                                                     const uint8_t *, size_t,
                                                     const ext_pledge_call_options *,
                                                     ext_pledge_buffer *);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_drain_with_options(ext_pledge_host *,
                                                    const ext_pledge_call_options *);
/* Calls are serialized unless an extension declares EXT_PLEDGE_BACKEND_CONCURRENT.
 * Queue time counts toward timeout. Copies no retained caller pointers.
 * Input/output are Ext envelopes; domain errors return EXT_PLEDGE_OK with
 * Response.error. Caller owns returned buffer and frees via the same engine
 * instance that allocated it. Never pass handles or buffers between separately
 * linked engine copies. Request deadline and timeout_ms both bound dispatch.
 * Failed dispatched calls close the session; local validation/policy denial
 * leave it usable. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_invoke(ext_pledge_host *, const uint8_t *, size_t,
                                        uint32_t timeout_ms, ext_pledge_buffer *out);
/* Input: {contract:{name,version},operation,payload?}. Engine supplies
 * identity, surface, deadline and unique ID. Output is a complete response
 * envelope. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_call(ext_pledge_host *, const uint8_t *, size_t,
                                      const ext_pledge_call_options *, ext_pledge_buffer *);
/* Progress events. A plugin may report progress and log events while a call
 * runs, if its descriptor declares progress for the operation. The engine
 * validates each event, applies the rate limit as a backstop to what the plugin
 * sent, and passes on what is within it. fn receives the JSON of one Progress
 * object: {"kind":"progress"|"log","stream"?:"out"|"err","text"?,"completed"?,
 * "total"?,"dropped"?}, zero fields left out. dropped counts events lost to the
 * rate limit since the previous delivered one; the last event of a call that
 * lost events is a marker with only kind "log" and dropped, delivered before the
 * call returns, whatever its outcome. fn runs between the call's start and its
 * return, on the thread that is making the call, or on an engine thread when the
 * plugin declares reverse operations (the engine reads while no call is in
 * flight), except on a host in EXT_PLEDGE_HOST_REVERSE_CALLER_THREAD mode, where it
 * always runs on the thread making the call (see below); it never runs once the
 * call has returned. It must return promptly,
 * must not throw or reenter the host, and may not retain the borrowed bytes. user
 * must live until the call returns. */
typedef void (*ext_pledge_progress_fn)(void *user, const uint8_t *json, size_t len);
typedef struct {
  uint32_t struct_size;
  ext_pledge_progress_fn deliver; /* NULL: events are limited and discarded */
  void *user;
  /* Events and bytes of text per second for the call, with a burst of twice
   * that; zero uses 50 events and 65536 bytes. At most 2^20 and 2^30. The rate
   * travels to the plugin in the request, so both ends apply the same one. */
  uint32_t events_per_second;
  uint32_t bytes_per_second;
} ext_pledge_progress_options;
/* ext_pledge_host_call with progress events. progress may be NULL, which is
 * ext_pledge_host_call: an operation that declares progress still runs, and its events
 * are discarded. For an operation that does not declare progress, progress is
 * ignored and fn is never called. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_call_progress(ext_pledge_host *, const uint8_t *,
                                               size_t,
                                               const ext_pledge_call_options *,
                                               const ext_pledge_progress_options *,
                                               ext_pledge_buffer *);

/* Reverse calls. A plugin whose descriptor lists operations in "reverse" may call
 * them on its host: while a call of its own is in flight (call scoped, the
 * request names that call as its parent) or at any time after the handshake
 * (session scoped, no parent). The engine checks each request (the frame is well
 * formed, a parent is the call in flight, the operation is declared, the
 * payload is within bounds, the plugin's deadline has not passed, fewer than
 * max_in_flight are running) and refuses it with a stable code otherwise:
 * reverse_undeclared, reverse_unavailable (no services configured, or the
 * handshake has not matched), denied, too_large, busy, expired. The plugin gets
 * the refusal as its answer and the call goes on; a request that breaks the
 * framing rules fails the session with EXT_PLEDGE_PROTOCOL.
 *
 * What the engine does not decide is policy. authorize runs for every request
 * that passed the checks (zero allows); handle serves it. Both receive the
 * request as the JSON of a Request (apiVersion, id, plugin, contract, operation,
 * surface, deadline, payload and, for a call-scoped request, parent: the id of
 * the call in flight) and an ext_pledge_call_options with these meanings:
 *   value      the binding's context for the request: the value of the call in
 *              flight for a call-scoped request, so a binding can derive the
 *              handler's context from the caller's, and services.session_value
 *              for a session-scoped one;
 *   cancel     an engine-owned signal for this request, set when the call in
 *              flight ends (call scoped), when the host is closed, or when the
 *              caller cancels the call; poll it, it is valid until the hook
 *              returns;
 *   timeout_ms the time left to this reverse call, the earliest of the plugin's
 *              deadline, the call's (call scoped) and services.timeout_ms.
 * Hooks run on engine threads, up to max_in_flight at a time, so they must be
 * safe to run concurrently, must honor cancel and the deadline, and must not
 * reenter the host. A call does not return until the hooks of its call-scoped
 * requests have, so value stays valid.
 *
 * handle emits exactly one result through emit and returns EXT_PLEDGE_OK: a payload (a
 * JSON value; empty means null) or a public error (the JSON of a RemoteError,
 * which the plugin receives unchanged if it is valid, and as operation_failed
 * if a peer would reject it). Returning anything else, or emitting twice, is a
 * failure the plugin sees as operation_failed. A result that outlives the
 * deadline is a failure too. */
#define EXT_PLEDGE_HOST_REVERSE_PAYLOAD 0u
#define EXT_PLEDGE_HOST_REVERSE_PUBLIC_ERROR 1u
typedef ext_pledge_status (*ext_pledge_reverse_emit)(void *sink, uint32_t kind,
                                       const uint8_t *data, size_t len);
typedef ext_pledge_status (*ext_pledge_reverse_handler)(void *user, const ext_pledge_call_options *,
                                          const uint8_t *request, size_t len,
                                          ext_pledge_reverse_emit emit, void *sink);
typedef struct {
  uint32_t struct_size;
  void *user;
  ext_pledge_context_policy authorize; /* required */
  ext_pledge_reverse_handler handle;   /* required */
  uint32_t timeout_ms;          /* zero uses 30000 */
  uint32_t max_payload_bytes;   /* zero uses 1 MiB; at most the frame limit */
  uint32_t max_in_flight;       /* zero uses 4; at most 1024 */
  void *session_value;          /* the options' value for session-scoped calls */
} ext_pledge_host_services;
/* Configure once, before start or any concurrent use. Copies the struct; user
 * and session_value must live until destroy returns. EXT_PLEDGE_DENIED when a hook is
 * missing, EXT_PLEDGE_INVALID for a bound out of range. A host created over an
 * extension backend serves reverse calls only if it was created with
 * EXT_PLEDGE_BACKEND_FRAMES. Destroy waits for the hooks that are running. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_set_services(ext_pledge_host *,
                                              const ext_pledge_host_services *);

/* Where the reverse hooks run. By default (EXT_PLEDGE_HOST_REVERSE_ENGINE_THREADS) the
 * engine runs authorize and handle on threads of its own, up to max_in_flight
 * at a time. With EXT_PLEDGE_HOST_REVERSE_CALLER_THREAD they run on a thread of the
 * application instead, one request at a time, for a host whose language cannot
 * run code on a thread it did not create (Ruby, Lua, PHP): the engine queues
 * each admitted request, and a thread that is waiting in a call on this host
 * (ext_pledge_host_call, ext_pledge_host_call_progress, ext_pledge_host_invoke) serves the queue
 * while it waits, whichever call the request belongs to. A session-scoped
 * request that arrives while no call is in flight waits in the queue until a
 * call starts or ext_pledge_host_serve_reverse runs. Everything else is as on engine
 * threads: admission, the codes, the deadline chain, cancellation (a request
 * still queued when its call ends, the host closes or its deadline passes is
 * answered expired without its hooks running) and the shape of every answer.
 * Requests a frames backend hands over with ext_pledge_host_backend_reverse_run run
 * where that call is made, in either mode. Progress follows the same rule in this
 * mode: an event another thread hands over (the engine's reader, or a thread of an
 * extension backend) is queued for the thread making its call, which delivers it
 * while it waits and before the call returns, and one handed over on that thread
 * (ext_pledge_host_backend_progress from inside the call's invoke) is delivered at once.
 *
 * ext_pledge_host_set_reverse_mode configures it before start, like
 * ext_pledge_host_set_services; EXT_PLEDGE_INVALID for an unknown mode or a host that has
 * started. ext_pledge_host_serve_reverse runs the queued requests on this thread and
 * returns once it has served at least one and the queue is empty (EXT_PLEDGE_OK), when
 * timeout_ms passes with nothing to serve (EXT_PLEDGE_TIMEOUT), when cancel is
 * signaled (EXT_PLEDGE_CANCELED) or when the host is closed or failed (EXT_PLEDGE_CLOSED).
 * It is EXT_PLEDGE_UNSUPPORTED on a host that runs its hooks on engine threads. Neither
 * may be called from inside a hook of the same host. */
#define EXT_PLEDGE_HOST_REVERSE_ENGINE_THREADS 0u
#define EXT_PLEDGE_HOST_REVERSE_CALLER_THREAD 1u
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_set_reverse_mode(ext_pledge_host *, uint32_t mode);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_serve_reverse(ext_pledge_host *,
                                               const ext_pledge_call_options *);

/* A guest registry composes guests through their host: a reverse call one guest
 * makes is served by a forward call to another guest, along an edge the host
 * declared. The host stays the authority. Nothing changes on the wire: the
 * calling guest sees an ordinary reverse response and the target an ordinary
 * call, and the registry routes only between hosts the application created and
 * started; it discovers and launches nothing.
 *
 * ext_pledge_registry_register names the host that serves a forward contract; the host
 * must be started and its descriptor must list the contract (EXT_PLEDGE_UNSUPPORTED
 * otherwise, EXT_PLEDGE_EXISTS when the contract is already registered).
 * ext_pledge_registry_route declares one edge: a reverse call of from_operation in
 * from_contract is served by a call of to_operation in to_contract (EXT_PLEDGE_EXISTS
 * when that reverse operation is already routed). ext_pledge_registry_attach installs
 * the registry as the reverse handler of a source host, in place of
 * ext_pledge_host_set_services and under the same rules: services->handle must be NULL
 * (the registry serves the calls), services->authorize is required and runs
 * first, as for every reverse call, and the bounds and session_value apply as
 * they do there. Names are copied; hosts are borrowed.
 *
 * A reverse call the registry serves is answered:
 *   - reverse_undeclared when no edge leaves its (contract, operation);
 *   - reverse_unavailable when the edge's target contract is not registered,
 *     or its host is closed, draining or does not offer the operation;
 *   - denied when the target host's authorize refuses the forward call, or the
 *     call would re-enter a host already on its call chain (see below);
 *   - expired when the forward call ran out of time;
 *   - otherwise with the target's answer, unchanged: its payload, or its public
 *     error as the target returned it. Any other failure is operation_failed.
 * The forward call runs with the reverse call's time left and its cancel
 * signal, so a deadline or cancellation reaches the target. Its value is NULL:
 * the reverse call's value belongs to the source's binding, and the target may
 * be another one.
 *
 * Cycles. A call chain starts at a source host's reverse call and grows by one
 * host for each forward call the registry makes. A reverse call that a target
 * makes inside such a forward call continues that chain; a session-scoped one
 * starts a new chain at its source. An edge whose target host is already on the
 * chain (A to A, or A to B to A) is refused with denied instead of waiting on a
 * host that is busy with the call that leads to it. A chain that leaves the
 * registry (a handler of the application that calls another guest itself) is not
 * seen, and is bounded only by the deadline it carries.
 *
 * All functions are safe to call concurrently with each other and with calls
 * being routed. ext_pledge_registry_unregister removes a contract and waits for the
 * forward calls routed to its host to return, so the host may be destroyed after
 * it returns; it is EXT_PLEDGE_NOT_FOUND for a contract that is not registered.
 * ext_pledge_registry_destroy frees the registry; call it only once every host
 * attached to it has been destroyed. */
typedef struct ext_pledge_registry ext_pledge_registry;
typedef struct {
  uint32_t struct_size;
  const char *from_name, *from_version, *from_operation;
  const char *to_name, *to_version, *to_operation;
} ext_pledge_registry_edge;
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_registry_create(ext_pledge_registry **out);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_registry_register(ext_pledge_registry *, const char *name,
                                              const char *version,
                                              ext_pledge_host *host);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_registry_unregister(ext_pledge_registry *,
                                                const char *name,
                                                const char *version);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_registry_route(ext_pledge_registry *,
                                           const ext_pledge_registry_edge *);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_registry_attach(ext_pledge_registry *, ext_pledge_host *source,
                                            const ext_pledge_host_services *);
EXT_PLEDGE_HOST_API void ext_pledge_registry_destroy(ext_pledge_registry *);

/* Frames from an extension backend. A backend owns its transport and its threads,
 * so it reads the plugin's tagged frames itself and hands them to the engine, which
 * validates them and decides exactly as it does for a process it reads: progress
 * events are checked, limited and delivered to the call they belong to; a reverse
 * request is admitted or refused, and its hooks run. Both calls need a host whose
 * backend was created with EXT_PLEDGE_BACKEND_FRAMES (EXT_PLEDGE_INVALID otherwise), may be
 * made from any thread, and return EXT_PLEDGE_PROTOCOL for a frame that breaks the rules,
 * which the backend must treat as a failed connection. A frame names its call by
 * id, so a call is in flight from the moment its invoke callback is entered until
 * it returns.
 *
 * ext_pledge_host_backend_progress takes one progress frame, as JSON. *delivered, when
 * given, is set to 1 if the event was passed on and 0 if the rate limit dropped it.
 *
 * A reverse request takes two steps, so the backend's reader is never held while a
 * hook runs. ext_pledge_host_backend_reverse_admit takes one reverse_request frame and
 * either refuses it, setting *ticket to NULL and *answer to the reverse_response
 * frame to send, or admits it, setting *ticket and leaving *answer empty. Then
 * ext_pledge_host_backend_reverse_run, called exactly once for each ticket and on any
 * thread, runs the hooks, which can take as long as the request's deadline, and
 * sets *answer to the reverse_response frame to send. caller, when given, is a
 * signal of the backend's own that ends the hooks early, as the engine's own
 * signal does (the plugin's context, for a plugin in the host's process); it must
 * stay valid until run returns. The ticket is consumed. A
 * call does not return from its invoke callback's host until the requests of that
 * call have been run, so hooks that borrow the call's options stay valid; a request
 * that is admitted and never run holds the host open. Free *answer with
 * ext_pledge_buffer_free. */
typedef struct ext_pledge_reverse_ticket ext_pledge_reverse_ticket;
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_backend_progress(ext_pledge_host *, const uint8_t *frame,
                                                  size_t len, int *delivered);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_backend_reverse_admit(
    ext_pledge_host *, const uint8_t *frame, size_t len, ext_pledge_reverse_ticket **ticket,
    ext_pledge_buffer *answer);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_backend_reverse_run(ext_pledge_host *,
                                                     ext_pledge_reverse_ticket *ticket,
                                                     const ext_pledge_cancel *caller,
                                                     ext_pledge_buffer *answer);
/* Thread-safe and idempotent. Stops admission, wakes I/O, kills the owned
 * child with its process group (job object on Windows), and returns once that
 * child has exited, even with a call in flight. A timeout/cancellation
 * after dispatch terminates this session. Policies are synchronous and cannot
 * be forcibly interrupted. */
EXT_PLEDGE_HOST_API void ext_pledge_host_close(ext_pledge_host *);
/* Drain stops admission and waits for admitted calls. Timeout reopens
 * admission; it does not abort active work. A simultaneous drain returns
 * EXT_PLEDGE_DRAINING. timeout_ms: 1..UINT32_MAX. close still aborts immediately
 * during a drain. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_drain(ext_pledge_host *, uint32_t timeout_ms);
typedef enum {
  EXT_PLEDGE_HOST_CREATED,
  EXT_PLEDGE_HOST_READY,
  EXT_PLEDGE_HOST_DRAINING,
  EXT_PLEDGE_HOST_CLOSED,
  EXT_PLEDGE_HOST_FAILED
} ext_pledge_host_state;
EXT_PLEDGE_HOST_API ext_pledge_host_state ext_pledge_host_get_state(ext_pledge_host *);
/* After all calls/start/close have returned, exactly one owner destroys the
 * handle. Reaps child and frees resources. No concurrent use or double destroy.
 */
EXT_PLEDGE_HOST_API void ext_pledge_host_destroy(ext_pledge_host *);
/* Copies up to capacity bytes of the retained stderr of a host created with
 * EXT_PLEDGE_BACKEND_JSONLINE_PROCESS_LAUNCH, and sets *length to the retained size.
 * The output is bounded, possibly truncated, and untrusted text. Hosts of other
 * kinds retain none (length 0). */
/* Confines the guest a process backend starts to a grant, before start and once: sandbox is the JSON object
 * {"grant", "accept", "runner", "driver", "secrets", "desktop", "report_fd"} (services.md, "Confined
 * launches"). Checked here, so a grant this machine cannot enforce is refused before anything runs:
 * EXT_PLEDGE_UNSUPPORTED for a class nobody enforces or a backend that starts no process, and
 * EXT_PLEDGE_DENIED for a grant that does not let the guest itself run. The guest's environment is then only
 * what the launch and the grant name: nothing is taken from the host's. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_set_sandbox(ext_pledge_host *, const uint8_t *sandbox,
                                                size_t sandbox_len);
/* The boundary report of a ready host: what confines the guest, by whom, and every class left unenforced.
 * {"boundary":"process"} is a guest with the user's whole authority, {"boundary":"in-process"} one that runs
 * inside this process. Closed unless ready; unsupported where the engine did not start the guest. Free the
 * buffer with ext_pledge_buffer_free. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_boundary(ext_pledge_host *, ext_pledge_buffer *report);
/* Live child locator, not a durable process identity. Closed unless ready;
 * unsupported for non-process backends. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_process_id(ext_pledge_host *, uint64_t *pid);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_process_stderr(ext_pledge_host *, uint8_t *buffer,
                                                size_t capacity,
                                                size_t *length);
EXT_PLEDGE_HOST_API void ext_pledge_buffer_free(ext_pledge_buffer *);
/* Strict bounded JSON validation used by bindings/conformance, not a schema
 * API. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_validate_json(const uint8_t *, size_t);
EXT_PLEDGE_HOST_API const char *ext_pledge_host_status_string(ext_pledge_status);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_sha256(const uint8_t *, size_t,
                                          uint8_t out[32]);
/* Read-only filesystem integrity. Rejects symlinks and special files. Root
 * and file contents must be protected by the application against modification.
 * This verifies bytes, never publisher trust. Directory traversal is bounded
 * to 1024 nested directories. Digests are 32 raw bytes. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_package_verify(const uint8_t *manifest, size_t len,
                                           const char *root);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_directory_digest(const char *root, uint8_t out[32]);
/* Digest of one artifact addressed by a portable relative path under root,
 * never following symbolic links: the SHA-256 of a file, or when tree is
 * nonzero the directory digest of a tree that holds at least one file. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_artifact_digest(const char *root, const char *path,
                                            int tree, uint8_t out[32]);
/* The package template for one target: manifest is the template (an ext.json whose digests and
 * revision may be empty). An artifact that names another os or arch is dropped, with the
 * entrypoints and assets that use it, so the artifacts of different targets may share a name or a
 * path. What is left is checked as ext_pledge_package_seal will leave it (EXT_PLEDGE_INVALID), and
 * a template with entrypoints must keep one for the target (EXT_PLEDGE_UNSUPPORTED). Nothing is
 * read from disk. *out is that template in the canonical form below, with the declared artifacts
 * for the target; free it with ext_pledge_buffer_free. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_package_template(const uint8_t *manifest, size_t len,
                                                                  const char *os, const char *arch,
                                                                  ext_pledge_buffer *out);
/* Seal a package template for one target: manifest is the template and root the directory that
 * holds its artifacts, which are read in place and never followed through a symbolic link; nothing
 * is copied or written. The template is first taken for the target as
 * ext_pledge_package_template does. Each kept
 * artifact gets its digest (the directory digest for kind "tree") and, when it names none, the
 * target's os and arch: a package is sealed for one target. A digest the template already gives
 * must match (EXT_PLEDGE_MISMATCH), and no artifact may be or hold manifest_path (NULL:
 * "ext.json"). An empty revision becomes the digest of the sole entrypoint's artifact or, with
 * none or several, the SHA-256 of the canonical manifest as sealed so far. os and arch are
 * [a-z0-9][a-z0-9_]*, or both "" for a portable package: then no artifact is dropped and none is
 * given a target (here and in ext_pledge_package_template). *sealed is the sealed manifest in its canonical form, the bytes
 * the revision covers: compact JSON in the package manifest's field order, HTML-safe, as
 * encoding/json writes it. Writing it beside the artifacts is the caller's; free it with
 * ext_pledge_buffer_free. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_package_seal(const uint8_t *manifest, size_t len,
                                                              const char *root, const char *manifest_path,
                                                              const char *os, const char *arch,
                                                              ext_pledge_buffer *sealed);
/* Package trust is scoped by a host-defined purpose (for example one
 * contract). Installing a package never records trust. A changed digest is
 * distinct from a package that has never been reviewed. The host owns the
 * trust-file path and must serialize writers across processes. The parent
 * directory must exist and be protected from untrusted local writers. */
typedef enum {
  EXT_PLEDGE_TRUST_UNTRUSTED = 0,
  EXT_PLEDGE_TRUST_TRUSTED = 1,
  EXT_PLEDGE_TRUST_CHANGED = 2
} ext_pledge_trust_state;
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_trust_state_of(const char *path, const char *scope,
                                          const char *id,
                                          const uint8_t current[32],
                                          ext_pledge_trust_state *out);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_trust_record(const char *path, const char *scope,
                                         const char *id,
                                         const uint8_t reviewed[32]);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_trust_revoke(const char *path, const char *scope,
                                         const char *id);

/* Elevation grant records, stored beside trust in a host-owned JSON file
 * ("apiVersion": "ext.grants/v1"). Each grant names one package id, one
 * operation, and the exact 32-byte sealed package digest it was granted for.
 * Changing the package digest invalidates the grant (EXT_PLEDGE_GRANT_CHANGED).
 * A grant never constrains arguments and never substitutes for package trust. */
typedef enum {
  EXT_PLEDGE_GRANT_ABSENT = 0,
  EXT_PLEDGE_GRANT_GRANTED = 1,
  EXT_PLEDGE_GRANT_CHANGED = 2
} ext_pledge_grant_state;
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_grant_state_of(const char *path, const char *id,
                                          const char *operation,
                                          const uint8_t current[32],
                                          ext_pledge_grant_state *out);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_grant_record(const char *path, const char *id,
                                         const char *operation,
                                         const uint8_t reviewed[32]);
/* Revokes one (id, operation) grant, or every grant for id when operation is
 * NULL or empty. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_grant_revoke(const char *path, const char *id,
                                         const char *operation);
/* Lists grants as a JSON array of {"id","operation","digest"} objects: for id
 * when non-empty, or every grant in the file when id is NULL or empty. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_grant_list(const char *path, const char *id,
                                       ext_pledge_buffer *out);
/* Verify one installed ext.io/v1 directory below root. Its directory is
 * named by the package id with '/' encoded as "%2f". The manifest id must
 * agree with that name, every listed artifact must match, and no unlisted
 * file may appear. On success out is the directory digest used for trust. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_digest(const char *root, const char *id,
                                         uint8_t out[32]);
/* The package store: install, upgrade, replace, remove and load reviewed
 * ext.io/v1 packages under a root the application supplies. A package is
 * its manifest and the artifacts it lists, in a directory named by
 * the package id with '/' encoded as "%2f". The store copies and re-verifies
 * content; it never runs it or grants authority, and it has no default
 * location. A missing root is an empty store and is made (owner-only) by the
 * first install. One store serializes its own calls; several processes
 * mutating one root are the application's to serialize.
 *
 * Statuses: EXT_PLEDGE_INVALID for a package or id that is not valid, a directory that
 * is not a package, or an artifact over a limit; EXT_PLEDGE_MISMATCH for an artifact
 * whose digest differs, a directory that does not match its manifest, or an
 * upgrade that changes the id or the contracts; EXT_PLEDGE_EXISTS for an install over
 * an installed id; EXT_PLEDGE_NOT_FOUND for an id that is not installed. The manifest
 * returned is the installed manifest, verbatim. */
/* A cross-process writer shared by all stores and approvals under one EXT_HOME.
 * Acquire creates home when absent and exclusively owns .package-write.lock;
 * EXISTS means contention. No waiting or stale-lock recovery. Protect home from
 * hostile mutation. Hold across the entire read/check/write transaction.
 * Release is idempotent and checks directory ownership; free releases if needed.
 * Serialize calls on a writer; free consumes its pointer. A crash leaves the lock.
 * This API ships with the portable store, without process-host dependencies. */
typedef struct ext_pledge_store_writer ext_pledge_store_writer;
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_writer_acquire(const char *home,
    ext_pledge_store_writer **out);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_writer_release(ext_pledge_store_writer *writer);
EXT_PLEDGE_HOST_API void ext_pledge_store_writer_free(ext_pledge_store_writer *writer);

typedef struct ext_pledge_store ext_pledge_store;
typedef struct {
  /* Bounds on one artifact file (a file inside a tree counts too), on the files
   * in one tree and on the bytes of one tree. Zero takes the default: 4 GiB,
   * 250000 files and 16 GiB. */
  uint64_t max_artifact_bytes;
  uint32_t max_tree_files;
  uint64_t max_tree_bytes;
} ext_pledge_store_limits;
/* Paths are relative to each package root. fallback_path, if set, is used
 * only when manifest_path is absent. The store retains the selected path when
 * copying packages, including reviewed snapshots. A NULL layout selects the
 * legacy plugin.json convention for existing callers. */
typedef struct {
  const char *manifest_path;
  const char *fallback_path;
} ext_pledge_store_layout;
/* Keep the owner-execute bit of a file artifact (not a tree's files, which
 * always keep it) that has any execute bit in the source. The default installs
 * only entrypoints as executable. */
#define EXT_PLEDGE_STORE_PRESERVE_EXECUTABLE 1u
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_open(const char *root,
                                       const ext_pledge_store_limits *limits,
                                       ext_pledge_store **out);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_open_with_layout(const char *root,
    const ext_pledge_store_limits *limits, const ext_pledge_store_layout *layout,
    ext_pledge_store **out);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_digest_with_layout(const char *root,
    const char *id, const ext_pledge_store_layout *layout, uint8_t out[32]);
EXT_PLEDGE_HOST_API void ext_pledge_store_close(ext_pledge_store *store);
/* Copy the package in the directory source into the store. install never
 * replaces an installed id; upgrade replaces an installed package with a new
 * revision of the same id and contracts (the previous installation survives any
 * failure); replace installs or replaces whatever contracts it has. On success
 * *manifest is the installed manifest, to be freed with ext_pledge_buffer_free. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_install(ext_pledge_store *store, const char *source,
                                          uint32_t flags, ext_pledge_buffer *manifest);
/* Copy one reviewed package into this private destination store without replacing
 * an existing package. id and the lowercase SHA-256 directory digest must match
 * the source; the staged copy must have the same digest before publication.
 * No trust records or install receipts are copied and no authority is granted.
 * The caller owns the private destination and its cleanup, and coordinates source
 * review/copy with the package writer. The copy uses ordinary store bounds. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_snapshot(ext_pledge_store *store,
    const char *source, const char *id, const char *reviewed_digest,
    ext_pledge_buffer *manifest);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_upgrade(ext_pledge_store *store, const char *source,
                                          uint32_t flags, ext_pledge_buffer *manifest);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_replace(ext_pledge_store *store, const char *source,
                                          uint32_t flags, ext_pledge_buffer *manifest);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_remove(ext_pledge_store *store, const char *id);
/* Install the package in a pinned archive, or upgrade the installed package of
 * the same id to it (as ext_pledge_store_upgrade does). archive is the native path of
 * a zip, a gzip-compressed tar or a plain tar, told apart by its content;
 * sha256 is the digest the file must have, 64 hexadecimal characters in either
 * case; id, when not NULL or empty, is the package the archive must hold;
 * max_archive_bytes bounds the archive file, 512 MiB when zero. The file is
 * checked against the digest before anything is extracted. Extraction is
 * bounded by the store's limits (max_tree_files counts every entry,
 * max_tree_bytes the extracted total, max_artifact_bytes one file) and writes
 * only directories and regular files: a link or special entry, a path that is
 * absolute, leaves the archive, repeats another whatever its case or could not
 * exist on Windows, and an entry that is not what its header declares are
 * EXT_PLEDGE_INVALID. The selected manifest is relative to the archive root or to its one top-level
 * directory. What was extracted is installed like a directory, so the package
 * is verified against its manifest. A package already installed at the
 * archive's revision must have the archive's content.
 *
 * A successful install leaves a receipt: the archive digest and the revision
 * it produced. When the receipt of an installed package names this digest and
 * the revision installed now, and the package still verifies, the call returns
 * it without opening the archive.
 *
 * Statuses, besides those of install and upgrade: EXT_PLEDGE_MISMATCH for a digest
 * that differs, an archive that holds another package than id, or other
 * content at the installed revision; EXT_PLEDGE_UNSUPPORTED for a format that is not
 * read (zstd, xz and bzip2 are not, nor is a zip in the zip64 form, which is
 * EXT_PLEDGE_INVALID); EXT_PLEDGE_MISSING for an archive that is not there. Downloading an
 * archive is the application's. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_install_archive(ext_pledge_store *store,
                                                  const char *archive,
                                                  const char *sha256,
                                                  const char *id, uint32_t flags,
                                                  uint64_t max_archive_bytes,
                                                  ext_pledge_buffer *manifest);
/* The receipt of an installed package as JSON: {"id", "revision",
 * "artifact_sha256"}, the last in lower case. EXT_PLEDGE_NOT_FOUND when no archive
 * install recorded one. It describes the install that wrote it: compare its
 * revision with the installed package before relying on it. ext_pledge_store_remove
 * deletes it. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_receipt(ext_pledge_store *store, const char *id,
                                          ext_pledge_buffer *receipt);
/* Read and verify one installed package, returning its manifest. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_load(ext_pledge_store *store, const char *id,
                                       ext_pledge_buffer *manifest);
/* The ids of the installed packages as a JSON array of strings in byte order.
 * Staging directories (a leading ".") are skipped; any other entry that is not a
 * package directory is EXT_PLEDGE_INVALID. Nothing is read or verified. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_ids(ext_pledge_store *store, ext_pledge_buffer *ids);
/* Whole-root reports, as JSON. Every line has "id" (the directory name when
 * that is not a valid package id), "directory" (the root joined with the
 * entry's name, lexically cleaned) and "layer" (0 for a store; the position of
 * the root in a layered view). Lines are sorted by id, then layer. Staging
 * directories (a leading ".") are skipped and a missing root is empty. The
 * status is only for a root that cannot be read, or for the failure that stops
 * a list.
 *
 * ext_pledge_store_list reads and verifies every package and returns an array of
 * {id, directory, layer, manifest}, the manifest being the selected document as an
 * embedded value. It fails with the status of the first entry that is not a
 * package directory and of the first package that does not verify.
 *
 * ext_pledge_store_verify checks every entry and does not stop at a bad one: an array
 * of {id, directory, layer, status}, where status is the ext_pledge_status verifying
 * it gave (0, EXT_PLEDGE_OK, verified; EXT_PLEDGE_INVALID for an entry that is not a package
 * directory). It runs nothing and changes nothing.
 *
 * ext_pledge_store_list_unverified reads only the manifests and checks them against
 * their directory names; no artifact is read or hashed, so THE RESULT IS
 * UNVERIFIED and must not be launched or trusted as it stands. It returns
 * {"packages": [{id, directory, layer, manifest}], "problems": [{id, directory,
 * layer, status}]}; a package that cannot be read does not hide the others. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_list(ext_pledge_store *store, ext_pledge_buffer *packages);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_verify(ext_pledge_store *store, ext_pledge_buffer *checks);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_list_unverified(ext_pledge_store *store,
                                                  ext_pledge_buffer *listing);
/* Entrypoint resolution: pick the executable that serves a contract and a
 * protocol on a platform, for a package the caller has reviewed. It reads and
 * verifies the whole package (as ext_pledge_store_load does), requires that the
 * package serves the exact contract name and version, compares the directory
 * digest of the package with reviewed_digest (lowercase hex, the digest the
 * caller recorded when it reviewed the package) and then selects an entrypoint.
 * No package is trusted merely because it is installed: an empty or changed
 * digest is EXT_PLEDGE_DENIED, and nothing is selected without it.
 *
 * Only entrypoints with runtime "argv" or "process" that list protocol are considered. One
 * whose name ends in ".windows", ".linux", ".darwin", ".freebsd" or ".android"
 * is for that platform alone. Its artifact must have no os or arch, or the
 * given ones. The best match scores 2 for an artifact that names an os, 1 for
 * one that names an arch and 2 for an entrypoint name with the platform
 * suffix; the first entrypoint, in manifest order, with the highest score wins.
 * os and arch are Go's runtime.GOOS and runtime.GOARCH names; NULL takes those
 * of the platform the engine was built for. EXT_PLEDGE_UNSUPPORTED means the package
 * does not serve the contract or has no compatible entrypoint.
 *
 * On success *entrypoint is the JSON {"name","artifact","path","digest"}: the
 * entrypoint's name, its artifact's name, the artifact's path (the cleaned
 * package directory joined with the artifact's path; for a tree artifact, the
 * directory) and the package digest. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_store_resolve_entrypoint(
    ext_pledge_store *store, const char *id, const char *contract, const char *version,
    const char *protocol, const char *reviewed_digest, const char *os,
    const char *arch, ext_pledge_buffer *entrypoint);
/* Run one installed package's command once, from a private copy of the bytes that were reviewed.
 *
 * The package is the one stored under packages_root with this id (layout as the store's). Under
 * the package writer lock of home (retried for a few seconds while another writer holds it) the
 * directory digest is read, checked against reviewed_digest when one is given and against the
 * trust record of trust_path and trust_scope when those are given; at least one of the two must
 * be, or the call is EXT_PLEDGE_INVALID, and an untrusted or changed package is
 * EXT_PLEDGE_DENIED. That digest is what ext_pledge_store_snapshot copies into a private
 * directory below temp_root (NULL: the system's), and the entrypoint serving contract, version and
 * protocol (an argv command: runtime and protocol as ext_pledge_store_resolve_entrypoint
 * selects it, a single file) is run as `<entrypoint> <operation>` with exactly the environment
 * given, in its own process group (a job object on Windows), no input and no inherited
 * descriptors. On Windows a `.ps1` entrypoint runs under the system's Windows PowerShell from an
 * encoded command that passes every argument as a literal string, and a `.cmd` or `.bat` one under
 * cmd (COMSPEC) with /d /s /c.
 *
 * With an adapter invocation (adapter, for an ext.adapter protocol) the arguments and the
 * environment are those the adapter contract lays down, so every host invokes an adapter the
 * same way: the arguments are `<operation>` for list, observe and inventory, `<operation>
 * <arguments...>` for programs, `<operation> <selection>` for validate and doctor, and
 * `<operation> [<selection>] -- <arguments...>` otherwise (the selection only when one is given).
 * The environment is the one given without any EXT_ADAPTER_* (EXT_ADAPTER_VALUE_* included),
 * EXT_PROJECT_DIR or EXT_PROFILE in it, then EXT_ADAPTER_API (version), EXT_ADAPTER_NAME (id),
 * EXT_ADAPTER_COMMAND (command, or the id), EXT_ADAPTER_REAL_COMMAND, EXT_PROJECT_DIR,
 * EXT_PROFILE and EXT_ADAPTER_VALUE_<KEY> for each value, its key in upper case (letters, digits
 * and '_' only).
 *
 * It stops at timeout_ms and at max_stdout bytes of output (max_stderr bytes of standard error
 * are kept, the rest dropped), killing the whole group, and removes the private copy. The
 * outcome of the run is in result->state; the status is only for what stopped it from running
 * (EXT_PLEDGE_DENIED, MISMATCH, UNSUPPORTED for a package with no such entrypoint, IO).
 * Free the result with ext_pledge_run_result_free. */
typedef struct {
  const char *selection;               /* NULL: none */
  const char *const *arguments;        /* NULL-terminated, or NULL */
  const char *const *values;           /* NULL-terminated KEY=value entries, or NULL */
  const char *command;                 /* the name it was invoked as; NULL: the id */
  const char *real_command, *project, *profile; /* NULL: empty */
} ext_pledge_adapter_invocation;
typedef struct {
  const char *packages_root, *home, *id;
  const ext_pledge_store_layout *layout; /* NULL: the legacy plugin.json layout */
  const char *reviewed_digest;           /* 64 hexadecimal characters, or NULL */
  const char *trust_path, *trust_scope;  /* or NULL */
  const char *contract, *version, *protocol, *os, *arch; /* os and arch NULL: this platform */
  const char *operation;                 /* the first argument */
  const char *const *environment;        /* NULL-terminated NAME=value entries */
  const ext_pledge_adapter_invocation *adapter; /* NULL: `<entrypoint> <operation>`, environment as given */
  const char *temp_root;
  uint32_t timeout_ms;                   /* 1 to 3600000 */
  size_t max_stdout, max_stderr;         /* up to 64 MiB and 1 MiB */
  const uint8_t *stdin_data;             /* optional input written to stdin, or NULL */
  size_t stdin_len;                      /* up to 4 MiB */
} ext_pledge_run_options;
enum {
  EXT_PLEDGE_RUN_OK,           /* it exited with status 0 */
  EXT_PLEDGE_RUN_FAILED,       /* it exited with another status */
  EXT_PLEDGE_RUN_TIMEOUT,      /* killed at timeout_ms */
  EXT_PLEDGE_RUN_TOO_LARGE     /* killed at max_stdout */
};
typedef struct {
  int state;
  int exit_code;            /* -1 when it was killed */
  ext_pledge_buffer out, err;
} ext_pledge_run_result;
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_package_run(const ext_pledge_run_options *options,
                                                             ext_pledge_run_result *result);
EXT_PLEDGE_HOST_API void ext_pledge_run_result_free(ext_pledge_run_result *result);
/* A read-only view over several roots in priority order, highest first, such as
 * a user root before a system root. An id is served from the first root that
 * holds it; a copy in a lower root is shadowed and never read. If the winning
 * copy does not verify, load and list fail instead of falling back to a lower
 * one. The view never writes, so a system root is never created or modified
 * through it; install, upgrade and remove stay with the ext_pledge_store the caller
 * owns. It has no default roots. Roots are compared as cleaned paths: a repeated
 * root, an empty one, or no root at all is EXT_PLEDGE_INVALID. Reports are those of
 * ext_pledge_store_list, ext_pledge_store_verify and ext_pledge_store_list_unverified over all the
 * roots, one line per id from the root that serves it. */
typedef struct ext_pledge_layered ext_pledge_layered;
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_layered_open(const char *const *roots, size_t count,
                                         const ext_pledge_store_limits *limits,
                                         ext_pledge_layered **out);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_layered_open_with_layout(const char *const *roots,
    size_t count, const ext_pledge_store_limits *limits, const ext_pledge_store_layout *layout,
    ext_pledge_layered **out);
EXT_PLEDGE_HOST_API void ext_pledge_layered_close(ext_pledge_layered *layered);
/* Read and verify the package from the first root that holds id, returning its
 * manifest and, when layer is not NULL, the position of that root.
 * EXT_PLEDGE_NOT_FOUND means no root holds it. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_layered_load(ext_pledge_layered *layered, const char *id,
                                         ext_pledge_buffer *manifest, size_t *layer);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_layered_list(ext_pledge_layered *layered,
                                         ext_pledge_buffer *packages);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_layered_verify(ext_pledge_layered *layered,
                                           ext_pledge_buffer *checks);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_layered_list_unverified(ext_pledge_layered *layered,
                                                    ext_pledge_buffer *listing);
/* Pure engine services: strict bounded JSON input/output, no runtime callbacks,
 * filesystem access, discovery or authorization. Returns an owned JSON value.
 * See services.md for operations and schemas. Free output with ext_pledge_buffer_free.
 */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_services_call(const char *operation,
                                        const uint8_t *input, size_t input_len,
                                        ext_pledge_buffer *out);
/* ---- the library interface ----
 * The engine's objects behind four functions, as every library of lib/ has, so a binding in any
 * language binds these and nothing else; the typed functions above stay for C callers.
 *
 * ext_pledge_open opens an object from a JSON config and returns its handle:
 *   {"object":"store","root":"...","limits":{"max_artifact_bytes","max_tree_files","max_tree_bytes"}}
 *   {"object":"layered","roots":["...", ...],"limits":{...}}
 *   {"object":"host","descriptor":{...},"backend":{"kind":"process","executable","arguments":[],
 *    "environment":["NAME=value"],"working_directory","stderr_bytes"} or {"kind":"shared_library","path"}
 *    or {"kind":"socket","socket":descriptor,"own_clock":bool} (then "descriptor" may be left out),
 *    "requirements":[{contract, operation, identity}],
 *    "verify":"allow"|"event","authorize":"allow"|"event","observe":false,
 *    "services":{"timeout_ms","max_payload_bytes","max_in_flight"},"event_timeout_ms":30000}
 *   {"object":"guest","descriptor":{...},"max_call_ms":30000}
 * A host whose descriptor does not meet its requirements (descriptor.requirements) is not opened.
 * A host's callbacks are the interface's own: each becomes an event in the host's queue,
 * {"seq","ticket","kind","tag"?,"data"}, which the binding takes with "events" and, for those that ask (ticket
 * not 0), answers with "answer" from another thread than the one waiting in "start" or "call":
 * verify and authorize (the policies set to "event"), reverse_authorize and reverse (with
 * "services": reverse calls the plugin makes), progress and observe (asking nothing; dropped, and
 * counted in a "dropped" event, when the queue is full). An event that asks and is not answered
 * within event_timeout_ms (or the reverse call's own time) is a denial. seq counts queued events
 * from 1 and "sequence" returns the last one queued: once a call returns, every event it caused
 * (its progress) has a seq no greater than what "sequence" then says. A "dropped" event has seq 0.
 * A guest serves a plugin from the binding: the engine validates each request given to "invoke" and
 * frames its response, and the request itself is a "request" event, tagged with the invoke's tag,
 * that the binding answers with {ticket, payload} or {ticket, error} within the call's own time.
 * ext_pledge_call runs one operation on a handle with a JSON object in and a JSON value out (free
 * *out with ext_pledge_free); handle 0 is the library itself:
 *   0        describe: lib/pledge/interface.json, the description of this interface (its objects,
 *            operations, schemas and events) that bindings are driven by or generated from;
 *            every service of ext_pledge_services_call (services.md), with the same input;
 *            directory_digest {root}, artifact_digest {root, path, tree}, store_digest {root, id},
 *            package_verify {manifest, root}, trust_state and trust_record {path, scope, id, digest},
 *            trust_revoke {path, scope, id}, code_name {code}; digests are lowercase hex strings
 *   store    install, upgrade and replace {source, preserve_executable}, install_archive {archive,
 *            sha256, id, preserve_executable, max_archive_bytes}, remove {id}, load {id},
 *            receipt {id}, ids, list, verify, list_unverified, resolve_entrypoint {id, contract,
 *            version, protocol, reviewed_digest, os, arch}
 *   layered  load {id} ({"layer","manifest"}), list, verify, list_unverified
 *   host     start {timeout_ms}, call {call: {contract, operation, payload}, timeout_ms, tag, progress:
 *            {events_per_second, bytes_per_second}} (its progress events carry tag), invoke {request, timeout_ms}, drain {timeout_ms},
 *            state, stderr, events {timeout_ms, max}, answer {ticket, allow | payload | error}, sequence
 *   guest    descriptor, invoke {request, timeout_ms, tag} (the response envelope), events, answer,
 *            sequence
 *   every object  submit {op, input} -> {id} runs any other of its operations on the engine's worker
 *            pool; results {timeout_ms, max} takes the finished ones, {id, op, status, code, result?};
 *            cancel {id}; notify_fd is one descriptor (an event HANDLE on Windows), owned by the
 *            handle, readable while the object has events or results waiting or is closing. A
 *            binding on an event loop watches it and blocks no thread.
 * An operation that returns nothing returns null; an unknown one is EXT_PLEDGE_UNSUPPORTED and an
 * unknown or closed handle EXT_PLEDGE_NOT_FOUND. ext_pledge_close frees an object once no call
 * holds it. Handles are never reused. */
/* execution_graph owns a process-provider graph through this interface. Open
 * selects manifests and routes without launching. start requires application-
 * reviewed identity/digest pairs; call invokes its root. Reverse authorization
 * is an event carrying consumer, provider and request. Close cancels all hosts
 * and removes private copies after active calls release them. See interface.json
 * and docs/adr-ext-graph.md for the configuration and application responsibilities. */
#define EXT_PLEDGE_ABI_VERSION 1u
EXT_PLEDGE_HOST_API uint32_t ext_pledge_abi_version(void);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_open(const char *config, size_t len, uint64_t *handle);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_call(uint64_t handle, const char *op, const char *input,
                                                      size_t len, char **out, size_t *out_len);
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_close(uint64_t handle);
EXT_PLEDGE_HOST_API void ext_pledge_free(void *p);
/* Opens a "stream" object, the host's side of one ext.stream/v2 stream, over a host made with
 * ext_pledge_host_create. config is the object's without "object" and "host". The handle is used with
 * ext_pledge_call and ext_pledge_close; close it, with no call on it running, before the host is
 * destroyed. The guest's ready signals reach the stream in the engine: they run no hook, and need no
 * services. */
EXT_PLEDGE_HOST_API ext_pledge_status ext_pledge_host_open_stream(ext_pledge_host *, const char *config, size_t len,
                                                                  uint64_t *handle);
/* The name of a status as an identifier ("invalid", "not_found", "out_of_memory", ...), the
 * vocabulary every library of lib/ names its codes in. */
EXT_PLEDGE_HOST_API const char *ext_pledge_code_name(int32_t code);
#ifdef __cplusplus
}
#endif
#endif

/* The bridge cases runner (testdata/v1/bridge-cases.json).
 *
 * A bridge is a binding's WebAssembly runtime for Wasm ABI guests, plugged into the engine as its
 * backend. The runner drives every case through the engine's host API, so a bridge only says how
 * to make a backend for a module and, if it carries reverse calls, how to bind one to its host.
 * Any bridge that can fill in ext_pledge_backend_extension_context can be checked by it, whatever
 * language implements the runtime: the WAMR backend (lib/pledge/wamr/tests/bridge_cases.c) is the
 * first. POSIX only, like the WAMR backend. */
#ifndef EXT_BRIDGE_CASES_H
#define EXT_BRIDGE_CASES_H
#include "ext_pledge_host.h"
#include <stddef.h>
#include <stdint.h>

/* What a bridge may lack; a case that requires one is skipped on a bridge without it. */
#define EXT_BRIDGE_MEMORY_LIMIT 1u      /* "memoryLimit" */
#define EXT_BRIDGE_INSTRUCTION_LIMIT 2u /* "instructionLimit" */
#define EXT_BRIDGE_DIAGNOSTICS 4u       /* "diagnostics" */
#define EXT_BRIDGE_REVERSE 8u           /* "reverse" */

typedef void (*ext_bridge_diagnostic)(void *sink, const uint8_t *data, size_t len);
typedef struct {
  uint32_t memory_limit_pages; /* zero: the bridge's default */
  uint64_t instruction_limit;  /* zero: none */
  ext_bridge_diagnostic diagnostic; /* where the bridge reports why it refused a module */
  void *diagnostic_sink;
} ext_bridge_options;

typedef struct {
  const char *name;
  uint32_t abilities;
  void *user;
  /* Prepares a backend for module (borrowed for the call) without running it, as
   * ext_pledge_host_create takes it. The runner owns out->user until ext_pledge_host_create
   * succeeds, and releases it if that fails. */
  ext_pledge_status (*create)(void *user, const uint8_t *module, size_t len,
                              const ext_bridge_options *options,
                              ext_pledge_backend_extension_context *out);
  /* Binds a created backend (out->user) to the host made over it, before ext_pledge_host_start,
   * so its reverse calls reach the engine. NULL when the bridge has no reverse ability. */
  ext_pledge_status (*bind)(void *user, void *backend_user, ext_pledge_host *host);
} ext_bridge;

typedef struct {
  const char *testdata;    /* the testdata/v1 directory */
  const char *conformance; /* the built "conformance" guest, or NULL */
  const char *reverse;     /* the built "reverse" guest, or NULL */
  const char *only;        /* run only the case of this name, or NULL */
} ext_bridge_inputs;

/* Runs every case and prints one line for each. Returns the number of failed cases; a case
 * whose built module was not given is not run and counts as failed unless allow_missing. */
int ext_bridge_cases_run(const ext_bridge *bridge, const ext_bridge_inputs *inputs, int allow_missing);
#endif

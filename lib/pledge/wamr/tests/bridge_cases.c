/* The bridge cases (testdata/v1/bridge-cases.json) on the WAMR backend.
 *
 * Usage: ext_wamr_bridge_cases <testdata/v1> [--conformance shared.wasm] [--reverse wasm_reverse.wasm]
 *                              [--case name] [--allow-missing]
 * The Wasm ABI guests are the Rust SDK's examples built for wasm32-wasip1 (scripts/plugin-wamr.sh builds
 * them); without them their cases are not run, which fails unless --allow-missing. */
#include "../../tests/bridge_cases.h"
#include "ext_wamr.h"
#include <stdio.h>
#include <string.h>

static ext_pledge_status create(void *user, const uint8_t *module, size_t len, const ext_bridge_options *o,
                                ext_pledge_backend_extension_context *out) {
  (void)user;
  ext_wamr_options w;
  memset(&w, 0, sizeof(w));
  w.struct_size = sizeof(w);
  w.memory_limit_pages = o->memory_limit_pages;
  w.instruction_limit = o->instruction_limit;
  w.diagnostic = o->diagnostic;
  w.diagnostic_user = o->diagnostic_sink;
  return ext_wamr_backend_create(module, len, &w, out);
}
static ext_pledge_status bind(void *user, void *backend_user, ext_pledge_host *host) {
  (void)user;
  return ext_wamr_backend_bind_host(backend_user, host);
}

int main(int argc, char **argv) {
  setvbuf(stdout, NULL, _IOLBF, 0);
  ext_bridge_inputs in = {NULL, NULL, NULL, NULL};
  int allow_missing = 0;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--conformance") && i + 1 < argc)
      in.conformance = argv[++i];
    else if (!strcmp(argv[i], "--reverse") && i + 1 < argc)
      in.reverse = argv[++i];
    else if (!strcmp(argv[i], "--case") && i + 1 < argc)
      in.only = argv[++i];
    else if (!strcmp(argv[i], "--allow-missing"))
      allow_missing = 1;
    else if (!in.testdata && argv[i][0] != '-')
      in.testdata = argv[i];
    else {
      in.testdata = NULL;
      break;
    }
  }
  if (!in.testdata) {
    fprintf(stderr, "usage: ext_wamr_bridge_cases <testdata/v1> [--conformance shared.wasm] "
                    "[--reverse wasm_reverse.wasm] [--case name] [--allow-missing]\n");
    return 2;
  }
  ext_bridge wamr = {"wamr",
                     EXT_BRIDGE_MEMORY_LIMIT | EXT_BRIDGE_INSTRUCTION_LIMIT | EXT_BRIDGE_DIAGNOSTICS |
                         EXT_BRIDGE_REVERSE,
                     NULL, create, bind};
  return ext_bridge_cases_run(&wamr, &in, allow_missing) ? 1 : 0;
}

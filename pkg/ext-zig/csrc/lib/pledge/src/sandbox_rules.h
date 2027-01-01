#ifndef EXT_SANDBOX_RULES_H
#define EXT_SANDBOX_RULES_H
/* The rules of the sandbox contract (docs/adr-sandboxing.md): what a boundary, a policy, a grant and
 * a report are, the grant a request and a policy give, and what of it a driver enforces. They confine
 * nothing and read nothing but their input; testdata/v1/sandbox-cases.json holds them. */
#include "wire.h"

/* The position of a word in its vocabulary, or -1. */
#define EXT_SANDBOX_BOUNDARIES 6
int ext_sandbox_boundary(yyjson_val *);
int ext_sandbox_class(yyjson_val *);
int ext_sandbox_class_named(const char *);
#define EXT_SANDBOX_CLASSES 21
extern const char *const ext_sandbox_classes[EXT_SANDBOX_CLASSES];

ext_pledge_status ext_sandbox_policy_check(yyjson_val *policy);
/* The modes of a valid policy, with what an absent one means. */
const char *ext_sandbox_network_mode(yyjson_val *policy);
const char *ext_sandbox_desktop_mode(yyjson_val *policy);

/* Classes by name as bits; false when one is unknown, or repeated while distinct. */
int ext_sandbox_class_set(yyjson_val *names, uint32_t *set, int distinct);
/* The report of a launch under a valid grant and capabilities. UNSUPPORTED is a class neither enforced
 * nor accepted unenforced, and the report is there as well. */
ext_pledge_status ext_sandbox_report(yyjson_val *grant, yyjson_val *capabilities, yyjson_val *accept, ext_pledge_buffer *out);

/* A sandbox.* operation of ext_pledge_services_call. */
ext_pledge_status ext_sandbox_service(const char *operation, yyjson_val *input, ext_pledge_buffer *out);
#endif

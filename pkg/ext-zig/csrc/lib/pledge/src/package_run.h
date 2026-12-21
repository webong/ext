#ifndef EXT_PACKAGE_RUN_H
#define EXT_PACKAGE_RUN_H
#include "ext_pledge_host.h"
/* The directory of an installed package: the id's directory name below root. Free the result. */
char *ext_store_package_dir(const char *root, const char *id);
/* The library operation package_run: JSON in, JSON out (see interface.json). */
#include "yyjson.h"
#include "ext_pledge_host.h"
ext_pledge_status ext_interface_package_run(yyjson_val *input, char **out, size_t *out_len);
/* The library operation adapter_invocation: what package_run would start for an adapter. */
ext_pledge_status ext_interface_adapter_invocation(yyjson_val *input, char **out, size_t *out_len);
#endif

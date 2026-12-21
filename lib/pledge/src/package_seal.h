#ifndef EXT_PACKAGE_SEAL_H
#define EXT_PACKAGE_SEAL_H
#include "ext_pledge_host.h"
#include "yyjson.h"
/* The canonical form of a package manifest: what the default revision covers and what
 * ext_pledge_package_seal returns. Free out->data with ext_pledge_buffer_free. */
ext_pledge_status ext_manifest_canonical(yyjson_val *manifest, ext_pledge_buffer *out);
/* The library operations package_template and package_seal: JSON in, JSON out (see
 * interface.json). */
ext_pledge_status ext_interface_package_template(yyjson_val *input, char **out, size_t *out_len);
ext_pledge_status ext_interface_package_seal(yyjson_val *input, char **out, size_t *out_len);
#endif

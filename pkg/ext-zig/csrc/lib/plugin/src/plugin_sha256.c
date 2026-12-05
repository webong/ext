#include "ext_plugin_host.h"
#include "sha256.h"

ext_plugin_status ext_plugin_sha256(const uint8_t *input, size_t len,
                                    uint8_t out[32]) {
  if (!out || (!input && len))
    return EXT_PLUGIN_INVALID;
  ext_hash s;
  ext_hash_init(&s);
  ext_hash_update(&s, input, len);
  ext_hash_finish(&s, out);
  return EXT_PLUGIN_OK;
}

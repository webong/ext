#include "ext_pledge_host.h"
#include "sha256.h"

ext_pledge_status ext_pledge_sha256(const uint8_t *input, size_t len,
                                    uint8_t out[32]) {
  if (!out || (!input && len))
    return EXT_PLEDGE_INVALID;
  ext_hash s;
  ext_hash_init(&s);
  ext_hash_update(&s, input, len);
  ext_hash_finish(&s, out);
  return EXT_PLEDGE_OK;
}

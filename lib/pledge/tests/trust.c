#include "ext_pledge_host.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
  assert(argc == 2);
  const char *path = argv[1];
  remove(path);
  uint8_t first[32] = {0}, second[32] = {0};
  second[0] = 1;
  ext_pledge_trust_state state = EXT_PLEDGE_TRUST_CHANGED;
  assert(ext_pledge_trust_state_of(path, "ext.command/v1", "example/tools", first,
                            &state) == EXT_PLEDGE_OK);
  assert(state == EXT_PLEDGE_TRUST_UNTRUSTED);
  assert(ext_pledge_trust_record(path, "ext.command/v1", "example/tools", first) == EXT_PLEDGE_OK);
  assert(ext_pledge_trust_state_of(path, "ext.command/v1", "example/tools", first,
                            &state) == EXT_PLEDGE_OK);
  assert(state == EXT_PLEDGE_TRUST_TRUSTED);
  assert(ext_pledge_trust_state_of(path, "ext.command/v1", "example/tools", second,
                            &state) == EXT_PLEDGE_OK);
  assert(state == EXT_PLEDGE_TRUST_CHANGED);
  assert(ext_pledge_trust_state_of(path, "inference.provider/v1", "example/tools",
                            first, &state) == EXT_PLEDGE_OK);
  assert(state == EXT_PLEDGE_TRUST_UNTRUSTED);
  assert(ext_pledge_trust_record(path, "inference.provider/v1", "example/tools",
                          second) == EXT_PLEDGE_OK);
  assert(ext_pledge_trust_state_of(path, "inference.provider/v1", "example/tools",
                            second, &state) == EXT_PLEDGE_OK);
  assert(state == EXT_PLEDGE_TRUST_TRUSTED);
  assert(ext_pledge_trust_revoke(path, "ext.command/v1", "example/tools") == EXT_PLEDGE_OK);
  assert(ext_pledge_trust_state_of(path, "ext.command/v1", "example/tools", first,
                            &state) == EXT_PLEDGE_OK);
  assert(state == EXT_PLEDGE_TRUST_UNTRUSTED);
  assert(ext_pledge_trust_state_of(path, "inference.provider/v1", "example/tools",
                            second, &state) == EXT_PLEDGE_OK);
  assert(state == EXT_PLEDGE_TRUST_TRUSTED);
  assert(ext_pledge_trust_record(path, "bad\nkey", "example/tools", first) == EXT_PLEDGE_INVALID);
  FILE *f = fopen(path, "wb");
  assert(f);
  assert(fwrite("{}", 1, 2, f) == 2);
  assert(!fclose(f));
  assert(ext_pledge_trust_state_of(path, "inference.provider/v1", "example/tools",
                            second, &state) == EXT_PLEDGE_INVALID);
  assert(ext_pledge_trust_record(path, "ext.command/v1", "example/tools", first) == EXT_PLEDGE_INVALID);
  remove(path);
  return 0;
}

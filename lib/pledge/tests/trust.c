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

  /* Elevation grants (ext.grants/v1). */
  ext_pledge_grant_state gstate = EXT_PLEDGE_GRANT_CHANGED;
  assert(ext_pledge_grant_state_of(path, "example/tools", "install", first, &gstate) == EXT_PLEDGE_OK);
  assert(gstate == EXT_PLEDGE_GRANT_ABSENT);
  assert(ext_pledge_grant_record(path, "example/tools", "install", first) == EXT_PLEDGE_OK);
  assert(ext_pledge_grant_state_of(path, "example/tools", "install", first, &gstate) == EXT_PLEDGE_OK);
  assert(gstate == EXT_PLEDGE_GRANT_GRANTED);
  assert(ext_pledge_grant_state_of(path, "example/tools", "install", second, &gstate) == EXT_PLEDGE_OK);
  assert(gstate == EXT_PLEDGE_GRANT_CHANGED);
  assert(ext_pledge_grant_state_of(path, "example/tools", "remove", first, &gstate) == EXT_PLEDGE_OK);
  assert(gstate == EXT_PLEDGE_GRANT_ABSENT);
  assert(ext_pledge_grant_record(path, "example/tools", "remove", second) == EXT_PLEDGE_OK);
  assert(ext_pledge_grant_record(path, "example/other", "install", first) == EXT_PLEDGE_OK);

  /* Unprivileged-only operations can never be granted elevation. */
  assert(ext_pledge_grant_record(path, "example/tools", "inventory", first) == EXT_PLEDGE_INVALID);
  assert(ext_pledge_grant_record(path, "example/tools", "observe", first) == EXT_PLEDGE_INVALID);
  assert(ext_pledge_grant_record(path, "example/tools", "list", first) == EXT_PLEDGE_INVALID);
  assert(ext_pledge_grant_record(path, "example/tools", "programs", first) == EXT_PLEDGE_INVALID);

  /* List grants for one package and across all packages. */
  ext_pledge_buffer buf = {0};
  assert(ext_pledge_grant_list(path, "example/tools", &buf) == EXT_PLEDGE_OK);
  assert(buf.data && strstr((const char *)buf.data, "\"operation\":\"install\""));
  assert(strstr((const char *)buf.data, "\"operation\":\"remove\""));
  assert(!strstr((const char *)buf.data, "\"example/other\""));
  ext_pledge_buffer_free(&buf);

  assert(ext_pledge_grant_list(path, NULL, &buf) == EXT_PLEDGE_OK);
  assert(buf.data && strstr((const char *)buf.data, "\"example/other\""));
  ext_pledge_buffer_free(&buf);

  /* Revoke one operation, then revoke all for a package. */
  assert(ext_pledge_grant_revoke(path, "example/tools", "install") == EXT_PLEDGE_OK);
  assert(ext_pledge_grant_state_of(path, "example/tools", "install", first, &gstate) == EXT_PLEDGE_OK);
  assert(gstate == EXT_PLEDGE_GRANT_ABSENT);
  assert(ext_pledge_grant_state_of(path, "example/tools", "remove", second, &gstate) == EXT_PLEDGE_OK);
  assert(gstate == EXT_PLEDGE_GRANT_GRANTED);

  assert(ext_pledge_grant_revoke(path, "example/tools", NULL) == EXT_PLEDGE_OK);
  assert(ext_pledge_grant_state_of(path, "example/tools", "remove", second, &gstate) == EXT_PLEDGE_OK);
  assert(gstate == EXT_PLEDGE_GRANT_ABSENT);
  assert(ext_pledge_grant_state_of(path, "example/other", "install", first, &gstate) == EXT_PLEDGE_OK);
  assert(gstate == EXT_PLEDGE_GRANT_GRANTED);

  remove(path);
  return 0;
}

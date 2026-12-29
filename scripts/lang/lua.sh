#!/usr/bin/env bash
# The Lua guest SDK and host (pkg/ext-lua). Needs lua (EXT_LUA names it; default lua) and go.
#   test   the SDK's own tests and the guest under the Go hosts (scripts/ext-lua.sh)
#   rock   lint both rockspecs, install the SDK rock into a scratch tree and load it; needs luarocks
#          and Lua 5.4
. "$(dirname "$0")/common.sh"

lang_cmd_test() {
  scripts/ext-lua.sh
}

lang_cmd_rock() {
  local tree
  lang_temp
  tree="$LANG_TEMP/rocks"
  (cd pkg/ext-lua &&
    shopt -s nullglob &&
    specs=(ext-io-[0-9]*.rockspec) &&
    host_specs=(ext-io-host-[0-9]*.rockspec) &&
    [[ ${#specs[@]} -eq 1 && ${#host_specs[@]} -eq 1 ]] &&
    luarocks lint "${specs[0]}" &&
    luarocks lint "${host_specs[0]}" &&
    luarocks make --tree "$tree" "${specs[0]}")
  # Only the tree's own directories, for the Lua version luarocks installed for, so the check loads
  # the installed rock and nothing else.
  (cd "$tree/.." &&
    v="$(luarocks config lua_version)" &&
    LUA_PATH="$tree/share/lua/$v/?.lua;$tree/share/lua/$v/?/init.lua" \
      lua -e 'local p = require("ext_io.guest"); assert(p.API_VERSION == "ext.io.pc/v1" and p.capability.Router)')
}

lang_main "$0" "$@"

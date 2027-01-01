-- LuaRocks package of the Lua host SDK (ext_io.host): an opt-in part beside the pure-Lua guest
-- (ext-io), with one C module that loads the C engine's shared library (libext_pledge_host) at run time.
-- It is built against the Lua headers and lib/pledge/include/ext_pledge_host.h, so it builds from a
-- checkout of the repository or the release's source archive. `luarocks make ext-io-host-0.3.0-1.rockspec` here installs it.
rockspec_format = "3.0"
package = "ext-io-host"
version = "0.3.0-1"
source = {
  url = "https://github.com/webong/ext/releases/download/ext-lua-v0.3.0/ext-lua-0.3.0.tar.gz",
  dir = "ext-lua-0.3.0/pkg/ext-lua",
}
description = {
  summary = "ext for Lua: the host SDK for ext.io.pc/v1 on the ext C engine",
  detailed = [[
    Runs ext plugins (JSON-line processes, C ABI libraries and lua-source trees, each in a Lua
    state of its own) from Lua through the ext C engine,
    which does admission, handshake checks, validation, deadlines and the session lifecycle. Needs
    the engine's shared library, libext_pledge_host, from an ext-pledge release or a CMake build.
  ]],
  homepage = "https://github.com/webong/ext/tree/main/pkg/ext-lua",
  issues_url = "https://github.com/webong/ext/issues",
  license = "MIT",
  labels = { "ext", "plugin", "sdk", "host" },
}
dependencies = {
  "lua >= 5.1",
  "ext-io == 0.3.0",
}
build = {
  type = "builtin",
  modules = {
    ["ext_io.host"] = "ext_io/host/init.lua",
    ["ext_io.engine"] = "ext_io/engine/init.lua",
    ["ext_io.engine.core"] = { sources = { "ext_io/engine/core.c" } },
    ["ext_io.source"] = "ext_io/source.lua",
    ["ext_io.host.core"] = {
      sources = { "ext_io/host/core.c" },
      incdirs = { "../../lib/pledge/include" },
    },
  },
}

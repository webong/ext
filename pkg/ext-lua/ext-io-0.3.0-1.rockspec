-- LuaRocks package of the Lua guest SDK. `luarocks make` in this directory installs the checkout;
-- a published rock is built from the release's source archive named in source.
rockspec_format = "3.0"
package = "ext-io"
version = "0.3.0-1"
source = {
  url = "https://github.com/webong/ext/releases/download/ext-lua-v0.3.0/ext-lua-0.3.0.tar.gz",
  dir = "ext-lua-0.3.0/pkg/ext-lua",
}
description = {
  summary = "ext for Lua: the plugin guest SDK for ext.io.pc/v1 over JSON lines (pure Lua)",
  detailed = [[
    A guest for the ext plugin protocol (ext.io.pc/v1) that a host runs as a process and speaks
    to in JSON lines over standard input and output. Pure Lua with its own strict JSON module:
    no C modules and no native build. Runs on Lua 5.1 to 5.5 and LuaJIT.
  ]],
  homepage = "https://github.com/webong/ext/tree/main/pkg/ext-lua",
  issues_url = "https://github.com/webong/ext/issues",
  license = "MIT",
  labels = { "ext", "plugin", "sdk", "json" },
}
dependencies = {
  "lua >= 5.1",
}
build = {
  type = "builtin",
  modules = {
    ["ext_io"] = "ext_io/init.lua",
    ["ext_io.json"] = "ext_io/json.lua",
    ["ext_io.guest"] = "ext_io/guest/init.lua",
    ["ext_io.guest.capability"] = "ext_io/guest/capability.lua",
    ["ext_io.guest.clock"] = "ext_io/guest/clock.lua",
    ["ext_io.guest.core"] = "ext_io/guest/core.lua",
    ["ext_io.guest.event_streams"] = "ext_io/guest/event_streams.lua",
    ["ext_io.guest.frames"] = "ext_io/guest/frames.lua",
    ["ext_io.guest.guest"] = "ext_io/guest/guest.lua",
  },
}
test = {
  type = "command",
  script = "tests/run.lua",
}

-- The reference conformance guest as a lua-source guest: the tree ext_io.host's Engine:source
-- runs in its own Lua state (tests/test_source.lua). It answers the shared host cases
-- (lib/pledge/testdata/v1/host-cases.json) as the Go reference guest does.
local plugin = require("ext_io.guest")
local handler = require("conformance.handler")

local descriptor = {
  apiVersion = "ext.io.pc/v1",
  identity = { id = "ext/conformance", revision = "fixture-1" },
  contracts = {
    {
      name = "ext.conformance",
      version = "v1",
      operations = { { name = "echo" }, { name = "wait" }, { name = "private-error" }, { name = "public-error" } },
    },
  },
}

return plugin.Guest(descriptor, handler, { redact_errors = true })

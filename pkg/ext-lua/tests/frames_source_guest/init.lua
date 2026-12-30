-- The frames conformance guest (lib/pledge/testdata/v1/frames-descriptor.json) as a lua-source
-- guest: the tree ext_io.host's Engine:source runs in its own Lua state
-- (tests/test_frames_host.lua). It reports progress and calls its host as tests/frames_guest.lua
-- does over standard input and output.
local plugin = require("ext_io.guest")
local handler = require("frames.handler")

local function ops(...)
  local out = {}
  for i, name in ipairs({ ... }) do out[i] = { name = name } end
  return out
end

local operations = ops("stream", "flood", "limits", "split", "plain", "call", "twice", "idle", "collect", "burst")
for i = 1, 4 do operations[i].progress = true end
local reverse = ops("sign", "secret", "empty", "fail", "errok", "errretryok", "big", "hold")
reverse[1].surface = "signing"

local descriptor = {
  apiVersion = "ext.io.pc/v1",
  identity = { id = "ext/frames", revision = "fixture-1" },
  contracts = { { name = "ext.frames", version = "v1", operations = operations } },
  reverse = { { name = "host.svc", version = "v1", operations = reverse } },
}

return plugin.Guest(descriptor, handler, { redact_errors = true })

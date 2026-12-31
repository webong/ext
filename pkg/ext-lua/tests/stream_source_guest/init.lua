-- A guest with event streams, as a lua-source tree and, run by tests/stream_guest.lua, as a process:
-- a stream writes the numbers from 1 to count, then echoes its input until it is stopped, and then
-- writes "bye".
local plugin = require("ext_io.guest")

local streams = plugin.EventStreams(function(parameters)
  if type(parameters) == "table" and parameters.spin then
    return function() while true do end end -- never lets the host in
  end
  local count = type(parameters) == "table" and parameters.count
  if type(count) ~= "number" then error(plugin.remote_error("invalid", "count is a number"), 0) end
  return function(stream)
    for i = 1, count do stream:write(i) end
    while true do
      local value, why = stream:input()
      if why == "stopped" then break end
      if why then return end
      stream:write(value)
    end
    stream:write("bye")
  end
end, { capacity = 4, max_items = 50, lifetime = "process" })

return plugin.Guest({
  apiVersion = "ext.io.pc/v1",
  identity = { id = "example/streams", revision = "r1" },
  contracts = { { name = "ext.stream", version = "v2",
    operations = { { name = "open" }, { name = "read" }, { name = "send" }, { name = "stop" }, { name = "close" } } } },
}, plugin.capability.Router():event_streams(streams))

-- A module of the tree, loaded by the guest's require.
local plugin = require("ext_io.guest")

return function(contract, operation, payload)
  if operation == "wait" then
    -- Runs until the host's deadline stops it.
    while true do end
  end
  if operation == "private-error" then error("secret diagnostic") end
  if operation == "public-error" then error(plugin.remote_error("busy", "try later", 10)) end
  return payload
end

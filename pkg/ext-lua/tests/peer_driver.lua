-- JSON-line bridge for the shared native peer cases. The controller owns policy.
local root = (arg[0]:match("^(.*[/\\])") or "") .. "../"
package.path = root .. "?.lua;" .. root .. "?/init.lua;" .. package.path

local host = require("ext_io.host")
local json = require("ext_io.json")
local engine = host.Engine(assert(os.getenv("EXT_PLUGIN_LIBRARY")))
local handles = {}

local function dispatch(command)
  local method, name, input = command.method, command.name, command.input or {}
  if method == "open" then
    if handles[name] then return "exists" end
    handles[name] = engine:peer(input)
    return "ok"
  end
  local peer = handles[name]
  if not peer then return "not_found" end
  if method == "start" or method == "answer" then
    return "ok", peer[method](peer, input)
  elseif method == "status" or method == "stop" then
    return "ok", peer[method](peer)
  elseif method == "events" then
    return "ok", peer:events(input.timeout_ms, input.max)
  elseif method == "close" then
    peer:close()
    handles[name] = nil
    return "ok"
  end
  return "invalid"
end

for line in io.lines() do
  local ok, status, result = pcall(dispatch, json.decode(line))
  local reply
  if ok then
    reply = { status = status, result = result == nil and json.null or result }
  elseif host.is_host_error(status) then
    reply = { status = status.status, diagnostic = tostring(status) }
  else
    error(status, 0)
  end
  io.write(json.encode(reply), "\n")
  io.flush()
end

for _, peer in pairs(handles) do peer:close() end

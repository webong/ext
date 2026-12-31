--- Event streams through ext_io.host, from a Lua guest as a process (tests/stream_guest.lua) and as a
--- lua-source tree (tests/stream_source_guest). It has the needs of test_frames_host;
--- scripts/host-cases.sh runs it.
local t = require("support")
local json = require("ext_io.json")

local REQUIRED = os.getenv("EXT_HOST_REQUIRED") == "1"
local WINDOWS = package.config:sub(1, 1) == "\\"

local cases = {}
local function case(name, fn) cases[#cases + 1] = { name, fn } end

local missing
if not pcall(require, "ext_io.host.core") then
  missing = "ext_io.host.core is not on package.cpath (scripts/ext-lua-host.sh builds it)"
elseif (os.getenv("EXT_HOST_LIBRARY") or "") == "" then
  missing = "set EXT_HOST_LIBRARY, or run scripts/host-cases.sh"
end
if missing then
  if REQUIRED then
    case("the host is available", function() error(missing) end)
  else
    print("skip test_stream_host: " .. missing)
  end
  return cases
end

local host = require("ext_io.host")
local engine = host.Engine()

local function absolute(path)
  if path:match("^/") or path:match("^%a:[/\\]") then return path end
  local p = assert(io.popen(WINDOWS and "cd" or "pwd"))
  local cwd = p:read("*l")
  p:close()
  return cwd .. (WINDOWS and "\\" or "/") .. path
end

-- The running interpreter as an absolute path: the engine starts no program by a relative name.
local function interpreter()
  local exe = t.interpreter()
  if exe:find("[/\\]") then return absolute(exe) end
  local p = assert(io.popen((WINDOWS and "where " or "command -v ") .. exe))
  local found = p:read("*l")
  p:close()
  return found
end

local TREE = absolute(t.ROOT .. "/tests/stream_source_guest")
local DESCRIPTOR = {
  apiVersion = "ext.io.pc/v1",
  identity = { id = "example/streams", revision = "r1" },
  contracts = { { name = "ext.stream", version = "v2",
    operations = { { name = "open" }, { name = "read" }, { name = "send" }, { name = "stop" }, { name = "close" } } } },
}
local ALLOW = { verify = function() return true end, authorize = function() return true end }

local KINDS = {
  process = function()
    return engine:process(DESCRIPTOR, interpreter(), { arguments = { absolute(t.ROOT .. "/tests/stream_guest.lua") },
      verify = ALLOW.verify, authorize = ALLOW.authorize })
  end,
  source = function() return engine:source(DESCRIPTOR, TREE, engine:directory_digest(TREE), ALLOW) end,
}

local function each(name, fn)
  for _, kind in ipairs({ "process", "source" }) do
    case(name .. " (" .. kind .. ")", function()
      local h = KINDS[kind]()
      h:start(10)
      local ok, err = xpcall(function() fn(h) end, debug.traceback)
      h:destroy()
      if not ok then error(err, 0) end
    end)
  end
end

local function refused(status, f)
  local err = t.raises(f, status)
  if not host.is_host_error(err) then error("not a HostError: " .. tostring(err), 2) end
  t.eq(err.status, status)
end

local function said(code, f)
  local err = t.raises(f, code)
  if not host.is_remote_error(err) then error("not a remote_error: " .. tostring(err), 2) end
  t.eq(err.code, code)
end

each("a stream", function(h)
  local stream = h:open_stream({ count = 500 })
  local n = 0
  while n < 500 do
    local batch = stream:read(10)
    t.ok(#batch.items > 0, "a read came back empty")
    for _, item in ipairs(batch.items) do
      n = n + 1
      t.eq({ item.seq, item.value }, { n, n })
    end
    stream:ack(n)
  end
  local idle = stream:read(0.2)
  t.eq({ #idle.items, idle.state }, { 0, "running" })
  stream:send({ hello = 1 })
  t.eq(stream:read(10).items, { { seq = 501, value = { hello = 1 } } })
  -- Leave it, and read on from the item before.
  local at = stream:position()
  t.eq({ at.lifetime, at.after, at.input }, { "process", 501, 1 })
  stream:detach()
  refused("closed", function() stream:read() end)
  local again = h:resume_stream(at.id, { after = 500, input = at.input })
  t.eq(again:read(10).items, { { seq = 501, value = { hello = 1 } } })
  again:send("more")
  t.eq(again:read(10).items, { { seq = 502, value = "more" } })
  again:stop()
  local rest = {}
  for seq, value in again:each() do rest[#rest + 1] = { seq, value } end
  t.eq(rest, { { 503, "bye" } })
  t.eq(again:read().state, "stopped")
  refused("sequence", function() again:send("late") end)
  again:close()
  refused("not_found", function() h:resume_stream(at.id, { after = 500, input = at.input }):read(10) end)
  t.eq(h:state(), "ready")
end)

each("refusals", function(h)
  said("invalid", function() h:open_stream({ count = "many" }) end)
  local streams = {}
  for i = 1, 4 do streams[i] = h:open_stream({ count = 0 }) end
  said("busy", function() h:open_stream({ count = 0 }) end)
  for i = 1, 4 do streams[i]:close() end
  local id = h:open_stream({ count = 1 }):position().id
  collectgarbage()
  collectgarbage()
  local last = h:resume_stream(id)
  t.eq(last:read(10).items, { { seq = 1, value = 1 } })
  last:close()
  local left = h:open_stream({ count = 0 })
  h:close()
  refused("closed", function() left:read() end)
  h:destroy()
  refused("closed", function() left:stop() end)
  left:detach()
end)

-- Work runs in a coroutine, which the call's deadline reaches too.
each("work that never lets the host in", function(h)
  local stream = h:open_stream({ spin = true }, { call_timeout = 2 })
  refused("timeout", function() stream:read() end)
  t.ok(h:state() ~= "ready")
  refused("closed", function() stream:read() end)
end)

return cases

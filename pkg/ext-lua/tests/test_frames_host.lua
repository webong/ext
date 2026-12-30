--- Progress events and reverse calls through ext_io.host, on the frames conformance guest
--- (lib/pledge/testdata/v1/frames-descriptor.json) twice: as a process (tests/frames_guest.lua)
--- and as a lua-source guest (tests/frames_source_guest). The cases are those of the Go frames
--- suite (pkg/ext-go/engine/plugin/plugintest/frames.go) that a guest which reads inline answers.
---
--- It needs ext_io.host.core on package.cpath (scripts/ext-lua-host.sh builds it) and the engine's
--- shared library (EXT_HOST_LIBRARY). Without them these tests are skipped, or fail when
--- EXT_HOST_REQUIRED=1. scripts/host-cases.sh builds everything and runs them.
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
    print("skip test_frames_host: " .. missing)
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

local CONTRACT = { name = "ext.frames", version = "v1" }
local DESCRIPTOR = t.fixture("frames-descriptor.json")
local TREE = absolute(t.ROOT .. "/tests/frames_source_guest")
local PROCESS = absolute(t.ROOT .. "/tests/frames_guest.lua")

-- The host side of host.svc v1, as the Go suite serves it.
local function services()
  local s = { authorized = {}, handled = {} }
  function s.authorize(call)
    s.authorized[#s.authorized + 1] = call.request
    return call.request.operation ~= "secret"
  end
  function s.handle(call)
    s.handled[#s.handled + 1] = call.request
    local op = call.request.operation
    if op == "sign" then return "signed" end
    if op == "empty" then return nil end
    if op == "errok" then error(host.remote_error("policy", "refused for you", 5), 0) end
    if op == "errretryok" then error(host.remote_error("policy", "x", 31536000000), 0) end
    if op == "big" then return string.rep("0123456789", 7) end
    error("boom")
  end
  return s
end

local function events_of(list)
  return { progress = function(event) list[#list + 1] = event end }
end

local function suite(kind, make)
  local function open(serve)
    local h = make()
    local s = services()
    if serve ~= false then h:serve(s.authorize, s.handle, { timeout = 5, max_payload_bytes = 64 }) end
    h:start(5)
    return h, s
  end

  local function with(serve, fn)
    local h, s = open(serve)
    local ok, err = pcall(fn, h, s)
    h:destroy()
    if not ok then error(err, 0) end
  end

  local function run(h, op, payload, opts)
    return h:call(CONTRACT, op, payload, 5, opts)
  end

  local function each(name, fn) case(kind .. ": " .. name, function() with(true, fn) end) end

  each("progress events arrive in order", function(h)
    local events = {}
    t.eq(run(h, "stream", nil, events_of(events)), { done = true })
    t.eq(events, {
      { kind = "progress", completed = 1, total = 3 },
      { kind = "log", stream = "out", text = "hello" },
      { kind = "log", stream = "err", text = "oops" },
    })
    -- A call that asks for no events gets the same result.
    t.eq(run(h, "stream"), { done = true })
    t.eq(h:state(), "ready")
  end)

  each("a progress flood is limited and counted", function(h)
    local events = {}
    local opts = events_of(events)
    opts.events_per_second = 5
    local out = run(h, "flood", { count = 300 }, opts)
    local delivered, reported = 0, 0
    for _, e in ipairs(events) do
      if e.text ~= nil then delivered = delivered + 1 end
      reported = reported + (e.dropped or 0)
    end
    t.ok(delivered >= 10 and delivered <= 60, "delivered " .. delivered)
    t.eq(delivered + out.dropped, 300)
    t.eq(reported, out.dropped)
  end)

  each("progress limits reach the guest", function(h)
    for _, c in ipairs({
      { {}, { declared = true, events = 50, bytes = 65536 } },
      { { events_per_second = 7, bytes_per_second = 900 }, { declared = true, events = 7, bytes = 900 } },
      { { events_per_second = 7 }, { declared = true, events = 7, bytes = 65536 } },
    }) do
      local opts = c[1]
      opts.progress = function() end
      t.eq(run(h, "limits", nil, opts), c[2])
    end
  end)

  each("an operation that declares no progress", function(h)
    local events = {}
    t.eq(run(h, "plain", nil, events_of(events)), { unsupported = true, limits = false })
    t.eq(events, {})
  end)

  each("progress text is split on characters", function(h)
    local long = string.rep("a", 2047) .. "\226\130\172" .. string.rep("b", 10) .. string.rep("\195\169", 2000)
    local events = {}
    local out = run(h, "split", { text = long }, events_of(events))
    t.ok(#events >= 3, "events " .. #events)
    local pieces = {}
    for i, e in ipairs(events) do
      t.ok(#e.text <= 2048 and e.stream == "out", "piece " .. i)
      pieces[i] = e.text
    end
    t.eq(table.concat(pieces), long)
    t.eq(out.pieces, #events)
  end)

  each("a progress callback that raises is raised after the call", function(h)
    local err = t.raises(function()
      run(h, "stream", nil, { progress = function() error("no thanks", 0) end })
    end)
    t.ok(tostring(err):find("no thanks", 1, true), tostring(err))
    t.eq(h:state(), "ready")
    t.eq(run(h, "stream"), { done = true })
  end)

  each("reverse answers", function(h)
    for _, c in ipairs({
      { "sign", { n = 1 }, { result = "signed" } },
      { "empty", nil, { result = json.null } },
      { "secret", nil, { error = { code = "denied", message = "reverse call refused" } } },
      { "fail", nil, { error = { code = "operation_failed", message = "host service failed" } } },
      { "errok", nil, { error = { code = "policy", message = "refused for you", retry = 5 } } },
      { "errretryok", nil, { error = { code = "policy", message = "x", retry = 31536000000 } } },
      { "big", nil, { error = { code = "too_large", message = "reverse call refused" } } },
    }) do
      t.eq(run(h, "call", { op = c[1], payload = c[2] }), c[3], c[1])
    end
    t.eq(h:state(), "ready")
  end)

  each("a reverse request as the host saw it", function(h, s)
    run(h, "call", { op = "sign", payload = { n = 1 } })
    local r = s.handled[#s.handled]
    t.eq({ r.contract, r.operation, r.surface, r.payload },
      { { name = "host.svc", version = "v1" }, "sign", "signing", { n = 1 } })
    t.ok(r.parent ~= nil and r.parent ~= "", "parent")
    t.ok(r.deadline ~= nil and r.deadline ~= "", "deadline")
  end)

  each("an undeclared reverse call is refused by the guest", function(h, s)
    t.eq(run(h, "call", { op = "nothere" }).error.code, "reverse_undeclared")
    t.eq(#s.authorized, 0)
  end)

  each("reverse calls in sequence", function(h)
    t.eq(run(h, "twice"), { first = "signed", second = "signed" })
  end)

  case(kind .. ": reverse calls without services are unavailable", function()
    with(false, function(h)
      t.eq(run(h, "call", { op = "sign" }).error.code, "reverse_unavailable")
    end)
  end)

  each("progress and reverse calls in one session", function(h)
    local events = {}
    t.eq(run(h, "stream", nil, events_of(events)), { done = true })
    t.eq(run(h, "call", { op = "sign" }), { result = "signed" })
    t.eq(#events, 3)
  end)
end

suite("process", function()
  return engine:process(DESCRIPTOR, interpreter(), { arguments = { PROCESS } })
end)

suite("source", function()
  return engine:source(DESCRIPTOR, TREE, engine:directory_digest(TREE))
end)

return cases

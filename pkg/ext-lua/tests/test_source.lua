--- lua-source guests (docs/adr-source-guests.md): Engine:source runs a tree of Lua source in a Lua
--- state of its own, held to the tree's digest.
---
--- It needs ext_io.host.core on package.cpath (scripts/ext-lua-host.sh builds it) and the engine's
--- shared library (EXT_HOST_LIBRARY). It runs every case of lib/pledge/testdata/v1/host-cases.json
--- on tests/source_guest, then what a source guest adds: the digest, text only, the environment
--- and its grants, and the deadline hook. Without them these tests are skipped, or fail when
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
    print("skip test_source: " .. missing)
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

local TREE = absolute(t.ROOT .. "/tests/source_guest")
local DIGEST = engine:directory_digest(TREE)

local spec = t.fixture("host-cases.json")
local descriptor = t.fixture(spec.descriptor)
local contract = spec.contract

local function quote(path) return '"' .. path .. '"' end

local function mkdir(path)
  if WINDOWS then
    local name = quote(path:gsub("/", "\\"))
    assert(os.execute("if not exist " .. name .. " mkdir " .. name)) -- mkdir fails when it is there already
  else
    assert(os.execute("mkdir -p " .. quote(path)))
  end
end

-- A tree of the given files ({["a/b.lua"] = text}) in a new directory.
local function tree(files)
  local root = os.tmpname()
  os.remove(root)
  if WINDOWS and not root:match("^%a:") then -- the older C runtime names it from the root of the drive
    root = os.getenv("TEMP") .. "\\" .. root:gsub("[^%w]", "")
  end
  mkdir(root)
  for path, text in pairs(files) do
    local dir = path:match("^(.*)/[^/]*$")
    if dir then mkdir(root .. "/" .. dir) end
    t.write_file(root .. "/" .. path, text)
  end
  return root
end

local function remove_tree(root)
  if WINDOWS then
    os.execute("rmdir /s /q " .. quote(root:gsub("/", "\\")))
  else
    os.execute("rm -rf " .. quote(root))
  end
end

local function expect_host_error(f, status, what)
  local ok, err = pcall(f)
  if ok then error((what or "call") .. " succeeded, want " .. tostring(status), 2) end
  if not host.is_host_error(err) then error((what or "call") .. ": " .. t.show(err) .. ", want " .. tostring(status), 2) end
  if status then t.eq(err.status, status, what) end
  return err
end

-- A guest for the shared descriptor whose echo answers probe(payload).
local function probe_guest(body)
  return [[
local plugin = require("ext_io.guest")
local descriptor = {
  apiVersion = "ext.io.pc/v1",
  identity = { id = "ext/conformance", revision = "fixture-1" },
  contracts = { { name = "ext.conformance", version = "v1", operations = {
    { name = "echo" }, { name = "wait" }, { name = "private-error" }, { name = "public-error" } } } },
}
local function probe(payload)
]] .. body .. [[

end
return plugin.Guest(descriptor, function(contract, operation, payload)
  return probe(payload)
end)
]]
end

-- Runs fn(h) on a started host for the tree of files, with opts, and removes the tree.
local function with_tree(files, opts, fn)
  local root = tree(files)
  local ok, err = pcall(function()
    local h = engine:source(descriptor, root, engine:directory_digest(root), opts)
    local done, e = pcall(fn, h)
    h:destroy()
    if not done then error(e, 0) end
  end)
  remove_tree(root)
  if not ok then error(err, 0) end
end

local function start(files, opts)
  local status
  with_tree(files, opts, function(h)
    local ok, err = pcall(h.start, h, 5)
    if ok then status = "ok"
    elseif host.is_host_error(err) then status = err.status
    else error(err, 0) end
  end)
  return status
end

local function echo(h, payload, timeout)
  return h:call(contract, "echo", payload or {}, timeout)
end

-- Every shared host case, on the source guest.
local function run_call(h, i, step)
  local where = string.format("step %d (%s)", i, step.call)
  local payload = step.payload
  if payload == json.null then payload = nil end
  local ok, value = pcall(h.call, h, contract, step.call, payload, (step.timeoutMs or 3000) / 1000)
  local outcome = "result"
  if not ok then
    if host.is_remote_error(value) then
      outcome = "error"
    elseif host.is_host_error(value) then
      outcome, value = "status", value.status
    else
      error(where .. ": " .. tostring(value))
    end
  end
  if step.fails then
    t.ok(outcome ~= "result", where .. " succeeded with " .. t.show(value))
  elseif step.result ~= nil then
    t.eq(outcome, "result", where .. ": " .. t.show(value))
    t.eq(value, step.result, where)
  elseif step.error ~= nil then
    t.eq(outcome, "error", where .. ": " .. t.show(value))
    t.eq(value.code, step.error.code, where)
    t.eq(value.message, step.error.message, where)
    t.eq(value.retry_after_ms or 0, step.error.retryAfterMilliseconds or 0, where)
  else
    t.eq(outcome, "status", where .. ": " .. t.show(value))
    local allowed = step.status
    if type(allowed) == "string" then allowed = { allowed } end
    local found = false
    for _, s in ipairs(allowed) do found = found or s == value end
    t.ok(found, where .. ": status " .. tostring(value) .. ", want " .. t.show(step.status))
  end
end

for _, c in ipairs(spec.cases) do
  case("host case source/" .. c.name, function()
    local d = t.copy(descriptor)
    if c.revision then d.identity.revision = c.revision end
    local h = engine:source(d, TREE, DIGEST, {
      verify = c.verify == "deny" and function() return false end or nil,
      authorize = c.authorize == "deny" and function() return false end or nil,
    })
    local ok, err = pcall(function()
      local got = "ok"
      local started, e = pcall(h.start, h, 5)
      if not started then
        if not host.is_host_error(e) then error(e, 0) end
        got = e.status
      end
      t.eq(got, c.start or "ok", "start")
      if got ~= "ok" then return end
      for i, step in ipairs(c.steps or {}) do
        if step.close then
          h:close()
        elseif step.state then
          t.eq(h:state(), step.state, "step " .. i)
        else
          run_call(h, i, step)
        end
      end
    end)
    h:destroy()
    if not ok then error(err, 0) end
  end)
end

case("the digest is the engine's directory digest, in hex", function()
  t.ok(DIGEST:match("^%x+$") and #DIGEST == 64 and DIGEST:lower() == DIGEST, DIGEST)
  t.eq(engine:directory_digest(TREE), DIGEST)
end)

case("a tree that is not its digest does not start", function()
  local other = (DIGEST:sub(1, 1) == "0" and "1" or "0") .. DIGEST:sub(2)
  local h = engine:source(descriptor, TREE, other)
  expect_host_error(function() h:start(5) end, "mismatch")
  h:destroy()
end)

case("the tree is read when the host starts, after verify", function()
  local root = tree({ ["init.lua"] = probe_guest("return { n = 1 }") })
  local digest = engine:directory_digest(root)
  local h = engine:source(descriptor, root, digest)
  t.write_file(root .. "/init.lua", probe_guest("return { n = 2 }"))
  expect_host_error(function() h:start(5) end, "mismatch")
  h:destroy()
  remove_tree(root)
end)

case("the arguments are checked", function()
  t.raises(function() engine:source(descriptor, "relative/tree", DIGEST) end, "a relative tree")
  t.raises(function() engine:source(descriptor, TREE, "abc") end, "a short digest")
  t.raises(function() engine:source(descriptor, TREE, DIGEST:upper()) end, "an uppercase digest")
  t.raises(function() engine:source(descriptor, TREE, DIGEST, { grant = { "ffi" } }) end, "an unknown grant")
end)

case("bytecode is refused", function()
  local dump = string.dump(function() return 1 end)
  t.eq(start({ ["init.lua"] = dump }), "invalid")
end)

case("a tree without an init.lua that returns a Guest does not start", function()
  t.eq(start({ ["main.lua"] = "return 1" }), "invalid")
  t.eq(start({ ["init.lua"] = "return {}" }), "invalid")
  t.eq(start({ ["init.lua"] = "error('broken')" }), "invalid")
  t.eq(start({ ["init.lua"] = "this is not Lua" }), "invalid")
end)

case("the tree is bounded", function()
  local files = { ["init.lua"] = probe_guest("return {}"), ["data.lua"] = string.rep("-", 4096) }
  t.eq(start(files, { max_source_bytes = 4096 }), "invalid")
  t.eq(start(files, { max_source_files = 1 }), "invalid")
  t.eq(start(files), "ok")
end)

if not WINDOWS then
  case("links in the tree are refused", function()
    local root = tree({ ["init.lua"] = probe_guest("return {}") })
    assert(os.execute("ln -s init.lua " .. quote(root .. "/link.lua")))
    local h = engine:source(descriptor, root, DIGEST)
    expect_host_error(function() h:start(5) end, "invalid")
    h:destroy()
    remove_tree(root)
  end)
end

case("the environment holds only what reaches nothing outside the state", function()
  with_tree({ ["init.lua"] = probe_guest([[
  local names = { "io", "os", "debug", "package", "load", "loadstring", "loadfile", "dofile", "print",
    "collectgarbage", "jit", "ffi", "module", "newproxy", "setfenv", "getfenv" }
  local seen = {}
  for _, name in ipairs(names) do
    if _G[name] ~= nil then seen[#seen + 1] = name end
  end
  local ffi_ok = pcall(require, "ffi")
  local os_ok = pcall(require, "os")
  local outside_ok = pcall(require, "ext_io.host")
  return { present = seen, ffi = ffi_ok, os = os_ok, outside = outside_ok,
    string = type(string.format), math = type(math.floor), table = type(table.concat),
    coroutine = type(coroutine.wrap) }
]]) }, nil, function(h)
    h:start(5)
    local got = echo(h)
    t.eq(#got.present, 0, "present: " .. table.concat(got.present, ", "))
    t.eq(got.ffi, false, "require ffi")
    t.eq(got.os, false, "require os")
    t.eq(got.outside, false, "require ext_io.host")
    t.eq(got.string, "function")
    t.eq(got.math, "function")
    t.eq(got.table, "function")
    t.eq(got.coroutine, "function")
  end)
end)

case("a grant adds what it names", function()
  with_tree({ ["init.lua"] = probe_guest("return { os = type(os), clock = type(os.clock), io = type(io) }") },
    { grant = { "os" } }, function(h)
      h:start(5)
      t.eq(echo(h), { os = "table", clock = "function", io = "nil" })
    end)
end)

case("modules come from the tree, each once", function()
  with_tree({
    ["init.lua"] = probe_guest([[
  local a = require("lib.counter")
  local b = require("lib.counter")
  a.n = a.n + 1
  return { n = b.n, same = a == b, nested = require("lib").name }
]]),
    ["lib/counter.lua"] = "return { n = 0 }",
    ["lib/init.lua"] = "return { name = 'lib' }",
  }, nil, function(h)
    h:start(5)
    t.eq(echo(h), { n = 1, same = true, nested = "lib" })
    t.eq(echo(h), { n = 2, same = true, nested = "lib" })
  end)
end)

case("a module that requires itself fails", function()
  with_tree({
    ["init.lua"] = probe_guest([[
  local ok, err = pcall(require, "loop")
  return { ok = ok, err = tostring(err):match("requires itself") ~= nil }
]]),
    ["loop.lua"] = "return require('loop')",
  }, nil, function(h)
    h:start(5)
    t.eq(echo(h), { ok = false, err = true })
  end)
end)

case("a module of the tree is loaded as text", function()
  with_tree({
    ["init.lua"] = probe_guest([[
  local ok = pcall(require, "compiled")
  return { ok = ok }
]]),
    ["compiled.lua"] = string.dump(function() return 1 end),
  }, nil, function(h)
    h:start(5)
    t.eq(echo(h), { ok = false })
  end)
end)

case("the deadline stops a guest that catches its own errors", function()
  with_tree({ ["init.lua"] = probe_guest([[
  if payload.spin then
    while true do pcall(function() while true do end end) end
  end
  return { ok = true }
]]) }, nil, function(h)
    h:start(5)
    t.eq(echo(h), { ok = true })
    local started = os.clock()
    expect_host_error(function() echo(h, { spin = true }, 0.2) end, "timeout")
    t.ok(os.clock() - started < 2, "the hook stopped the call")
    -- The stopped state takes no further calls.
    local err = expect_host_error(function() echo(h) end)
    t.ok(err.status ~= "ok", err.status)
  end)
end)

case("the deadline stops a hot loop", function()
  -- Loops LuaJIT would compile to traces, which run no hooks: the guest's state runs interpreted.
  with_tree({ ["init.lua"] = probe_guest([[
  local s = 0
  if payload.numeric then
    for i = 1, 1e15 do s = s + i end
  end
  while true do s = s + 1 end
]]) }, nil, function(h)
    h:start(5)
    expect_host_error(function() echo(h, {}, 0.2) end, "timeout")
  end)
  with_tree({ ["init.lua"] = probe_guest("local s = 0 for i = 1, 1e15 do s = s + i end return { s = s }") },
    nil, function(h)
      h:start(5)
      expect_host_error(function() echo(h, {}, 0.2) end, "timeout")
    end)
end)

case("the deadline stops a guest inside a coroutine", function()
  with_tree({ ["init.lua"] = probe_guest([[
  local co = coroutine.wrap(function() while true do end end)
  co()
]]) }, nil, function(h)
    h:start(5)
    expect_host_error(function() echo(h, {}, 0.2) end, "timeout")
  end)
end)

case("the deadline stops a guest that spins while it starts", function()
  t.eq(start({ ["init.lua"] = "while true do end" }), "timeout")
end)

case("each guest has a state of its own", function()
  local files = { ["init.lua"] = probe_guest([[
  shared = (shared or 0) + 1
  return { n = shared }
]]) }
  local root = tree(files)
  local digest = engine:directory_digest(root)
  local a = engine:source(descriptor, root, digest)
  local b = engine:source(descriptor, root, digest)
  a:start(5)
  b:start(5)
  t.eq(echo(a), { n = 1 })
  t.eq(echo(a), { n = 2 })
  t.eq(echo(b), { n = 1 })
  a:destroy()
  b:destroy()
  remove_tree(root)
end)

return cases

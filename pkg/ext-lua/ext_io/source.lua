--- The inside of a lua-source guest (docs/adr-source-guests.md).
---
--- ext_io.host.core runs this module in the guest's own Lua state, never the host's, after it has
--- read the package's tree into memory and held it to the artifact's digest. It builds the guest's
--- environment, evaluates the tree's init.lua there as text, and answers the engine's connect and
--- invoke with the Guest that init.lua returns. A guest is written against ext_io.guest, as a
--- JSON-line guest is; it returns its Guest instead of serving it:
---
---     local plugin = require("ext_io.guest")
---     return plugin.Guest(descriptor, function(contract, operation, payload) return payload end)
---
--- The environment holds only what the host grants. By default that is the base functions that
--- reach nothing outside the state, copies of string, table, math, coroutine and (where the Lua
--- has it) utf8, and a require that loads the guest SDK (ext_io.guest, ext_io.guest.*, ext_io.json)
--- and the tree's own modules, never a file outside the tree or a C module. io, os, debug,
--- package, load, loadstring, loadfile, dofile, print, collectgarbage and the standard require are
--- left out unless the host grants them by name.
---
--- A call reports progress and calls its host as it would over standard input and output: each
--- call's link hands its progress frames and reverse requests to the engine through the C module,
--- which checks them as it checks a process's, and a reverse call's hooks run in the host's state
--- on this thread, inside the call.
local core = require("ext_io.guest.core")
local frames = require("ext_io.guest.frames")
local sdk = require("ext_io.guest")

local source = {}

--- The entry file at the root of the tree.
source.ENTRY = "init.lua"

local BASE = {
  "assert", "error", "ipairs", "next", "pairs", "pcall", "rawequal", "rawget", "rawlen", "rawset",
  "select", "setmetatable", "getmetatable", "tonumber", "tostring", "type", "xpcall", "unpack",
  "_VERSION",
}
local LIBRARIES = { "string", "table", "math", "coroutine", "utf8" }

--- What a host may grant by name, beyond the default environment.
source.GRANTABLE = {
  io = true, os = true, debug = true, package = true, require = true, load = true,
  loadstring = true, loadfile = true, dofile = true, print = true, collectgarbage = true,
}

-- The link of one call: its frames go to the engine (engine.progress and engine.reverse, from the
-- C module), not to a stream.
local EngineLink = setmetatable({}, { __index = frames.Link })
EngineLink.__index = EngineLink

local function engine_link(engine)
  local self = frames.Link.new(nil, nil)
  self.engine = engine
  return setmetatable(self, EngineLink)
end

function EngineLink:write(frame)
  local ok, status = self.engine.progress(frame)
  if ok then return end
  if status == "protocol" then self:violated() end
  error("the engine refused the frame: " .. tostring(status), 0)
end

function EngineLink:round_trip(data)
  local answer, status = self.engine.reverse(data)
  if answer ~= nil then return answer end
  if status == "protocol" then error(self:violated(), 0) end
  return nil
end

local function copy(t)
  local out = {}
  for k, v in pairs(t) do out[k] = v end
  return out
end

-- The SDK modules a guest may require without a grant.
local function sdk_module(name)
  return name == "ext_io.guest" or name == "ext_io.json" or name:match("^ext_io%.guest%.[%w_]+$") ~= nil
end

--- Builds the guest's environment and evaluates its entry file. files maps slash paths below
--- the tree to their bytes; grants is a list of names from source.GRANTABLE; load_text(text,
--- chunkname, env) is the C module's text-only loader; engine holds the C module's progress and
--- reverse, which take a call's frames. Returns the runner the C module calls.
function source.start(files, grants, load_text, engine)
  local env = {}
  for _, name in ipairs(BASE) do env[name] = rawget(_G, name) end
  if env.unpack == nil then env.unpack = table.unpack end
  for _, name in ipairs(LIBRARIES) do
    local lib = rawget(_G, name)
    if type(lib) == "table" then env[name] = copy(lib) end
  end
  env._G = env

  local granted = {}
  for _, name in ipairs(grants or {}) do
    if not source.GRANTABLE[name] then error("cannot grant " .. tostring(name) .. " to a lua-source guest", 0) end
    granted[name] = true
    env[name] = rawget(_G, name)
  end

  if not granted.require then
    -- Modules of the tree, each loaded once, as text, in the guest's environment.
    local loaded, loading = {}, {}
    env.require = function(name)
      if type(name) ~= "string" then error("module name must be a string", 2) end
      if sdk_module(name) then return require(name) end
      if loaded[name] ~= nil then return loaded[name] end
      if loading[name] then error("module " .. name .. " requires itself", 2) end
      local base = name:gsub("%.", "/")
      local path = base .. ".lua"
      local text = files[path]
      if text == nil then
        path = base .. "/init.lua"
        text = files[path]
      end
      if text == nil then error("module " .. name .. " is not in the guest's tree", 2) end
      loading[name] = true
      local chunk = load_text(text, "@" .. path, env)
      local value = chunk(name)
      loading[name] = nil
      if value == nil then value = true end
      loaded[name] = value
      return value
    end
  end

  local text = files[source.ENTRY]
  if text == nil then error("the tree has no " .. source.ENTRY .. " at its root", 0) end
  local g = load_text(text, "@" .. source.ENTRY, env)()
  if getmetatable(g) ~= sdk.Guest then
    error(source.ENTRY .. " must return an ext_io.guest Guest", 0)
  end

  local runner = {}

  --- The descriptor, as JSON: connect's answer.
  function runner.handshake()
    return core.encode_frame(g:handshake())
  end

  --- One request envelope in, one response envelope out, as serve answers it; false and a message
  --- for an envelope serve would end the stream on.
  function runner.invoke(raw)
    local ok, request = pcall(core.decode_frame, raw)
    if not ok then return false, tostring(request.message or request) end
    local response
    local link = engine and engine_link(engine) or nil
    ok, response = pcall(g.invoke, g, request, link)
    if not ok then return false, tostring(type(response) == "table" and response.message or response) end
    if link ~= nil and link.failure ~= nil then
      return false, "the engine refused a frame" -- the session ends, as serve would end it
    end
    local frame = core.encode_frame(response)
    if #frame > core.MAX_FRAME_BYTES then
      frame = core.encode_frame(core.ordered(
        "apiVersion", core.API_VERSION,
        "id", response.id,
        "error", core.ordered("code", "response_too_large", "message", "response exceeds the frame limit")
      ))
    end
    return true, frame
  end

  return runner
end

return source

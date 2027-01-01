--- The engine's C libraries (ext_ledger, ext_agenda and any that follows) through the one interface
--- they all have: a library opens objects, runs operations with JSON in and out, and describes itself.
---
---     local engine = require("ext_io.engine")
---
---     local ledger = engine.Library("ext_ledger")  -- EXT_LEDGER_LIBRARY, or libext_ledger on the loader path
---     local store = ledger:open("store", { backend = "file", path = "/var/lib/app/graph" })
---     store:call("register", { schema = { namespace = "app.jobs", version = "1" } })
---     store:close()                                -- or let it go out of scope: local store <close> = ...
---
--- What a library can do, and what each operation takes and returns, is Library.description (its
--- interface.json); nothing here knows one library from another. Values are ext_io.json's: an empty
--- table is an object, json.array() an empty array and json.null a null. It needs the C module
--- ext_io.engine.core, which loads the library at run time. To run addons use ext_io.host, which
--- serves their callbacks as well.
local core = require("ext_io.engine.core")
local json = require("ext_io.json")

local engine = {}

--- A library refused or failed: its code by name (status: "invalid", "not_found" ...) and what was
--- being done (action).
local EngineError = { __name = "ext_io.EngineError" }
EngineError.__index = EngineError
EngineError.__tostring = function(e) return e.action .. ": " .. e.status end
engine.EngineError = EngineError

function engine.is_engine_error(v) return getmetatable(v) == EngineError end

local function fail(status, action)
  error(setmetatable({ status = status, action = action }, EngineError), 0)
end

local Library, Object = {}, {}
local library_mt = { __index = Library, __name = "ext_io.engine.Library" }
local object_mt = { __index = Object, __name = "ext_io.engine.Object" }

local function default_path(name)
  if package.config:sub(1, 1) == "\\" then return name .. ".dll" end
  local uname = io.popen and io.popen("uname -s 2>/dev/null")
  local system = uname and uname:read("*l") or ""
  if uname then uname:close() end
  return "lib" .. name .. (system == "Darwin" and ".dylib" or ".so")
end

local function run(native, name, operation, input)
  local answer, status = native:call(operation, json.encode(json.object(input or {})))
  if not answer then fail(status, name .. " " .. operation) end
  return json.decode(answer)
end

--- The library of that prefix, from the shared library at path. Raises a string error when it cannot
--- be loaded, and an EngineError "unsupported" when it is another library or another version of the
--- interface. A library is never unloaded.
function engine.Library(name, path)
  if type(name) ~= "string" or not name:match("^[a-z][a-z0-9_]*$") then
    error(tostring(name) .. " is not a library's prefix", 2)
  end
  path = path or os.getenv(name:upper() .. "_LIBRARY")
  if not path or path == "" then path = default_path(name) end
  local native, abi = core.load(name, path)
  local description = run(native, name, "describe")
  if description.library ~= name or description.abi_version ~= abi then fail("unsupported", name) end
  return setmetatable({ name = name, description = description, _native = native }, library_mt)
end

--- Runs one of the library's own operations and returns its result.
function Library:call(operation, input) return run(self._native, self.name, operation, input) end

--- Opens an object of kind. An object as a value of config stands for its handle, and is kept open
--- while the new object is.
function Library:open(kind, config)
  local values, keep = json.object({ object = kind }), {}
  for member, value in pairs(config or {}) do
    if getmetatable(value) == object_mt then
      local handle, status = value._native:handle()
      if not handle then fail(status, self.name .. " " .. value.kind) end
      keep[#keep + 1], value = value, handle
    end
    values[member] = value
  end
  local native, status = self._native:open(json.encode(values))
  if not native then fail(status, self.name .. " open " .. kind) end
  return setmetatable({ library = self, kind = kind, _native = native, _keep = keep }, object_mt)
end

--- Runs one operation and returns its result. It blocks until the library answers; where the
--- operation takes timeout_ms, that bounds the wait. EngineError "closed" once the object is closed.
function Object:call(operation, input) return run(self._native, self.library.name, operation, input) end

--- Closes the object; closing it again does nothing. EngineError "busy" while another open object is
--- built on it, and then it stays open. An object nothing refers to is closed when it is collected.
function Object:close()
  local closed, status = self._native:close()
  if not closed then fail(status, self.library.name .. " close " .. self.kind) end
  self._keep = nil
end
object_mt.__close = Object.close

return engine

--- ext_io.engine on lib/ledger and lib/agenda: the cases every language's binding runs
--- (lib/<library>/testdata/binding/v1/cases.json). scripts/library-cases.sh builds both and runs it.
local t = require("support")
local json = require("ext_io.json")

local cases = {}
local function case(name, fn) cases[#cases + 1] = { name, fn } end

local missing
if not pcall(require, "ext_io.engine.core") then
  missing = "ext_io.engine.core is not on package.cpath (scripts/ext-lua-host.sh builds it)"
elseif (os.getenv("EXT_LEDGER_LIBRARY") or "") == "" or (os.getenv("EXT_AGENDA_LIBRARY") or "") == "" then
  missing = "set EXT_LEDGER_LIBRARY and EXT_AGENDA_LIBRARY, or run scripts/library-cases.sh"
end
if missing then
  if os.getenv("EXT_LIBRARY_REQUIRED") then
    case("the libraries are available", function() error(missing) end)
  else
    print("skip test_engine: " .. missing)
  end
  return cases
end

local engine = require("ext_io.engine")

local function matches(want, got)
  if json.is_array(want) and not (json.is_object(want) and next(want) == nil and getmetatable(want) ~= json.array_mt) then
    if getmetatable(got) ~= json.array_mt or #want ~= #got then return false end
    for i = 1, #want do
      if not matches(want[i], got[i]) then return false end
    end
    return true
  elseif json.is_object(want) then
    if getmetatable(got) ~= json.object_mt or (next(want) == nil and next(got) ~= nil) then return false end
    for name, value in pairs(want) do
      if got[name] == nil or not matches(value, got[name]) then return false end
    end
    return true
  end
  return want == got
end

local WINDOWS = package.config:sub(1, 1) == "\\"
local function temporary()
  local path = os.tmpname()
  if WINDOWS and not path:match("^%a:") then path = (os.getenv("TEMP") or ".") .. path end
  os.remove(path)
  return path
end

local function step(library, objects, paths, s)
  local input = {}
  for member, value in pairs(s.input or {}) do input[member] = value end
  for member, name in pairs(s.objects or {}) do input[member] = objects[name] end
  for member, name in pairs(s.paths or {}) do
    paths[name] = paths[name] or temporary()
    input[member] = paths[name]
  end
  if s.open then
    objects[s.as] = library:open(s.open, input)
  elseif s.close then
    objects[s.close]:close()
  else
    return (s.on and objects[s.on] or library):call(s.call, input)
  end
end

for _, name in ipairs({ "ext_ledger", "ext_agenda" }) do
  local path = t.ROOT .. "/../../lib/" .. name:sub(5) .. "/testdata/binding/v1/cases.json"
  local library = engine.Library(name)
  for _, c in ipairs(json.decode(t.read_file(path)).cases) do
    case(name .. ": " .. c.name, function()
      local objects, paths = {}, {}
      for _, s in ipairs(c.steps) do
        local ok, got = pcall(step, library, objects, paths, s)
        if not ok then
          if not engine.is_engine_error(got) then error(got, 0) end
          t.eq(got.status, s.code, json.encode(s))
        else
          t.eq(nil, s.code, json.encode(s))
          t.ok(s.expect == nil or matches(s.expect, got), json.encode(s) .. "\ngot " .. json.encode(got))
        end
      end
      for _, directory in pairs(paths) do
        os.execute((WINDOWS and 'rmdir /s /q "' or "rm -rf '") .. directory .. (WINDOWS and '"' or "'"))
      end
    end)
  end
end

case("an object left behind is closed with the one it is built on", function()
  local ledger = engine.Library("ext_ledger")
  for _ = 1, 3 do
    ledger:open("watch", { store = ledger:open("store", { backend = "memory" }), buffer = 8 })
  end
  collectgarbage()
  collectgarbage()
end)

case("what cannot be loaded", function()
  t.ok(type(t.raises(function() engine.Library("ext_ledger", "/does/not/exist/libext_ledger.so") end)) == "string")
  t.raises(function() engine.Library("../ext_ledger") end)
  t.raises(function() engine.Library("ext_ledger", os.getenv("EXT_AGENDA_LIBRARY")) end)
end)

return cases

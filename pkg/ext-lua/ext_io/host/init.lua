--- Host SDK for ext.io.pc/v1: runs plugins through the C engine (lib/pledge).
---
---     local host = require("ext_io.host")
---
---     local engine = host.Engine()          -- EXT_HOST_LIBRARY, or libext_pledge_host on the loader path
---     local h = engine:process(descriptor, "/opt/plugins/echo/1.0.0/echo")
---     h:start()
---     h:call({ name = "ext.echo", version = "v1" }, "echo", { value = 7 })
---     h:destroy()                           -- or let h go out of scope: local h <close> = ...
---
--- The engine does the work a host must get right: admission, the handshake check against the
--- descriptor, request and response validation, deadlines and the session's lifecycle. This
--- module only moves bytes and policy decisions across a small C module, ext_io.host.core, which
--- loads the engine's shared library (libext_pledge_host) at run time. Requiring ext_io.guest (the
--- guest) never loads either.
---
--- Guests may be JSON-line child processes (Engine:process), libraries that export the C ABI of
--- ext_pledge_guest.h (Engine:shared_library), or trees of Lua source run in a Lua state of their own
--- (Engine:source, runtime lua-source). Native code in a shared library runs inside this process
--- with its full access.
local core = require("ext_io.host.core")
local json = require("ext_io.json")
local guest_core = require("ext_io.guest.core")

local host = {
  ABI_VERSION = core.ABI_VERSION,
  STATUS_NAMES = core.STATUS_NAMES, -- 0-based: STATUS_NAMES[0] == "ok"
  remote_error = guest_core.remote_error,
  is_remote_error = guest_core.is_remote_error,
}

--- A host failure: the engine's status by name (status: "denied", "closed" ...), its number
--- (code) and what was being done (action).
local HostError = { __name = "ext_io.HostError" }
HostError.__index = HostError
HostError.__tostring = function(e)
  return "ext host: " .. (e.action ~= "" and (e.action .. ": ") or "") .. e.status
end
host.HostError = HostError

function host.is_host_error(v)
  return getmetatable(v) == HostError
end

--- The results of a pcall, with a failure the C module raised turned into a HostError, raised
--- again at level 0.
local function finish(ok, ...)
  if ok then return ... end
  local err = ...
  if type(err) == "table" and err.host_error then
    error(setmetatable({ code = err.code, status = err.status, action = err.action }, HostError), 0)
  end
  error(err, 0)
end

local function guard(f, ...)
  return finish(pcall(f, ...))
end

local function library_names()
  local sep = package.config:sub(1, 1)
  if sep == "\\" then return { "ext_pledge_host.dll" } end
  local uname = io.popen and io.popen("uname -s 2>/dev/null")
  local system = uname and uname:read("*l") or ""
  if uname then uname:close() end
  if system == "Darwin" then return { "libext_pledge_host.dylib" } end
  return { "libext_pledge_host.so" }
end

--- The C engine, loaded from path, EXT_HOST_LIBRARY, or libext_pledge_host on the loader path. Raises
--- a string error when no library loads or its ABI is not this module's.
function host.Engine(path)
  path = path or os.getenv("EXT_HOST_LIBRARY")
  if path and path ~= "" then
    return setmetatable({ _engine = core.open(path) }, host.Engine_mt)
  end
  local last
  for _, name in ipairs(library_names()) do
    local ok, engine = pcall(core.open, name)
    if ok then return setmetatable({ _engine = engine }, host.Engine_mt) end
    last = engine
  end
  error("the ext engine library was not found: set EXT_HOST_LIBRARY to libext_pledge_host, or pass its path ("
    .. tostring(last) .. ")", 2)
end

local Engine = {}
host.Engine_mt = { __index = Engine, __name = "ext_io.host.Engine" }

local Writer = {}
local Writer_mt = { __index = Writer, __name = "ext_io.host.PackageWriter" }
function Writer:close() return guard(self._writer.close, self._writer) end
Writer_mt.__close = Writer.close

--- Acquire the native EXT_HOME writer lock without waiting. Close after all mutations.
function Engine:package_writer(root)
  if type(root) ~= "string" then error("package writer root must be a string", 2) end
  return setmetatable({ _writer = guard(self._engine.package_writer, self._engine,
    json.encode({ object = "package_writer", root = root })) }, Writer_mt)
end

--- Scoped cleanup on all supported Lua versions; preserves all callback return values.
function Engine:with_package_writer(root, fn)
  if type(fn) ~= "function" then error("package writer callback must be a function", 2) end
  local writer = self:package_writer(root)
  local function pack(...) return { n = select("#", ...), ... } end
  local result = pack(pcall(fn, writer))
  writer:close()
  if not result[1] then error(result[2], 0) end
  return (table.unpack or unpack)(result, 2, result.n)
end

local Peer = {}
local Peer_mt = { __index = Peer, __name = "ext_io.host.Peer" }

--- Open a publishing, consuming, or discovery handle. Supply mode and the mode's native
--- options. The directory of live peers is the caller's: answer each peer_directory event
--- ({operation, input}) with the operation's result.
function Engine:peer(config)
  local input = { object = "peer" }
  for key, value in pairs(config) do
    if key ~= "object" then input[key] = value end
  end
  return setmetatable({ _peer = guard(self._engine.peer, self._engine, json.encode(input)) }, Peer_mt)
end

local function peer_call(self, operation, input)
  return json.decode(guard(self._peer.call, self._peer, operation, json.encode(input or json.object({}))))
end

function Peer:start(options)
  return peer_call(self, "start", options)
end

function Peer:status()
  return peer_call(self, "status")
end

--- Read events on the caller's Lua thread. Zero timeout polls without waiting.
function Peer:events(timeout_ms, max)
  return peer_call(self, "events", { timeout_ms = timeout_ms or 0, max = max or 64 })
end

--- Answer a ticket with a payload or structured error. Use json.null to
--- approve a review or renewal.
function Peer:answer(reply)
  return peer_call(self, "answer", reply)
end

--- Begin graceful shutdown. Wait for the closed state before close.
function Peer:stop()
  return peer_call(self, "stop")
end

function Peer:close()
  return guard(self._peer.close, self._peer)
end
Peer_mt.__close = Peer.close

local function encode(value)
  if type(value) == "string" then return value end
  return json.encode(value)
end

--- A policy for the C module: decide(table) -> truthy allows. The C module denies on an error.
local function policy(decide)
  if decide == nil then return nil end
  return function(data)
    return decide(json.decode(data)) and true or false
  end
end

local Host = {}
local Host_mt = { __index = Host, __name = "ext_io.host.Host" }
Host_mt.__close = function(h) h:destroy() end
host.Host_mt = Host_mt

local function wrap(raw)
  return setmetatable({ _host = raw }, Host_mt)
end

--- A host for a JSON-line guest started as executable (an absolute path, no shell). opts holds
--- arguments and environment (arrays of strings; environment entries are NAME=value added to a
--- scrubbed base of PATH), working_directory, stderr_bytes (default 4096; read with
--- Host:stderr()), and the policies verify (sees the descriptor before the child starts) and
--- authorize (each validated request). A policy returns true to allow; an error denies. Neither
--- may block or use this host.
---
--- opts.sandbox confines the guest, and everything it starts, to a grant before it runs: a table
--- { grant = {...} } with the fields of a confined launch (lib/pledge/services.md). The guest then
--- gets only the environment named here and in the grant, no PATH. Nothing runs unconfined instead: a
--- grant this machine cannot enforce raises a host error "unsupported", one that does not let the
--- guest itself run "denied", a malformed one "invalid". Host:boundary() says what confines it.
function Engine:process(descriptor, executable, opts)
  opts = opts or {}
  local sandbox = opts.sandbox ~= nil and encode(opts.sandbox) or nil
  local raw = guard(self._engine.process, self._engine, encode(descriptor), executable,
    opts.arguments, opts.environment, opts.working_directory, opts.stderr_bytes,
    policy(opts.verify), policy(opts.authorize))
  if sandbox then
    local ok, err = pcall(guard, raw.confine, raw, sandbox)
    if not ok then
      raw:destroy()
      error(err, 0)
    end
  end
  return wrap(raw)
end

--- A host for a guest library that exports the C ABI of ext_pledge_guest.h. path is an absolute path to
--- a verified, revision-specific artifact; it is loaded when the host starts, after verify, and is
--- never unloaded. opts holds verify and authorize, as for Engine:process.
function Engine:shared_library(descriptor, path, opts)
  opts = opts or {}
  return wrap(guard(self._engine.shared_library, self._engine, encode(descriptor), path,
    policy(opts.verify), policy(opts.authorize)))
end

-- package.path for a source guest's state: the directories this SDK's ext_io.source and
-- ext_io.guest were found in (one directory in a checkout, the same tree once both rocks are
-- installed), so the guest's state finds them there and nowhere else.
local function module_root(name, file)
  local found = package.searchpath and package.searchpath(name, package.path)
  if not found then
    for template in package.path:gmatch("[^;]+") do
      local candidate = template:gsub("%?", (name:gsub("%.", "/")))
      local f = io.open(candidate, "rb")
      if f then
        f:close()
        found = candidate
        break
      end
    end
  end
  if not found then error(name .. " is not on package.path", 4) end
  local root = found:gsub("[/\\]", "/"):gsub(file .. "$", "")
  return root
end

local function sdk_path()
  local roots = { module_root("ext_io.source", "ext_io/source%.lua") }
  local guest = module_root("ext_io.guest", "ext_io/guest/init%.lua")
  if guest ~= roots[1] then roots[2] = guest end
  local templates = {}
  for _, root in ipairs(roots) do
    templates[#templates + 1] = root .. "?.lua"
    templates[#templates + 1] = root .. "?/init.lua"
  end
  return table.concat(templates, ";")
end

--- A host for a lua-source guest (docs/adr-source-guests.md): a package whose artifact is a tree
--- of Lua source with init.lua at its root, run in this process in a Lua state of its own.
--- directory is the tree's absolute path and digest its directory digest (64 lowercase
--- hexadecimal digits, the manifest's sha256 for a tree artifact). When the host starts, after
--- verify, the tree is read once into memory and held to the digest, and only those bytes are
--- evaluated, as text, never bytecode. init.lua returns an ext_io.guest Guest:
---
---     local plugin = require("ext_io.guest")
---     return plugin.Guest(descriptor, function(contract, operation, payload) return payload end)
---
--- The guest's environment holds the base functions that reach nothing outside its state,
--- string, table, math, coroutine and utf8, and a require of the guest SDK and the tree's own
--- modules. opts.grant lists what else it gets by name: io, os, debug, package, require (the
--- standard one, which reads package.path), load, loadstring, loadfile, dofile, print and
--- collectgarbage. A call that runs past its deadline, is canceled or outlives Host:close is
--- stopped by a count hook, and the guest takes no further calls; on LuaJIT the guest's state
--- runs with its compiler off, since compiled traces run no hooks. A long call into a C function
--- (string.rep, a pattern match) is not interrupted. opts.max_source_bytes (default 16 MiB) and opts.max_source_files (default
--- 4096) bound the tree; opts.verify and opts.authorize are as for Engine:process. The guest
--- runs in this process: the state is the boundary of what it can name, not of what it can use
--- up (memory, time inside C functions).
local GRANTABLE = {
  io = true, os = true, debug = true, package = true, require = true, load = true,
  loadstring = true, loadfile = true, dofile = true, print = true, collectgarbage = true,
}

function Engine:source(descriptor, directory, digest, opts)
  opts = opts or {}
  for _, name in ipairs(opts.grant or {}) do
    if not GRANTABLE[name] then error("cannot grant " .. tostring(name) .. " to a lua-source guest", 2) end
  end
  return wrap(guard(self._engine.source, self._engine, encode(descriptor), directory, digest,
    opts.grant, sdk_path(), opts.max_source_bytes, opts.max_source_files,
    policy(opts.verify), policy(opts.authorize)))
end

--- The directory digest of a tree on disk, as 64 lowercase hexadecimal digits: what a manifest
--- records as a tree artifact's sha256.
function Engine:directory_digest(directory)
  return guard(self._engine.directory_digest, self._engine, directory)
end

--- Starts the guest and checks its handshake against the descriptor. timeout is in seconds
--- (default 3), as for every call below.
function Host:start(timeout)
  guard(self._host.start, self._host, timeout)
end

--- Calls an operation and returns its payload (nil when it has none). A domain error raises the
--- guest SDK's RemoteError (host.is_remote_error); a host failure raises a HostError.
---
--- opts.progress(event), when given, receives the progress events of an operation that declares
--- progress, each a table as the engine delivers it: kind ("progress" or "log") and, when not
--- zero, stream ("out" or "err"), text, completed, total and dropped (events the rate limit dropped
--- since the previous one; the last event of a call that lost some is a marker with only kind and
--- dropped). Events arrive in order, on this thread, before the call returns and never after.
--- opts.events_per_second and opts.bytes_per_second set the call's rate, which travels to the
--- guest (zero uses 50 events and 65536 bytes). It must not call back into this host; an error
--- it raises stops its events and is raised again once the call has returned.
function Host:call(contract, operation, payload, timeout, opts)
  local request = json.object({
    contract = json.object({ name = contract.name, version = contract.version }, { "name", "version" }),
    operation = operation,
  }, { "contract", "operation" })
  if payload ~= nil and payload ~= json.null then
    request.payload = payload
    json.object(request, { "contract", "operation", "payload" })
  end
  local deliver
  if opts ~= nil and opts.progress ~= nil then
    local progress = opts.progress
    if type(progress) ~= "function" then error("opts.progress must be a function", 2) end
    deliver = function(event) progress(json.decode(event)) end
  end
  local response = json.decode(guard(self._host.call_json, self._host, json.encode(request), timeout, operation,
    deliver, deliver and opts.events_per_second or nil, deliver and opts.bytes_per_second or nil))
  local e = response.error
  if e ~= nil and e ~= json.null then
    local retry = e.retryAfterMilliseconds
    error(setmetatable({ code = e.code, message = e.message,
      retry_after_ms = retry ~= json.null and retry or nil }, guest_core.RemoteError), 0)
  end
  local result = response.payload
  if result == json.null then return nil end
  return result
end

--- One event stream (ext.stream/v2, docs/adr-event-streams.md), on the engine's stream object: the
--- engine keeps the position, checks that no item is missing and waits for the guest's signals.
--- Host:open_stream and Host:resume_stream make one. A failure raises a HostError, with the status
--- "not_found" when the stream did not survive and "closed" once the session has ended.
local Stream = {}
host.Stream_mt = { __index = Stream, __name = "ext_io.host.Stream" }

local function stream_call(self, operation, input)
  return json.decode(guard(self._stream.call, self._stream, operation, json.encode(input or json.object())))
end

local function stream_error(e)
  return guest_core.remote_error(e.code, e.message, e.retryAfterMilliseconds)
end

local function open_stream(self, config, opts)
  config.call_timeout_ms = math.floor((opts.call_timeout or 30) * 1000)
  config.poll_ms = math.floor((opts.poll or 5) * 1000)
  local stream = setmetatable({ _stream = guard(self._host.open_stream, self._host, json.encode(config)) }, host.Stream_mt)
  local ok, err = pcall(stream_call, stream, "start")
  if ok and err.error ~= nil then ok, err = false, stream_error(err.error) end
  if not ok then
    stream:detach()
    error(err, 0)
  end
  return stream
end

--- Starts an event stream of the guest. parameters is what the guest opens it with, any JSON value
--- (nil is null); a guest that refuses them raises its remote_error. opts.call_timeout seconds (default 30, at least 2) bound each call to the guest; one
--- that runs past them ends the session, as any call does. opts.poll (default 5) is how long a read
--- waits for the guest's signal before it asks again. The guest's signals need no Host:serve.
function Host:open_stream(parameters, opts)
  if parameters == nil then parameters = json.null end
  return open_stream(self, { parameters = parameters }, opts or {})
end

--- Reads a stream on, on this session or a new one, with the id of its position; opts.after and
--- opts.input (default 0) are its after and input, and the rest as for Host:open_stream. When it did
--- not survive, the first read is "not_found".
function Host:resume_stream(id, opts)
  opts = opts or {}
  return open_stream(self, { id = id, after = opts.after or 0, input = opts.input or 0 }, opts)
end

--- The items after the last ones read, at most limit (default 256), once there are any or the stream
--- has ended: {items = {{seq = ..., value = ...}, ...}, state = ..., error = ...}. state is "running",
--- "done", "stopped" or "failed" (with error, a remote_error); the last three come with or after the
--- last item. After timeout seconds (nil: as long as it takes) items is empty and state "running".
--- After a failure the same read gets the same items.
function Stream:read(timeout, limit)
  local left = timeout and math.max(0, math.floor(timeout * 1000))
  while true do
    local slice = left and math.min(left, 60000) or 60000
    local answer = stream_call(self, "read", { timeout_ms = slice, limit = limit or 256 })
    if left then left = left - slice end
    if #answer.items > 0 or answer.state ~= "running" or left == 0 then
      local e = answer.error
      if e ~= nil then e = stream_error(e) end
      return { items = answer.items, state = answer.state, error = e }
    end
  end
end

--- Every item up to seq is stored, so the guest may forget them; it is told with the next read. The
--- guest stops producing once it keeps as many items as it allows, so a host that never acknowledges
--- stalls the work.
function Stream:ack(seq)
  stream_call(self, "ack", { seq = seq })
end

--- for seq, value in stream:each() do ... end, to the end of the stream. An item is acknowledged when
--- the next is asked for, so store it in the loop. A failed stream raises its remote_error after its
--- last item.
function Stream:each()
  local batch, at = { items = {}, state = "running" }, 0
  return function()
    if at > 0 then self:ack(batch.items[at].seq) end
    while at == #batch.items do
      if batch.state == "failed" then error(batch.error, 0) end
      if batch.state ~= "running" then
        at = 0
        batch.items = {}
        return nil
      end
      batch, at = self:read(), 0
    end
    at = at + 1
    return batch.items[at].seq, batch.items[at].value
  end
end

--- Gives the work one input, any JSON value (nil is null). A HostError "capacity": the guest's queue is
--- full; "sequence": the work has ended. After any other failure, sending the same value again has no
--- second effect.
function Stream:send(value)
  if value == nil then value = json.null end
  stream_call(self, "send", { value = value })
end

--- Asks the work to end; what it still produces is read as before.
function Stream:stop()
  stream_call(self, "stop")
end

--- What to keep to read the stream on later (Host:resume_stream): id, lifetime, after and input. A
--- host that stores items keeps the number of the last one it stored as after, not the last one read.
function Stream:position()
  return stream_call(self, "position")
end

--- Has the guest forget the stream, stopping its work, and releases it here.
function Stream:close()
  local ok, err = pcall(stream_call, self, "close")
  self:detach()
  if not ok then error(err, 0) end
end

--- Releases the stream here and leaves it in the guest; `local s <close>` and garbage collection do
--- it too. Again is harmless.
function Stream:detach()
  guard(self._stream.close, self._stream)
end
host.Stream_mt.__close = Stream.detach

--- Sends a complete request envelope (a JSON string) and returns the response envelope (a string).
function Host:invoke(request, timeout)
  return guard(self._host.invoke, self._host, request, timeout)
end

--- Stops admission and waits for the calls in flight; a timeout reopens admission.
function Host:drain(timeout)
  guard(self._host.drain, self._host, timeout)
end

--- Aborts the session; calls in flight end with "closed". Harmless after destroy.
function Host:close()
  guard(self._host.close, self._host)
end

--- "created", "ready", "draining", "closed" or "failed".
function Host:state()
  return guard(self._host.state, self._host)
end

--- What a process guest wrote to stderr, bounded and untrusted.
function Host:stderr()
  return guard(self._host.stderr, self._host)
end

--- What confines the guest of a started host, as a table: the report of its sandbox, or
--- { boundary = "process" } for a guest with the user's whole authority and
--- { boundary = "in-process" } for a library in this process.
function Host:boundary()
  return json.decode(guard(self._host.boundary, self._host))
end

--- Frees the host. Once is enough; again is harmless. Garbage collection does it too.
function Host:destroy()
  guard(self._host.destroy, self._host)
end

--- The bounds of reverse services, from opts: timeout (seconds), max_payload_bytes and
--- max_in_flight; zero or absent uses the defaults (30 s, 1 MiB, 4).
local function bounds(opts)
  opts = opts or {}
  local ms = opts.timeout and math.max(1, math.floor(opts.timeout * 1000)) or 0
  return ms, opts.max_payload_bytes or 0, opts.max_in_flight or 0
end

--- One reverse request for a hook: call.request is the Request as a table (apiVersion, id, plugin,
--- contract, operation, surface, deadline, payload and, for a call-scoped request, parent);
--- call.remaining the seconds left to it.
local function reverse_call(data, ms)
  return { request = json.decode(data), remaining = ms / 1000 }
end

local function reverse_authorize(authorize)
  assert(type(authorize) == "function", "authorize must be a function")
  return function(data, ms)
    return authorize(reverse_call(data, ms)) and true or false
  end
end

local function reverse_handle(handle)
  assert(type(handle) == "function", "handle must be a function")
  return function(data, ms)
    local ok, result = pcall(handle, reverse_call(data, ms))
    if ok then
      if result == nil then return false, "null" end
      return false, json.encode(result)
    end
    if guest_core.is_remote_error(result) then
      local e = json.object({ code = result.code, message = result.message }, { "code", "message" })
      if result.retry_after_ms and result.retry_after_ms ~= 0 then
        e.retryAfterMilliseconds = result.retry_after_ms
        json.object(e, { "code", "message", "retryAfterMilliseconds" })
      end
      return true, json.encode(e)
    end
    error(result, 0) -- the plugin sees operation_failed
  end
end

--- Offers the plugin the operations its descriptor lists under "reverse", before start.
--- authorize(call) returns true to allow; handle(call) returns a value (nil is null) or raises the
--- guest SDK's remote_error for an error the plugin receives as it is; any other error reaches it
--- as operation_failed. They run on the Lua thread of an engine call that waits on this host (the
--- engine's caller-thread mode), one at a time, and must not use this host. A request made between
--- calls waits for the next call or Host:serve_reverse. opts as for bounds.
function Host:serve(authorize, handle, opts)
  guard(self._host.serve, self._host, reverse_authorize(authorize), reverse_handle(handle), bounds(opts))
end

--- Serves the reverse requests made between calls: true once it served one, false when none came
--- within timeout seconds (default 3).
function Host:serve_reverse(timeout)
  return guard(self._host.serve_reverse, self._host, timeout)
end

--- Makes this host a source of registry, in place of serve and before start: its plugin's
--- reverse calls are served by forward calls to the hosts registered there, along the declared
--- edges, after authorize(call) allowed them.
function Host:attach(registry, authorize, opts)
  assert(getmetatable(registry) == host.Registry_mt, "registry must be a Registry")
  guard(self._host.attach, self._host, registry._registry, reverse_authorize(authorize), bounds(opts))
end

--- A guest registry (ext_registry_* in ext_pledge_host.h): a reverse call one guest makes is served by a
--- forward call to another guest, along an edge declared with route. An undeclared edge is
--- refused with reverse_undeclared, an unregistered target with reverse_unavailable, and a call
--- that would re-enter a host already on its call chain with denied; the target's answer passes
--- through unchanged. A host is a source once Host:attach names the registry, and a target once
--- register names a contract it serves; it stays alive until it leaves, by unregister or its own
--- destroy. Failures raise a HostError.
local Registry = {}
host.Registry_mt = { __index = Registry, __name = "ext_io.host.Registry" }

function host.Registry(engine)
  return setmetatable({ _registry = guard(engine._engine.registry, engine._engine) }, host.Registry_mt)
end

--- Names h (started, and listing the contract) as the host that serves contract.
function Registry:register(contract, h)
  guard(self._registry.register, self._registry, contract.name, contract.version, h._host)
end

--- Removes the contract and waits for the forward calls routed to its host.
function Registry:unregister(contract)
  guard(self._registry.unregister, self._registry, contract.name, contract.version)
end

--- A reverse call of from ({name, version, operation}) is served by a call of to.
function Registry:route(from, to)
  guard(self._registry.route, self._registry, from.name, from.version, from.operation,
    to.name, to.version, to.operation)
end

return host

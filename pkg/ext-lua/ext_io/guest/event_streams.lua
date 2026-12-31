--- Event streams (ext.stream/v2, docs/adr-event-streams.md): streams of numbered items that are kept
--- until the host acknowledges them, so neither a slow host nor a lost answer loses one, and that
--- take input and a stop from the host.
---
---     local streams = guest.EventStreams(function(parameters)
---       return function(stream)
---         for line in lines(parameters.path) do
---           if not stream:write(line) then return end
---         end
---       end
---     end)
---     guest.serve_stdio("plugin.json", guest.capability.Router():event_streams(streams))
---
--- open(parameters) checks what the host asked for and returns the work, a function of the stream; a
--- remote_error it raises reaches the host. Lua has one thread, so the work runs in a coroutine while
--- the host reads, and must not block (Stream:pause). A stream ends when its work returns: "done", or
--- "stopped" if the host asked. When the work raises a remote_error it is "failed" with that code and
--- message; any other error is reported only as "failed", since its text may be private.
---
--- The descriptor lists the contract's five operations (open, read, send, stop, close). It does not
--- declare ext.stream.signal/v2: a host that waited for a signal would not ask, and the work would
--- stand still.
local json = require("ext_io.json")
local core = require("ext_io.guest.core")
local clock = require("ext_io.guest.clock")

local null = json.null
local ordered = core.ordered

local event_streams = {
  CONTRACT = { "ext.stream", "v2" },
  OPERATIONS = { "open", "read", "send", "stop", "close" },
  MAX_ITEMS = 256,
  MAX_BATCH_BYTES = 1024 * 1024,
  MAX_WAIT_MS = 1000,
}

local FIELDS = {
  open = core.set({ "parameters" }),
  read = core.set({ "id", "after", "ack", "limit", "wait_ms" }),
  send = core.set({ "id", "input", "value" }),
  stop = core.set({ "id" }),
  close = core.set({ "id" }),
}
local FIRST_ITEMS_NS = 10 * 1000 * 1000

local function refuse(code, message)
  error(core.remote_error(code, message), 0)
end

local function invalid()
  refuse("invalid", "invalid stream request")
end

--- The value as the host will read it, with its size as compact JSON.
local function encoded(value)
  if value == nil then value = null end
  local size = #json.encode(value, { ascii = false })
  if size > event_streams.MAX_BATCH_BYTES then error("a stream value is at most 1 MiB of JSON", 0) end
  -- Read inside the four levels of a read's answer, which count to the wire's 64.
  return { value = core.decode_frame("[[[[" .. core.encode_frame(value) .. "]]]]")[1][1][1][1], size = size }
end

--- Values with their total size, first in first out.
local Queue = {}
Queue.__index = Queue

local function queue()
  return setmetatable({ first = 1, last = 0, bytes = 0 }, Queue)
end

function Queue:count()
  return self.last - self.first + 1
end

function Queue:add(entry)
  self.last = self.last + 1
  self[self.last] = entry
  self.bytes = self.bytes + entry.size
end

function Queue:take()
  local entry = self[self.first]
  self[self.first] = nil
  self.first = self.first + 1
  self.bytes = self.bytes - entry.size
  return entry.value
end

function Queue:fits(size, count, most)
  -- The first always does, as one is bounded alone.
  return self:count() == 0 or (self:count() < count and self.bytes + size <= most)
end

--- The work's side of one stream. write, input and pause let the host in, and nothing else does.
--- stream.id is its id, and stream.stopping is true once the host stopped or closed it.
local Stream = {}
Stream.__index = Stream

local function in_work(self)
  return self._work ~= nil and coroutine.running() == self._work
end

-- What write, input and pause answer after a close. Work that asks over and over instead of returning
-- would never let the host in again, so it is ended with an error.
local function closed(self)
  if in_work(self) then
    self._after_close = (self._after_close or 0) + 1
    if self._after_close > 1000 then error("the stream is closed", 0) end
  end
  return nil, "closed"
end

-- `reason` is what the work waits for, or "wrote" when it only gives way after an item.
local function wait(self, reason)
  if not self._closed then
    self._waits = reason
    coroutine.yield()
  end
end

--- Calls fn() once when the host stops or closes the stream (at once if it has), for work that has
--- something else to end, such as a child process.
function Stream:on_stop(fn)
  if self.stopping then
    fn()
  else
    self._stops[#self._stops + 1] = fn
  end
end

--- Adds one item, any JSON value of at most 1 MiB (nil is null), and returns true. It raises a string
--- error for a value JSON cannot hold.
---
--- While the stream keeps as many items as it may, the work waits here for the host to acknowledge
--- some, so it slows to the host's pace. A stopped stream may still be written to. nil and "closed"
--- say that nobody will read it: the work should return. Outside the work, in a handler of another
--- operation for instance, a write never waits and may return nil and "full".
function Stream:write(value)
  local entry = encoded(value)
  while true do
    if self._closed or self._state ~= "running" then return closed(self) end
    if self._items:fits(entry.size, self._bounds.max_items, self._bounds.max_bytes) then break end
    if not in_work(self) then return nil, "full" end
    wait(self, "room")
  end
  self._items:add(entry)
  if in_work(self) then wait(self, "wrote") end
  return true
end

--- Takes the next value the host sent, waiting for one (null is json.null). Returns nil and "stopped"
--- when none is left and the host asked the work to stop, and nil and "closed" after a close. Outside
--- the work it never waits and may return nil and "empty".
function Stream:input()
  while true do
    if self._closed then return closed(self) end
    if self._inputs:count() > 0 then return self._inputs:take() end
    if self.stopping then return nil, "stopped" end
    if not in_work(self) then return nil, "empty" end
    wait(self, "input")
  end
end

--- Whether input() has a value now.
function Stream:has_input()
  return self._inputs:count() > 0
end

--- Lets the host in, and returns true when it asks again: within about a tenth of a second while it
--- reads. For work that waits for something else, which must check it and pause, never block. Returns
--- nil and "closed" after a close.
function Stream:pause()
  if in_work(self) then wait(self, "pause") end
  if self._closed then return closed(self) end
  return true
end

-- --- the owner's side ----------------------------------------------------------------------

--- Runs the work until it waits or ends.
function Stream:_run()
  if self._state ~= "running" or coroutine.running() == self._work and self._work ~= nil then return end
  if self._work == nil then self._work = coroutine.create(self._start) end
  if coroutine.status(self._work) ~= "suspended" then return end -- called from inside the work
  local ok, err = coroutine.resume(self._work, self)
  if ok and coroutine.status(self._work) ~= "dead" then return end
  if ok then
    self._state = self.stopping and "stopped" or "done"
  else
    self._state = "failed"
    self._error = core.is_remote_error(err) and err:to_wire()
      or ordered("code", "failed", "message", "the stream's work failed")
  end
  self._work, self._stops = nil, {}
end

function Stream:_read(after, ack, limit)
  local items = self._items
  if after > items.last then invalid() end
  if after < items.first - 1 then refuse("stale", "the position was acknowledged and forgotten") end
  while ack >= items.first do items:take() end
  if items.last == after then
    -- Run the work until it has a batch, waits, or has taken long enough for the first items.
    local began = clock.monotonic_ns()
    repeat
      self:_run()
    until self._state ~= "running" or self._waits ~= "wrote" or items.last - after >= limit
      or clock.monotonic_ns() - began >= FIRST_ITEMS_NS
  end
  if self._closed then refuse("not_found", "no such stream") end -- the work closed it
  local out, bytes = json.array(), 0
  for seq = after + 1, math.min(items.last, after + limit) do
    local entry = items[seq]
    if #out > 0 and bytes + entry.size > event_streams.MAX_BATCH_BYTES then break end
    bytes = bytes + entry.size
    out[#out + 1] = ordered("seq", seq, "value", entry.value)
  end
  local ended = after + #out == items.last
  return ordered("items", out, "state", ended and self._state or "running", "error", ended and self._error or nil)
end

function Stream:_take_input(number, value)
  if number <= self._input then return end -- taken already: its answer was lost
  if number ~= self._input + 1 then invalid() end
  if self._state ~= "running" then refuse("stale", "the work has ended") end
  local ok, entry = pcall(encoded, value)
  if not ok then invalid() end
  if not self._inputs:fits(entry.size, self._bounds.max_inputs, self._bounds.max_bytes) then
    refuse("busy", "the stream's input is full")
  end
  self._inputs:add(entry)
  self._input = number
end

--- Asks the work to stop; with close it is resumed once more, to end.
function Stream:_end(close)
  self.stopping = true
  self._closed = self._closed or close
  local stops = self._stops
  self._stops = {}
  for _, fn in ipairs(stops) do pcall(fn) end -- the work's own; the stop still counts
  if close and self._work ~= nil then self:_run() end -- write, input and pause no longer wait
end

-- --- the set -------------------------------------------------------------------------------

local EventStreams = {}
EventStreams.__index = EventStreams
event_streams.EventStreams = EventStreams

local random -- /dev/urandom, once opened, or false

-- Not a secret: the scope decides who may use a stream. It must not name another stream, of this
-- process or one before it.
local count = 0
local function new_id()
  if random == nil then
    local ok, f = pcall(function() return io.open("/dev/urandom", "rb") end)
    random = ok and f or false
  end
  local bytes = random and random:read(24)
  if bytes and #bytes == 24 then
    return (bytes:gsub(".", function(c) return string.format("%02x", c:byte()) end))
  end
  count = count + 1
  local address = tostring({}):gsub("[^%x]", "")
  return string.format("%x-%s-%x-%x", os.time(), address:sub(-12), math.random(0, 0x7fffffff), count)
end

--- opts: capacity, the streams open at once (16; a finished one counts until the host closes it);
--- max_items (1024) and max_inputs (64), what one keeps, and max_bytes (4 MiB), the bytes of each;
--- lifetime, what the streams outlive: "session" (the default), "process" (the guest can be reached
--- again) or "durable"; and scope(call), the subject a call acts for, from what the host vouches for:
--- only the scope that opened a stream reaches it. Without one, every call is the one host's.
function EventStreams.new(open, opts)
  opts = opts or {}
  if type(open) ~= "function" then error("open must be a function", 2) end
  local capacity, lifetime = opts.capacity or 16, opts.lifetime or "session"
  local bounds = {
    max_items = opts.max_items or 1024,
    max_inputs = opts.max_inputs or 64,
    max_bytes = opts.max_bytes or 4 * 1024 * 1024,
  }
  if capacity < 1 or capacity > 1024 or bounds.max_items < 1 or bounds.max_inputs < 1
    or bounds.max_bytes < event_streams.MAX_BATCH_BYTES
  then
    error("the bounds are out of range", 2)
  end
  if lifetime ~= "session" and lifetime ~= "process" and lifetime ~= "durable" then
    error("lifetime is session, process or durable", 2)
  end
  return setmetatable({
    open = open, capacity = capacity, lifetime = lifetime, bounds = bounds, scope = opts.scope,
    streams = {}, count = 0, closed = false,
  }, EventStreams)
end

local function number(payload, name)
  local value = core.int64(payload, name)
  if value == nil or value < 0 or payload[name] == null then invalid() end
  return value
end

local function find(self, payload, scope)
  local id = payload.id
  if type(id) ~= "string" or #id < 1 or #id > 64 then invalid() end
  local stream = self.streams[id]
  if stream == nil then refuse("not_found", "no such stream") end
  if stream._scope ~= scope then refuse("denied", "stream access denied") end
  return stream
end

local function start(self, payload, scope)
  if payload.parameters == nil then invalid() end
  if self.closed then refuse("closed", "the guest is closing") end
  if self.count >= self.capacity then refuse("busy", "too many streams are open") end
  local work = self.open(payload.parameters)
  if type(work) ~= "function" then error("open must return the stream's work") end
  local stream = setmetatable({
    id = new_id(), stopping = false,
    _scope = scope, _start = work, _bounds = self.bounds, _items = queue(), _inputs = queue(), _input = 0,
    _state = "running", _closed = false, _stops = {},
  }, Stream)
  self.streams[stream.id] = stream
  self.count = self.count + 1
  return ordered("id", stream.id, "lifetime", self.lifetime)
end

--- Answers one operation of the contract for a scope.
function EventStreams:answer(operation, payload, scope)
  local fields = FIELDS[operation]
  if fields == nil then refuse("unsupported", "operation is not implemented") end
  if not json.is_object(payload) or not core.only(payload, fields) then invalid() end
  if operation == "open" then return start(self, payload, scope) end
  if operation == "read" then
    local after, ack, limit = number(payload, "after"), number(payload, "ack"), number(payload, "limit")
    -- The wait is an upper bound, and waiting here would hold up everything else.
    if ack > after or limit < 1 or limit > event_streams.MAX_ITEMS
      or number(payload, "wait_ms") > event_streams.MAX_WAIT_MS
    then
      invalid()
    end
    return find(self, payload, scope):_read(after, ack, limit)
  end
  if operation == "send" then
    local n = number(payload, "input")
    if n < 1 or payload.value == nil then invalid() end
    find(self, payload, scope):_take_input(n, payload.value)
    return json.object()
  end
  local ok, stream = pcall(find, self, payload, scope)
  if not ok then
    if operation == "close" and core.is_remote_error(stream) and stream.code == "not_found" then
      return json.object() -- closing twice is not an error
    end
    error(stream, 0)
  end
  if operation == "close" then
    self.streams[stream.id] = nil
    self.count = self.count - 1
  end
  stream:_end(operation == "close")
  return json.object()
end

--- Answers one operation for the call being handled.
function EventStreams:__call(operation, payload)
  local scope = "host"
  if self.scope then scope = self.scope(require("ext_io.guest.guest").current_call()) end
  if type(scope) ~= "string" or scope == "" then refuse("denied", "stream access denied") end
  return self:answer(operation, payload, scope)
end

--- Closes every stream, ending its work, and refuses new ones.
function EventStreams:close()
  self.closed = true
  local streams = self.streams
  self.streams, self.count = {}, 0
  for _, stream in pairs(streams) do stream:_end(true) end
end

return event_streams

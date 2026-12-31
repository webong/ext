--- The guest's event streams: the shared cases every implementation runs
--- (lib/pledge/testdata/v1/stream-cases.json), and work that waits in its coroutine. This guest sends
--- no signals, so the cases' "ready" steps, which count them, are passed over.
local t = require("support")
local json = require("ext_io.json")
local guest = require("ext_io.guest")

local cases = {}
local function case(name, fn) cases[#cases + 1] = { name, fn } end

local function code_of(f)
  local err = t.raises(f)
  if not guest.is_remote_error(err) then error("not a remote error: " .. tostring(err), 2) end
  return err.code
end

local function run_case(c)
  local opened
  local opts = { capacity = 8 }
  for k, v in pairs(c.options or {}) do opts[k] = v end
  local streams = guest.EventStreams(function()
    local work = {}
    opened = work
    return function(stream)
      work.stream = stream
      while not work.ended do stream:pause() end
      if work.error ~= json.null then error(guest.remote_error(work.error.code, work.error.message), 0) end
    end
  end, opts)
  local ids, driven = {}, {}
  for i, step in ipairs(c.steps) do
    local where = string.format("%s, step %d: %s", c.name, i - 1, json.encode(step))
    local to = driven[step.stream or ""]
    if step.call then
      local payload = t.copy(step.payload)
      if json.is_object(payload) and ids[payload.id] then payload.id = ids[payload.id] end
      local ok, answer = pcall(streams.answer, streams, step.call, payload, step.scope or "host")
      if not ok then
        t.eq(guest.is_remote_error(answer) and answer.code or answer, step.error, where)
      else
        t.ok(step.error == nil, where .. ": no error")
        if step.call == "open" then
          ids["$" .. (step.as or "id")] = answer.id
          streams.streams[answer.id]:_run() -- to its first pause
          driven[step.as or ""] = opened
          answer = { lifetime = answer.lifetime }
        end
        t.eq(t.copy(answer), step.response, where)
      end
    elseif step.write ~= nil then
      local ok, why = to.stream:write(step.write)
      t.eq(ok and "written" or why, step.full and "full" or step.closed and "closed" or "written", where)
    elseif step.finish ~= nil then
      to.ended, to.error = true, step.finish
      to.stream:_run()
    elseif step.input ~= nil then
      t.eq(to.stream:input(), step.input, where)
    elseif step.input_empty then
      t.eq(to.stream:input(), nil, where)
    elseif step.stopping ~= nil then
      t.eq(to.stream.stopping, step.stopping, where)
    elseif step.ready == nil then
      error("an unknown " .. where)
    end
  end
  streams:close()
end

case("the shared cases", function()
  local all = t.fixture("stream-cases.json").cases
  t.ok(#all > 0)
  for _, c in ipairs(all) do run_case(c) end
end)

local function open(streams, parameters)
  return streams:answer("open", json.object({ parameters = parameters or json.null }), "host").id
end

local function read(streams, id, after, ack, limit)
  return streams:answer("read",
    json.object({ id = id, after = after or 0, ack = ack or 0, limit = limit or 256, wait_ms = 1000 }), "host")
end

case("a writer waits for the host", function()
  local at = 0
  local streams = guest.EventStreams(function(count)
    return function(stream)
      for i = 1, count do
        at = i
        stream:write(i)
      end
    end
  end, { max_items = 10 })
  local id = open(streams, 2000)
  t.eq(at, 0, "nothing runs until the host reads")
  local seen, batch = 0, nil
  repeat
    batch = read(streams, id, seen, seen, 7)
    t.ok(#batch.items <= 7)
    for _, item in ipairs(batch.items) do
      seen = seen + 1
      t.eq({ item.seq, item.value }, { seen, seen })
    end
    t.ok(at - seen <= 11, "the work ran ahead")
  until batch.state ~= "running"
  t.eq({ seen, batch.state }, { 2000, "done" })
  -- Without an acknowledgement it stops at what it may keep.
  id = open(streams, 100)
  local n = 0
  for _ = 1, 20 do n = n + #read(streams, id, n).items end
  t.eq(n, 10)
  t.ok(#read(streams, id, 10, 10).items > 0)
  streams:close()
end)

case("a stop and a close", function()
  local log = {}
  local streams = guest.EventStreams(function()
    return function(stream)
      stream:on_stop(function() log[#log + 1] = "on stop" end)
      stream:write((stream:input()))
      local _, why = stream:input()
      if why == "stopped" then stream:write("bye") end
      log[#log + 1] = why
    end
  end)
  local id = open(streams)
  t.eq(json.encode(read(streams, id)), '{"items":[],"state":"running"}')
  streams:answer("send", json.object({ id = id, input = 1, value = "x" }), "host")
  t.eq(read(streams, id).items, { { seq = 1, value = "x" } })
  read(streams, id, 1)
  streams:answer("stop", json.object({ id = id }), "host")
  t.eq(log, { "on stop" })
  t.eq(read(streams, id, 1).items, { { seq = 2, value = "bye" } })
  t.eq(read(streams, id, 2).state, "stopped")
  t.eq(log, { "on stop", "stopped" })
  log = {}
  id = open(streams)
  read(streams, id)
  streams:answer("close", json.object({ id = id }), "host") -- ends work that waits
  t.eq(log, { "on stop", "closed" })
  streams:close()
  t.eq(code_of(function() open(streams) end), "closed")
end)

case("work that ignores a close is ended", function()
  local streams = guest.EventStreams(function()
    return function(stream) while true do stream:pause() end end
  end)
  local id = open(streams)
  read(streams, id)
  streams:answer("close", json.object({ id = id }), "host")
  t.eq(code_of(function() read(streams, id) end), "not_found")
end)

case("what the host sees of a failure", function()
  for code, err in pairs({ failed = "password is hunter2", exit_1 = guest.remote_error("exit_1", "it broke") }) do
    local streams = guest.EventStreams(function() return function() error(err) end end)
    local batch = read(streams, open(streams))
    t.eq({ batch.state, batch.error.code }, { "failed", code })
    t.ok(not json.encode(batch):find("hunter2"))
  end
end)

case("values", function()
  local bad, deep = 0, 0
  for _ = 1, 60 do deep = { deep } end -- as deep as an answer can carry
  local streams = guest.EventStreams(function()
    return function(stream)
      for _, value in ipairs({ 0 / 0, "\255", string.rep("x", 1024 * 1024), function() end }) do
        if not pcall(guest.json.encode, value) or #tostring(value) > 1000 then
          bad = bad + 1
          t.raises(function() getmetatable(stream).write({ _closed = false }, value) end)
        end
      end
      local value = { text = "h\195\169llo" }
      stream:write(value)
      value.text = "changed"
      if not pcall(getmetatable(stream).write, { _closed = false }, { deep }) then bad = bad + 1 end
      stream:write(nil)
      stream:write(deep)
      stream:pause()
    end
  end)
  local items, id = {}, open(streams)
  for _ = 1, 5 do
    for _, item in ipairs(read(streams, id, #items).items) do items[#items + 1] = item.value end
  end
  t.eq(bad, 5)
  t.eq(items, { { text = "h\195\169llo" }, json.null, deep })
  streams:close()
end)

return cases

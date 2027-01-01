# ext for Lua (`ext-io`): plugin guest and host SDK

> **Why `ext-io`:** the bare name `ext` is taken on crates.io, PyPI and npm, so `ext-io` is the one package for all of ext's APIs, one namespace per area. `ext_io.guest` and `ext_io.host` are built; `system`, `web` and `int` are planned.

Pure-Lua guest for `ext.io.pc/v1` over JSON lines: no C modules and no native build, on Lua 5.1 to
5.5 and LuaJIT. It brings its own strict JSON module (`ext_io.json`). Hosts use the Go
`pkg/ext-go/cengine/pledge` process host (`OpenProcess`, or any JSON-line client) to run it. A Lua program can
also host plugins itself with the opt-in [host SDK](#host-sdk-ext_iohost) on the C engine.

```lua
local guest = require("ext_io.guest")

local function handler(contract, operation, payload)
  if operation == "busy" then
    error(guest.remote_error("busy", "try later", 250))
  end
  return payload                        -- any JSON value; nil is null
end

guest.serve_stdio("plugin.json", handler)   -- or a descriptor table
```

The example uses `plugin.json`; callers choose the manifest filename. `serve_stdio` accepts the manifest or a bare descriptor file by
structure.

Put this directory on `package.path` (`?.lua` and `?/init.lua`), or `luarocks make` the rockspec
here. Until the rocks are on LuaRocks, an `ext-lua-vX.Y.Z` GitHub release carries the guest rock
(`luarocks install ext-io-X.Y.Z-1.all.rock`) and `ext-lua-X.Y.Z.tar.gz`, from whose `pkg/ext-lua` the
host rock builds (`luarocks make ext-io-host-X.Y.Z-1.rockspec`). The `dist/ext-lua` branch holds both rocks
at its root, with rockspecs that fetch its `ext-lua-X.Y.Z` tag, so `luarocks install
https://raw.githubusercontent.com/webong/ext/ext-lua-X.Y.Z/ext-io-X.Y.Z-1.rockspec` works as well. [`examples/echo`](../../examples/plugins/lua/echo) is a complete guest.

The current release is 0.2.1 (source guests, `engine:source`, arrived in 0.2.0):

```sh
luarocks install https://raw.githubusercontent.com/webong/ext/ext-lua-0.2.1/ext-io-0.2.1-1.rockspec
luarocks install https://raw.githubusercontent.com/webong/ext/ext-lua-0.2.1/ext-io-host-0.2.1-1.rockspec
```

- `serve_stdio(descriptor, handler, opts)`: serves until the input ends. `descriptor` is a table or
  the path of an `ext.io/v1` `plugin.json` (its runtime descriptor is derived from identity and contracts) or a bare descriptor
  file. `opts` holds `max_call_seconds` (default 30), `redact_errors` (default false) and `clock`
  (see [Time](#time)).
- `Guest(descriptor, handler, opts)` (or `Guest.new`), `serve(guest, input, output)`: the same with
  caller-supplied streams, for tests. `input` has a `read` method like a Lua file and `output` has
  `write` and `flush`; `guest:invoke(request)` validates and answers one decoded request.
- `remote_error(code, message, retry_after_ms)`: a structured error; raise it with `error()`
  (`is_remote_error` tells one apart). Any other error becomes `provider_error` with
  `tostring(err)` cut to 4096 bytes on a character boundary (bytes that are not UTF-8 become `?`);
  that text reaches the host, so pass `redact_errors = true` to send a generic `operation_failed`
  instead. A string error raised with `error(msg)` carries Lua's `file:line:` prefix; use
  `error(msg, 0)` to leave it out.
- `current_call()`: `request_id`, `contract_name`, `contract_version`, `operation`, `surface` and
  absolute `deadline` (epoch seconds) of the in-flight call. Calls are sequential and cannot be
  interrupted, so long handlers should check `call:remaining()`.
- `load_descriptor(path)`, `validate_descriptor(d)`: raise a string error for an invalid descriptor.

## Values

`ext_io.json` maps JSON to Lua like this, and the handler sees payloads in this form:

| JSON | Lua |
| --- | --- |
| object | table with metatable `json.object_mt`; the decoded key order is kept and written back |
| array | table with metatable `json.array_mt`, elements `1..n` |
| null | the sentinel `json.null` (also `guest.null`) inside tables; a null or absent top-level payload is `nil` |
| number | an integer when the text has no fraction or exponent and it fits (Lua 5.3+), else a float; Lua 5.1, 5.2 and LuaJIT have only floats |
| string, true, false | string (UTF-8), booleans |

When encoding a result, a plain table is an array when its keys are exactly `1..n` and an object when
they are all strings. **An empty plain table is an object, `{}`**: return `json.array()` (or
`json.array(t)`) for an empty array, and `json.object(t, keys)` to fix the key order (plain tables
are written with sorted keys). A table that mixes keys, has holes, a cycle, a non-finite number, a
function or a string that is not UTF-8 cannot be encoded and becomes a `provider_error`.

Decoding is strict, as the Go host's: UTF-8 only, no duplicate keys, trailing data, `NaN`/`Infinity`,
leading zeros, raw control characters, invalid escapes or unpaired surrogate escapes (a valid pair
decodes to its four-byte character). Output is ASCII: every character past U+007E is a `\u`
escape, as Python's `ensure_ascii` writes it. `json.number_text(container, key)` returns the
source text of a number whose value alone loses information (a fraction or exponent, sixteen or
more characters, or `-0`); the frame checks use it, so `1.0` is not a whole number and counts up
to 2^64 - 1 compare exactly on every Lua. A decoded number written back unchanged keeps what its
text said, so an echoed payload is the same bytes as from the Python SDK on every Lua, integers past
2^53 included.

## Report progress and call the host

A guest served by `serve` can report progress while a call runs and call back into its host. An
operation that reports declares `"progress": true` in the descriptor; the host operations a guest
may call are the descriptor's `reverse` list. Both go through `current_call()`:

```lua
local function handler(contract, operation, payload)
  local call = guest.current_call()
  -- Events reach the host in order, before the result. DROPPED is routine: the rate limit the
  -- host set dropped it and counts it for the next event.
  call:progress(guest.Progress.log("starting"))
  call:progress(guest.Progress.fraction(1, 3))
  -- The host's refusal or error raises a RemoteError with its code (denied, busy, too_large,
  -- expired, ...).
  return call.reverse:call({ "host.svc", "v1" }, "sign", payload)
end
```

`call:progress` raises a FrameError (`is_frame_error`) whose `code` is `unsupported` (the operation
did not declare progress, the host asked for no events, or there is no frame channel: stop
reporting), `invalid` (the event breaks the rules; nothing is sent) or `closed` (the call is over).
Events are `Progress.log(text)`, `Progress.out(text)`, `Progress.err(text)`,
`Progress.fraction(completed, total)` or `Progress(kind, stream, text, completed, total)`.
`call.progress_limits` is the rate the host set (`events_per_second`, `bytes_per_second`), and
`split_progress_text` cuts a long line into events that each fit. This guest reads *inline*: it
has no reader of its own, so the code that waits for the host's answer reads the connection
itself. The host sends nothing but that answer during a call, so this suffices, with limits: one
reverse call at a time (`call.reverse.concurrent` is false); `call.session_reverse` is always nil;
and the wait ends with the answer or the end of the connection, since standard input cannot be read
with a timeout (`call.reverse:call(contract, operation, payload, timeout)` bounds the deadline the
host is given). A frame the host may not send ends the session with a ProtocolError
(`is_protocol_error`) and the call in flight is not answered; when the input ends during a call,
the call is answered and the session ends. `guest:invoke(request)` on its own has no frames:
`call.reverse` is nil.

`guest.capability.Router()` is a handler for the optional `ext.health`, `ext.configuration` and
`ext.stream` contracts that checks each payload and result against them (`router:health(check)`,
`router:configuration(update)`, `router:stream(open, read, close)`, `router:on(...)`).

## Event streams

`guest.EventStreams` serves `ext.stream/v2` ([event streams](../../docs/adr-event-streams.md)): work
that outlives one call, whose items are numbered and kept until the host acknowledges them, and that
takes input and a stop from the host.

```lua
local streams = guest.EventStreams(function(parameters)
  local file = io.open(parameters.path)
  if not file then error(guest.remote_error("not_found", "no such file"), 0) end
  return function(stream)
    for line in file:lines() do
      if not stream:write(line) then break end -- any JSON value; waits while the host is behind
      if stream.stopping then break end        -- or stream:on_stop(fn), called when the host asks
    end
    file:close()
  end
end)
guest.serve_stdio("plugin.json", guest.capability.Router():event_streams(streams))
```

The outer function checks the request and returns the work; a `remote_error` it raises reaches the
host. The work ends the stream by returning (`done`, or `stopped` if the host asked) or by raising. A
`remote_error` reaches the host as it is; anything else is only `failed`.

Lua has one thread, so the work runs in a coroutine, and only while the host reads. `write`, `input`
and `pause` let the host in, so they cannot be called through a `pcall` on Lua 5.1, nor from another
coroutine. Work must not block: to wait for something else, check it and `stream:pause()`. They
return `nil` and a reason instead of raising: `"closed"` once the host closed the stream, when the
work should return, and from `input`, which takes the next value the host sends (null is
`json.null`), `"stopped"` when the host asked the work to stop and no input is left.

The descriptor declares the contract's five operations (`open`, `read`, `send`, `stop`, `close`) and
**not** `ready` of `ext.stream.signal/v2`: a host that waited for a signal would not read, and the
work would stand still.

## Time

Deadlines are epoch seconds on the wall clock. Standard Lua has no sub-second wall clock and this
package loads no C module, so `ext_io.guest.clock` picks its source once: on LuaJIT the built-in
FFI calls `clock_gettime` (`GetSystemTimeAsFileTime` and `QueryPerformanceCounter` on Windows);
elsewhere it is `os.time()`, whole seconds, so a deadline is honoured to within a second and the
progress rate limit refills once a second. `guest.clock.source` says which. A guest with a better
clock passes it: `{ clock = require("socket").gettime }` (LuaSocket) or any function returning
epoch seconds.

## Differences from the Python SDK

- Options are a table (`opts`), errors are raised with `error()` and told apart with
  `is_remote_error`, `is_frame_error` and `is_protocol_error`, and validation failures are string
  errors where Python raises `ValueError`.
- A reverse call may come from any coroutine of the handler: Lua has no threads, so the
  "another thread gets `unsupported`" rule has nothing to guard.
- `serve_stdio` sends `print`, `io.write` and `io.stdout` to standard error while it serves, but
  pure Lua cannot duplicate file descriptors: a child process started with `os.execute` or
  `io.popen` still writes to the real standard output. On Windows the standard streams are in text
  mode, which pure Lua cannot change.
- On Lua 5.2+ and LuaJIT a frame is read as one line and then checked against the 24 MiB limit;
  Lua 5.1 has no `"*L"` read format, so it reads byte by byte, which is bounded but slower.

## Host SDK (`ext_io.host`)

`ext_io.host` runs plugins from Lua through the C engine (`lib/pledge`), which does what a host must
get right: admission, the handshake check against the descriptor, request and response validation,
deadlines and the session's lifecycle. It is opt-in and separate from the guest: one C module,
`ext_io.host.core`, which loads the engine's shared library (`libext_pledge_host`, from an `ext-pledge-vX.Y.Z`
release or a CMake build of `lib/pledge`) at run time, so it is built against the Lua headers and
`ext_pledge_host.h` only. Requiring `ext_io.guest` loads neither. The rock is `ext-io-host`
(`ext-io-host-0.3.0-1.rockspec`, built from a checkout); `scripts/ext-lua-host.sh <dir>` builds the
module for one interpreter into `<dir>/ext_io/host/core.so` (`core.dll` on Windows, where it links
against the interpreter's Lua library and is built by gcc from MSYS2 or, with `CC=cl`, by MSVC).

```lua
local host = require("ext_io.host")

local engine = host.Engine()          -- EXT_HOST_LIBRARY, or libext_pledge_host on the loader path
local h <close> = engine:process(descriptor, "/opt/plugins/echo/1.0.0/echo")   -- Lua 5.4+
h:start()
print(h:call({ name = "ext.echo", version = "v1" }, "echo", { value = 7 }).value)
```

- `Engine(path)`: the engine from `path`, `EXT_HOST_LIBRARY`, or `libext_pledge_host` on the loader path; it
  must have host ABI 2. An engine is never unloaded.
- `engine:process(descriptor, executable, opts)`: a JSON-line guest started as `executable` (an
  absolute path, no shell). `opts` holds `arguments`, `environment` (`NAME=value` entries added to a
  scrubbed base of `PATH`), `working_directory`, `stderr_bytes` (default 4096) and the policies.
- `opts.sandbox` confines the guest, and everything it starts, to a grant before it runs:
  `{ grant = { filesystem = { { path = "/opt/echo", access = { "read", "execute" } } } }, runner = { "lifecycle.fresh" } }`, with the fields of a
  [confined launch](../../lib/pledge/services.md#confined-launches). The guest then gets only the environment named in
  the launch and the grant, no `PATH`. Nothing runs unconfined instead: `HostError` `unsupported` is a grant
  this machine cannot enforce, `denied` one that does not let the guest itself run, `invalid` a
  malformed one. No driver makes the fresh workspace a grant is for: `runner` says the caller does, and
  `accept` in its place does without. `h:boundary()` says what confines a started guest: the sandbox's report,
  or `process` for one with the user's whole authority and `in-process` for a library.
- `engine:shared_library(descriptor, path, opts)`: a guest library that exports the C ABI of
  `ext_pledge_guest.h`, loaded when the host starts, after `verify`, and never unloaded. Its native code
  runs in this process with its full access.
- `opts.verify(descriptor)` and `opts.authorize(request)` receive decoded JSON and return true to
  allow; absent allows. An error denies, and so does a yield.
- `h:start(timeout)`, `h:call(contract, operation, payload, timeout)` (the payload, or `nil`),
  `h:invoke(envelope, timeout)` (JSON strings in and out), `h:drain(timeout)`, `h:close()`,
  `h:state()`, `h:stderr()` and `h:destroy()`; timeouts are seconds (default 3). Garbage collection
  and `<close>` destroy a host too.
- A domain error raises the guest SDK's remote error (`host.is_remote_error`, with `code`, `message`
  and `retry_after_ms`); a host failure raises a `HostError` (`host.is_host_error`) whose `status` is
  the engine's status by name (`denied`, `closed`, `timeout` ...).
- `h:call(contract, operation, payload, timeout, { progress = fn, events_per_second = 0,
  bytes_per_second = 0 })` passes the progress events of an operation that declares them to `fn` as
  they come, each a table (`kind`, and `stream`, `text`, `completed`, `total` or `dropped`), on
  this thread and before the call returns; the last counts the events the limits dropped. Zero
  rates are the engine's defaults (50 events and 65536 bytes a second). An error `fn` raises stops
  its events and is raised once the call has returned.

The engine runs policies on the thread that makes the call, which is the Lua thread (or coroutine)
calling `start` or `call`, so the module calls them there with `lua_pcall`. A policy may not use the
host it decides for: a call to it from inside the policy raises `HostError` `invalid`. Lua has no
threads, so calls are sequential; the engine still serializes a host's calls itself.

Package mutations coordinate with the CLI and other hosts through the native writer:

```lua
engine:with_package_writer(ext_home, function(writer)
  -- Read and update installed packages and approvals under the same lock.
end)
```

`engine:package_writer(ext_home)` returns an explicitly owned handle with `:close()`;
Lua 5.4 also supports `local writer <close> = engine:package_writer(ext_home)`.
The callback helper works on earlier Lua versions too, releases on errors, and preserves
all callback return values. The lock is `EXT_HOME/.package-write.lock`: acquisition
fails immediately with `HostError` `exists` on contention. Closing twice is harmless;
a replaced lock raises `mismatch` without deleting the replacement. Garbage collection
is only a cleanup fallback, and abrupt termination leaves a lock requiring deliberate
recovery. Existing locks are never recovered by age. Older engines without the described
writer object report `unsupported`.

Every host is in the engine's caller-thread mode (`ext_pledge_host_set_reverse_mode`), so reverse
hooks and progress events come there too, on the Lua thread of the engine call that waits:

- `h:serve(authorize, handle, opts)`, before `start`, offers the plugin the operations its
  descriptor lists under `reverse`. The hooks get `{ request = ..., remaining = seconds }`; `handle`
  returns a value, or raises `host.remote_error(...)` for an error the plugin receives unchanged.
  `opts` holds `timeout`, `max_payload_bytes` and `max_in_flight`. A request made between calls
  waits for the next call or `h:serve_reverse(timeout)`, which returns true once it served one.
- `host.Registry(engine)` composes guests: `h:attach(registry, authorize, opts)` (in place of
  `serve`) makes a host a source whose plugin's reverse calls are served by forward calls to the
  hosts `registry:register(contract, h)` names, along the edges `registry:route(from, to)` declares.
  Undeclared edges are `reverse_undeclared`, unregistered targets `reverse_unavailable`, and a call
  that would re-enter a host on its call chain `denied`. A registry holds its targets until they
  leave, by `unregister` or their own `destroy`.

### Read an event stream

```lua
local stream = h:open_stream({ path = "/var/log/app.log" })
for seq, value in stream:each() do
  store(seq, value)   -- acknowledged when the next is asked for
end                   -- a failed stream raises its remote_error
stream:close()
```

`stream:read(timeout, limit)` with `stream:ack(seq)` is the same by hand, `stream:send(value)` gives
the work input and `stream:stop()` asks it to end. To read on after a lost session, keep
`stream:position()` with the number of the last item stored and call
`h:resume_stream(id, { after = ..., input = ... })` on the next one. `stream:detach()`, or collecting
the object, only releases the stream here; `close` has the guest forget it. The engine takes the
guest's signals itself, so this needs no `h:serve`.

### Source guests in this process

`engine:source(descriptor, directory, digest, opts)` runs a `lua-source` guest: a package whose
artifact is a tree of Lua source, run in this process in a Lua state of its own instead of a child
process ([source guests](../../docs/adr-source-guests.md),
[runtime guide](../../docs/plugin-runtimes.md#source-guests-in-other-interpreters)). The tree's
`init.lua` returns the same `Guest` a JSON-line guest serves over stdio, and one tree can ship
under both entrypoints:

```lua
-- init.lua, at the root of the tree
local plugin = require("ext_io.guest")
local handler = require("echo.handler")          -- echo/handler.lua in the same tree
return plugin.Guest(descriptor, handler, { redact_errors = true })
```

```lua
local h <close> = engine:source(descriptor, "/opt/plugins/echo/1.0.0/tree", digest, { grant = { "os" } })
h:start()
```

- `directory` is the tree's absolute path and `digest` its directory digest, the 64 lowercase
  hexadecimal digits a manifest records as a tree artifact's `sha256` (`engine:directory_digest(path)`
  computes it). Pass a tree the host has verified. When the host starts, after `verify`, the tree is
  read once into memory and held to the digest (`mismatch` otherwise), and only those bytes are
  evaluated, as text: bytecode is refused, and so are links and special files in the tree.
  `opts.max_source_bytes` (default 16 MiB) and `opts.max_source_files` (default 4096) bound it.
- The guest's environment holds the base functions that reach nothing outside its state, copies of
  `string`, `table`, `math`, `coroutine` and `utf8`, and a `require` that loads the guest SDK
  (`ext_io.guest`, `ext_io.guest.*`, `ext_io.json`) and the tree's own modules, each once, never a
  file outside the tree or a C module. `opts.grant` adds by name any of `io`, `os`, `debug`,
  `package`, `require` (the standard one), `load`, `loadstring`, `loadfile`, `dofile`, `print` and
  `collectgarbage`. The guest's state finds the SDK where this host loaded `ext_io.source` and
  `ext_io.guest` from.
- A call that runs past its deadline, is canceled, or is still running when the host closes is
  stopped by a count hook, which raises at every instruction from then on, so a guest's `pcall`
  cannot keep it going. The host is then `timeout`, `canceled` or `closed`, and the guest takes no
  further calls. On LuaJIT the guest's state runs with its compiler off, since compiled traces run
  no hooks. A long call inside a C function (`string.rep`, a pattern match) is not stopped.
- Each guest has its own state, so two guests share no globals or modules, and destroying the host
  frees the state. The state is the boundary of what a guest can name, not of what it can use up:
  nothing bounds its memory, and it runs with this process's privileges. Run in-process only the
  packages the host has chosen to.
- Progress and reverse calls work as over stdio: the tree's handler reports through
  `call:progress` and calls its host through `call.reverse`, and the host's `progress` function and
  reverse hooks see them as they see a process's, on this thread, inside the call.

### Embedded peers

Use `engine:peer(config)` with a C engine that provides the `peer` object.
Set `mode` and its mode-specific fields. A server takes `namespace`
and `descriptor`. A client takes the selected `advertisement` and
`binding_digest`. The directory of live peers is the caller's: answer each
`peer_directory` event (`{operation, input}`) with the operation's result (for
example from a `lib/ledger` file store). Multiple handles can share one engine
so an application can publish and consume at the same time.
For discovery, set `mode = "directory"` and start `operation = "list"` or
`operation = "select"`. For selection pass a `selection` table with exact
identity and contract, plus an operation or session if needed.

`peer:start(options)` starts publication or one client exchange. Poll
`peer:status()` for readiness or the result. Read `peer:events(timeout_ms, max)`
on the Lua thread and pass a table to `peer:answer` with the `ticket` and one
of `payload` or a structured `error`. Set `payload` to `require("ext_io.json").null`
to approve a review or renewal. For graceful
withdrawal, call `peer:stop()` and drain events until the server reports
`closed` before calling `peer:close()`. Closing a client releases its own
handle. The transport uses same-user Unix sockets on macOS and Linux.
[Ext peer protocol](https://github.com/webong/ext/blob/main/docs/plugin-interoperability.md#embedded-hosts)

## The ledger and the agenda (`ext_io.engine`)

The engine's other C libraries, `ext_ledger` (the graph store, the recorder and the process
supervisor) and `ext_agenda` (workflow graphs), have one interface: objects to open, operations with JSON
in and out. `ext_io.engine` is that interface from Lua and names no library itself. It comes with the
`ext-io-host` rock, whose C module `ext_io.engine.core` loads the library at run time.

```lua
local engine = require("ext_io.engine")

local ledger = engine.Library("ext_ledger") -- EXT_LEDGER_LIBRARY, a path as the second argument, or the loader's
local store = ledger:open("store", { backend = "file", path = "/var/lib/app/graph" })
store:call("register", { schema = { namespace = "app.jobs", version = "1" } })
local watch = ledger:open("watch", { store = store, buffer = 8 })
store:call("apply", { transaction = { namespace = "app.jobs", vertices = { { id = "a", kind = "app.jobs/job" } } } })
local change = watch:call("next", { timeout_ms = 1000 })
watch:close()
store:close()
```

What a library can do is its description (its `interface.json`, `Library.description`):
[the ledger's](../../lib/ledger/README.md#the-library-interface) and [the agenda's](../../lib/agenda/README.md).
A failure raises an error whose `status` is the library's code by name
(`engine.is_engine_error` tells it from others), and `closed` once the object is closed.
`scripts/library-cases.sh lua` runs the cases every language's binding runs on both libraries
(`lib/<library>/testdata/binding/v1/cases.json`).

## Behavior

Behavior matches the Go `jsonline` server: `session.hello` is required first and answered with the
descriptor; frames are at most 24 MiB; envelopes with unknown fields, duplicate keys, trailing
values, non-finite numbers, unpaired surrogates or nesting beyond 64 levels end the stream; each
request is checked for API version, id, identity, contract, operation, surface and deadline, and a
mismatch returns `invalid_request`. Frames are written byte for byte as the Python SDK writes them.

## Tests

`lua tests/run.lua` here (no dependencies; `lua tests/run.lua test_guest` runs one file). The tests
reproduce the shared fixtures (`lib/pledge/testdata/v1/{frame-cases,progress-limiter-cases,model-cases}.json`,
computed by the Go contract) with no exceptions, and cover the router with a scripted host in a
coroutine. `scripts/ext-lua.sh` (with `EXT_LUA` naming the interpreter) runs them, then
`TestLuaGuest` in `pkg/ext-go/engine/plugin/plugintest`, which runs `tests/conformance_guest.lua` through
`process.Start` against the shared conformance suite, and `TestLuaFramesGuest` in
`tests/crosslang`, which runs `tests/frames_guest.lua`, the frames conformance guest of
[docs/plugin-guest-frames.md](https://github.com/webong/ext/blob/main/docs/plugin-guest-frames.md)
(it answers the operations that need a reader of its own with the public error `unsupported`).
CI (the `runtime/lua` (`sdk`) job of `.github/ci/areas.json`) runs that script on Lua 5.1, 5.2, 5.3, 5.4, 5.5 and LuaJIT.

`tests/test_host.lua` checks the host SDK: every case of `lib/pledge/testdata/v1/host-cases.json` on
the reference guest as a process and as a C ABI library, then policies, envelopes, reentry and
ownership. It needs the C module on `package.cpath`, `EXT_HOST_LIBRARY`, `EXT_GO_GUEST` and
`EXT_GO_SHARED`, and is skipped without them (it fails instead with `EXT_HOST_REQUIRED=1`).
`tests/test_source.lua` runs the same cases on the conformance guest as a `lua-source` tree
(`tests/source_guest`), then the digest, text-only loading, the environment and its grants, and the
deadline hook; it needs the C module and `EXT_HOST_LIBRARY`. `tests/test_frames_host.lua` runs
progress events and reverse calls on the frames conformance guest as a process
(`tests/frames_guest.lua`) and as a source tree (`tests/frames_source_guest`), with the same needs.
`tests/test_event_streams.lua` runs the guest's event streams on the shared cases
(`lib/pledge/testdata/v1/stream-cases.json`), and `tests/test_stream_host.lua` a host against them, as
a process and as a source tree (`tests/stream_source_guest`), with the needs of `test_source.lua`.
`scripts/host-cases.sh` builds them all and runs them, and CI (the `runtime/lua` (`hosts`) job of `.github/ci/areas.json`) runs that
on Lua 5.1, 5.4, 5.5 and LuaJIT.

# ext for Ruby (`ext-io`): plugin guest and host SDK

> **Why `ext-io`:** the bare name `ext` is taken on RubyGems (and on crates.io, PyPI and npm), so `ext-io` is the one gem for all of ext's APIs, one namespace per area. `EXT::IO::Guest` and `EXT::IO::Host` are built; `system`, `web` and `int` are planned.

Standard-library-only guest for `ext.io.pc/v1` over JSON lines (Ruby 3.1+). It needs no C and no
native build. Hosts use the Go `pkg/ext-go/cengine/pledge` process host (`OpenProcess`, or any JSON-line client) to run it.
A Ruby program can also host plugins itself with the opt-in [host SDK](#host-sdk-extiohost) on the C engine.

```ruby
require "ext_io/guest"

EXT::IO::Guest.serve_stdio("plugin.json") do |contract, operation, payload|   # or a descriptor Hash
  raise EXT::IO::Guest::RemoteError.new("busy", "try later", retry_after_ms: 250) if operation == "busy"

  payload                      # any JSON value: Hash, Array, String, Symbol, Integer, Float, true, false, nil
end
```

The example uses `plugin.json` for an `ext.io/v1` manifest; callers choose the filename. `serve_stdio` accepts the
manifest or a bare descriptor file by structure. [`examples/echo`](../../examples/plugins/ruby/echo) is a complete
plugin: a manifest whose artifact is `main.rb`, served through `Capability::Router`.

Add `lib` to the load path (`ruby -I pkg/ext-ruby/lib`), build and install the gem
(`gem build ext-io.gemspec`), or install `ext-io-X.Y.Z.gem` from an `ext-ruby-vX.Y.Z` GitHub release
(`gem install --local ext-io-X.Y.Z.gem`; the gems are not on RubyGems yet), or take it with Bundler from
the `dist/ext-ruby` branch: `gem "ext-io", git: "https://github.com/webong/ext", tag: "ext-ruby-X.Y.Z"`. Requiring `"ext_io"` alone loads no area.

The current release is 0.2.0, the first with source guests (`Engine#source`). With Bundler:

```ruby
gem "ext-io", git: "https://github.com/webong/ext", tag: "ext-ruby-0.2.0"
gem "ext-io-host", git: "https://github.com/webong/ext", tag: "ext-ruby-0.2.0" # only for a host
```

- `EXT::IO::Guest.serve_stdio(descriptor, handler = nil, max_call_seconds: 30, redact_errors: false, &block)`:
  serves until EOF. `descriptor` is a Hash or the path of an `ext.io/v1` `plugin.json` (its
  runtime descriptor is derived from identity and contracts) or a bare descriptor file. The handler is the second argument or the
  block: anything that responds to `call(contract, operation, payload)`.
- `Guest.new(descriptor, handler = nil, ...)`, `serve(guest, input, output)`: the same with
  caller-supplied binary streams (a `StringIO` works), for tests. `Guest#invoke(request)` answers
  one decoded request.
- `RemoteError.new(code, message, retry_after_ms: nil)`: sent as the structured error. Any other
  error (a `StandardError`, a `ScriptError` such as `NotImplementedError`, or a
  `SystemStackError`) becomes `provider_error` with its message cut to 4096 bytes; that text
  reaches the host, so pass `redact_errors: true` to send a generic `operation_failed` instead.
  Signals, `exit` and `NoMemoryError` still end the guest.
- `EXT::IO::Guest.current_call`: request id, contract, operation, surface and absolute `deadline`
  (a `Time`) for the in-flight call. Calls are sequential and cannot be interrupted, so long
  handlers should check `remaining` (seconds, a Float).
- `load_descriptor(path)`, `validate_descriptor(hash)`: both raise `ArgumentError`. A descriptor
  given as a Hash is read as JSON first, so symbol keys work.
- `Capability::Router` with `health`, `configuration`, `stream(open:, read:, close:)` and `on`:
  the typed `ext.health`, `ext.configuration` and `ext.stream` contracts, checked before and after
  your code runs (a payload that fails is `invalid_input`).

## Report progress and call the host

A guest served by `serve` can report progress while a call runs and call back into its host.
An operation that reports declares `"progress": true` in the descriptor; the host operations a
guest may call are the descriptor's `reverse` list. Both go through `current_call`:

```ruby
handler = lambda do |contract, operation, payload|
  call = EXT::IO::Guest.current_call
  # Events reach the host in order, before the result. DROPPED is routine: the rate limit the
  # host set dropped it and counts it for the next event.
  call.progress(EXT::IO::Guest::Progress.log("starting"))
  call.progress(EXT::IO::Guest::Progress.fraction(1, 3))
  # The host's refusal or error raises RemoteError with its code (denied, busy, too_large,
  # expired, ...).
  call.reverse.call(["host.svc", "v1"], "sign", payload)
end
```

`call.progress` returns `EXT::IO::Guest::SENT` or `DROPPED` and raises `FrameError` whose `code` is
`unsupported` (the operation did not declare progress, the host asked for no events, or there is
no frame channel: stop reporting), `invalid` (the event breaks the rules; nothing is sent) or
`closed` (the call is over). `call.progress_limits` is the rate the host set, and
`EXT::IO::Guest.split_progress_text` cuts a long line into events that each fit. This guest reads
*inline*: it has no reader of its own, so the thread that waits for the host's answer reads the
connection itself. The host sends nothing but that answer during a call, so this suffices, with
limits: one reverse call at a time, from the handler's thread (`call.reverse.concurrent` is false
and another thread gets `unsupported`); `call.session_reverse` is always `nil`; and the wait ends
with the answer or the end of the connection, since standard input cannot be read with a timeout
(`timeout:` bounds the deadline the host is given). A frame the host may not send ends the
session with `ProtocolError` and the call in flight is not answered; when the input ends during a
call, the call is answered and the session ends. `Guest#invoke(request)` on its own has no frames:
`call.reverse` is `nil`.

### Event streams

`EXT::IO::Guest::EventStreams` serves `ext.stream/v2`
([event streams](../../docs/adr-event-streams.md)): work that outlives one call, whose items are
kept until the host acknowledges them, so a host that lost its connection reads on where it was. The
block gets the parameters and returns the work, which runs on a thread of its own:

```ruby
streams = EXT::IO::Guest::EventStreams.new(lifetime: "process") do |parameters|
  lambda do |stream|
    tail(parameters["path"]) do |line|
      stream.write(line)               # any JSON value; waits while the host is behind
      break if stream.stopping?        # or stream.on_stop { ... }, called when the host asks
    end
  end
end
EXT::IO::Guest.serve_stdio(DESCRIPTOR, EXT::IO::Guest::Capability::Router.new.event_streams(streams))
streams.close
```

`stream.input` waits for the next value the host sends. The work ends the stream by returning
(`done`, or `stopped` when it was asked to stop) or raising: a `RemoteError` reaches the host as it
is, and of any other exception the host sees only the code `failed`. The descriptor declares the
contract's five operations and, so that a host need not poll, `ready` of `ext.stream.signal/v2`
under `reverse`. `capacity:`, `max_items:`, `max_inputs:` and `max_bytes:` bound what is kept.

Behavior matches the Go `jsonline` server and the Python SDK (`pkg/ext-python`): `session.hello`
is required first and answered with the descriptor; frames are at most 24 MiB and read with a
bound; envelopes with unknown fields, duplicate keys, trailing values, non-finite numbers,
unpaired surrogates or nesting beyond 64 levels end the stream; each request is checked for API
version, id, identity, contract, operation, surface and deadline, and a mismatch returns
`invalid_request`. The JSON reader and writer are the SDK's own (the `json` gem is not used):
frames are written compactly with everything outside printable ASCII escaped, byte for byte as
the Python SDK writes them. Standard output carries only protocol frames: file descriptor 1 (and
so `$stdout`, `STDOUT` and child processes) is redirected to standard error.

## Host SDK (`EXT::IO::Host`)

`EXT::IO::Host` (`require "ext_io/host"`) runs plugins from Ruby through the C engine (`lib/pledge`),
which does what a host must get right: admission, the handshake check against the descriptor,
request and response validation, deadlines and the session's lifecycle. It is opt-in and separate
from the guest, as the gem `ext-io-host` (`ext-io-host.gemspec`): one native extension,
`EXT::IO::Host::Native` (`ext/ext_io_host`), which loads the engine's shared library (`libext_pledge_host`,
from an `ext-pledge-vX.Y.Z` release or a CMake build of `lib/pledge`) at run time, so it is built
against the Ruby headers and `ext_pledge_host.h` only. Outside a checkout, install it with
`gem install ext-io-host -- --with-ext_pledge_host-dir=<unpacked ext-pledge release>` (or set
`EXT_HOST_INCLUDE`). `scripts/ext-ruby-host.sh <dir>` builds the extension into
`<dir>/ext_io/host/native.<so|bundle>` for `-I <dir>`. Requiring `"ext_io/guest"` loads neither.

```ruby
require "ext_io/host"

engine = EXT::IO::Host::Engine.new        # EXT_HOST_LIBRARY, or libext_pledge_host on the loader path
engine.process(descriptor, "/opt/plugins/echo/1.0.0/echo") do |host|   # destroyed after the block
  host.start
  host.call({ "name" => "ext.echo", "version" => "v1" }, "echo", { "value" => 7 })  # => {"value"=>7}
end
```

- `Engine.new(path = nil)`: the engine from `path`, `EXT_HOST_LIBRARY`, or `libext_pledge_host` on the
  loader path; it must have host ABI 2 (`LoadError` otherwise). An engine is never unloaded.
- `engine.process(descriptor, executable, arguments:, environment:, working_directory:, stderr_bytes:, verify:, authorize:, sandbox:)`:
  a JSON-line guest started as `executable` (an absolute path, no shell); `environment` entries are
  `NAME=value`, added to a scrubbed base of `PATH`.
- `sandbox:` confines the guest, and everything it starts, to a grant before it runs:
  `{ "grant" => { "filesystem" => [{ "path" => "/opt/echo", "access" => %w[read execute] }] }, "runner" => ["lifecycle.fresh"] }`, with the fields of a
  [confined launch](../../lib/pledge/services.md#confined-launches). The guest then gets only the environment named in
  the launch and the grant, no `PATH`. Nothing runs unconfined instead: `HostError` `unsupported` is a grant
  this machine cannot enforce, `denied` one that does not let the guest itself run, `invalid` a
  malformed one. No driver makes the fresh workspace a grant is for: `runner` says the caller does, and
  `accept` in its place does without. `boundary` says what confines a started guest: the sandbox's report,
  or `process` for one with the user's whole authority and `in-process` for a library.
- `engine.shared_library(descriptor, path, verify:, authorize:)`: a guest library that exports the C
  ABI of `ext_pledge_guest.h`, loaded when the host starts, after `verify`, and never unloaded. Its
  native code runs in this process with its full access.
- `verify` and `authorize` are callables that receive the decoded JSON and return truthy to allow;
  absent allows, and an exception denies. A policy may not use the host it decides for: a call to
  it from inside the policy raises `HostError` `invalid`.
- `start(timeout = 3.0)`, `call(contract, operation, payload = nil, timeout: 3.0)` (the payload),
  `invoke(envelope, timeout: 3.0)` (JSON strings in and out), `drain(timeout)`, `close`, `state`,
  `stderr`, `destroy`, `destroyed?`. With a block, `process` and `shared_library` yield the host and
  destroy it afterwards; garbage collection frees an unreachable one.
- A domain error raises `EXT::IO::Guest::RemoteError` (also `EXT::IO::Host::RemoteError`); a host
  failure raises `EXT::IO::Host::HostError`, whose `status` is the engine's status by name
  (`denied`, `closed`, `timeout` ...).
- `call(contract, operation, payload, timeout:, events_per_second: 0, bytes_per_second: 0) { |event| ... }`
  (or `progress:`, anything that responds to `call`) passes the progress events of an operation
  that declares them to the block as they come, each a Hash (`"kind"`, and `"stream"`, `"text"`,
  `"completed"`, `"total"` or `"dropped"`), on the calling thread and before the call returns; the
  last counts the events the limits dropped. Zero rates are the engine's defaults (50 events and
  65536 bytes a second). What the block raises stops its events and is raised once the call has
  returned.

Every call that can block runs on a native helper thread while the calling Ruby thread waits
without the global VM lock, so other threads keep running and may call the same host; the engine
serializes a host's calls itself. An interrupt that raises (`Thread#raise`, `Thread#kill`, Ctrl-C)
cancels the call in progress through the engine, and is raised once the call has ended; one that
does not, such as a signal trap or a child process ending, runs and the call goes on. The engine
runs policies on the thread making the call, the helper, which hands each to the waiting Ruby
thread to run with the lock.

Reverse calls, progress events and the guest registry run the same way: every host is in the
engine's caller-thread mode (`ext_pledge_host_set_reverse_mode`), so a hook or a progress block runs
on the Ruby thread of a call that waits on the host, never on an engine thread.

- `host.serve(authorize:, handle:, timeout:, max_payload_bytes:, max_in_flight:)`, before `start`,
  offers the plugin the operations its descriptor lists under `reverse`. The hooks get an
  `EXT::IO::Host::ReverseCall` (`request`, `remaining`); `handle` returns a JSON value, or raises
  `RemoteError` for an error the plugin receives unchanged. A request made between calls waits for
  the next call or `host.serve_reverse(timeout)`, which returns true once it served one.
- `EXT::IO::Host::Registry.new(engine)` composes guests: `host.attach(registry, authorize:)` (in place
  of `serve`) makes a host a source whose plugin's reverse calls are served by forward calls to the
  hosts `registry.register(contract, host)` names, along the edges `registry.route(from, to)`
  declares. Undeclared edges are `reverse_undeclared`, unregistered targets `reverse_unavailable`,
  and a call that would re-enter a host on its call chain `denied`. A registry keeps its targets
  alive, and a destroyed host leaves it.

### Read an event stream

```ruby
host.open_stream({ "path" => "/var/log/app.log" }) do |stream|
  stream.each { |item| store(item.seq, item.value) }  # acknowledged once the block returns
end                                                   # a failed stream raises its RemoteError
```

`stream.read(timeout:, limit:)` with `stream.ack(seq)` is the same by hand, `stream.send_input(value)`
gives the work input and `stream.stop` asks it to end, from any thread. To read on after a lost
session, keep `stream.position` with the number of the last item stored and call
`host.resume_stream(id, after:, input:)` on the next one. Leaving the block only releases the stream
here; `stream.close` has the guest forget it. The engine takes the guest's signals itself, so this
needs no `serve`. An interrupt is raised within about a second.

### Source guests in this process

`engine.source(descriptor, directory, digest, verify: nil, authorize: nil)` runs a `ruby-source`
guest: a package whose artifact is a tree of Ruby source, evaluated in this process instead of a
child process ([source guests](../../docs/adr-source-guests.md),
[runtime guide](../../docs/plugin-runtimes.md#source-guests-in-other-interpreters)). The last
value of the tree's `init.rb` is the same `EXT::IO::Guest::Guest` a JSON-line guest serves over
stdio:

```ruby
# init.rb, at the root of the tree
require_relative "lib/handler"          # lib/handler.rb in the same tree

EXT::IO::Guest::Guest.new(DESCRIPTOR, MyGuest::Handler.new, redact_errors: true)
```

```ruby
engine.source(descriptor, "/opt/plugins/echo/1.0.0/tree", digest) { |h| h.start }
```

- `directory` is the tree's absolute path and `digest` its directory digest, the 64 lowercase
  hexadecimal digits a manifest records as a tree artifact's `sha256` (`engine.directory_digest(path)`
  computes it). Pass a tree the host has verified. When the host starts, after `verify`, the tree is
  read once into memory and held to the digest (`mismatch` otherwise), and its files are evaluated
  from those bytes: links and special files are refused, and `max_source_bytes` (16 MiB) and
  `max_source_files` (4096) bound it.
- Inside the tree, `require_relative` loads the tree's own files, each once. Each file is compiled
  as a file of its own with a refinement that does this, so `require_relative` everywhere else in
  the process is Ruby's. `__dir__` names no directory on disk.
- Ruby has one set of constants. Before a tree is evaluated, its files are parsed for the classes,
  modules and constants they define and the methods they define at the top level, and a tree
  that would define one this process already has (from the host or another tree) is refused
  rather than reopen it. A module that only holds other classes and modules is a namespace trees
  may share.
- A tree is evaluated once per process, and every host of it shares its Guest.
- The guest has this process's full access, shares its gems, is never unloaded, and cannot be
  stopped at its deadline. Its handler must watch `EXT::IO::Guest.current_call.remaining`. Run
  in-process only the packages the host has chosen to; one that arrives from elsewhere is better
  run as a process session, which stays warm while it is open.
- Progress and reverse calls work as over stdio: the tree's handler reports through
  `call.progress` and calls its host through `call.reverse`, and the host's progress block and
  reverse hooks see them as they see a process's. The guest's invoke runs on the Ruby thread that
  made the call, so it hands each frame back to the helper making the engine call, and runs the
  hooks the frame brings meanwhile.

### Embedded peers

Use `Engine#peer(mode:, **options)` with a C engine that provides the `peer`
object. The directory of live peers is the caller's: answer each
`peer_directory` event (`{operation, input}`) with the operation's result (for
example from a `lib/ledger` file store).
Pass `namespace:` and `descriptor:` for a server, or the selected
`advertisement:` and `binding_digest:` for a client. Multiple handles can
share one engine so an application can publish and consume at the same time.
For discovery, open `mode: "directory"` and start `operation: "list"` or
`operation: "select"`. For selection supply `selection:` with exact identity
and contract, plus an operation or session if needed.

`Peer#start` starts publication or one client exchange. Poll `status` for
readiness or the result, and use `events(timeout_ms:, max:)` and
`answer(ticket:, payload: ...)` or `answer(ticket:, error: ...)` on the Ruby
thread. Answer an approved review or renewal with `payload: nil`. The
application reviews the provider and decides which operations to run.
For graceful withdrawal call `stop` and drain events until the server reports
`closed` before calling `close`. Closing a client releases only its own handle.
The transport uses same-user Unix sockets on macOS and Linux.
[Ext peer protocol](https://github.com/webong/ext/blob/main/docs/plugin-interoperability.md#embedded-hosts)

## The ledger and the agenda (`EXT::IO::Engine`)

The engine's other C libraries, `ext_ledger` (the graph store, the recorder and the process
supervisor) and `ext_agenda` (workflow graphs), have one interface: objects to open, operations with JSON
in and out. `require "ext_io/engine"` is that interface from Ruby, and names no library itself. It comes
with `ext-io` and needs no native build: it uses Fiddle, which ships with Ruby (since 3.5 as a bundled
gem, so a program that uses Bundler adds `gem "fiddle"`).

```ruby
ledger = EXT::IO::Engine::Library.new("ext_ledger") # EXT_LEDGER_LIBRARY, a path as the second argument, or the loader's
ledger.open("store", backend: "file", path: "/var/lib/app/graph") do |store|
  store.call("register", schema: { namespace: "app.jobs", version: "1" })
  ledger.open("watch", store: store, buffer: 8) do |watch|
    store.call("apply", transaction: { namespace: "app.jobs", vertices: [{ id: "a", kind: "app.jobs/job" }] })
    change = watch.call("next", timeout_ms: 1000)
  end
end
```

What a library can do is its description (its `interface.json`, `Library#description`):
[the ledger's](../../lib/ledger/README.md#the-library-interface) and [the agenda's](../../lib/agenda/README.md).
A failure is an `EngineError` whose `status` is the library's code by name
(`not_found`, `busy`, ...), and `closed` once the object is closed. A call that waits lets other threads
run. `scripts/library-cases.sh ruby` runs the cases every language's binding runs on both libraries
(`lib/<library>/testdata/binding/v1/cases.json`).

## Tests

`ruby test/all.rb` here (Minitest, bundled with Ruby) runs:

- `test/test_fixtures.rb`: the shared fixtures
  (`lib/pledge/testdata/v1/{frame-cases,progress-limiter-cases,model-cases}.json`, computed by the
  Go contract), with no exceptions;
- `test/test_guest.rb`, `test/test_capability.rb`, `test/test_serve_frames.rb`: the cases of the
  Python SDK's tests, the router driven by a host on pipes;
- `test/test_example.rb`: the example plugin and its manifest digest;
- `test/test_host.rb`: the host SDK, with every case of `lib/pledge/testdata/v1/host-cases.json`
  on the reference guest as a process and as a C ABI library, then threads, interrupts, policies,
  envelopes and ownership. It needs the extension on the load path, `EXT_HOST_LIBRARY`,
  `EXT_GO_GUEST` and `EXT_GO_SHARED`, and is skipped without them (it fails instead with
  `EXT_HOST_REQUIRED=1`); `scripts/host-cases.sh` builds them all and runs it, on Ruby 3.1, 3.4
  and 4.0 in CI (the `runtime/ruby` (`hosts`) job of `.github/ci/areas.json`).
- `test/test_source.rb`: the same cases on the conformance guest as a `ruby-source` tree
  (`test/testdata/source_guest`), then the digest, the tree's bounds and links, `require_relative`
  inside and outside the tree, one evaluation per tree and the refusal of a tree that would
  redefine what this process has. It needs the extension and `EXT_HOST_LIBRARY`;
  `scripts/host-cases.sh` runs it too.
- `test/test_frames_host.rb`: progress events and reverse calls on the frames conformance guest as
  a process (`test/frames_guest.rb`) and as a source tree (`test/testdata/frames_source_guest`),
  with the same needs;
- `test/test_event_streams.rb` and `test/test_stream_host.rb`: event streams, the guest's on the
  shared cases and the host's on a guest as a process and as a source tree.

`test/frames_guest.rb` is the frames conformance guest of
[docs/plugin-guest-frames.md](https://github.com/webong/ext/blob/main/docs/plugin-guest-frames.md)
(it answers the operations that need a reader of its own with the public error `unsupported`).
The Go suite in `pkg/ext-go/engine/plugin/plugintest` (`TestRubyGuest`, `TestRubyUnitTests`) runs
`test/conformance_guest.rb` through `process.Start` against the shared conformance fixtures; set
`EXT_RUBY` to an interpreter's absolute path to choose one. CI (the `runtime/ruby` (`sdk`) job of `.github/ci/areas.json`) runs
all of this on Ruby 3.1 through the latest.

### Coordinating package writes

`Engine#package_writer` holds the C engine's cooperating writer for an Ext home:

```ruby
engine = EXT::IO::Host::Engine.new
result = engine.package_writer("/path/to/ext-home") do
  # Plan, publish and update approval in this scope.
  :done
end
```

The block result is returned, and `ensure` closes the native handle even when
the block raises. Without a block, the returned handle must be closed explicitly
with `close` (idempotent). Pass the Ext home, not its `packages` subdirectory.
The C engine uses the same `.package-write.lock` directory as the CLI and CTX.
Contention and stale directories raise `HostError` with status `exists`; locks
are never stolen. Releasing a replacement owned by another writer fails with
`mismatch` without removing it. An abrupt exit leaves a stale lock: establish
that the former owner stopped before manual recovery. Store/trust calls do not
lock implicitly. This requires a library exposing the `package_writer` object;
older engines without the described interface report `unsupported` on this API.
The host conformance suite includes block cleanup, contention, replacement
ownership and abrupt-child-exit checks.

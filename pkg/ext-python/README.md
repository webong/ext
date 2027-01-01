# ext for Python (`ext-io`): plugin guest and host SDK

> **Why `ext-io`:** the bare name `ext` is taken on crates.io, PyPI and npm, so `ext-io` is the one package for all of ext's APIs, one namespace per area. Only `guest` and `host` are built; `system`, `web` and `int` are reserved names, added when someone needs them.

Standard-library-only guest for `ext.io.pc/v1` over JSON lines (Python 3.8+).
Any ext host runs it, including the Go `pkg/ext-go/cengine/pledge` process host (`OpenProcess`) and the Python host
below, or any JSON-line client.

```python
from ext_io import guest

def handler(contract, operation, payload):
    if operation == "busy":
        raise guest.RemoteError("busy", "try later", retry_after_ms=250)
    return payload                      # any JSON-serializable value

guest.serve_stdio("plugin.json", handler)   # or a descriptor dict
```

The example uses `plugin.json`; callers choose the manifest filename. `serve_stdio` accepts the manifest or a bare descriptor file by structure, so only the
file name in your code changes.

Import `ext_io.guest` from this directory (add it to `PYTHONPATH`, or `pip install` it).

The current release is 0.2.0, the first with source guests (`Engine.source`), from the `dist/ext-python`
branch or the `ext-python-v0.2.0` GitHub release's wheel:

```sh
pip install "ext-io @ git+https://github.com/webong/ext@ext-python-0.2.0"
# or
pip install https://github.com/webong/ext/releases/download/ext-python-v0.2.0/ext_io-0.2.0-py3-none-any.whl
```

- `serve_stdio(descriptor, handler, max_call_seconds=30, redact_errors=False)`:
  serves until EOF. `descriptor` is a dict or the path of an `ext.io/v1`
  `plugin.json` (its runtime descriptor is derived from identity and contracts) or a bare descriptor file.
- `Guest(descriptor, handler, ...)`, `serve(guest, stdin, stdout)`: the same
  with caller-supplied binary streams, for tests.
- `RemoteError(code, message, retry_after_ms=None)`: sent as the structured
  error. Any other exception becomes `provider_error` with `str(exc)` cut to
  4096 bytes; that text reaches the host, so pass `redact_errors=True` to send
  a generic `operation_failed` instead.
- `current_call()`: request id, contract, operation, surface and absolute
  `deadline` for the in-flight call. Calls are sequential and cannot be
  interrupted, so long handlers should check `remaining()`.
- `load_descriptor(path)`, `validate_descriptor(d)`.

## Report progress and call the host

A guest served by `serve` can report progress while a call runs and call back into its host.
An operation that reports declares `"progress": true` in the descriptor; the host operations a
guest may call are the descriptor's `reverse` list. Both go through `current_call()`:

```python
def handler(contract, operation, payload):
    call = guest.current_call()
    # Events reach the host in order, before the result. DROPPED is routine: the rate limit the
    # host set dropped it and counts it for the next event.
    call.progress(guest.Progress.log("starting"))
    call.progress(guest.Progress.fraction(1, 3))
    # The host's refusal or error raises RemoteError with its code (denied, busy, too_large,
    # expired, ...).
    return call.reverse.call(("host.svc", "v1"), "sign", payload)
```

`call.progress` raises `FrameError` whose `code` is `unsupported` (the operation did not
declare progress, the host asked for no events, or there is no frame channel: stop reporting),
`invalid` (the event breaks the rules; nothing is sent) or `closed` (the call is over).
`call.progress_limits` is the rate the host set, and `split_progress_text` cuts a long line into
events that each fit. This guest reads *inline*: it has no reader of its own, so the thread that
waits for the host's answer reads the connection itself. The host sends nothing but that answer
during a call, so this suffices, with limits: one reverse call at a time, from the handler's
thread (`call.reverse.concurrent` is false and another thread gets `unsupported`);
`call.session_reverse` is always `None`; and the wait ends with the answer or the end of the
connection, since standard input cannot be read with a timeout (`timeout=` bounds the deadline
the host is given). A frame the host may not send ends the session with `ProtocolError` and the
call in flight is not answered; when the input ends during a call, the call is answered and the
session ends. `Guest.invoke(request)` on its own has no frames: `call.reverse` is `None`.

### Event streams

`guest.EventStreams` serves `ext.stream/v2`
([event streams](../../docs/adr-event-streams.md)): work that outlives one call, whose items are
kept until the host acknowledges them, so a host that lost its connection reads on where it was.
`open_(parameters)` returns the work, which runs on a thread of its own:

```python
def open_(parameters):
    def work(stream):
        for line in tail(parameters["path"]):
            stream.write(line)              # any JSON value; waits while the host is behind
            if stream.stopping:             # or stream.on_stop(f), called when the host asks
                return
    return work

with guest.EventStreams(open_, lifetime="process") as streams:
    guest.serve_stdio(DESCRIPTOR, guest.capability.Router().event_streams(streams))
```

`stream.input()` waits for the next value the host sends. The work ends the stream by returning
(`done`, or `stopped` when it was asked to stop) or raising: a `RemoteError` reaches the host as it
is, and of any other exception the host sees only the code `failed`. The descriptor declares the
contract's five operations and, so that a host need not poll, `ready` of `ext.stream.signal/v2`
under `reverse`. `capacity`, `max_items`, `max_inputs` and `max_bytes` bound what is kept.

A stream can outlive the guest too, when its work keeps each item on disk before it writes it:
`EventStreams(open_, lifetime="durable", restore=restore, forget=forget)`. `restore(id, after)` returns the
work of a stream the host had from an earlier guest, whose first `write` is item `after + 1`, or
raises `RemoteError("not_found", ...)`; `forget(id)` is called once the host closed the stream.
[The test runner](../../examples/test-runner) does this.

`tests/test_fixtures.py` reproduces the shared fixtures
(`lib/pledge/testdata/v1/{frame-cases,progress-limiter-cases,model-cases}.json`, computed by the
Go contract) with no exceptions, `tests/test_serve_frames.py` covers the router, and
`tests/frames_guest.py` is the frames conformance guest of
[docs/plugin-guest-frames.md](https://github.com/webong/ext/blob/main/docs/plugin-guest-frames.md), which
`scripts/plugin-crosslang.sh` runs through the Go session and the C engine (it answers the
operations that need a reader of its own with the public error `unsupported`).

Behavior matches the Go `jsonline` server: `session.hello` is required first and
answered with the descriptor; frames are at most 24 MiB and read with a bound;
envelopes with unknown fields, duplicate keys, trailing values, non-finite
numbers, unpaired surrogates or nesting beyond 64 levels end the stream; each
request is checked for API version, id, identity, contract, operation, surface
and deadline, and a mismatch returns `invalid_request`. Stdout carries only
protocol frames: file descriptor 1 and `sys.stdout` are redirected to stderr.

Tests: `python3 -I -m unittest discover -s tests` here (CI runs it), and the Go suite in
`pkg/ext-go/engine/plugin/plugintest` (`TestPythonGuest`) runs this guest through
`process.Start` against the shared conformance fixtures.

## Host plugins from Python

`ext_io.host` runs plugins through the C engine (`lib/pledge`), so a Python program can host any
ext plugin, whatever language it is written in. The engine does what a host must get right:
admission, the handshake check against the descriptor, request and response validation,
deadlines and the session's lifecycle. The module only moves bytes and policy decisions across
`ctypes`, so it is still standard library only, but it needs the engine's shared library,
`libext_pledge_host`. Take it from an `ext-pledge-vX.Y.Z` release (`lib/libext_pledge_host.so`, `lib/libext_pledge_host.dylib`
or `bin/ext_pledge_host.dll` in the archive for your platform), or build it with
`cmake -S lib/pledge -B build -DEXT_BUILD_SHARED=ON`, and point `EXT_HOST_LIBRARY` at it, or pass its path
to `Engine`. Importing the guest (`ext_io.guest`)
never loads the host.

```python
from ext_io import guest, host

engine = host.Engine()                                   # EXT_HOST_LIBRARY, or the loader path
descriptor = guest.load_descriptor("plugin.json")
contract = {"name": "ext.echo", "version": "v1"}

# A JSON-line guest, started as a child process (an absolute path, no shell).
with engine.process(descriptor, "/opt/plugins/echo/1.0.0/echo",
                    verify=lambda d: d["identity"]["id"] == "example/echo",
                    authorize=lambda request: request["operation"] == "echo") as h:
    h.start(timeout=3.0)
    print(h.call(contract, "echo", {"value": 7}))         # {'value': 7}

# A guest built as a C ABI library (ext_pledge_guest.h): C, C++, Rust, Zig, Go c-shared or Swift.
with engine.shared_library(descriptor, "/opt/plugins/echo/1.0.0/libecho.so") as h:
    h.start()
    try:
        h.call(contract, "busy")
    except guest.RemoteError as e:                       # a domain error from the plugin
        print(e.code, e.message)
    except host.HostError as e:                           # a host failure: e.status is "denied", "closed" ...
        print(e.status)
```

- `verify(descriptor)` runs before the guest starts and `authorize(request)` before each call;
  each returns True to allow, gets the JSON as a dict, and an exception denies. They run on the
  calling thread and must not call back into the host.
- `engine.process(..., sandbox=...)` confines the guest, and everything it starts, to a grant before it runs:
  `{"grant": {"filesystem": [{"path": "/opt/echo", "access": ["read", "execute"]}]}, "runner": ["lifecycle.fresh"]}`, with the fields of a
  [confined launch](../../lib/pledge/services.md#confined-launches). The guest then gets only the environment named in
  the launch and the grant, no `PATH`. Nothing runs unconfined instead: `HostError` `unsupported` is a grant
  this machine cannot enforce, `denied` one that does not let the guest itself run, `invalid` a
  malformed one. No driver makes the fresh workspace a grant is for: `runner` says the caller does, and
  `accept` in its place does without. `h.boundary()` says what confines a started guest: the sandbox's report,
  or `process` for one with the user's whole authority and `in-process` for a library.
- `call` returns the payload, or raises `guest.RemoteError` for a domain error and
  `host.HostError` for a host failure. `invoke` sends and returns complete envelopes as bytes.
- `h.call(contract, operation, payload, progress=events.append, events_per_second=0,
  bytes_per_second=0)` passes the progress events of an operation that declares them to
  `progress` as they come, each a dict (`kind`, and `stream`, `text`, `completed`, `total` or
  `dropped`), before the call returns; the last counts the events the limits dropped. Zero rates
  are the engine's defaults (50 events and 65536 bytes a second). What `progress` raises stops its
  events and is raised once the call has returned.
- Calls may come from several threads; the engine serializes them for a process or a shared
  library, and `ctypes` releases the GIL while a call runs. `close` aborts, `drain` waits for the
  calls in flight, and leaving the `with` block (or `destroy`) frees the host.
- A shared library is loaded when the host starts, after `verify`, and is never unloaded. Its
  code runs in this process with the process's full access.
- `h.serve(authorize, handle, timeout=None, max_payload_bytes=0, max_in_flight=0)`, before
  `start`, offers the plugin the operations its descriptor lists under `reverse`. The engine admits
  or refuses each request with a stable code; `authorize(call)` and `handle(call)` get a
  `host.ReverseCall` (`request`, `remaining`, `canceled()`) on an engine thread. `handle` returns a
  JSON value, or raises `guest.RemoteError` for an error the plugin receives unchanged.
- `host.Registry(engine)` composes guests: `h.attach(registry, authorize)` (in place of `serve`)
  makes a host a source whose plugin's reverse calls are served by forward calls to the hosts
  `registry.register(contract, h)` names, along the edges `registry.route(source, target)`
  declares. Undeclared edges are `reverse_undeclared`, unregistered targets `reverse_unavailable`,
  and a call that would re-enter a host on its call chain `denied`. A destroyed host leaves the
  registry.

### Read an event stream

```python
with h.open_stream({"path": "/var/log/app.log"}) as stream:
    for item in stream:                 # to the end; a failed stream raises its RemoteError
        store(item.seq, item.value)     # acknowledged when the next item is asked for
```

`stream.read(timeout, limit)` with `stream.ack(seq)` is the same by hand, `stream.send(value)` gives
the work input and `stream.stop()` asks it to end, from any thread. To read on after a lost session,
keep `stream.position` with the number of the last item stored and call
`h.resume_stream(id, after, input)` on the next one. Leaving the `with` block only releases the
stream here; `stream.close()` has the guest forget it. The engine takes the guest's signals itself,
so this needs no `serve`.

`tests/test_host.py` runs the shared host cases (`lib/pledge/testdata/v1/host-cases.json`), the
same file the Go host is held to, on the reference guest as a child process and as a C ABI
library, and the reverse services and the shared registry cases (`registry-cases.json`) against
the engine's scripted guests (`EXT_REVERSE_TEST_GUEST`, `EXT_REGISTRY_TEST_GUEST`). `scripts/host-cases.sh` builds the engine and both guests and runs it, on Linux, macOS and
Windows (the engine built with MinGW-w64 or MSVC).
`tests/test_source.py` runs the same cases on the conformance guest as a `python-source` tree
(`tests/testdata/source_guest`), then the digest, the tree's bounds and links, the package a tree
is imported as and one import per tree; it needs `EXT_HOST_LIBRARY`, and `scripts/host-cases.sh`
runs it too. `tests/test_frames_host.py` runs progress events and reverse calls on the frames
conformance guest as a process (`tests/frames_guest.py`) and as a source tree
(`tests/testdata/frames_source_guest`), and `tests/test_stream_host.py` event streams both ways.


### Source guests in this process

`engine.source(descriptor, directory, digest, verify=None, authorize=None)` runs a `python-source`
guest: a package whose artifact is a tree of Python source, imported in this process instead of a
child process ([source guests](../../docs/adr-source-guests.md),
[runtime guide](../../docs/plugin-runtimes.md#source-guests-in-other-interpreters)). The tree's
root `__init__.py` sets `GUEST` to the same `Guest` a JSON-line guest serves over stdio:

```python
# __init__.py, at the root of the tree
from ext_io import guest
from .handler import handle            # handler.py in the same tree

GUEST = guest.Guest(DESCRIPTOR, handle, redact_errors=True)
```

```python
with engine.source(descriptor, "/opt/plugins/echo/1.0.0/tree", digest) as h:
    h.start()
```

- `directory` is the tree's absolute path and `digest` its directory digest, the 64 lowercase
  hexadecimal digits a manifest records as a tree artifact's `sha256` (`engine.directory_digest(path)`
  computes it). Pass a tree the host has verified. When the host starts, after `verify`, the tree is
  read once into memory and held to the digest (`mismatch` otherwise), and its modules are imported
  from those bytes, never from disk: links and special files are refused, and
  `max_source_bytes` (16 MiB) and `max_source_files` (4096) bound it.
- The tree is imported as a package of its own (`_ext_source_<digest prefix>`), so its modules
  import each other relatively and two trees with modules of the same name do not collide.
  Libraries outside the tree are this process's: one copy each, shared with the host and every
  other guest.
- A tree is imported once per process, and every host of it shares its `GUEST`.
- Python has no boundary inside a process: the guest has this process's full access
  (subinterpreters are not a security boundary), is never unloaded, and cannot be stopped at its
  deadline. Its handler must watch `guest.current_call().remaining()`. Run in-process only the
  packages the host has chosen to; one that arrives from elsewhere is better run as a process
  session, which stays warm while it is open.
- Progress and reverse calls work as over stdio: the tree's handler reports through
  `call.progress` and calls its host through `call.reverse`, and the host's `progress` callback
  and reverse hooks see them as they see a process's.

## The ledger and the agenda (`ext_io.engine`)

The engine's other C libraries, `ext_ledger` (the graph store, the recorder and the process
supervisor) and `ext_agenda` (workflow graphs), have one interface: objects to open, operations with JSON
in and out. `ext_io.engine` is that interface from Python, with the standard library only, and names no
library itself:

```python
from ext_io import engine

ledger = engine.Library("ext_ledger")   # EXT_LEDGER_LIBRARY, a path as the second argument, or the loader's
with ledger.open("store", backend="file", path="/var/lib/app/graph") as store:
    store.call("register", schema={"namespace": "app.jobs", "version": "1"})
    with ledger.open("watch", store=store, buffer=8) as watch:
        store.call("apply", transaction={"namespace": "app.jobs", "vertices": [{"id": "a", "kind": "app.jobs/job"}]})
        change = watch.call("next", timeout_ms=1000)
```

What a library can do is its description (its `interface.json`, `Library.description`):
[the ledger's](../../lib/ledger/README.md#the-library-interface) and [the agenda's](../../lib/agenda/README.md).
A failure is an `EngineError` whose `status` is the library's code by name
(`not_found`, `busy`, ...), and `closed` once the object is closed. A call that waits holds up no other
thread. `scripts/library-cases.sh python` runs the cases every language's binding runs on both libraries
(`lib/<library>/testdata/binding/v1/cases.json`).

### Coordinating package writes

With a C library that exposes `package_writer`, hold a native writer across your
package planning, publication and approval changes:

```python
from ext_io import host

engine = host.Engine()
with engine.package_writer("/path/to/ext-home"):
    # Perform your package/trust workflow through the engine here.
    pass
```

The argument is the Ext home, not its `packages` subdirectory. The C handle uses
the same `.package-write.lock` directory as the CLI and CTX. Acquisition fails
immediately with `HostError.status == "exists"` for a competing or stale lock;
there is no automatic recovery or waiting. Context exit releases it, including
when your code raises. An abrupt process exit leaves a stale lock; establish that
the old writer has stopped before removing it. Close checks directory identity
and refuses to delete a replacement owned by another writer. This coordinates
cooperating clients only; store and trust APIs do not lock implicitly. Guest
imports remain independent of the native engine.

`scripts/host-cases.sh` includes the Python writer regressions alongside the
shared host/session cases when Python is selected.

### Embedded peers

Use `engine.peer(mode, **options)` with a C engine that exposes the described
`peer` object. The directory of live peers is the caller's: answer each
`peer_directory` event (`{operation, input}`) with the operation's result (for
example from a `lib/ledger` file store). The native transport supports macOS
and Linux.

The peer object exposes `start()`, `status()`, `events()`, `answer()`,
`stop()`, and `close()`. Drain events on a thread that can apply the app's
policy. A publisher answers each review and invokes only the requests it
authorizes. For review and renewal, return `answer(ticket, payload=None)`
on approval or `answer(ticket, error={"code": "denied", "message": ...})`
on denial. Check the invocation's `deadline_ms` before dispatching and keep
the work within that deadline. For orderly withdrawal, call `stop()` and continue draining
until the state is `closed` before releasing the handle. The context manager
releases the handle, including when the application raises an exception.

See the [shared peer cases](../../lib/pledge/testdata/v1/peer-cases.md) to run
the Python SDK against an independent publisher or consumer.

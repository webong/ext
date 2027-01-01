# EXT.IO.Host

The ext plugin host for .NET: runs `ext.io.pc/v1` plugins through the ext C engine (`lib/pledge`),
which does what a host must get right: admission, the handshake check against the descriptor,
request and response validation, deadlines and the session's lifecycle. This package only moves
bytes and policy decisions across P/Invoke. It loads the engine's shared library (`libext_pledge_host`,
`ext_pledge_host.dll` on Windows, from an `ext-pledge-vX.Y.Z` release or a CMake build of `lib/pledge`) at
run time, so it carries no native code of its own. `net8.0`, any OS the engine is built for.

```csharp
using System.Text.Json.Nodes;
using EXT.IO.Host;

var engine = new Engine();                      // EXT_HOST_LIBRARY, or libext_pledge_host on the loader path
using var host = engine.Process(descriptor, "/opt/plugins/echo/1.0.0/echo");
host.Start();
var result = host.Call("ext.echo", "v1", "echo", new JsonObject { ["value"] = 7 });   // {"value":7}
```

- `new Engine(string? path = null)`: the engine from `path`, `EXT_HOST_LIBRARY`, or `libext_pledge_host`
  on the loader path; it must have host ABI 2 (`DllNotFoundException` otherwise). An engine is
  never unloaded.
- `engine.Process(descriptor, executable, arguments, environment, workingDirectory, stderrBytes, verify, authorize, sandbox)`:
  a JSON-line guest started as `executable` (an absolute path, no shell); `environment` entries are
  `NAME=value`, added to a scrubbed base of `PATH`.
- `sandbox` confines the guest, and everything it starts, to a grant before it runs:
  `{"grant": {"filesystem": [{"path": "/opt/echo", "access": ["read", "execute"]}]}, "runner": ["lifecycle.fresh"]}`, with the fields of a
  [confined launch](../../../lib/pledge/services.md#confined-launches). The guest then gets only the environment named in
  the launch and the grant, no `PATH`. Nothing runs unconfined instead: `HostException` `unsupported` is a grant
  this machine cannot enforce, `denied` one that does not let the guest itself run, `invalid` a
  malformed one. No driver makes the fresh workspace a grant is for: `runner` says the caller does, and
  `accept` in its place does without. `Boundary()` says what confines a started guest: the sandbox's report,
  or `process` for one with the user's whole authority and `in-process` for a library.
- `engine.SharedLibrary(descriptor, path, verify, authorize)`: a guest library that exports the C
  ABI of `ext_pledge_guest.h`, loaded when the host starts, after `verify`, and never unloaded. Its native
  code runs in this process with its full access.
- `engine.Socket(socket, descriptor, ownClock, verify, authorize)`: a guest at the other end of a
  connected stream socket, such as one in a virtual machine. The host works on a handle of its own, and
  `socket` is disposed. Without
  a `descriptor` it takes the guest's own, and `verify` decides on that one before any call. Set
  `ownClock` when the guest's clock is not this machine's.
- `verify` and `authorize` are `Policy` delegates that receive the decoded JSON and return true to
  allow; null allows, and an exception denies. A policy may not use the host it decides for: a call
  to it from inside the policy throws `HostException` `invalid`.
- `Start`, `Call(contractName, contractVersion, operation, payload, timeout, token)` (the payload,
  or null), `Invoke` (UTF-8 envelopes in and out), `Drain`, `Close`, `State`, `Stderr`, `Dispose`.
  Timeouts default to 3 seconds. A `CancellationToken` cancels the call in progress ("canceled").
- A domain error throws `RemoteException` (`ErrorCode`, `Message`, `RetryAfterMilliseconds`); a host
  failure throws `HostException`, whose `Status` is the engine's status by name (`denied`, `closed`,
  `timeout` ...).
- `host.Serve(new ReverseServices(authorize, handle) { Timeout, MaxPayloadBytes, MaxInFlight })`,
  before `Start`, offers the plugin the operations its descriptor lists under `reverse`. The engine
  admits or refuses each request with a stable code; the delegates get a `ReverseCall` (`Request`,
  `Remaining`, `Canceled`) on an engine thread, and `handle`'s `RemoteException` reaches the plugin
  unchanged.
- `new Registry(engine)` composes guests: `host.Attach(registry, new ReverseServices(authorize, null))`
  (in place of `Serve`) makes a host a source whose plugin's reverse calls are served by forward calls
  to the hosts `registry.Register(name, version, host)` names, along the edges
  `registry.Route(from, to)` declares. Undeclared edges are `reverse_undeclared`, unregistered targets
  `reverse_unavailable`, and a call that would re-enter a host on its call chain `denied`. A disposed
  host leaves the registry; the native registry is freed once neither it nor any host can use it.

Package mutations can coordinate with the CLI and other hosts through the native
writer handle. Hold it across the entire read/modify/write operation:

```csharp
using (var writer = engine.PackageWriter(extHome))
{
    // Read and update installed packages and approvals here.
}
```

This acquires `EXT_HOME/.package-write.lock` without waiting. Contention raises
`HostException` with status `exists`; an abandoned lock is never removed by age.
`Dispose` is idempotent and reports `mismatch` if another directory replaced the
owned lock, preserving that replacement. Always use a `using` scope: finalization
is only a fallback, and abrupt process termination leaves the lock in place.
The engine must expose the described `package_writer` object (older engines report
`unsupported` when opening a writer).

## Event streams

```csharp
using var stream = host.OpenStream(new JsonObject { ["path"] = "/var/log/app.log" });
foreach (var item in stream.ReadAll())   // a failed stream throws its RemoteException
{
    Store(item.Seq, item.Value);         // acknowledged when the next is asked for
}
stream.Close();
```

`stream.Read(timeout, limit, token)` with `stream.Ack(seq)` is the same by hand, `stream.Send(value)`
gives the work input and `stream.Stop()` asks it to end, from any thread. To read on after a lost
session, keep `stream.Position()` with the number of the last item stored and call
`host.ResumeStream(id, after, input)` on the next one. `Dispose` only releases the stream here;
`Close` has the guest forget it. The engine takes the guest's signals itself, so this needs no
`Serve`. The contract is `ext.stream/v2` ([event streams](https://github.com/webong/ext/blob/main/docs/adr-event-streams.md)).

## Live peers

`Engine.LivePeerServer`, `LivePeerDirectory`, and `LivePeerClient` use the
native same-user Unix sockets on macOS and Linux and local named pipes on
Windows. The directory of live peers is the caller's: drain `Events()` and
answer each `peer_directory` event (`{operation, input}`) with the operation's
JSON result (for example from a shared `lib/ledger` file store) or an error.
Opening a peer on other platforms or against an earlier engine raises
`HostException` with status `unsupported`.

Keep the server in a `using` scope after `StartServer()`, drain `Events()`
on an application thread, and wait for `Status().State` to become `ready`.
Use `AnswerPolicy` for `peer_review` and `peer_renew`. Authorize each
`peer_invoke` in application code and use `AnswerResult` with the complete
Ext response envelope. `AnswerError` can reject an event without dispatch.

Use `StartList` or `StartSelect` on a directory and read the terminal result.
A selection carries `binding_digest` alongside its advertisement fields.
Pass the digest and the original advertisement fields to `LivePeerClient`.
A client starts one exchange with `StartDescriptor` or `StartCall`, then
reads its terminal `Status()`. The engine verifies the selected binding
and descriptor. The calling application chooses its trusted identities,
contracts, and operations.

On shutdown, call `Stop()`, continue draining events until the server closes,
then dispose the handle. Disposing a client releases its own exchange.

Calls may come from several threads; the engine serializes a host's calls for a process or a
shared library. The engine runs policies on the thread making the call, so they are
`UnmanagedCallersOnly` callbacks on that thread. `Dispose` closes the session, waits for the calls
in flight to return, then frees the host; an unreachable host is freed by its finalizer.

The engine's functions are resolved with `NativeLibrary` as unmanaged function pointers rather than
`LibraryImport`, so each `Engine` binds the library it was given. The structures restate
`ext_pledge_host.h`; the ABI version check and the shared host cases
(`lib/pledge/testdata/v1/host-cases.json`) hold them to it.

## Tests

`EXT.IO.Host.Tests` runs every host case on the reference guest as a process and as a C ABI
library, then threads, cancellation, policies, envelopes and ownership:

    dotnet run --project pkg/ext-dotnet/EXT.IO.Host.Tests -- lib/pledge/testdata/v1

It needs `EXT_HOST_LIBRARY`, `EXT_GO_GUEST` and `EXT_GO_SHARED`; without them it says so and exits
0 (1 with `EXT_HOST_REQUIRED=1`). `scripts/host-cases.sh` builds them all and runs it on Linux,
macOS and Windows.

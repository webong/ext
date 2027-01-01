# EXT.IO.Guest

The ext plugin guest SDK for .NET. A plugin written with it speaks `ext.io.pc/v1` as bounded JSON
lines on standard input and output, so any ext host (Go, the C engine, Rust, Zig, TypeScript, Python,
Ruby, PHP, Lua or .NET's own `EXT.IO.Host`) can run it as a process. It uses the base class library only
(`System.Text.Json.Nodes` for values) and needs no native code.

```csharp
using System.Text.Json.Nodes;
using EXT.IO.Guest;

Guest.ServeStdio("plugin.json", (contract, operation, payload) => operation switch
{
    "echo" => payload,
    "busy" => throw new RemoteError("busy", "try later", retryAfterMs: 250),
    _ => throw new RemoteError("unsupported", "operation is not implemented"),
});
```

`Guest` answers `session.hello` with the descriptor (from a `plugin.json` package manifest or a bare
descriptor), validates every request the way the Go host does, and calls the handler once at a time.

- **Errors.** A `RemoteError` reaches the host as it is. Any other exception becomes `provider_error`
  with its message cut to 4096 bytes; pass `redactErrors: true` to send a generic `operation_failed`
  instead.
- **Call details.** `Guest.CurrentCall` gives the request id, the contract and its version, the
  surface and the deadline.
- **Progress.** `CurrentCall.Progress(Progress.Fraction(1, 3))` or `Progress.Out("line")` reports
  events while the call runs, within the rate the host set. This works only for operations the
  descriptor marks `"progress": true`.
- **Reverse calls.** `CurrentCall.Reverse.Call(new ContractRef("host.svc", "v1"), "sign", payload)`
  calls an operation the host offers, which the descriptor must list under `reverse`. The guest
  reads inline, so a handler makes one reverse call at a time, from its own thread.
- **Capabilities.** `Capability.Router` serves `ext.health`, `ext.configuration` and `ext.stream`.
  It checks each payload before your code runs and each result after.
- **Event streams.** `EventStreams` serves `ext.stream/v2`: see [below](#event-streams).
- **Standard output.** `ServeStdio` sends `Console.Out` to standard error, so stray
  `Console.WriteLine` output cannot corrupt the protocol stream.

## Event streams

`EventStreams` serves `ext.stream/v2` ([event streams](https://github.com/webong/ext/blob/main/docs/adr-event-streams.md)): work that
outlives one call, whose items are numbered and kept until the host acknowledges them, and that takes
input and a stop from the host.

```csharp
using var streams = new EventStreams(parameters =>
{
    var path = (string?)parameters?["path"] ?? throw new RemoteError("invalid", "path is required");
    return stream =>                              // on a thread of its own
    {
        foreach (var line in File.ReadLines(path))
        {
            stream.Write(line);                   // any JSON value; waits while the host is behind
            if (stream.Stopping.IsCancellationRequested) return;
        }
    };
});
Guest.ServeStdio("plugin.json", new Capability.Router().EventStreams(streams).Handle);
```

`stream.Input()` waits for the next value the host sends. The work ends the stream by returning
(`done`, or `stopped` if the host asked) or by throwing. A `RemoteError` reaches the host as it is;
anything else is only `failed`. A `StreamError` `closed` or `stopped`, from `Write` or `Input` once the
host closed or stopped the stream, may be left to end the work. `EventStreamOptions` bounds what is
kept and says what the streams outlive.

The descriptor declares the contract's five operations (`open`, `read`, `send`, `stop`, `close`) and,
so that the host need not poll, `ready` of `ext.stream.signal/v2` under `reverse`.

## Tests

The rules are checked against the shared fixtures in `lib/pledge/testdata/v1` (frames, the progress
rate limiter, the wire model and event streams) by `EXT.IO.Guest.Tests`. The Go conformance and frames suites run the guest
in `EXT.IO.Conformance` (`scripts/lang/csharp.sh test`).

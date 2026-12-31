# ext for Zig (`ext_io`): plugin SDK

> **Why `ext_io`:** it matches the `ext-io` package of the other languages: one package for all of ext's APIs, one namespace per area. Only `plugin` is built; `system`, `web` and `int` are reserved names, added when someone needs them.

This package implements typed guests and host sessions for `ext.io.pc/v1`,
including JSON-line and C ABI bindings. It targets **Zig 0.17.0**, pinned because
Zig's standard library and build APIs change between releases. It has no
third-party dependencies and links libc for clocks and standalone stdio.

Add the package to your `build.zig.zon` with `zig fetch`, then import its named module:

```sh
zig fetch --save https://github.com/webong/ext/archive/refs/tags/ext-zig-0.4.0.tar.gz
```

```zig
const ext = b.dependency("ext_io", .{ .target = target, .optimize = optimize });
exe.root_module.addImport("ext_io", ext.module("ext_io"));
```

Zig has no registry and `zig fetch` needs an archive whose root holds `build.zig.zon`, which this
repository's root does not. So each release (`ext-zig-vX.Y.Z`, made by
[`.github/workflows/release.yml` (package `ext-zig`)](../../.github/workflows/release.yml)) is also put at the
root of the `dist/ext-zig` branch and tagged `ext-zig-X.Y.Z`; that tag's archive is the URL above. The
workflow tests the package on its own, then fetches that URL and checks that Zig computes the hash it
recorded, which the release page carries as `ext-zig-X.Y.Z-package-hash.txt`. See
[distribution branches](../../docs/module-versioning.md#distribution-branches). To develop against a
checkout instead, point a path dependency at this directory.

The package compiles the C engine's portable guest core (validation and dispatch) with Zig, so it
needs no CMake and no prebuilt library. It carries a generated copy of the needed sources from
[`lib/pledge`](../../lib/pledge) and [`util`](../../util) in [`csrc`](csrc). Run `scripts/ext-zig-sync.sh`
after changing those sources. `scripts/ext-zig-release.sh` checks that the copy is current.
`-Dengine-src=<checkout>/lib/pledge` builds directly from a checkout.

## Typed authoring

```zig
const sdk = @import("ext_io");
const Message = struct { text: []const u8 };
const echo: sdk.author.Method(Message, Message) = .{
    .contract = .{ .name = "example.echo", .version = "v1" },
    .operation = .{ .name = "echo", .surface = "observation" },
    .validate_input = validate,
};
fn validate(input: Message) !void {
    if (input.text.len > 256) return error.Invalid;
}
fn handle(ctx: *sdk.author.Context, _: sdk.wire.Request, input: Message) !Message {
    try ctx.check();
    return input;
}
fn authorize(request: sdk.wire.Request) !void {
    // Apply domain policy here; this local example permits the echo operation.
    if (!sdk.wire.eq(u8, request.operation, "echo")) return error.Denied;
}
pub fn factory(a: sdk.wire.Allocator) !sdk.author.Guest {
    var registry = try sdk.author.Registry.init(a, .{
        .id = "example/echo", .revision = "build-1",
    });
    defer registry.deinit();
    try registry.register(Message, Message, echo, handle);
    return registry.guest(authorize);
}
```

Methods/handlers are registered at compile time with typed input/output and
optional validators. JSON payload structs reject unknown fields. Domain bounds
belong in validators; this package does not implement the separate
`ext.schema/v1` interpreter. Runtime domain state can be managed by the
application; the initial dispatcher API uses function pointers, not closures.

`Registry.guest` deep-copies its declaration and entries into an owned arena.
Release it once with `Guest.deinit`; registry allocations can be released as
soon as the guest is created. Request/response trees are allocated in per-call
arenas. Do not retain their slices after the call; duplicate retained data into
your own allocator. The types owning arenas/connections must not be copied and
then independently deinitialized.

## Guest entry points

- Command or WASI: use `jsonline.Stdio.connection()` and
  `jsonline.serve(&guest, &connection, allocator)`. Stdout is protocol-only.
- C shared library: `comptime { sdk.cabi.exportGuest(factory); }` supplies the
  four ext C ABI exports. The factory creates an independent guest per handle.
  The helper owns/deinitializes guests, admits up to 64 handles and serializes
  ABI calls. Its callback work must honor `Context.check()` deadlines.
- Return `ctx.fail(.{ .code = "busy", .message = "try later" })` for a deliberate
  public error. Other handler errors are sanitized to `operation_failed`.

The [C ABI](../../lib/pledge/include/ext_pledge_guest.h) passes only borrowed byte buffers. A foreign
caller owns them and supplies 24 MiB response capacity. Zig does not return
allocator-owned memory or free caller memory. Valid non-overlapping pointers
are required. Panics cannot be recovered by this helper and can terminate the
host when running natively.

## Event streams

`event_streams` serves `ext.stream/v2` ([event streams](../../docs/adr-event-streams.md)): work that
outlives one call, whose items are numbered and kept until the host acknowledges them, and that takes
input and a stop from the host. The work of a stream is a type, and each stream's runs on a thread of
its own:

```zig
const Tail = struct {
    path: []const u8,
    // What a allocates lives as long as the work. A public error (ctx.fail) reaches the host.
    pub fn open(ctx: *sdk.author.Context, a: Allocator, parameters: sdk.wire.Value) !Tail { ... }
    pub fn run(self: *Tail, stream: *sdk.event_streams.Stream) !void {
        while (try nextLine(self)) |line| try stream.write(line); // waits while the host is behind
    }
    // Optional: the host stopped or closed the stream, for work that waits in something else.
    pub fn stop(self: *Tail) void { ... }
    // Optional: the work has ended and the host has closed the stream.
    pub fn deinit(self: *Tail) void { ... }
};
const streams = try sdk.event_streams.EventStreams(Tail).init(allocator, .{});
defer streams.deinit(5000) catch {}; // closes them and waits for their work
try streams.register(&registry);
```

`stream.input(a)` waits for the next value the host sends, and `writeTimeout` and `inputTimeout` wait
only so long. The stream ends when `run` returns: `done`, `stopped` if the host asked, or `failed`.
`return stream.fail(...)` says why; of any other error the host sees only that the work failed.
`error.Closed` and `error.Stopped`, which `write` and `input` return, may be passed on with `try`.

`register` declares the contract's five operations and `ready` of `ext.stream.signal/v2`, so the host
need not poll. The rules are the C engine's. Streams need threads: in WASI `init` is
`error.Unsupported`. [`examples/streams.zig`](examples/streams.zig) is a whole addon, and
[the engine binding](engine/README.md) reads its streams.

A handler that takes and returns JSON trees, with a pointer of its own, is registered with
`Registry.registerRaw`, as these are.

## Report progress and call the host

A guest served by `jsonline.serve` (a command or a WASI module, not the C ABI) can report
progress while a call runs and call back into its host. An operation that reports declares
`.progress = true`; the host operations a guest may call are declared with
`Registry.declareReverse`. Both go through the call's `Context`:

```zig
fn handle(ctx: *sdk.author.Context, _: sdk.wire.Request, input: sdk.wire.Value) !sdk.wire.Value {
    // Events reach the host in order, before the result. .dropped is routine: the rate limit the
    // host set dropped it and counts it for the next event.
    _ = try ctx.progress(sdk.frames.Progress.log("starting"));
    _ = try ctx.progress(sdk.frames.Progress.fraction(1, 3));
    // The host's refusal or error is left in ctx.reverse_error and returned as error.Remote
    // (denied, busy, too_large, expired, ...). The answer lives as long as ctx.allocator.
    return ctx.reverse(.{ .name = "host.svc", .version = "v1" }, "sign", input);
}
```

`ctx.progress` fails with `error.Unsupported` for an operation that did not declare progress, a
call the host asked no events of, or a transport with no frames (stop reporting),
`error.Invalid` for an event that breaks the rules (nothing is sent), and `error.Closed` once the
call is over. `ctx.progressLimits()` is the rate the host set, and `frames.splitText` cuts a long
line into events that each fit. This guest reads *inline*: it has no reader of its own, so the
thread that waits for the host's answer reads the connection itself. The host sends nothing but
that answer during a call, so this suffices, with limits: one reverse call at a time, no
session-scoped caller, and a wait that ends with the answer or the end of the connection (standard
input cannot be read with a timeout). A frame the host may not send ends the session with
`error.Protocol` and the call in flight is not answered; when the input ends during a call,
`ctx.reverse` fails with `error.Closed`, the call is answered and the session ends. `Guest.invoke`
on its own has no frames, so `progress` and `reverse` fail with `error.Unsupported` there.

`src/frames_tests.zig` reproduces the shared fixtures
(`lib/pledge/testdata/v1/{frame-cases,progress-limiter-cases,model-cases}.json`, computed by the Go
contract) and runs the router against a scripted host; `examples/frames.zig` is the frames
conformance guest of [docs/plugin-guest-frames.md](../../docs/plugin-guest-frames.md), which
`scripts/plugin-crosslang.sh` runs natively and as a WASI command through the Go session. It
answers the operations that need a reader of its own with the public error `unsupported`. The
fixtures are read from `EXT_FIXTURES`, or relative to the build root or the repository root.

Requests are decoded with `wire.requestFromValue`, which reads a request the way the Go contract
does (a member it does not know is refused, a null member is empty); `wire.descriptorFromValue`
does the same for a descriptor.

**Status:** tested with Zig 0.17.0: the SDK tests (including the shared fixtures and the scripted
router) pass, and the frames suite passes natively through the Go test harness and the C engine, and
as a WASI command.

## Capability contracts

`capability` defines the optional contracts `ext.health`, `ext.configuration` and `ext.stream`
with the wire shapes and limits of the Go library (`engine/plugin/guest/capability` and
`engine/plugin/guest/stream`), as typed `author.Method` values. A guest registers handlers for them like
any other method, and a host calls them through the same values:

```zig
const cap = sdk.capability;
try registry.register(cap.HealthRequest, cap.Health, cap.health_method, health);
try registry.register(cap.Configuration, cap.Configured, cap.configuration_method, configure);
try registry.register(cap.stream.OpenRequest, cap.stream.OpenResponse, cap.stream.open_method, open);
try registry.register(cap.stream.ReadRequest, cap.stream.Batch, cap.stream.read_method, read);
try registry.register(cap.stream.CloseRequest, cap.stream.Empty, cap.stream.close_method, close);
```

- `ext.health` `check` (surface `observation`) takes `{}` and answers `{status, ready}`, where the
  status is `healthy`, `degraded` or `unhealthy`; a handler that returns anything else is not answered.
- `ext.configuration` `update` (surface `configuration`) takes `{instance, revision, values}` and
  answers `{instance, revision}`. The instance and the revision are 1 to 256 bytes; `values` is any
  JSON document, required, that the guest's own schema then checks (the SDK has no schema
  interpreter) and that must not carry credentials.
- `ext.stream` is a pull stream: `open` takes `{parameters}` and answers `{id}` (1 to 64 bytes),
  `read` takes `{id, sequence, limit}` and answers `{items, done}`, `close` takes `{id}` and answers
  `{}`. A read carries a sequence from 1 and a limit from 1 to `stream.max_items` (256); a batch holds
  at most 256 items and `stream.max_batch_bytes` (1 MiB) of compact JSON. `sequence` and `limit` are
  whole JSON numbers, as in Go: `1.0` and `1e0` are refused, though the standard parser would take
  them. The guest owns the stream's state (its scope, its lifetime, and that each read carries the next
  sequence); the SDK defines what travels, not Go's `stream.Service`.
- `stream.Client` pulls one stream over a `host.Session`: `open`, `read(limit)` and `close`. It
  numbers the reads, answers locally once the stream is done, checks that a batch holds no more than
  the limit, and ends the stream when a read fails, since items may already have been consumed.

A request that does not satisfy a method never reaches the handler. `src/capability_tests.zig`
pins the limits and the wire shapes (the cases the Rust, Python and TypeScript SDKs check too), and
`examples/capability.zig` and `examples/capability-host.zig` take part in
`tests/crosslang/capability_test.go`: the Go library's own methods and stream client call the
Zig guest (natively and as a WASI command), and the Zig host calls a guest the Go library serves
(`stream.Service`, `RegisterConfiguration`, `RegisterHealth`).

## Host API

`host.Session.open(allocator, selected, verify, connector, authorize)` snapshots
the selection, verifies before connecting, and checks the full handshake.
Policies are required. `Session.call(Input, Output, allocator, method, input)`
returns either `.value` or `.remote`, preserving structured public errors.
`callRaw` accepts explicit contract/operation/JSON and a timeout in nanoseconds.
Returned values live in the caller's arena. Close/deinit a session once; these
are serial APIs requiring external synchronization if shared across threads.

- `host.CShared.open(absolute_path)` supplies a native backend: through Zig's
  libc dynamic loader on Linux, macOS and the BSDs, and on Windows through
  `LoadLibraryExW` (the UTF-8 path converted to UTF-16, dependent DLLs found
  beside the guest and in the system directories, never the working directory),
  as `lib/pledge` loads one. Its image remains resident.
- `host.JSONLine` binds `jsonline.Connection` to the Session contract. Supply
  `jsonline.IO` callbacks for reads, writes, closure and enforced I/O deadlines.
- A custom `host.Backend` receives ABI operation `1` (deadline-bearing hello)
  or `2` (request), and returns descriptor/response JSON.

**Cancellation is cooperative in the Zig host bindings.** C calls and the
standalone libc stdio helper are synchronous. The host checks deadlines before
and after a call but cannot forcibly interrupt native execution or a blocking
libc read. For bounded IPC waits, supply deadline-aware `IO` callbacks; for
untrusted execution, use a host that can terminate the WASI module/process.
The Go host's WASI/C backends retain their existing cancellation behavior when
hosting Zig guests. No retry, installation, discovery or native-code unloading
is implicit.

## Build and test

```sh
zig build test --build-file pkg/ext-zig/build.zig
zig build --build-file pkg/ext-zig/build.zig
zig build --build-file pkg/ext-zig/build.zig -Dtarget=wasm32-wasi --prefix /tmp/ext-zig-wasi
scripts/plugin-crosslang.sh
```

The SDK runs the C engine's guest core (validation and dispatch), so a guest carries it. In a
WASI module that is about 270 KB of code on top of the SDK's own: 175 KB became 445 KB, of which the
vendored JSON parser is 165 KB. wazero compiles about 0.35 ms per KB of code, so a host that
opens the module compiles it three times slower than before (54 ms became 154 ms on a laptop; the
test harness measured 0.9 s become 2.9 s per session on a hosted Linux runner). A host that opens the same module more than once should share a
compilation cache (`wasm.NewCompilationCache()` in `pkg/ext-go/wasm`): a later open then takes about
3 ms. Debug information is most of the file's size (2.3 MB) and costs nothing to compile.

`examples/common.zig` contains the shared conformance guest, `examples/frames.zig` the frames one, and
`examples/capability.zig` and `examples/capability-host.zig` the capability ones. Native builds
produce command/host executables and a C shared library. WASI builds produce
only the command guest. The native integration runner targets Linux and macOS;
Windows native hosting and other Zig versions are not validated by this pass.

Parsing rejects duplicate keys (including escaped aliases), unknown envelope
fields, invalid UTF-8, trailing JSON, excessive depth and oversized frames.
Raw JSON numbers are retained as text to avoid losing precision; typed methods
choose their numeric types. Use decimal strings for values that must remain
exact when exchanged with JavaScript peers.

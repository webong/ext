# ext for TypeScript (`ext-io`): plugin SDK

> **Why `ext-io`:** the bare name `ext` is taken on crates.io, PyPI and npm, so `ext-io` is the one package for all of ext's APIs, one namespace per area. Only `plugin` is built; `system`, `web` and `int` are reserved names, added when someone needs them.

Portable host and guest APIs for `ext.io.pc/v1`. The runtime is dependency-free
ES modules with `.d.mts` declarations; Node-specific stream wiring is a separate
export. It has not been published to npm yet.

Use a local `file:` dependency on this directory, or import `index.mjs` directly.
The `ext-io/plugin` and `ext-io/plugin/node` export maps provide runtime and type
entry points, and `ext-io/plugin/engine` binds the C engine (see below). Modern browser bundlers can use the portable entry point with a
caller-supplied authenticated duplex transport. Node examples require Node 22.

```ts
import { Registry, schemaCodec, call, type Method } from 'ext-io/plugin';

type Echo = { message: string };
const codec = schemaCodec<Echo>({
  type: 'object',
  properties: { message: { type: 'string', maxLength: 256 } },
  required: ['message'],
});
const echo: Method<Echo, Echo> = {
  contract: { name: 'example.echo', version: 'v1' },
  operation: { name: 'echo', surface: 'observation' },
  input: codec,
  output: codec,
};
const registry = new Registry({ id: 'example/echo', revision: 'artifact-digest' });
registry.register(echo, async input => input);
const guest = registry.guest({ authorize: checkGuestPermission });
// await serveGuest(authenticatedIO, guest, shutdownSignal);
// const output = await call(admittedSession, echo, { message: 'hello' });
```

Hosts use `Session.open(descriptor, {verify, connect, authorize})`. All three
callbacks are mandatory. `connect` returns a `Backend`; `JSONLineBackend(io)`
supplies one over explicit I/O. The transport must authenticate its peer and
unblock pending reads/writes when `close()` is called. It must honor abort
signals. Host callbacks and guest handlers must also honor their signals.

Identity/descriptor snapshots are detached copies. Transport errors, invalid
responses and invocation cancellation fail the session. `close()` drains active
calls; a drain cancellation restores admission. `abort()` closes immediately.
No action or stream read is retried. Only explicit `RemoteError` instances expose
public guest errors; other errors become `operation_failed`.

`Registry` freezes handlers for each created guest. Method codecs perform runtime
validation; TypeScript types alone are insufficient. `schemaCodec` implements
ext's bounded schema vocabulary, with no external schema engine. Large exact
integers and decimals should use strings and domain validators: JavaScript cannot
preserve arbitrary JSON numeric precision. The parser rejects unsafe integers,
nonfinite numbers, duplicate keys, invalid UTF-8, trailing values, excessive
nesting and frames over 24 MiB. IO adapters must return nonempty byte chunks of
at most MaxFrameBytes+1, or null for EOF. Canonical envelope field spelling is
required. Contract schemas should avoid relying on decoder-specific coercions.

`healthMethod` and `openStream` consume the same optional contracts as Go. Host
callbacks use a separately admitted reverse session. Application UI frameworks,
translations, credentials and process launch policy belong to the embedding
application. The pure-JS `ext-io/plugin` entry point does not duplicate Go's
instance manager or package/graph tooling; the native `ext-io/plugin/engine`
subpath exposes the C engine's `PackageStore`, `Instances` and `Streams` (see
below).

## Event streams

`EventStreams` serves `ext.stream/v2` ([event streams](../../docs/adr-event-streams.md)): work that
outlives one call, whose items are numbered and kept until the host acknowledges them, and that takes
input and a stop from the host.

```ts
import { EventStreams, RemoteError, serveGuest } from 'ext-io/plugin';

const streams = new EventStreams(async parameters => {
  const child = start(parameters);            // a RemoteError it throws reaches the host
  return async stream => {
    stream.stopping.addEventListener('abort', () => child.kill());
    for await (const line of child.lines) await stream.write(line);   // waits while the host is behind
  };
}).register(registry);
await serveGuest(io, registry.guest({ authorize }));
await streams.close();
```

`stream.input()` waits for the next value the host sends, and `for await (const value of stream)`
takes them until the host stops the stream. The stream ends when the work settles: `done`, `stopped`
if the host asked, or `failed`. A `RemoteError` reaches the host as it is; of any other error it sees
only that the work failed. A `StreamError`, which `write` and `input` throw once the stream is stopped
or closed, may be left to end the work. `register` declares the contract's five operations and
`ready` of `ext.stream.signal/v2`, so the host need not poll.

A host reads these streams through the C engine: `host.openStream` of
[`ext-io/plugin/engine`](engine/README.md#event-streams).

## Report progress and call the host

A guest can report progress while a call runs and call back into its host, over a
transport that carries frames (`serveGuest` on a process or a socket; not the C ABI).
An operation that reports declares `progress: true`; the host operations a guest may
call are declared with `registry.declareReverse`. A typed handler gets the call's
`frames` as its fourth argument.

```ts
const registry = new Registry(identity)
  .declareReverse({ name: 'host.svc', version: 'v1' }, [{ name: 'sign' }])
  .register({ ...method, operation: { name: 'echo', progress: true } }, async (input, signal, request, frames) => {
    // Events reach the host in order, before the result. 'dropped' is routine: the
    // rate limit the host set dropped it and counts it for the next event.
    await frames.progress({ kind: 'log', text: 'starting' });
    await frames.progress({ kind: 'progress', completed: 1, total: 3 });
    // The host's refusal or error comes back as a RemoteError with its code
    // (denied, busy, too_large, expired, ...).
    return frames.reverse!.call({ name: 'host.svc', version: 'v1' }, 'sign', input, signal);
  });
```

`frames.progress` rejects with a `FrameError` whose `code` is `unsupported` (the
operation did not declare progress, or the transport has no frames), `invalid` (the
event breaks the rules; nothing is sent) or `closed` (the call is over);
`frames.progressLimits` is the rate the host set, and `splitProgressText` cuts a long
line into events that each fit. `serveGuest` keeps reading while a handler runs, so a
handler may have several reverse calls outstanding and `frames.sessionReverse` is a
caller that background work keeps after the call returned (a host answers it only
while the session lives). `frames.reverse.call` honors the signal and the call's
deadline. A frame that breaks the rules ends the session: `serveGuest` rejects with a
`FrameError` whose code is `protocol`, and the call in flight is not answered. A
transport with no frames (`Guest.invoke` called directly) gives `frames.reverse` and
`frames.sessionReverse` as null.

The shared fixtures (`lib/pledge/testdata/v1/{frame-cases,progress-limiter-cases,model-cases}.json`,
computed by the Go contract) are reproduced by `frames.test.mjs`, with the exceptions
that follow from JavaScript numbers: an integer beyond 2^53 is refused where Go
accepts it, and a count written `1.0` reads as `1`. The list of exceptions is
checked in both directions, so a case that starts agreeing fails the test until it
is removed. `router.test.mjs` covers the router itself, and `examples/frames/guest.mjs`
is the frames conformance guest of
[docs/plugin-guest-frames.md](https://github.com/webong/ext/blob/main/docs/plugin-guest-frames.md), which
`scripts/plugin-crosslang.sh` runs through the Go session and the C engine.

## Native engine (`ext-io/plugin/engine`)

The portable entry point and `ext-io/plugin/node` are plain ES modules and need nothing native. The
`ext-io/plugin/engine` subpath is different: `loadEngine(absoluteAddonPath)` loads a Node-API addon that
**you build yourself** from `engine/addon.c` (shipped in the package) against the ext engine headers,
the Node headers and `libext_pledge_host_static` or `libext_pledge_host`. No prebuilt addons are published for any
platform, so installing this package does not give you a working engine binding: `loadEngine` fails
until you supply an addon. See [engine/README.md](engine/README.md); the repository's
`scripts/pledge-cengine.sh` builds and exercises both link choices.

Through the addon, `PackageStore` also installs a package from a pinned zip, tar.gz or plain tar
archive (`installArchive`, `receipt`). The subpath exports `download`, an HTTPS download on Node's own
`https` under the rules every binding shares, which needs no addon; `PackageStore.installArchiveFrom`
joins the two.

## The ledger and the agenda (`ext-io/engine`)

The engine's other C libraries, `ext_ledger` (the graph store, the recorder and the process
supervisor) and `ext_agenda` (workflow graphs), have one interface: objects to open, operations with JSON
in and out. `ext-io/engine` is that interface from JavaScript, and names no library itself:

```js
import {Library} from 'ext-io/engine';

const ledger=new Library('ext_ledger'); // EXT_LEDGER_LIBRARY, {path}, or where the system's loader looks
const store=ledger.open('store',{backend:'file',path:'/var/lib/app/graph'});
store.call('register',{schema:{namespace:'app.jobs',version:'1'}});
const watch=ledger.open('watch',{store,buffer:8});
const next=watch.callAsync('next',{timeout_ms:60_000}); // waits on a worker thread
store.call('apply',{transaction:{namespace:'app.jobs',vertices:[{id:'a',kind:'app.jobs/job'}]}});
console.log(await next);
watch.close();store.close();
```

It uses the runtime's own way to call C, so most need no build:

| Runtime | What it uses |
| --- | --- |
| Bun | `bun:ffi` |
| Deno | `Deno.dlopen` (`--allow-ffi`, `--allow-env`, and `--allow-read` for the library) |
| Node.js 26 or later with `--experimental-ffi` | `node:ffi` |
| any other Node.js | `engine/library.c`, a Node-API addon that needs only Node's headers to build (the command is at its top) and links no library; give its path as `{addon}` or in `EXT_LIBRARY_ADDON` |

What a library can do is its description (its `interface.json`, `library.description`):
[the ledger's](../../lib/ledger/README.md#the-library-interface) and [the agenda's](../../lib/agenda/README.md).
`call` blocks the thread until the library answers, which is right for short
operations; `callAsync` is the same on a worker thread, for one that waits, and each call still waiting has a
thread of its own. A failure is an `EngineError` whose `code` is the library's code by name (`not_found`, `busy`,
...), and `closed` once the object is closed. Numbers are JavaScript's: an integer above 2^53 loses digits.
`scripts/library-cases.sh node` runs the cases every language's binding runs on both libraries
(`lib/<library>/testdata/binding/v1/cases.json`).

## Run

From the repository root:

```sh
node --test pkg/ext-ts/test.mjs pkg/ext-ts/frames.test.mjs pkg/ext-ts/router.test.mjs pkg/ext-ts/event-streams.test.mjs
tsc --noEmit --strict --module NodeNext --moduleResolution NodeNext --target ES2022 pkg/ext-ts/typecheck.mts
go run ./examples/plugins/go/plugin-typescript
go build -o /tmp/ext-plugin-example ./examples/plugins/go/plugin-typescript
node examples/plugins/go/plugin-typescript/host.mjs /tmp/ext-plugin-example
```

Use a platform-appropriate executable path on Windows. The two process examples
exercise both host/guest language directions. Both trust only the explicitly
selected local development fixture; replace that policy in production.

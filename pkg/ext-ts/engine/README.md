# Node binding to the ext C engine

`loadEngine(absoluteAddonPath)` loads an application-selected Node-API addon.
Build `addon.c` against the installed engine headers, Node headers and
`libext_pledge_host_static` (default) or `libext_pledge_host`. The repository's
`scripts/pledge-cengine.sh` builds and exercises both choices. No prebuilt npm
binaries are published yet.

The returned `Host` has `open`, `start`, `invoke`, `call`, `drain`, and `close`.
Verification and authorization callbacks are mandatory and may return promises;
returning false or throwing denies access. `call` supplies identity, surface,
ID and deadline in C and returns the full response envelope. Domain errors remain
in `response.error`. Call options accept a timeout in milliseconds and AbortSignal.

A `Host`, a `Guest` and a `Registry` are objects of the engine's described interface
(`ext_pledge_open`, see `ext_pledge_host.h`), driven from Node's own loop: each
operation is submitted to the engine's worker pool, and the engine's questions
(verify, authorize, reverse calls), progress and observations are events in the
host's queue. Both are taken when the host's `notify_fd` is readable, watched with
a `uv_poll_t`, and policy callbacks run on the JS thread and are answered from it,
with an AbortSignal bounded by the event timeout (30 s) and the call's own time.
No libuv worker waits on a host, so the libuv pool does not bound how many host
calls can wait. A rejected call carries the engine's `status` and `code`
(`canceled` when its signal aborted, `closed` when the host closed first); a call
abandoned in flight ends the plugin's session. A pending call holds the loop open.

`Guest` accepts an immutable descriptor and an async handler returning
`{payload}` or `{error}`. The engine validates each request and frames each
response; the request reaches the handler on the JS thread as the guest's
`request` event, the same way a host's policy questions do, with an AbortSignal
that aborts when the call's time (`maxCallDuration`, default 30 s, and the
invoke's timeout) runs out. A handler that throws, or does not answer in time,
answers `operation_failed`, and nothing private reaches the response. A late
answer is discarded.

`new engine.Peer(config)` opens a native directory, server, or client. Use
`start` and `status` to select a live registration, publish a descriptor, or
exchange one request with a provider. Poll `events` and answer on the JS thread
using the application's review and invocation policy. On POSIX, `events` watches
the engine's `notify_fd` on libuv's event loop (`uv_poll_t`) instead of blocking
a libuv worker thread; status and start queries run on libuv workers. Call
`stop`, answer outstanding events for graceful withdrawal, and await `close`.
See the [native peer contract](../../../docs/live-peer-native-interface.md).

`call(contract, operation, payload, {onProgress, progress})` hands each progress
event of an operation that declares progress to `onProgress`, in order, after the
engine has validated it and applied the rate limit and before the promise settles;
`progress` sets the rate the plugin may report at. `HostOptions.reverse`
(`{authorize, handle, timeout, maxPayloadBytes, maxInFlight}`) offers the plugin's
`reverse` operations to it: the engine admits or refuses each request with a stable
code, and the two functions are the host's policy, called for each admitted request
with its JSON; `handle` returns `{payload}` or `{error}`. Their `signal` aborts when
the reverse deadline passes, not when the engine cancels the request (the call ended
or the host closed): the answer is then discarded. `new engine.Registry()` composes guests (`ext_registry_*`): a host created with
`registry` and `reverse: {authorize}` (no `handle`) is a source whose plugin's reverse
calls are served by forward calls to the hosts `registry.register(contract, host)`
names, along the edges `registry.route(from, to)` declares; refusals are
`reverse_undeclared`, `reverse_unavailable` and `denied` (re-entry on the call chain),
and a closed host leaves the registry. Its methods throw with the engine's `status`.
`engine.endpoint.check(endpoint)`
and `engine.endpoint.validate(endpoint, policy)` admit loopback data endpoints and
throw an error whose `status` is `status.INVALID`, `status.DENIED` or
`status.EXPIRED`, never text. A plugin that breaks the framing rejects with
`status.PROTOCOL`.

`new engine.PackageStore(root, limits)` is the engine's package store: `install`,
`upgrade`, `replace`, `remove`, `load` and `ids` over reviewed `ext.io/v1` packages
under a root you supply, as the Go store does. Each call returns a promise and runs on a
libuv worker. `install`, `upgrade` and `replace` resolve with the installed `plugin.json`
as text, as the source had it; a rejection carries `status`: `status.INVALID` (not a
valid package, id or directory, or an artifact over a limit), `status.MISMATCH` (a digest
that differs, or an upgrade that changes the id or contracts), `status.EXISTS` (an install
over an installed id) or `status.NOT_FOUND`. A missing root is an empty store, made by
the first install; calls on one store are serialized by the engine, several processes
mutating one root are yours to serialize. `close()` lets calls in flight finish.

`installArchive(archive, sha256, {id, preserveExecutable})` installs, or upgrades to, the
package in a zip, tar.gz or plain tar file, which must have the pinned SHA-256 (64 hexadecimal
characters, either case); the engine checks the digest before it extracts anything, extracts
under the store's limits and `maxArchiveBytes` (512 MiB when absent), and resolves with the
installed `plugin.json`. `id`, when given, is the package the archive must hold. Besides the
statuses of `install` and `upgrade`, it rejects with `status.MISMATCH` (another digest, another
id, or other content at the installed revision), `status.UNSUPPORTED` (zstd, xz, bzip2 or not an
archive) and `status.MISSING` (no such file); a URL is `status.INVALID`. A successful install
leaves a receipt, so a repeat with the same digest skips the archive while the package still
verifies; `receipt(id)` resolves with it, `{id, revision, artifact_sha256}`, or rejects with
`status.NOT_FOUND`. Compare its revision with the installed package before relying on it.

The C engine has no HTTPS, so downloading is this package's. `download(url, destination,
{maxBytes, headers, ca, agent, signal, timeout})` uses Node's own `https` and follows the rules
every binding shares (`lib/pledge/testdata/v1/download-cases.json`): only `https` URLs with a
host and without user information or a fragment, for the first request and every redirect; at
most `MAX_REDIRECTS` (5) redirects; `headers` go with the first request only, and
`Authorization`, `Cookie` and `Referer` are dropped at a redirect; the body is held to `maxBytes`
(`DEFAULT_MAX_BYTES`, 512 MiB, when absent) whatever `Content-Length` says; the destination must
not exist, and a failed download leaves no file. A refusal by the rules rejects with
`status.INVALID`; an HTTP status other than 200 (as `httpStatus`), the network and the file reject
without a `status`. `store.installArchiveFrom(url, sha256, options)` downloads under the store's
`maxArchiveBytes` into a private directory (under `options.temporaryDirectory` or `os.tmpdir()`),
calls `installArchive` and removes the download. Neither sets a deadline unless you pass
`timeout` or `signal`.

`list()`, `verify()` and `listUnverified()` are the whole-root reports; each resolves with
the engine's JSON parsed (`PackageRecord[]`, `PackageCheck[]` and
`{packages, problems}`). `listUnverified()` reads no artifact: its result is unverified and
must not be launched or trusted as it stands. `new engine.LayeredPackageStore(roots,
limits)` is the read-only view over several roots in priority order, highest first: `load`
resolves with `{manifest, layer}` and the reports are those of the store over every root.
An id is served from the first root that holds it, a damaged winner rejects instead of
falling back to a lower copy, and the view never writes. A repeated root throws an error
whose `status` is `status.INVALID`.

`store.resolveEntrypoint({id, contract, version, protocol, reviewedDigest, os?, arch?})` is
the discovery of what a reviewed package runs. It reads and verifies the whole package,
requires that it serves the exact contract name and version, compares its directory digest
with `reviewedDigest` (lowercase hex, as recorded at review) and resolves with `{name,
artifact, path, digest}` of the best `argv` entrypoint that lists the protocol on the
platform (`os` and `arch` are Go's `GOOS` and `GOARCH` names and default to the platform the
engine was built for). An empty or changed digest rejects with `status.DENIED`, so an
installed package is never trusted for being installed; a package that does not serve the
contract, or has no entrypoint that fits, rejects with `status.UNSUPPORTED`. Nothing is run.

Call `close` explicitly. It stops new work and disposes native resources after
outstanding calls finish; GC finalizers and environment cleanup are fallbacks.
Guest close allows active calls to finish within their budgets. Pure shared
services are available through `service(operation, input)`.

This covers hosts, guests, pure services, integrity, observation and the
instance and stream resource managers. The parent TypeScript wire SDK remains available independently. Linux/macOS are the
current C engine platforms.

`directoryDigest(root)` and `verifyArtifacts(manifest, root)` run C filesystem
integrity operations on a worker thread. They reject symbolic links and operate
on application-selected roots; digests do not authenticate publishers.
`HostOptions.observe` receives metadata only, asynchronously, through the host's
event queue (1024 events). Observation is best effort: saturated queues and shutdown may
drop events, and observer exceptions never affect plugin calls. Use it for
telemetry, not authorization or durable audit records. Import this module as `ext-io/plugin/engine`
when consuming the package, and supply the explicitly selected addon path.

## Event streams

```js
const stream = await host.openStream({ path: '/var/log/app.log' });
for await (const { seq, value } of stream) await store(seq, value); // acknowledged when the next is asked for
await stream.close();                                               // a failed stream throws its error
```

`stream.read({timeout, limit, signal})` with `stream.ack(seq)` is the same by hand, `stream.send(value)`
gives the work input and `stream.stop()` asks it to end, beside a read that waits. To read on after a
lost session, keep `stream.position()` with the number of the last item stored as `after` and give it
to `host.resumeStream` on the next one. `detach` only releases the stream here; `close` has the guest
forget it. The engine takes the guest's signals itself, so this needs no `reverse` option. The
contract is `ext.stream/v2` ([event streams](../../../docs/adr-event-streams.md)); `Streams` below is
the manager of the older pull streams.

## Source guests in this process

`new engine.Host({source, descriptor, verify, authorize, ...})` runs a `js-source` guest: a package whose
artifact is a tree of JavaScript modules, run in this process instead of a child process
([source guests](../../../docs/adr-source-guests.md),
[runtime guide](../../../docs/plugin-runtimes.md#source-guests-in-other-interpreters)). The tree's root
`index.mjs` exports the same `Guest` a JSON-line guest serves over stdio:

```js
// index.mjs, at the root of the tree
import {Guest} from 'ext-io/plugin';
import {handler} from './handler.mjs'; // in the same tree

export default new Guest(descriptor,{handler}); // or registry.guest({authorize})
```

```js
const host=await engine.Host.open({
  source:{directory:'/opt/plugins/echo/1.0.0/tree',digest}, // in place of executable
  descriptor,verify:()=>true,authorize:()=>true,
});
```

- `directory` is the tree's absolute path and `digest` its directory digest, the 64 lowercase hexadecimal
  digits a manifest records as a tree artifact's `sha256` (`engine.directoryDigest(path)` computes it).
  Pass a tree the host has verified. When the host starts, after `verify`, the tree is read once into
  memory and held to the digest (`mismatch` otherwise), and its modules are imported from those bytes,
  never from disk. Links and special files are refused, and `maxBytes` (16 MiB) and `maxFiles` (4096)
  bound it. `start` rejects with the reason, and with what the tree threw as its `cause`.
- The tree's modules are `.mjs`, `.js` (always an ES module) and `.json` files, compiled beforehand from
  anything else, and import each other relatively. What they import by name is this process's: Node's
  modules, and packages as `ext-io` itself would find them, so `ext-io/plugin` is the host's copy. A tree
  that needs other packages ships them bundled.
- A tree is imported once per process, and every host of it shares its guest; two trees never collide.
- JavaScript has no boundary inside a process: the guest has this process's full access, is never
  unloaded, and cannot be stopped at its deadline. It shares the event loop too, so a handler that
  computes without awaiting holds up the whole host. Its `signal` aborts at the deadline and when the host
  closes. Run in-process only the packages the host has chosen to; one that arrives from elsewhere is
  better run as a process session, which stays warm while it is open.
- Progress, reverse calls, event streams and registries work as they do for a process, and calls are
  served one at a time.

It needs Node.js 22.15 or later (`module.registerHooks`). `source.test.mjs` runs the shared host cases, the
frames guest and the streams guest as trees.

## Resource managers

`new engine.Instances({create, dispose, validate, capacity})` wraps the C
instance manager: `configure(key, revision, config)`, `acquire(key)` (a lease with
`value`, `revision` and `release()`), `remove(key)` and `close()`. Configuration
is any JSON value; keys and revisions are text without NUL. A leased value is never
disposed, even after replacement or `close`. `close` stops admission and waits for
leases: on timeout it rejects with status 6, and you release leases and call it
again. Always release leases; an unreleased lease is leaked rather than released
from a GC finalizer, because a disposer would have to wait on the JS thread.

`new engine.Streams({open, capacity, maxAge})` wraps the scoped pull-stream manager.
`open(scope, parameters)` returns an opaque ID; `read(scope, id, sequence, limit)`
takes sequences starting at 1, each the previous plus one, and limits of 1..256.
A stream the scope does not own, or one already removed, is reported as denied.

Manager calls run on libuv workers and their callbacks on the JS thread, so
concurrently blocked calls are bounded by the libuv pool. Callbacks must not
await another call on the same manager.

Package mutations can coordinate across processes with the CLI's native writer:

```js
await store.withWriter(extHome, async locked => {
  await locked.install(source);
  return await locked.load('example/provider');
});
```

The lock remains held until the callback's promise settles. Await every store
operation inside that scope. Use `engine.withPackageWriter(extHome, async () =>
{ /* operations across stores and trust records */ })` for a wider transaction,
or `new engine.PackageWriter(extHome)` with explicit `close()` for manual ownership.
Pass `EXT_HOME`, not its package-store subdirectory. Acquisition fails immediately
with status `EXISTS` on contention. `close()` is idempotent; a replacement lock
reports `MISMATCH` and is preserved. Garbage collection is only a fallback, and
abrupt termination leaves the lock behind; it is never recovered by age.

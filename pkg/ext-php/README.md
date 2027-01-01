# ext for PHP (`webong/ext-io`): plugin guest and host SDK

> **Why `ext-io`:** the bare name `ext` is taken on the registries, so `ext-io` is the one package for all of ext's APIs, one namespace per area. `EXT\IO\Guest` and `EXT\IO\Host` are built; `EXT\IO\System`, `EXT\IO\Web` and `EXT\IO\Int` are planned.

A guest for `ext.io.pc/v1` over JSON lines that needs only `ext-json` (PHP 8.1+), with no
Composer dependencies and no native build.
Hosts use the Go `pkg/ext-go/cengine/pledge` process host (`OpenProcess`, or any JSON-line client) to run it.
A PHP program can also host plugins itself with the opt-in [host SDK](#host-sdk-extiohost) on the C engine.

```php
use EXT\IO\Guest;

Guest\serveStdio('plugin.json', function (string $contract, string $operation, mixed $payload): mixed {
    if ($operation === 'busy') {
        throw new Guest\RemoteError('busy', 'try later', 250);
    }
    return $payload;                    // any JSON-encodable value
});
```

The example uses `plugin.json`; callers choose the manifest filename. `serveStdio` accepts the manifest or a bare descriptor file by
structure.

Install it with Composer (`composer require webong/ext-io`, PSR-4 `EXT\IO\` → `src/`), or without
Composer `require 'path/to/pkg/ext-php/autoload.php';`. Until it is on Packagist, an `ext-php-vX.Y.Z` GitHub
release carries `ext-io-php-X.Y.Z.zip`: put it in a directory and name that directory as a Composer
repository of type `artifact`; or name `https://github.com/webong/ext` as a `vcs` repository and require
`"webong/ext-io": "dev-dist/ext-php"`, the `dist/ext-php` branch. [The echo example](../../examples/plugins/php/echo) is a complete guest.

The current release is 0.2.0, the first with source guests (`Engine::source()`). From its zip:

```sh
mkdir -p artifacts
curl -L -o artifacts/ext-io-php-0.2.0.zip \
  https://github.com/webong/ext/releases/download/ext-php-v0.2.0/ext-io-php-0.2.0.zip
composer config repositories.ext-io artifact ./artifacts
composer require webong/ext-io:0.2.0
```

- `serveStdio($descriptor, $handler, $maxCallSeconds = 30.0, $redactErrors = false)`: serves
  until the input ends. `$descriptor` is an array or `stdClass`, or the path of an
  `ext.io/v1` `plugin.json` (its runtime descriptor is derived from identity and contracts) or a bare descriptor file.
- `new Guest($descriptor, $handler, ...)`, `serve($guest, $in, $out)`: the same with
  caller-supplied streams, for tests. `Guest::invoke($request)` answers one decoded request.
- `new RemoteError($code, $message, $retryAfterMs = null)`: sent as the structured error.
  `getCode()` is the string code (as `PDOException`'s is) and `$retryAfterMs` the retry hint.
  Any other `Throwable` becomes `provider_error` with its message cut to 4096 bytes (bytes that
  are not UTF-8 become U+FFFD); that text reaches the host, so pass `redactErrors: true` to send
  a generic `operation_failed` instead.
- `currentCall()`: request id, contract, operation, surface and absolute `deadline` (seconds since
  the epoch) for the in-flight call. Calls are sequential and cannot be interrupted, so long
  handlers should check `remaining()`.
- `loadDescriptor($path)`, `validateDescriptor($d)` (both throw `InvalidArgumentException`).
- `Capability\Router` dispatches `ext.health`, `ext.configuration` and `ext.stream` and checks
  their payloads and results with `Capability\Shape`, as the Python and Go libraries do.

## JSON values

A request is decoded strictly, and its payload reaches the handler as JSON, not as PHP arrays:

- a JSON object is a `stdClass` and a JSON array is a list, so `{}` and `[]` stay apart and a
  guest that echoes its payload returns it unchanged. A handler can return arrays: a list
  encodes as a JSON array and an associative array as an object, but an *empty* PHP array
  encodes as `[]`, so return `new \stdClass()` for an empty object.
- an integer literal is an `int`, or a `JsonInteger` (its exact digits) when it does not fit in
  64 bits, which encodes back to the same digits; a number with a fraction or exponent is a
  `float`, and `1.0` encodes as `1.0`.
- results are encoded with `JSON_UNESCAPED_SLASHES | JSON_UNESCAPED_UNICODE |
  JSON_PRESERVE_ZERO_FRACTION`. A result that is not JSON (a resource, `NAN`, `INF`, a string
  that is not UTF-8) is a `provider_error`.

## Report progress and call the host

A guest served by `serve` can report progress while a call runs and call back into its host.
An operation that reports declares `"progress": true` in the descriptor; the host operations a
guest may call are the descriptor's `reverse` list. Both go through `currentCall()`:

```php
function handler(string $contract, string $operation, mixed $payload): mixed
{
    $call = Guest\currentCall();
    // Events reach the host in order, before the result. DROPPED is routine: the rate limit the
    // host set dropped it and counts it for the next event.
    $call->progress(Guest\Progress::log('starting'));
    $call->progress(Guest\Progress::fraction(1, 3));
    // The host's refusal or error throws RemoteError with its code (denied, busy, too_large,
    // expired, ...).
    return $call->reverse->call(['host.svc', 'v1'], 'sign', $payload);
}
```

`$call->progress()` throws `FrameError` whose `getCode()` is `unsupported` (the operation did not
declare progress, the host asked for no events, or there is no frame channel: stop reporting),
`invalid` (the event breaks the rules; nothing is sent) or `closed` (the call is over).
`$call->progressLimits` is the rate the host set, and `splitProgressText()` cuts a long line into
events that each fit. This guest reads *inline*: PHP has no threads, so the handler that waits for
the host's answer reads the connection itself. The host sends nothing but that answer during a
call, so this suffices, with limits: one reverse call at a time (`$call->reverse->concurrent` is
false); `$call->sessionReverse` is always `null`; and the wait ends with the answer or the end of
the connection, since standard input cannot be read with a timeout (`timeout:` bounds the deadline
the host is given). A frame the host may not send ends the session with `ProtocolError` and the
call in flight is not answered; when the input ends during a call, the call is answered and the
session ends. `Guest::invoke($request)` on its own has no frames: `$call->reverse` is `null`.

Behavior matches the Go `jsonline` server and the Python guest: `session.hello` is required first
and answered with the descriptor; frames are at most 24 MiB and read with a bound; envelopes with
unknown fields, duplicate keys, trailing values, non-finite numbers, unpaired surrogates or
nesting beyond 64 levels end the stream; each request is checked for API version, id, identity,
contract, operation, surface and deadline, and a mismatch returns `invalid_request`.

Standard output carries only protocol frames: `serveStdio` writes them to a private duplicate of
file descriptor 1 and points descriptor 1 at standard error, so `echo`, `print`, warnings and
child processes write there. The `STDOUT` constant is closed: write diagnostics to `STDERR`.
`display_errors` goes to standard error, and a `memory_limit` below 512M is raised to 512M, since
one 24 MiB frame is held several times over.

On Windows PHP writes `echo` and `print` through the C runtime's stdout stream, which closing
`STDOUT` closes, so descriptor 1 cannot be pointed at standard error for them: an output buffer
forwards the output layer to standard error instead, and a handler must not end it. `php://stdout`
and child processes still reach standard error through descriptor 1.

## Event streams

`EXT\IO\Guest\EventStreams` serves `ext.stream/v2`
([event streams](../../docs/adr-event-streams.md)): work that outlives one call, whose items are
numbered and kept until the host acknowledges them, and that takes input and a stop from the host.

```php
use EXT\IO\Guest\{Capability\Router, EventStream, EventStreams};

$streams = new EventStreams(function (stdClass $parameters): Closure {
    return function (EventStream $stream) use ($parameters): void {
        foreach (new SplFileObject($parameters->path) as $line) {
            $stream->write($line);           // any JSON value; waits while the host is behind
            if ($stream->stopping()) return; // or $stream->onStop(...), called when the host asks
        }
    };
});
EXT\IO\Guest\serveStdio('plugin.json', (new Router())->eventStreams($streams));
```

The outer function checks the request and returns the work; a `RemoteError` it throws reaches the
host. The work ends the stream by returning (`done`, or `stopped` if the host asked) or by throwing.
A `RemoteError` reaches the host as it is; anything else is only `failed`.

PHP has one thread, so the work runs in a fiber, and only while the host reads. `write()`, `input()`
(the next value the host sends) and `pause()` let the host in. Work must not block: to wait for
something else, check it and `pause()`. `write()`, `input()` and `pause()` throw `StreamClosed` once
the host closed the stream, and `input()` throws `StreamStopped` when the host asked the work to stop
and no input is left.

The descriptor declares the contract's five operations (`open`, `read`, `send`, `stop`, `close`) and
**not** `ready` of `ext.stream.signal/v2`: a host that waited for a signal would not read, and the
work would stand still.

## Differences from the Python guest

- No threads: a reverse call is made from the handler, so there is no "other thread" refusal.
- A JSON object key that starts with NUL cannot be a PHP property, so a frame that holds one ends
  the stream (no shared fixture uses one).
- `RemoteError` and `FrameError` carry their string code in `getCode()`; a `RemoteError` message
  must be UTF-8.

## Host SDK (`EXT\IO\Host`)

`EXT\IO\Host` runs plugins from PHP through the C engine (`lib/pledge`), which does what a host must
get right: admission, the handshake check against the descriptor, request and response validation,
deadlines and the session's lifecycle. It is opt-in: it needs the FFI extension (`ext-ffi`, which
the CLI may use with the default `ffi.enable=preload`; elsewhere set `ffi.enable=true`) and the
engine's shared library (`libext_pledge_host`, from an `ext-pledge-vX.Y.Z` release or a CMake build of
`lib/pledge`), and no compiled extension of its own. Autoloading `EXT\IO\Guest` never loads it.

```php
use EXT\IO\Host\Engine;

$engine = new Engine();                 // EXT_HOST_LIBRARY, or libext_pledge_host on the loader path
$host = $engine->process($descriptor, '/opt/plugins/echo/1.0.0/echo');
$host->start();
$host->call(['name' => 'ext.echo', 'version' => 'v1'], 'echo', ['value' => 7]);  // {"value":7}
$host->destroy();
```

- `new Engine(?string $path)`: the engine from `$path`, `EXT_HOST_LIBRARY`, or `libext_pledge_host` on the
  loader path; it must have host ABI 2 (`FFI\Exception` otherwise, `RuntimeException` when PHP has
  no FFI extension). An engine is never unloaded.
- `$engine->process($descriptor, $executable, $arguments, $environment, $workingDirectory, $stderrBytes, $verify, $authorize, $sandbox)`:
  a JSON-line guest started as `$executable` (an absolute path, no shell); `$environment` entries
  are `NAME=value`, added to a scrubbed base of `PATH`.
- `$sandbox` confines the guest, and everything it starts, to a grant before it runs:
  `['grant' => ['filesystem' => [['path' => '/opt/echo', 'access' => ['read', 'execute']]]], 'runner' => ['lifecycle.fresh']]`, with the fields of a
  [confined launch](../../lib/pledge/services.md#confined-launches). The guest then gets only the environment named in
  the launch and the grant, no `PATH`. Nothing runs unconfined instead: `HostError` `unsupported` is a grant
  this machine cannot enforce, `denied` one that does not let the guest itself run, `invalid` a
  malformed one. No driver makes the fresh workspace a grant is for: `runner` says the caller does, and
  `accept` in its place does without. `boundary()` says what confines a started guest: the sandbox's report,
  or `process` for one with the user's whole authority and `in-process` for a library.
- `$engine->sharedLibrary($descriptor, $path, $verify, $authorize)`: a guest library that exports
  the C ABI of `ext_pledge_guest.h`, loaded when the host starts, after `$verify`, and never unloaded. Its
  native code runs in this process with its full access.
- `$verify` and `$authorize` are callables that receive the decoded JSON (as `Json::decode` gives
  it) and return a truthy value to allow; `null` allows, and a throw denies. A policy may not use
  the host it decides for: a call to it from inside the policy throws `HostError` `invalid`.
- `start($timeout = 3.0)`, `call($contract, $operation, $payload = null, $timeout = 3.0)` (the
  payload as `Json::decode` gives it), `invoke($envelope, $timeout)` (JSON strings in and out),
  `drain($timeout)`, `close()`, `state()`, `stderr()`, `destroy()`, `destroyed()`. A host that goes
  away is destroyed too.
- A domain error throws `EXT\IO\Guest\RemoteError`; a host failure throws `EXT\IO\Host\HostError`,
  whose `status` is the engine's status by name (`denied`, `closed`, `timeout` ...).
- `call($contract, $operation, $payload, $timeout, $progress, $eventsPerSecond = 0, $bytesPerSecond = 0)`
  passes the progress events of an operation that declares them to the callable `$progress` as
  they come, each as `Json::decode` gives it (`kind`, and `stream`, `text`, `completed`, `total` or
  `dropped`), inside the call and before it returns; the last counts the events the limits
  dropped. Zero rates are the engine's defaults (50 events and 65536 bytes a second). What
  `$progress` throws stops its events and is thrown once the call has returned.

The engine runs policies on the thread making the call, which is PHP's own, inside the FFI call to
`start()` or `call()`, so they are ordinary FFI callbacks. The declarations FFI needs are restated
in `Engine` (FFI reads no headers); the ABI version check and the shared host cases hold them to
`ext_pledge_host.h`. On Windows PHP loads the library with a plain `LoadLibrary`, which finds the library's
dependencies (the MinGW runtime) on `PATH` and not in its own directory, so put that directory on
`PATH`; `scripts/host-cases.sh` does.

Every host is in the engine's caller-thread mode (`ext_pledge_host_set_reverse_mode`), so reverse hooks
and progress events are FFI callbacks too, inside the FFI call of an engine call that waits on the
host, never on a thread of the engine's:

- `$h->serve($authorize, $handle, $timeout, $maxPayloadBytes, $maxInFlight)`, before `start()`,
  offers the plugin the operations its descriptor lists under `reverse`. The hooks get an
  `EXT\IO\Host\ReverseCall` (`request`, `remaining`); `$handle` returns a value, or throws
  `RemoteError` for an error the plugin receives unchanged. A request made between calls waits for
  the next call or `$h->serveReverse($timeout)`, which returns true once it served one.
- `new EXT\IO\Host\Registry($engine)` composes guests: `$h->attach($registry, $authorize)` (in place of
  `serve()`) makes a host a source whose plugin's reverse calls are served by forward calls to the
  hosts `$registry->register($contract, $h)` names, along the edges `$registry->route($from, $to)`
  declares. Undeclared edges are `reverse_undeclared`, unregistered targets `reverse_unavailable`,
  and a call that would re-enter a host on its call chain `denied`. A destroyed host leaves the
  registry.

### Read an event stream

```php
$stream = $host->openStream(['path' => '/var/log/app.log']);
foreach ($stream as $seq => $value) {
    store($seq, $value);   // acknowledged when the next is asked for
}                          // a failed stream throws its RemoteError
$stream->close();
```

`$stream->read($timeout, $limit)` with `$stream->ack($seq)` is the same by hand, `$stream->send($value)`
gives the work input and `$stream->stop()` asks it to end. To read on after a lost session, keep
`$stream->position()` with the number of the last item stored and call
`$host->resumeStream($id, $after, $input)` on the next one. `$stream->detach()`, or dropping the
object, only releases the stream here; `close()` has the guest forget it. The engine takes the
guest's signals itself, so this needs no `serve()`.

### Source guests in this process

`$engine->source($descriptor, $directory, $digest, $verify, $authorize)` runs a `php-source`
guest: a package whose artifact is a tree of PHP source, included in this process instead of a
child process ([source guests](../../docs/adr-source-guests.md),
[runtime guide](../../docs/plugin-runtimes.md#source-guests-in-other-interpreters)). The tree's
`init.php` returns the same `EXT\IO\Guest\Guest` a JSON-line guest serves over stdio:

```php
<?php // init.php, at the root of the tree
require __DIR__ . '/lib/Handler.php';   // lib/Handler.php in the same tree

return new EXT\IO\Guest\Guest($descriptor, new MyGuest\Handler(), redactErrors: true);
```

```php
$h = $engine->source($descriptor, '/opt/plugins/echo/1.0.0/tree', $digest);
$h->start();
```

- `$directory` is the tree's absolute path and `$digest` its directory digest, the 64 lowercase
  hexadecimal digits a manifest records as a tree artifact's `sha256`
  (`$engine->directoryDigest($path)` computes it). Pass a tree the host has verified. When the
  host starts, after `$verify`, the tree is read once into memory and held to the digest
  (`mismatch` otherwise): links and special files are refused, and `$maxSourceBytes` (16 MiB)
  and `$maxSourceFiles` (4096) bound it.
- The tree's files are included from those bytes through the `ext-source://` stream wrapper, so
  `__DIR__` inside the tree is `ext-source://<digest>/...` and `require __DIR__ . '/...'` reads the
  tree's own files, never ones on disk.
- PHP cannot declare a class twice. Before a tree is included, its files are scanned for the
  classes, interfaces, traits, enums, functions and constants they declare, and a tree that would
  declare one this process already has (from the host or another tree) is refused, rather than let
  PHP fail later.
- A tree is included once per process, and every host of it shares its Guest.
- The guest has this process's full access, is never unloaded, and cannot be stopped at its
  deadline. Its handler must watch `Guest::currentCall()->remaining()`. Run in-process only the
  packages the host has chosen to; one that arrives from elsewhere is better run as a process
  session, which stays warm while it is open.
- Progress and reverse calls work as over stdio: the tree's handler reports through
  `$call->progress()` and calls its host through `$call->reverse`, and the host's `$progress` and
  reverse hooks see them as they see a process's, inside the call.

### Embedded peers

Use `Engine::peer($mode, $options)` with a C engine that provides the `peer`
object. The directory of live peers is the caller's: answer each
`peer_directory` event (`{operation, input}`) with the operation's result (for
example from a `lib/ledger` file store).
The server takes `namespace` and `descriptor` options. The client takes the
selected `advertisement` and `binding_digest`. Multiple peer handles can
share one engine so an application can publish and consume at the same time.
For discovery, open `directory` mode and start `list` or `select`. For
selection pass a `selection` object with exact identity and contract, plus an
operation or session if needed.

`start()` starts publication or one client exchange. Poll `status()` for
readiness or the result. Read `events($timeoutMs, $max)` and answer each
ticket on the PHP thread with a `payload` or structured `error`. Answer an
approved review or renewal with `answer(['ticket' => $ticket, 'payload' => null])`.
For graceful withdrawal call `stop()` and drain events until the
server reports `closed` before calling `close()`. Closing a client releases
its own handle. The transport uses same-user Unix sockets on macOS and Linux.
[Ext peer protocol](https://github.com/webong/ext/blob/main/docs/plugin-interoperability.md#embedded-hosts)

## The ledger and the agenda (`EXT\IO\Engine`)

The engine's other C libraries, `ext_ledger` (the graph store, the recorder and the process
supervisor) and `ext_agenda` (workflow graphs), have one interface: objects to open, operations with JSON
in and out. `EXT\IO\Engine\Library` is that interface from PHP, through FFI, and names no library itself:

```php
$ledger = new EXT\IO\Engine\Library('ext_ledger'); // EXT_LEDGER_LIBRARY, a path as the second argument, or the loader's
$store = $ledger->open('store', ['backend' => 'file', 'path' => '/var/lib/app/graph']);
$store->call('register', ['schema' => ['namespace' => 'app.jobs', 'version' => '1']]);
$watch = $ledger->open('watch', ['store' => $store, 'buffer' => 8]);
$store->call('apply', ['transaction' => ['namespace' => 'app.jobs', 'vertices' => [['id' => 'a', 'kind' => 'app.jobs/job']]]]);
$change = $watch->call('next', ['timeout_ms' => 1000]);
```

What a library can do is its description (its `interface.json`, `$ledger->description`):
[the ledger's](../../lib/ledger/README.md#the-library-interface) and [the agenda's](../../lib/agenda/README.md).
A failure is an `EngineError` whose `status` is the library's code by name
(`not_found`, `busy`, ...), and `closed` once the object is closed. `scripts/library-cases.sh php` runs the cases every language's binding runs on both libraries
(`lib/<library>/testdata/binding/v1/cases.json`).

## Tests

`php tests/run.php` here (no dependencies; CI runs it on PHP 8.1 and the latest release on Linux, and on macOS and Windows).
`tests/FixtureTest.php` reproduces the shared fixtures
(`lib/pledge/testdata/v1/{frame-cases,progress-limiter-cases,model-cases,invalid}.json`, computed
by the Go contract) with no exceptions, `tests/ServeFramesTest.php` covers the router as a host
on pipes, and `tests/frames_guest.php` is the frames conformance guest of
[docs/plugin-guest-frames.md](https://github.com/webong/ext/blob/main/docs/plugin-guest-frames.md).
The Go suites run this guest through `process.Start`: `TestPHPGuest` in
`pkg/ext-go/engine/plugin/plugintest` against the shared conformance cases, and `TestPHPFramesGuest` in
`tests/crosslang` through the frames suite (and the C engine under
`scripts/plugin-crosslang.sh`); both skip when `php` is not installed.

`tests/HostTest.php` checks the host SDK: every case of `lib/pledge/testdata/v1/host-cases.json` on
the reference guest as a process and as a C ABI library, then policies, envelopes, reentry and
ownership. It needs FFI, `EXT_HOST_LIBRARY`, `EXT_GO_GUEST` and `EXT_GO_SHARED`; without them it
says so and runs nothing (it fails instead with `EXT_HOST_REQUIRED=1`). `scripts/host-cases.sh`
builds them all and runs it, on PHP 8.1 and 8.4 in CI (the `runtime/php` (`hosts`) job of `.github/ci/areas.json`).
`tests/SourceTest.php` runs the same cases on the conformance guest as a `php-source` tree
(`tests/testdata/source_guest`), then the digest, the tree's bounds and links, the stream wrapper,
one include per tree, the declaration scan and the refusal of a tree that would redeclare what this
process has. It needs FFI and `EXT_HOST_LIBRARY`; `scripts/host-cases.sh` runs it too.
`tests/FramesHostTest.php` runs progress events and reverse calls on the frames conformance guest
as a process (`tests/frames_guest.php`) and as a source tree (`tests/testdata/frames_source_guest`),
with the same needs. `tests/EventStreamsTest.php` runs the guest's event streams on the shared cases
(`lib/pledge/testdata/v1/stream-cases.json`), and `tests/StreamHostTest.php` a host against them, as a
process and as a source tree (`tests/testdata/stream_source_guest`); `scripts/host-cases.sh` runs it too.

### Coordinating package writes

A C library exposing `package_writer` lets PHP participate in the same writer
boundary as the CLI and CTX:

```php
$engine = new EXT\IO\Host\Engine();
$result = $engine->withPackageWriter('/path/to/ext-home', function () use ($engine) {
    // Plan, publish and update approval within this workflow.
    return 'done';
});
```

Use the Ext home, not its `packages` subdirectory. The scoped helper releases
the native handle in `finally` and returns your callback's result. For explicit
lifetime control, use `packageWriter($home)` and `close()` in your own `finally`.
Close is idempotent. The C engine rejects contention and stale locks with
`HostError::$status === 'exists'`, and rejects release of a replacement directory
with `mismatch`. It never steals locks or recursively removes their contents.
An abrupt process exit leaves a stale lock; confirm the owner stopped before
manual removal. Store/trust calls do not lock implicitly, and all writers must
cooperate. `scripts/host-cases.sh` runs these checks with the PHP host suite.

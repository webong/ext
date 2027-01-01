# Pledge: the shared C addon engine

Pledge is how programs talk to each other. An addon (or plugin) is a program that makes a pledge, and this
library is the host, the guest, the package store, trust, the registry and the execution graph that
keep it. With `lib/ledger` (programs find each other) and `lib/agenda` (programs work together) it
is one of the three libraries every binding is built on. It was formerly `lib/plugin` with names
`ext_plugin_*`.

Pledge is Ext's **primary** addon/plugin engine for every language, including Go: Go hosts reach it
through `pkg/ext-go/cengine/pledge` over `purego`, `cgo` or `c2go` drivers (the former pure-Go host
session is test-only in `engine/plugin/plugintest/refhost`), and every other language SDK hosts on it
directly. See [the parity checklist](../../docs/plugin-engine-parity.md) and
[the library opener ADR](../../docs/adr-library-opener.md). Prebuilt platform archives ship with
each `ext-pledge-vX.Y.Z` GitHub release.

Pledge and ledger use the [Ext graph model](../../docs/adr-ext-graph.md).
`package.graph` exports resolved package facts as a schema and transaction that
ledger can ingest unchanged. Pledge neither links ledger nor grants authority
through those facts.

The same native engine can be embedded in Go, Rust, Zig, Node.js, Python, Ruby,
PHP, Lua, .NET, Swift and Java. Static linking is the default for compiled C/C++/Rust/Zig
consumers; shared libraries support runtime loading (`purego`, `ctypes`, FFI, P/Invoke, JNI).
The engine itself contains no Go runtime. Ext's `ext.io.pc/v1` guest protocol and language
guest implementations remain unchanged.

## Names

Every public name of this library is in the `ext_pledge_` name space (macros `EXT_PLEDGE_`), and the
side comes next, so the host and the guest never meet and no other library of `lib/` collides with it
(`lib/ledger` is `ext_ledger_`):

| Prefix | Header | What it is |
| --- | --- | --- |
| `ext_pledge_host_*` | [`ext_pledge_host.h`](include/ext_pledge_host.h) | the host ABI: embed the engine, admit a plugin and call it |
| `ext_pledge_store_*` | `ext_pledge_host.h` | the installed package store |
| `ext_pledge_guest_*` (exports) | [`ext_pledge_guest.h`](include/ext_pledge_guest.h) | the guest ABI a plugin built as a C shared library (or a `.wasm`) exports: `abi_version`, `open`, `call`, `close`, and on wasm `alloc` and `free` |
| `ext_pledge_guest_*` (functions) | [`ext_pledge_author.h`](include/ext_pledge_author.h) | the C guest authoring API (`create`, `descriptor`, `invoke`, `emit`, ...) |
| `ext_pledge_instance_*`, `ext_pledge_instances_*`, `ext_pledge_stream_*`, `ext_pledge_streams_*`, `ext_pledge_event_stream_*`, `ext_pledge_event_streams_*` | [`ext_pledge_instance.h`](include/ext_pledge_instance.h), [`ext_pledge_stream.h`](include/ext_pledge_stream.h) | instance leases, pull streams and event streams (`ext.stream/v2`) |
| `ext_pledge_surface_*` | [`ext_pledge_surface.h`](include/ext_pledge_surface.h) | the rules of the desktop contracts, and the desktops of a provider ([surface.md](surface.md)) |
| `ext_pledge_open`, `ext_pledge_call`, `ext_pledge_close`, `ext_pledge_abi_version`, `ext_pledge_free`, `ext_pledge_code_name` | `ext_pledge_host.h` | the library interface: the engine's objects behind four functions, as every library of `lib/` has; code names are identifiers (`not_found`), as the ledger's are; [`interface.json`](interface.json) describes it and `describe` serves it |
| `ext_pledge_services_call`, `ext_pledge_sha256` | `ext_pledge_host.h` | the engine's pure services by name on JSON (also handle 0 of the library interface), and its digest |
| `ext_pledge_buffer`, `ext_pledge_status`, `EXT_PLEDGE_OK` ... | `ext_pledge_host.h` | the shared buffer, status type and status codes |

The libraries are `libext_pledge_host` and `libext_pledge_guest` (static: `ext_pledge_host_static`,
`ext_pledge_guest_static`) and the CMake package is `find_package(ext_pledge)` with the targets
`EXT::host` and `EXT::guest`.

## The library interface

The engine's objects are also reachable through four functions, as every library of `lib/` has, so
a binding binds these and nothing else (ext-go's purego, cgo and ccgo drivers do): `ext_pledge_open`
opens an object from a JSON config and returns a handle, `ext_pledge_call` runs an operation by name
with a JSON object in and a JSON value out, and `ext_pledge_close` frees it. Handle 0 is the library
itself: every service of `ext_pledge_services_call` ([services.md](services.md)), and the digests and
trust records. The objects are hosts (a session with one plugin, over a child process or a shared library), the
package store and the layered view. A host's callbacks (the verify and authorize policies, progress,
the observer and reverse calls) become events in its queue: the binding takes them with `events` and
answers those that ask with `answer`, from another thread than the one waiting in `start` or `call`,
so a binding needs no way to be called from C. A call's own events (its progress) carry the tag the
call was given, so many calls with progress can run at once.

[`interface.json`](interface.json) describes the interface: its objects and their configs, each
operation's input and output as JSON Schema, the events each object raises and how each is answered
(`allow`, `result` or `none`), and the code names. It is the one source of that description: CMake
compiles it into the library, `describe` on handle 0 serves it as it is, and the interface test holds
the two equal. A binding is driven by it (ext-go's `cengine/library.Describe`, whose test calls every
operation it lists and requires an answer) or generated from it, so adding an operation here and in
`src/interface.c` is all a new operation takes. `include/ext_pledge_host.h` documents the same
configs and operations for C readers.

## Running one package operation

`ext_pledge_package_run` (library operation `package_run`) runs one operation of an installed `argv`
package once and returns what it printed. The caller names the packages root, the home, the package id
and the store layout, plus either a reviewed digest or a trust file and scope; the engine then:

- takes the package writer lock, checks the digest against the review or the trust state (`MISMATCH`
  or `DENIED` otherwise), snapshots the approved bytes into a private temp directory and releases the
  lock, so a package that changes afterwards is never the one that runs;
- starts the entrypoint as `<executable> <operation>` in its own process group with the caller's exact
  environment, an empty stdin and captured stderr, kills the whole group on a timeout (1 ms to one
  hour) or when stdout passes its cap (up to 64 MiB; stderr up to 1 MiB), and removes the copy;
- answers `ok`, `failed` (with the exit code), `timeout` or `too_large`, with stdout and stderr.

With an adapter invocation (`adapter`, for an `ext.adapter` protocol) the engine also lays out what
the adapter contract gives the operation, so every host invokes an adapter the same way: the
arguments (`list`, `observe` and `inventory` take none, `programs` the arguments, `validate` and
`doctor` the selection, any other the selection when there is one, `--` and the arguments) and the
environment (the caller's, without any `EXT_ADAPTER_*`, `EXT_PROJECT_DIR` or `EXT_PROFILE` it had,
then `EXT_ADAPTER_API`, `EXT_ADAPTER_NAME`, `EXT_ADAPTER_COMMAND`, `EXT_ADAPTER_REAL_COMMAND`,
`EXT_PROJECT_DIR`, `EXT_PROFILE` and `EXT_ADAPTER_VALUE_<KEY>`). The caller decides what to run and
interprets the output (an inventory scan validates the report with the ledger). A host that streams an
adapter's input and output itself asks `adapter_invocation` for the same program, arguments and
environment and starts it, after its own review and trust check. Only the `argv` runtime is run; any other is `UNSUPPORTED`. On Windows a
`.ps1` entrypoint runs under the system's Windows PowerShell from an encoded command (`-File` would
read a forwarded `--` as a parameter name), and a `.cmd` or `.bat` one under cmd. Go reaches it through `RunPackage` in
`pkg/ext-go/cengine/pledge`.

`ext_pledge_package_template` (library operation `package_template`) takes a package template for one
target, reading nothing: artifacts that name another `os` or `arch` are dropped with the entrypoints
and assets that use them, so different targets' artifacts may share a name or a path (one
`executable` that is `tool` on darwin and linux and `tool.exe` on windows), and what is left is checked
as sealing will leave it. A template with entrypoints that keeps none for the target is
`UNSUPPORTED`. `ext_pledge_package_seal` (library operation `package_seal`) seals a package template
for one target, reading its artifacts in place and writing nothing: it takes the template for the
target the same way (an empty os and arch seal a portable package, keeping every artifact and
recording no target), and each kept artifact gets its digest (the
directory digest for a `tree`) and the target when it names none, and an empty revision becomes the
digest of the sole entrypoint's artifact or, with none or several, the SHA-256 of the canonical
manifest as sealed so far. A digest or revision the template already gives is never replaced (a
wrong digest is `MISMATCH`), and no artifact may be or hold the manifest. The result is the sealed
manifest in its canonical form, the bytes the revision covers: compact JSON in the package
manifest's field order, empty optional fields left out, metadata keys sorted, HTML-safe escapes, as
`encoding/json` writes it. Staging the files and writing the manifest stay with the caller: `ext
package pack|build|test` copies the declared artifacts into a private directory and seals there, and
Go reaches it through `SealPackage` in `pkg/ext-go/cengine/pledge` (forwarded by `cgoengine/pledge`).

## What is implemented

- Versioned [host embedding API](include/ext_pledge_host.h) (ABI 2) and described library interface (`ext_pledge_open` / `ext_pledge_call` / `ext_pledge_close`).
- Linux/macOS JSON-line subprocess backend, owning one guest per session in its own
  process group, so closing the session ends everything the guest started.
- Immutable descriptor selection, exact handshake matching independent of
  declaration order, request validation, response correlation, domain errors.
- Socket backend: a guest at the other end of a stream socket the application connected, such as one
  in a virtual machine.
- Required verification callback before spawning and authorization callback
  before dispatch. Applications authenticate the executable and choose policy.
- Bounded strict JSON: 24 MiB frames, depth 64, UTF-8, duplicate keys (including
  escaped aliases), unknown envelope fields and exact number text preservation.
- Serialized JSON-line execution; extensions may declare concurrent invocation.
- Backend extension vtable with engine-owned result sinks, close and release.
- Shared-library backend for C ABI guests ([`ext_pledge_guest.h`](include/ext_pledge_guest.h)).
- Lifecycle state and bounded graceful drain; a drain timeout reopens admission.
- Millisecond deadlines, monotonic I/O/queue waits, per-call cancellation and
  original binding context; cancellation after dispatch terminates the session.
- Shared guest dispatch, contract/schema/package/route services and integrity.
- Instance leases and replacement, scoped pull-stream lifecycle and expiry.
- The addon's side of `ext.stream/v2`: event streams that keep every item until the host acknowledges it,
  and take input and a stop ([ADR](../../docs/adr-event-streams.md)).
- The host's side of `ext.stream/v2`: the described `stream` object ([services](services.md)).
- Metadata-only observation and typed Go registry integration.
- C-owned result buffers returned to the caller and freed through the same ABI.
- Bindings in [Go](../../pkg/ext-go/README.md), [Rust](../../pkg/ext-rust/README.md),
  [Zig](../../pkg/ext-zig/engine/README.md), [Node](../../pkg/ext-ts/engine/README.md),
  [Python](../../pkg/ext-python/README.md), [Ruby](../../pkg/ext-ruby/README.md),
  [PHP](../../pkg/ext-php/README.md), [Lua](../../pkg/ext-lua/README.md),
  [.NET](../../pkg/ext-dotnet/README.md), [Darwin/Swift](../../pkg/ext-darwin/README.md) and
  [Android/Java](../../pkg/ext-android/README.md).
  Each binding's glue lives with the binding; Go reaches the engine through its library
  interface (`ext_pledge_open`, `_call`, `_close`) and needs no custom glue, and this directory
  holds the engine alone.

See the [service and resource APIs](services.md) for the common operations.
The binding examples use permissive fixture policies; applications supply their
own verification and authorization. Rust, Zig and Node (`pkg/ext-ts/engine`) expose
instance, stream and package-store wrappers alongside raw host sessions; Node host/guest
callbacks may be async and support `AbortSignal`.

## Ownership and threading

1. `ext_pledge_host_create` copies backend configuration and the descriptor. The caller keeps
   policy callback code and user data alive until `ext_pledge_host_destroy` returns.
2. `ext_pledge_host_start` verifies, spawns and handshakes. Start exactly once. A failed
   start closes the session; there is no implicit retry.
3. `ext_pledge_host_invoke` receives borrowed request bytes for the duration of the call
   and returns an owned `ext_pledge_buffer`. Free it with `ext_pledge_buffer_free`, never a
   language allocator. Use the functions from the same engine instance that
   created the handle/buffer, including when multiple addons embed static copies.
   Never exchange these objects across engine copies. Domain errors are valid response envelopes with EXT_PLEDGE_OK.
4. Calls may come from multiple threads; the backend declares whether C serializes
   them. JSON-line is serialized. Queued
   calls count queue time toward their timeout. Admission is not FIFO.
5. `ext_pledge_host_close` is idempotent, concurrent-safe and wakes blocked I/O. After
   all operations return, the owner calls `ext_pledge_host_destroy` exactly once. It
   reaps the child and frees the handle. No calls may race with destruction.

Policies run synchronously on the calling thread and must return promptly.
They must not retain borrowed JSON, reenter the same host, or unwind/throw across
C. Cancellation cannot forcibly interrupt a policy callback or `posix_spawn`.
The Go wrapper joins its cancellation callback before allowing handle disposal.

The input request supplies its identity, contract, operation, ID and absolute
RFC3339 deadline. The engine validates them against the selection. The smaller
of the request deadline and the caller's 1..UINT32_MAX millisecond timeout bounds dispatch.
Local validation/policy rejection does not terminate a healthy C session;
dispatched transport failure does. Canceling an admitted call that is still
queued does not abort a different running call. Wire deadlines with fractional
milliseconds are rounded up; Go also enforces their original precision.

## Build and consume

Prerequisites: C11 compiler, CMake, pthreads/POSIX, Go with cgo, Rust/Cargo, Zig
0.17.0, Python 3, Node.js with matching Node-API headers. No network fetches are
needed by the C build or its Rust example. Pledge builds a private copy of the
[pinned yyjson parser](../../util/yyjson/README.md) and the shared SHA-256
implementation from `util/`. The package store uses the vendored
[miniz inflate decoder](vendor/README.md) to read zip and gzip-compressed tar
archives.

```sh
cmake -S lib/pledge -B /tmp/ext-cengine -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/ext-cengine
cmake --install /tmp/ext-cengine --prefix /tmp/ext-host-package
```

The default install contains `libext_pledge_host_static.a`, `libext_pledge_guest_static.a`,
five public headers (`ext_pledge_host.h`, `ext_pledge_author.h`, `ext_pledge_instance.h`,
`ext_pledge_stream.h`, `ext_pledge_guest.h`), versioned CMake package metadata and the Ext,
yyjson, miniz and Unicode-table licenses. Add `-DEXT_BUILD_SHARED=ON` to
also build/install host and guest shared libraries (`.so` / `.dylib` / `.dll`, ABI major 2).
Linux, macOS and Windows (MinGW-w64 x86_64/ARM64 and MSVC) are supported by the
subprocess backend (`channel_posix.c` and `channel_win32.c`). Windows creates
children with explicit arguments and Unicode environment blocks, limits handle
inheritance via `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, and terminates process
trees through a Job Object (`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`).

CMake consumers use:

```cmake
find_package(ext_pledge CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE EXT::host) # static default
# EXT::host_static is explicit; EXT::host_shared exists when installed.
# EXT::guest / guest_static / guest_shared omit host and resource runtimes.
```

The exported targets carry header paths, static API definitions and required
system libraries. The static archive uses position-independent code so it can
be embedded in a Node addon. Manual C consumers define `EXT_PLEDGE_HOST_STATIC` and
link `-lext_pledge_host_static -pthread -lm`, plus `-ldl` on Linux. Parser symbols are privately prefixed
at build time, allowing applications to link their own yyjson version; the inflate
decoder's functions are prefixed the same way, so an application's own miniz or zlib is untouched.

Prebuilt libraries are attached to each `ext-pledge-vX.Y.Z` GitHub release, one archive per
platform (`scripts/ext-pledge-release.sh`, see [module versioning](../../docs/module-versioning.md)):
a host that loads the engine at run time, such as the Python host, needs no C toolchain.

Go reaches the engine through `cengine/pledge`: the shared library through purego by default, or
linked through cgo when the program imports the cgo driver (`cgoengine/pledge/linked`, tag
`ext_pledge_cgo`), which names no library, so cgo is given the link:

```sh
CGO_CFLAGS="-I$PWD/lib/pledge/include -DEXT_PLEDGE_HOST_STATIC" \
CGO_LDFLAGS='-L/tmp/ext-cengine -lext_pledge_host_static -lpthread -lm' \
  go build -tags ext_pledge_cgo ./pkg/ext-go/cgoengine/pledge/examples/host
```

For shared linkage, link `-lext_pledge_host` without `-DEXT_PLEDGE_HOST_STATIC` and give the
runtime library search path. The Rust example defaults to static linkage and
accepts `--features shared`. Zig and Node builds select the archive or dynamic
library through linker flags; the runner demonstrates both choices.

Static embedding needs no separately deployed Ext library. Node still loads a
`.node` addon, with the C engine compiled into that addon. Go hosts without a C
toolchain use `cengine/pledge` over purego (with a prebuilt shared library) or c2go;
only the `ext_pledge_cgo` driver requires a C toolchain.
Browsers need a WASM embedding; they cannot load a native `.node` addon.

## Portable guest core

`-DEXT_BUILD_HOST=OFF` builds the guest dispatcher, strict wire parser, pure JSON
services, hashing and cancellation without pthreads, process launch, filesystem
access, instances or streams. Use `EXT::guest` or `-lext_pledge_guest_static`. Native
builds can also select that smaller library independently of the host target.

The checked-in `cmake/wasi-zig.cmake` toolchain builds WASI Preview 1 with Zig
0.17.0, including the correct Wasm archiver. `scripts/plugin-wasi-core.sh` builds
and executes both a C guest and the Rust `guest-only` binding in wazero. It needs
Zig, Go and Rust's `wasm32-wasip1` target. Guests still own their transport loop;
using the public wire contract requires no engine linkage.

## Embedding and execution are separate choices

Embedding chooses static or shared linkage. Backend configuration chooses how
plugins execute. Static engine linkage does not make a subprocess guest built-in.
The built-in C backends are the JSON-line subprocess and socket; a reviewed bridge can expose
HashiCorp behind that same contract. An engine service is deferred.

Embedding ABI **2** separates `ext_pledge_host_options` (descriptor and
policy) from `ext_pledge_backend_options` (kind, configuration pointer and size).
`EXT_PLEDGE_BACKEND_JSONLINE_PROCESS` accepts `ext_pledge_jsonline_process_options`.
Unknown kinds return `EXT_PLEDGE_UNSUPPORTED`. `EXT_PLEDGE_BACKEND_EXTENSION` accepts a
`ext_pledge_backend_extension` vtable for application-supplied runtime mechanics.
Rebuild all ABI 1 bindings; guest `ext.io.pc/v1` is unchanged.

### Socket guests

`EXT_PLEDGE_BACKEND_JSONLINE_SOCKET` takes an `ext_pledge_jsonline_socket_options`: a connected stream
socket the application opened, over which the guest speaks the same JSON lines as a subprocess does.
Framing, limits, matching, deadlines and reverse calls are the subprocess backend's.

- The engine authenticates nobody and starts nothing. Whoever connected the socket knows who is there.
- The host owns the socket once create succeeds: close shuts it down and destroy closes it. A failed
  create leaves it with the caller.
- An empty descriptor takes the guest's own. The verification callback then runs after the handshake,
  on that descriptor, and before any call.
- `EXT_PLEDGE_SOCKET_OWN_CLOCK` is for a guest whose clock is not this machine's, such as a VM's. A
  deadline is an absolute time, so the engine then sends one that never passes and ignores the guest's.
  The call's timeout still bounds it here.

The Go translation (`c2goengine`) refuses this backend with `EXT_PLEDGE_UNSUPPORTED`.
Through the library interface it is `"backend":{"kind":"socket","socket":N,"own_clock":true}`.

### Runtime extensions

An extension supplies connect/handshake, invoke, close and release callbacks.
Connect returns a descriptor; invoke returns a response envelope. Both emit
exactly one bounded result into the C engine's copying sink. Callback code and
user state stay alive until release. Close is called once and can run concurrently
with connect/invoke; it must interrupt runtime work. Release runs only after all
host calls have joined. Failed create leaves ownership with the caller.

An extension that also reads the plugin's tagged frames (progress events and
reverse requests) is created with `EXT_PLEDGE_BACKEND_FRAMES` and hands them to the engine
with `ext_pledge_host_backend_progress`, `ext_pledge_host_backend_reverse_admit` and
`ext_pledge_host_backend_reverse_run`: the engine validates, limits, admits and answers as
it does for a process it reads, and the backend keeps its transport and threads.
Without the flag the engine refuses a descriptor that declares progress or reverse
operations, since the backend could not carry them.

### Shared-library guests

`ext_pledge_shared_library_backend_create` turns an absolute path to a C ABI guest (the four
`ext_pledge_guest_*` exports of [`ext_pledge_guest.h`](include/ext_pledge_guest.h), from C, C++, Rust, Zig, Go
`-buildmode=c-shared` or Swift) into an `EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT` backend, so any
language that binds this engine can host one without a loader of its own:

```c
ext_pledge_shared_library_options library = {sizeof(library), "/opt/plugins/echo/1.0.0/libecho.so"};
ext_pledge_backend_extension_context ext;
ext_pledge_shared_library_backend_create(&library, &ext);
ext_pledge_backend_options backend = {sizeof(backend), EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT, &ext, sizeof(ext)};
ext_pledge_host_create(&host_options, &backend, &host);   /* then ext_pledge_host_start, ext_pledge_host_invoke ... */
```

It behaves as the Go loader in `pkg/ext-go/cengine/cguest` does. Nothing is loaded until
connect, which runs after the host's verify policy. Each canonical path is loaded once and
never unloaded. A library whose ABI version is not 1 or that lacks an export is refused.
Calls are serialized, with the ABI's 24 MiB response capacity and no retry. A nonzero ABI
status, an impossible length, or a call that outlives its deadline or cancellation ends the
session. Native code cannot be interrupted, so close only refuses further calls, and the
handle is closed in release. The C ABI has no frames, so a descriptor that declares progress
or reverse operations is refused, as for any extension without `EXT_PLEDGE_BACKEND_FRAMES`.
`tests/shared_library.c` checks it against C guests and, given a path, against the Go-built
guest that `tests/crosslang` runs through the Go loader.

Go consumers open a session on the engine (`cengine/pledge`) with a reviewed `Connect` factory:

```go
lib, err := pledge.Default()
session, err := lib.Open(ctx, descriptor, plugin.Options{
    Verify:    verifySelection,
    Authorize: authorizeRequest,
    Connect: func(ctx context.Context, selected plugin.Descriptor) (plugin.Backend, error) {
        return hashicorp.ConnectProcess(ctx, reviewedProcess)
    },
})
```

The factory runs after verification, and C checks its handshake against the selection. The same boundary accepts
other Go `plugin.Backend` implementations without nesting another session.
This provides backend reachability, not a claim that those runtimes are ported
into C. Backend contexts preserve the Go caller's values, bounded by per-call deadlines
and backend lifetime cancellation. Local Go error causes remain available to
the calling Go application; only status codes cross the C ABI.

`Session.State()` exposes C-owned lifecycle state; `Session.Close(ctx)` drains admitted calls
and `Session.Abort()` aborts. Typed host calls (`author.Call`) take any session.
See [the parity checklist](../../docs/plugin-engine-parity.md) for current engine coverage.

## Reproduce checks and measurements

From the repository root:

```sh
ZIG_BIN=/path/to/zig \
NODE_INCLUDE_DIR=/path/to/node/include/node \
EXT_CENGINE_BUILD_DIR=/tmp/ext-cengine-proof \
  scripts/pledge-cengine.sh
```

Set `EXT_CENGINE_LINKAGE=shared` to exercise the same host examples and Go
conformance harness through the optional shared library. Use separate output
directories for each run. Native sanitizer checks use the default static target.
`EXT_CENGINE_SKIP_SANITIZE=1` leaves out the sanitizer builds and the installed-package
check, and `EXT_CENGINE_SKIP_BENCH=1` the benchmarks; CI runs them on their own as
`engine/pledge (sanitize)` and, on a push to `main`, `engine/pledge (bench)`.

The runner retains binaries, sanitizer builds, JSON results and raw benchmarks
in the output directory. It checks:

- Existing `plugintest.Run` backend conformance through the Go wrapper.
- Direct C admission, policy denial, handshake mismatch and cleanup behavior.
- Shared invalid-JSON fixtures, malformed/oversized/truncated guest replies,
  response correlation, fragmented frames and stalled/exiting guests.
- Go race detection for wrapper lifecycle and callbacks.
- C address/undefined-behavior sanitizers and a separate thread-sanitizer build.
- Go/Rust/Zig/Node hosts calling the same engine; Node event-loop responsiveness.
- Rust/Zig resource ownership, Node integrity/observation and installed CMake targets.
- End-to-end startup, latency, throughput and host peak RSS against the existing
  Go JSON-line host. Three fresh-process repetitions, alternating engine order.

To also run the C engine's Go conformance harness against prebuilt Rust and Zig
command guests, set `EXT_CENGINE_RUST_GUEST` and `EXT_CENGINE_ZIG_GUEST` to those
absolute paths. These artifacts can be built from `pkg/ext-rust` and `pkg/ext-zig`.

Use `EXT_CROSSLANG_ENGINE=c` with `scripts/plugin-crosslang.sh` for Rust/Zig
JSON-line, C ABI and WASI guests and a native Go guest through C-owned sessions.
The runtime integration remains in Go; this does not port those runtimes to C.

Earlier measurements (superseded prototype): [prototype evaluation](evaluation.md). Tests establish
these scenarios, not exhaustive wire compatibility or memory safety.

## Explicit scope limits

The built-in process backend accepts an absolute executable and explicit, copied
argument/environment arrays. The default environment is empty; stderr is inherited. Applications must use reviewed
immutable artifacts and ensure unrelated inherited file descriptors have
close-on-exec set. The engine owns/reaps its direct child; embedding applications
must not reap that PID independently. The guest leads its own process group (a job
object on Windows), and closing the session kills the group, so its own children go
with it unless they leave the group (`setsid`, `setpgid`). On Windows the job object
also ends the tree when the host dies. On POSIX a host that dies without closing the
session (an uncatchable kill) leaves the guest to see end of input and its children
unsignalled, so a host that must end the tree when it is interrupted catches the
signal and closes its sessions. There is no OS sandbox. Artifact discovery, signature verification mechanisms and deployment
remain application/library-layer responsibilities, not hardcoded product rules.

HashiCorp, native Go and wazero/yaegi runtimes can be supplied through
the Go backend extension; they are **not ported into C** (C does include the built-in
shared-library guest backend `ext_pledge_shared_library_backend_create` and the optional
WAMR backend for Wasm ABI guests in [`wamr/`](wamr/README.md)). The C engine owns schema, package, instance, stream, observation and guest
mechanics across Linux, macOS and Windows. `Close` is abortive; `Drain`
provides bounded graceful shutdown.

A package manifest declares 1 to 64 contracts when it has an entrypoint. A manifest with no
entrypoint is a program-only package: it starts nothing and serves no contract, so it may declare
none (a product shipped only for its launcher is one). A plugin descriptor always declares at least one.

Manifest validation and `package.resolve` are bounded by the input size: duplicate names and
paths and tree overlap are found by sorting, providers by a hash index, and one directory digest
stops at 250,000 files or 64 MiB of path text. Before these bounds a 4 MB manifest of 4096
artifacts could take minutes to validate (`services.md` has the details). `tests/limits.c` holds
verdicts to a naive reference and CPU time to a bound at the documented limits; `tests/fuzz.c` is a
libFuzzer target (`-DEXT_FUZZ=ON`, clang) for the parsers and validators, run with a per-input
`-timeout` because sanitizers do not see an input that is merely slow.

The parser and output copy allocate native memory; the frame limit is not a
whole-process memory limit. The measured Go allocation count excludes that C
memory. Production hardening would require allocation-failure testing, longer
fuzzing campaigns, resource accounting, API compatibility review and broader platform/workload checks.

### Command guests in execution graphs

A local package row can supply a host-owned `launch` object. Its `kind` is
`process` (stdio protocol) or `command` (private authenticated loopback protocol).
The graph always resolves the executable from its reviewed snapshot; `launch`
cannot override that path. `environment` is an explicit array of `NAME=value`
strings and `working_directory` is optional and absolute. For `command`,
`standard` holds three borrowed POSIX descriptors or Windows HANDLE values for
stdin, stdout and stderr. Keep them valid until `start` returns. `extra_fds`
optionally lists POSIX descriptors 3–64 to preserve at the same numbers; Windows
rejects this feature explicitly. The engine duplicates the required handles.

The engine generates fresh `EXT_COMMAND_ADDR` and `EXT_COMMAND_TOKEN` values;
it does not accept these credentials from the supplied environment. The host
supplies `EXT_COMMAND_ID`, `EXT_COMMAND_REVISION` and `EXT_COMMAND_VERSION` from
the selected identity for existing command guests. The command transport does
not use stdin/stdout for protocol frames. No guest protocol change is required.

Graph `call` supports `progress` limits and tagged progress notifications.
`process_exit` returns the root process's observed shell exit code, or -1 while
it is running. Closing the graph remains mandatory: it cancels the whole graph,
reaps owned children and removes snapshots after calls have joined. The native
POSIX and Windows channels implement command launch; the translated channel
shim returns `unsupported` instead of treating command streams as protocol pipes.

### Ordinary command nodes

`execution_graph` with `mode: "commands"` owns ordinary subprocesses without
requiring an Ext guest handshake. Host-only `process_start` accepts the selected
executable, arguments, environment, working directory and borrowed OS handles;
`process_poll` reports PID and exit status; `process_close` stops its process
group (POSIX) or job (Windows) and reaps the leader. Graph close releases all
remaining nodes in reverse creation order. Exit observation retains the POSIX
leader until close, preventing PID reuse during group cleanup.

`command_scope` exposes the same operations and owns them alongside its reviewed
dependency snapshots. Starts also name an `artifact`: a regular file in that
snapshot, checked without following links. A host may select an interpreter for
that artifact. Interpreter selection, invocation arguments and authorization
remain host policy; these operations are not available through the shell broker.
Scope close stops processes before removing their private copies.

`process_start` takes either `standard`, three borrowed handles, or `terminal`, a terminal
the caller opened and keeps the other side of: on POSIX a descriptor of the program's side
(`posix_openpt`, `ptsname`), on Windows an `HPCON` (`CreatePseudoConsole`). The program leads a
session of its own with that as its controlling terminal, and starts with the default action for the
signals a terminal sends, whatever the host ignores. The caller reads, writes and resizes its side,
and closes it after `process_close`. A shell puts its jobs in process groups of their own, so closing
such a node on POSIX kills every process of the session and every one below the leader, whatever
session that is in. One that left the session and whose parent is gone is not found; on Windows the
job ends them all. A `sandbox` applies as to any command, and the program may open its own terminal
by name.

On macOS a caller keeps the program's side open until it has read everything: when the last process that
has it open exits, the kernel now and then drops what was written and not yet read. `posix_openpt` there
can also fail once with an error that is not one (-6) while others open terminals, and succeeds when it is
asked again.

POSIX ordinary nodes have a native parent-death guard; Windows uses its existing
kill-on-close job. A worker with its own private liveness channel may explicitly
set `external_liveness` so the guard does not preempt its shutdown sequence.
POSIX command guests receive a bounded interrupt opportunity before forced
termination, allowing nested graphs and scopes to close. This is lifecycle
ownership, not a sandbox: a deliberately detached process can escape a POSIX
process group, and an uncatchable host kill cannot run snapshot cleanup.

On POSIX, a command launched with its host's foreground controlling terminal
receives that terminal for its process group. Closing the command restores the
previous foreground group when the command still owns it; background launches
never take foreground ownership. This also applies to nested command graphs.

`bin/cmd` (`ext bridge --config`) and Go hosts (`cengine/pledge/host/commandscope`,
`ctx`, `cto`) use these nodes for ordinary subprocesses and liveness management: C owns
starting, exit observation, termination and reaping, while hosts retain selection, trust
review, discovery deadlines and policy. `scripts/package-acceptance.sh` exercises process-node,
adapter and bridge checks on POSIX without fetching external adapter repositories.
### Live peer transport

The described `peer` object owns same-user Unix socket publication and calls
on macOS and Linux (and local named pipes on Windows). It authenticates both
endpoints, pins the leased directory registration, and handles descriptor
validation, renewal, bounded connections, and shutdown. The host supplies
policy through the caller-thread `peer_review`, `peer_invoke`, and `peer_renew`
events, and answers `peer_directory` events from its own directory of live peers.
See the [native peer interface](../../docs/live-peer-native-interface.md).

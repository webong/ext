# Build a plugin once, choose its runtime

The Ext plugin library supports all four runtime families in the comparison:
native Go plugins, HashiCorp RPC subprocesses, WASM/WASI, and C shared libraries.
It also provides in-process endpoints and JSON-line connections. All use the
same descriptors, typed methods, host admission and `ext.io.pc/v1` envelopes.
These are runtime implementations in the library; applications and adapters
provide their own domain contracts and trust decisions.

## Authoring workflow

1. Define `author.Method[Input, Output]`, including schemas where needed.
2. Register the handler with `author.Register` and provide guest authorization.
3. Create a guest with `Registry.Guest`.
4. Choose a small entry point for the runtime below.
5. On the host, use `pledge.Open` (`pkg/ext-go/cengine/pledge`) with reviewed metadata, verification,
   authorization, and the chosen backend's `Open` or `Connect` function.
6. Call the same typed method using `author.Call`.

The [echo implementation](../examples/plugins/go/plugin-runtimes/echo/echo.go) and
[host](../examples/plugins/go/plugin-runtimes/host/main.go) demonstrate this. The echo
handler, schema and descriptor are shared by three build targets; only their
entry points differ. Existing health, configuration and pull-stream contracts
can also run over these backends' unary calls. Reverse host services need an
explicit binding and authorization; loaders do not automatically inject them.

| Runtime | Guest entry point | Host entry point | Availability |
| --- | --- | --- | --- |
| Native Go | Export `ExtPlugin(context.Context) (plugin.Backend, error)` | `nativego.Open(ctx, absolutePath)` | Linux, macOS, FreeBSD; cgo and Go plugin build support required |
| WASI Preview 1 command | `jsonline.ServeStdio(ctx, guest)` | `wasm.Open(ctx, verifiedBytes, options)` | wazero-supported host targets, no cgo required |
| C shared library | Four C exports backed by `pkg/ext-go/cengine/cguest/guest.Server` or a foreign implementation | `cguest.Open(ctx, absolutePath)` | Linux, macOS and Windows (amd64, arm64) without cgo via purego; Linux, macOS, FreeBSD and Windows with cgo (exporting a Go `-buildmode=c-shared` guest requires cgo) |
| Go source (yaegi) | The same `ExtPlugin` factory as native Go, in a package of Go source shipped as a tree artifact (entrypoint runtime `go-source`) | `yaegi.Open(ctx, verifiedDir, digest, options)` or `yaegi.PackageOptions` with a caller-opened C host | Every platform Go builds for, no cgo; imports limited to a host-chosen allow-list; see its [guide](../pkg/ext-go/yaegi/README.md) |
| HashiCorp | `hashicorp.Plugin` and go-plugin serving | `hashicorp.Connect` | Existing gRPC and net/rpc bindings; see its [guide](../pkg/ext-go/hashicorp/README.md) |

`nativego.Supported()` and `cguest.Supported()` report whether the loader is
compiled into the current build. Unsupported builds return
`plugin.ErrUnsupported` without loading code. They do not claim that an arbitrary
artifact's architecture or dependencies are compatible. The WASI implementation
supports **Preview 1 commands speaking Ext JSON lines**, not every WASM binary,
WASI Preview 2 component or arbitrary exported-function interface.

## Build and use the shared example

Run from the Ext repository root. Use the same Go toolchain, source tree and
build flags for the host and native Go guest. The commands below create local
artifacts and run the example; they do not install anything.

```sh
mkdir -p /tmp/ext-plugin-example
go build -o /tmp/ext-plugin-example/host ./examples/plugins/go/plugin-runtimes/host

# WASI: a Go command compiled to wasm.
GOOS=wasip1 GOARCH=wasm go build -o /tmp/ext-plugin-example/echo.wasm ./examples/plugins/go/plugin-runtimes/wasi
/tmp/ext-plugin-example/host --backend wasm \
  --artifact /tmp/ext-plugin-example/echo.wasm \
  --sha256 "$(shasum -a 256 /tmp/ext-plugin-example/echo.wasm | cut -d ' ' -f 1)"

# Native Go: Linux, macOS or FreeBSD with cgo.
go build -buildmode=plugin -o /tmp/ext-plugin-example/echo.so ./examples/plugins/go/plugin-runtimes/nativego
/tmp/ext-plugin-example/host --backend nativego \
  --artifact /tmp/ext-plugin-example/echo.so \
  --sha256 "$(shasum -a 256 /tmp/ext-plugin-example/echo.so | cut -d ' ' -f 1)"

# C ABI: this extension is for macOS; use .so on Linux/FreeBSD or .dll on Windows.
go build -buildmode=c-shared -o /tmp/ext-plugin-example/echo.dylib ./examples/plugins/go/plugin-runtimes/cshared
/tmp/ext-plugin-example/host --backend cshared \
  --artifact /tmp/ext-plugin-example/echo.dylib \
  --sha256 "$(shasum -a 256 /tmp/ext-plugin-example/echo.dylib | cut -d ' ' -f 1)"
```

Each example is intended to print `Hello from Ext`. Use native shell paths and
SHA-256 tooling on Windows. Hashing your own local build is an example trust
decision; computing a digest of a downloaded file does not establish publisher
trust. Production hosts verify reviewed packages and protect artifact paths and
their native dependencies against replacement before and during loading.

## Native Go guests

The entire transport entry point can be:

```go
func ExtPlugin(ctx context.Context) (plugin.Backend, error) {
    guest, err := registry.Guest(author.Options{Authorize: authorize})
    if err != nil {
        return nil, err
    }
    return inprocess.New(guest)
}
```

Define this in `package main` and build with `-buildmode=plugin`. The exported
factory must have exactly that signature. Each factory invocation must return
an independent backend and its `Close` must release any owned resources. For a
guest that owns instance/stream managers, return a backend whose `Close` closes
those too. The factory context bounds startup and must not become the guest's
lifetime context; `cengine/pledge.Open` cancels its startup context after the handshake.

Loading runs Go package initializers before the Ext handshake. Native Go has no
isolation from the host. Loader initialization cannot be canceled, handlers
must honor contexts, and `Close` releases resources but does not unload code.
Build the host and plugin with matching toolchains, relevant flags and shared
dependency source. See the [Go plugin documentation](https://pkg.go.dev/plugin)
for upstream build and platform restrictions. Restart the host to fully discard
old native code; use immutable artifact paths for each selected revision.

## WASI guests

Go authors use the existing typed guest and call `jsonline.ServeStdio` from
`main`. The [WASI entry point](../examples/plugins/go/plugin-runtimes/wasi/main.go) also
handles errors on stderr. Guests in other languages implement the existing
JSON-line hello/request/response protocol. Stdout is exclusively protocol data.

`wasm.Open` creates a dedicated wazero runtime and persistent command per
backend. It compiles the supplied verified bytes; Ext does not choose file paths
or grant permissions from module metadata. `cengine/pledge.Open` establishes readiness
through the usual exact handshake, so start failures and protocol mismatches
fail admission. The backend lifetime is independent of the startup context.

Defaults and limits:

- At most 64 MiB of module bytes, and 4096 linear memory pages (256 MiB).
- `Options.MemoryLimitPages` may set a different linear memory bound up to
  65536 pages. This does not bound total host/compilation memory or provide fuel
  accounting. The host should also bound concurrent runtimes.
- Every `wasm.Open` compiles the module unless `Options.CompilationCache` is set. A host
  that opens the same module more than once creates one with `wasm.NewCompilationCache()`,
  shares it among those sessions and closes it after they have closed. Compiling is most of
  the cost of opening a large module (about 150 ms for the Zig guest on a laptop, 3 ms from
  the cache). The cache keeps every module it compiles until it is closed, so it is not a bound
  on distinct modules; a host that loads unrelated modules chooses which sessions share one.
  The same field exists on `ABIOptions` and `CommandOptions`.
- No inherited environment, filesystem or sockets. `Args`, `Env` and `FS` are
  explicit grants. Clocks, interruptible sleep and system random bytes support
  normal Go/WASI execution. Filesystem implementations must confine access;
  `os.DirFS` alone does not prevent symlink escape.
- Diagnostics are discarded by default. Setting `Stderr` forwards at most
  64 KiB per module by default; `MaxStderrBytes` changes that cap. Diagnostic
  text is guest-controlled. Host writers and filesystem operations must return
  promptly; the runtime cannot forcibly interrupt arbitrary host Go callbacks.
- Calls are serialized. Dispatch cancellation or `Close` closes both protocol
  pipes and terminates WASM execution, including compute loops. There is no
  retry or continuation of that session. `Wait(ctx)` observes actual exit/traps.
- Runtimes are built without DWARF (`WithDebugInfoEnabled(false)`). Terminating a running
  guest unwinds it, and wazero would look up a source line in the module's debug information
  for every frame, reading the entries from the start each time; a Zig command built with debug
  information then kept `Close` busy for seconds on a loaded CI runner. A trap still lists the
  functions it passed through, but not their source lines.

The implementation pins wazero v1.10.1 to retain its
[Go 1.23 minimum](https://github.com/tetratelabs/wazero/blob/v1.10.1/go.mod).
The runtime's [configuration reference](https://pkg.go.dev/github.com/tetratelabs/wazero@v1.10.1#RuntimeConfig)
documents linear memory limits and execution cancellation.

## C ABI guests and foreign hosts

The portable contract is [ext_pledge_guest.h](../lib/pledge/include/ext_pledge_guest.h).
ABI version `1` is independent of `ext.io.pc/v1` and domain contract versions.
Every library must export these C calling-convention symbols:

| Export | Purpose |
| --- | --- |
| `ext_pledge_guest_abi_version` | Return `1` |
| `ext_pledge_guest_open` | Create an independent nonzero opaque session handle; return zero on failure |
| `ext_pledge_guest_call` | Perform handshake (`1`) or invocation (`2`) with bounded JSON buffers |
| `ext_pledge_guest_close` | Release the handle's resources after calls finish |

The handshake request is `{"deadline":"<RFC3339 timestamp>"}`; its response is
the Ext descriptor. Invocation uses ordinary `plugin.Request`/`Response` JSON.
Handshake must precede invocation. Status zero means a valid response, including
intentional domain failures encoded as `Response.error`. Other statuses are
transport failures; hosts must close the handle and must not replay the call.

The caller allocates request and response memory and owns it throughout.
Responses have exactly `plugin.MaxFrameBytes` (24 MiB) capacity, and the guest
reports the written length. There is no buffer-resize retry that could repeat
side effects. Guests must not retain/free caller pointers, overrun buffers, or
let exceptions cross the C boundary. Host and guest may use different languages
and allocators. The Go host uses C-allocated byte buffers; Go pointers and Go
objects never cross between independently compiled runtimes.

For Go, copy the [four cgo wrappers](../examples/plugins/go/plugin-runtimes/cshared/main.go)
and use `guest.New(factory, options)`. The helper owns handles, enforces capacity
(64 by default), serializes each handle, validates envelopes and applies
deadlines. It deliberately requires an explicit factory so each handle owns
its backend's resources. `CallInto` checks lengths; callers still must supply
valid native pointers. cgo's generated header declares the Go exports; foreign
implementations can use the portable header directly. Both have the same ABI.
A foreign host can load the Go-built library and use these four exports too;
that host must implement Ext selection, validation and admission policy itself.

Rust authors can use `ext_io::addon::export_guest!(factory)` from the
[Rust SDK](../pkg/ext-rust/README.md). Zig authors can use
`comptime { sdk.cabi.exportGuest(factory); }` from the
[Zig SDK](../pkg/ext-zig/README.md). These helpers implement serialization,
validation, dispatch and handle/buffer ownership around typed guest methods.
Both SDKs also serve command guests over JSON lines and compile them to WASI.
They include host Sessions for consuming Ext guests from those languages.

For other languages, implement the four exports in the header and the Ext JSON
envelopes. A library with unrelated C symbols does not become an Ext guest just
because the host can load its file. Run `scripts/plugin-crosslang.sh` for the
Rust/Zig/Go interoperability suite; see each SDK's guide for toolchain setup.

Native code has full host-process access. The host can stop waiting on a canceled
call, but it cannot forcibly stop that code. Cancellation closes admission;
cleanup happens after the active native call returns. `Close` initiates this
cleanup and `WaitClosed(ctx)` waits for actual handle disposal. A guest that
ignores deadlines can keep work/resources alive, and a native fault can crash
the host. No loaded library is unloaded, including on ABI failure, because its
initializers may already have created runtimes or callbacks. This lifetime rule
applies to all C ABI guests, including Go `c-shared` libraries.

## Source guests in other interpreters

A source guest is shipped as source and runs in the host's own interpreter instead of a child
process. Go's is yaegi (`go-source`, above). Ext owns the same route for the interpreted SDKs:
`lua-source`, `php-source`, `ruby-source`, `python-source` and `js-source`, each in its language's SDK beside
its host, decided in [source guests](adr-source-guests.md) and built: `engine:source` in Lua's
`ext_io.host`, `Engine::source()` in PHP's `EXT\IO\Host`, `Engine#source` in Ruby's
`EXT::IO::Host`, `Engine.source` in Python's `ext_io.host` and `new engine.Host({source})` in
JavaScript's `ext-io/plugin/engine` (each SDK's guide: [Lua](../pkg/ext-lua/README.md#source-guests-in-this-process),
[PHP](../pkg/ext-php/README.md#source-guests-in-this-process), [Ruby](../pkg/ext-ruby/README.md#source-guests-in-this-process),
[Python](../pkg/ext-python/README.md#source-guests-in-this-process),
[JavaScript](../pkg/ext-ts/engine/README.md#source-guests-in-this-process)). The products and any other
host use these runtimes rather than keep their own.

How one works, in every language:

- **The package.** An entrypoint whose runtime is `<language>-source` names a tree artifact. Its
  root holds one entry file, and evaluating it gives the host the guest: the same SDK `Guest`, with
  the same descriptor and handler, that the language's JSON-line guest serves over stdio. Lua's
  `init.lua` and PHP's `init.php` return it, Ruby's `init.rb` ends with it, and Python's
  `__init__.py` sets `GUEST` to it; JavaScript's `index.mjs` exports it as its default. The tree's other files are loaded from the same verified bytes
  (Lua's `require`, PHP's `require __DIR__ . '/...'`, Ruby's `require_relative`, Python's and
  JavaScript's relative imports). One tree can be shipped under a process entrypoint and a source entrypoint both.
- **The host.** The host opens an ordinary engine session whose backend is an extension
  (`EXT_PLEDGE_BACKEND_EXTENSION_CONTEXT`): connect evaluates the entry file and answers with the
  guest's `handshake()`, invoke calls its `invoke(request)`. The engine still runs the policies,
  checks the handshake against the descriptor, validates requests and responses and applies
  deadlines. It calls invoke on the thread that called the session, so the callbacks are like the
  policy callbacks each host already takes. JavaScript's host uses the `events` backend instead, which
  asks the same two questions on Node's event loop.
- **Verification.** The host re-verifies the installed package and runs its verify policy, then
  reads the tree once, holds it to the artifact's digest and evaluates what it read.
- **Selection.** A host lists `<language>-source` among the runtimes it gives entrypoint
  selection only for packages it will run in its own process. The default is a process session,
  which stays warm across calls while it is open.

What a source guest cannot have:

| | Go (`go-source`) | Lua (`lua-source`) | PHP, Ruby, Python, JavaScript |
| --- | --- | --- | --- |
| Limits on what the guest reaches | an import allow-list | an environment table holding only what the host grants | none: the guest has the host's access |
| Stopping a call at its deadline | stops the interpreter | a count hook (on LuaJIT the guest's state runs with its compiler off), except inside a C function | only if the guest returns |
| Two versions of one library | separate interpreters | separate states | no: one copy of each class or module per process. PHP and Ruby refuse a tree that would declare what the process has; Python names each tree's modules under a package of its own, and JavaScript under URLs of its own |
| Unloading | the interpreter goes with its session | a closed state is freed | no: a tree is loaded once per process, and its hosts share its guest |

A source guest reports progress and calls its host as it does over stdio: its backend is a frames
backend (`EXT_PLEDGE_BACKEND_FRAMES`), and each call's link hands the guest's frames to the engine
(`ext_pledge_host_backend_progress`, `ext_pledge_host_backend_reverse_admit` and `_run`), which
checks them as it checks a process's. The events reach the call's progress callback, and the
reverse hooks run, on the thread that made the call.

Run in-process only what you would link into the host. Code that arrives as a package belongs in a
process session unless the host has decided otherwise for that package.

## Package metadata

Declare the runtime from the backend profile:

- `nativego`
- `wasm/wasi-preview1`
- `cshared`
- `go-source`, `lua-source`, `php-source`, `ruby-source` and `python-source`
  ([source guests](adr-source-guests.md))
- Existing `inprocess`, `jsonline`, `hashicorp/grpc`, `hashicorp/netrpc`

All currently advertise `ext.io.pc/v1`. Add supported profiles explicitly to
`packagekit.Environment.Runtimes`; `SelectEntrypoint` preflights a named entry
point before launching it. Register native profiles only when `Supported()` is
true. Native artifacts should declare host `os` and `arch`. A portable WASI
artifact omits those fields: its `wasip1/wasm` compilation target describes the
guest, while the manifest's platform fields constrain the host.

The core does not select a backend by product name or infer one from an extension.
Native paths, installation and policy belong to the consuming application or
adapter. Adoption by other consumers remains separate work.

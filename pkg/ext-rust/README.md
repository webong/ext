# ext for Rust (`ext-io`)

> **Why `ext-io`:** the bare name `ext` is taken on crates.io, PyPI and npm, so `ext-io` is the one package for all of ext's APIs, one module per area, each behind a Cargo feature of the same name. `system`, `web` and `int` are reserved names, added when someone needs them.

An *addon* is anything built on the ext libraries, its hosts and its guests. The crate has two areas:

- **`ext_io::addon`** (feature `addon`, on by default) authors an addon's guest side in pure
  Rust: typed operations, the serve loop over JSON lines, progress and reverse calls, and the C
  ABI export. It needs no C library and builds for `wasm32-wasip1`.
- **`ext_io::pledge`** (feature `pledge`) binds `lib/pledge`, the engine library that lets
  addons talk to each other: hosts, the guest registry, the package store, live peers and the
  engine's services. A Rust host runs here, on the C engine; there is no host of Rust's own.
  See [Host an addon](#host-an-addon-ext_iopledge).

The engine's other libraries, `lib/ledger` and `lib/agenda`, get a module of their own beside
`pledge` when a Rust caller needs them. The crate has not been published to crates.io yet: use a path
dependency pointing at this directory, or a Git dependency pinned to a revision of
[webong/ext](https://github.com/webong/ext). Rust 1.88+ is required by the locked
dependencies; CI and local examples use Rust 1.98.1.

## Write a typed guest

```rust
use ext_io::addon::{ContractRef, Guest, Identity, Method, Operation, Registry, Result};
use serde::{Deserialize, Serialize};
use std::sync::Arc;

#[derive(Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
struct Message { text: String }

fn guest() -> Result<Guest> {
    let mut registry = Registry::new(Identity {
        id: "example/echo".into(), revision: "build-1".into(), version: "".into(),
    })?;
    let mut echo = Method::<Message, Message>::new(
        ContractRef { name: "example.echo".into(), version: "v1".into() },
        Operation { name: "echo".into(), surface: "observation".into() },
    );
    echo.validate_input = |v| {
        if v.text.len() > 256 { Err(ext_io::addon::Error::Invalid) } else { Ok(()) }
    };
    registry.register(echo, |context, _request, input| {
        context.check()?;
        Ok(input)
    })?;
    registry.guest(Arc::new(|request| {
        // Apply your domain authorization here. This local example allows echo.
        if request.operation == "echo" { Ok(()) } else { Err(ext_io::addon::Error::Denied) }
    }))
}
```

The registry derives the descriptor and freezes it when creating a guest. Later
registry changes do not expand that guest. Input/output validators apply on
both typed host calls and guest dispatch. Serde handles payload shapes; use
`deny_unknown_fields` on strict domain structs. Validators supply domain bounds.
This crate does not implement the separate `ext.schema/v1` schema interpreter.

## Choose the guest entry point

**Standalone or WASI command:**

```rust,ignore
ext_io::addon::guest::serve_stdio(&guest()?)?;
```

`serve_stdio` is `serve` on standard input and output; `serve` and `serve_with` take
any `BufRead + Send + 'static` and `Write + Send + 'static`.

## Report progress and call the host

A guest can report progress while a call runs and call back into its host, over a
transport that carries frames (a process or a WASI command; not the C ABI). An
operation that reports declares `Operation { progress: true, .. }`; the host
operations a guest may call are declared with `Registry::declare_reverse`.

```rust,ignore
registry.register(method, |ctx, _req, input| {
    // Events reach the host in order, before the result. Dropped is routine: the
    // rate limit the host set dropped it and counts it for the next event.
    ctx.progress(Progress::log("starting"))?;
    ctx.progress(Progress::fraction(1, 3))?;
    // Call a declared host operation; the host's refusal or error comes back as
    // Error::Remote with its code (denied, busy, too_large, expired, ...).
    let signed = ctx.reverse().ok_or(Error::Unsupported)?.call(&host, "sign", &input)?;
    Ok(signed)
})?;
```

`ctx.progress` returns `Err(Unsupported)` for an operation that did not declare
progress or a transport without frames, `Err(Invalid)` for an event that breaks the
rules (nothing is sent) and `Err(Closed)` once the call is over;
`ctx.progress_limits()` gives the rate the host set, and `split_progress_text` cuts a
long line into events that each fit. `serve` reads on a thread of its own where there
are threads (`Mode::Threaded`): a handler may have several reverse calls outstanding,
and `ctx.session_reverse()` is a caller that background work keeps after the call
returned. Where there are none (a WASI command, or `Mode::Inline`) the thread that
waits for the host's answer reads for it: one request at a time, no session-scoped
caller, and a wait for an answer ends only with the answer or the end of the
connection, since standard input cannot be read with a timeout. A frame that breaks
the rules ends the session with `Error::Protocol`.

**C shared library:** configure `crate-type = ["cdylib"]`, then export:

```rust,ignore
ext_io::addon::export_guest!(guest);
```

The macro supplies the four exports from the ext [C ABI](https://github.com/webong/ext/blob/main/lib/pledge/include/ext_pledge_guest.h).
Each `open` calls the factory for an independent guest; up to 64 handles are
admitted. Handle removal releases the guest when outstanding references finish.
Guest-owned closure state can use `Arc`/`Drop` for resources. Panics are caught
at the C boundary when the build uses unwinding; `panic=abort` still terminates
the process. Foreign callers must pass valid, non-overlapping owned buffers.
They may not retain pointers, call a closed handle, or unload the library.

## Host an addon (`ext_io::pledge`)

Build the C engine first (`lib/pledge`, with CMake), then set `EXT_ENGINE_LIB_DIR` to its
library directory and enable a pledge feature. Nothing is linked without one.

| Feature | Links | Offers |
| --- | --- | --- |
| `pledge` | `libext_pledge_host_static` | everything below |
| `pledge-guest` | `libext_pledge_guest_static`, the guest core alone | `Guest`, the services, the errors; builds for `wasm32-wasip1` |
| `pledge-shared` | the shared library in place of the static archive (set a loader path) | |
| `pledge-download` | adds ureq over rustls | `download::Downloader` |

The features only add: `pledge` includes `pledge-guest`. For WASI, build the engine with
`EXT_BUILD_HOST=OFF`, point `EXT_ENGINE_LIB_DIR` at that Wasm archive and build with
`--no-default-features --features pledge-guest --target wasm32-wasip1`;
`examples/pledge_guest.rs` runs the same C dispatcher natively and in WASI
(`scripts/plugin-wasi-core.sh` reproduces both). Raw FFI users must only call symbols present
in the library they link.

`Host::process` (a child speaking JSON lines) and `Host::shared_library` (a library
exporting the guest C ABI, loaded into this process) take explicit
artifact-verification and call-authorization callbacks; `start` admits the
descriptor, and calls follow. `Host::call` generates envelope metadata; `invoke` accepts a complete
wire request. Both return full response JSON, including public domain errors.
`Cancellation` is thread-safe: a canceled call ends `Error::CANCELED`, and the
engine ends the addon's session with it. `drain` rejects new calls and waits for
admitted work; `close` aborts it, and a call waiting on another thread returns
`Error::CLOSED` at once. Policy callbacks must not reenter the same host.

`Host` and `Registry` are objects of the engine's described interface
(`ext_pledge_open`, `ext_pledge_call`; see `lib/pledge/interface.json`). A host is
configured by its builders and opened on its first operation; a builder used after
that is `Error::SEQUENCE`. Its calls run on the engine's pool, and one dispatcher
thread per host waits on the object's notifier and delivers its results and events:
progress on that thread, the verify, authorize and reverse hooks each on a thread of
its own, answered within the event timeout (30 s). `object::Object` is the raw
object for a caller with a loop of its own: `notify_fd` is readable while results or
events wait, and `call` runs any operation the description lists, `submit`,
`results` and `events` among them. `tests/pledge_host.rs` holds cancellation, close, the
shared-library backend and the raw object to it.

`peer::Peer` opens the native live-peer object from a JSON configuration with
`"object":"peer"`. A directory selects a registration, a server publishes its
descriptor, and a client exchanges a descriptor or invocation with the selected
peer. Use `start` and `status` for each operation. Poll `events` and use `answer`
to apply the app's review and invocation policy on its own thread. With the
optional absolute `ledger_library` and `ledger_path` fields, the engine uses
the selected C ledger directly. Stop and service remaining events for graceful
withdrawal, then call `close`. See the [native peer contract](../../docs/live-peer-native-interface.md).

`Host::call_progress` is `call` for an operation that declares progress: the
callback in `Progress::on_event` receives the JSON of each event, in order, before
the call returns, after the engine has validated it and applied the rate limit.
`Host::with_services` offers the addon's `reverse` operations to it: the engine
admits or refuses each request with a stable code, and the `authorize` and `handle`
hooks of `Services` are the host's policy. They run on threads of their own, up to
`max_in_flight` at a time, see a `ReverseCall` with the request JSON and the time
left, poll `is_canceled` (the time is up or the host is closing) and answer with a
payload or a public error.
`endpoint::check` and `endpoint::validate` admit loopback data endpoints and
answer with `Error::INVALID`, `Error::DENIED` or `Error::EXPIRED`, never text.
`Error::PROTOCOL` is an addon that broke the framing; the session is closed.
`tests/pledge_frames.rs` runs the engine's scripted test guest (set
`EXT_REVERSE_TEST_GUEST` to the built `ext_reverse_test`) and the shared endpoint
fixture.

`Registry` composes guests (`ext_registry_*`): a source host, made with
`Host::with_registry` and a `RegistrySource` (an `authorize` and the bounds, no
handler), has its addon's reverse calls served by forward calls to the hosts
`Registry::register` names, along the edges `Registry::route` declares. Undeclared
edges are `reverse_undeclared`, unregistered targets `reverse_unavailable`, and a
call that would re-enter a host on its call chain `denied`. A host keeps the
registry alive and leaves it before it is destroyed. `tests/pledge_registry.rs` runs the
shared registry cases (set `EXT_REGISTRY_TEST_GUEST` to the built
`ext_registry_test`).

`store::Store` is the engine's package store (`ext_store_*`): `install`, `upgrade`,
`replace`, `remove`, `load` and `ids` over reviewed `ext.io/v1` packages under a
root you supply, as the Go store does. `install`, `upgrade` and `replace` copy the
package, verify it at the source and again once copied, and return the installed
`plugin.json` byte for byte. Failures are `Error::INVALID` (not a valid package, id or
directory, or an artifact over a `Limits` bound), `Error::MISMATCH` (a digest that
differs, or an upgrade that changes the id or contracts), `Error::EXISTS` (an install
over an installed id) and `Error::NOT_FOUND`. A missing root is an empty store, made
by the first install; calls on one `Store` are serialized by the engine, several
processes coordinate using `store::Writer` or `Store::with_writer`. `tests/pledge_store.rs`
covers store operations and cross-process writer contention.

```rust,ignore
store.with_writer(ext_home, |locked| {
    // Keep dependency checks, package writes and trust updates in this scope.
    locked.install(source, false)?;
    locked.load("example/provider")
})?;
```

Pass the shared `EXT_HOME`, not the `plugins` store subdirectory. For operations
spanning multiple stores, `store::Writer::acquire(ext_home)` provides the same
native lock as a guard. Drop releases it on errors or panic unwinding; `close()`
consumes it and reports release errors. Acquisition fails immediately with
`Error::EXISTS` when another writer holds the lock. Abandoned locks are not
recovered by age. Release detects replacement ownership and preserves the other
writer's lock. Abrupt termination leaves the lock behind. Low-level store calls
remain available; callers must use a writer scope when sharing their home.

`Store::list`, `verify` and `list_unverified` are the whole-root reports, and
`store::Layered` is the read-only view over several roots in priority order (`open`,
`load`, `list`, `verify`, `list_unverified`). They return the engine's JSON bytes as
`load` returns `plugin.json`, so you parse them with your own JSON library (the pledge
module adds no dependency without the `pledge-download` feature); the shapes are in `ext_pledge_store_list` of `lib/pledge/include/ext_pledge_host.h`.
`list_unverified` reads no artifact: its result is unverified and must not be launched or
trusted as it stands. A damaged winner in a layered view fails closed instead of falling
back to a lower root.

`Store::resolve_entrypoint` is the discovery of what a reviewed package runs: it reads and
verifies the whole package, requires that it serves the exact contract name and version,
compares its directory digest with the `reviewed_digest` the caller recorded (an empty or
changed digest is `Error::DENIED`, so an installed package is never trusted for being
installed) and returns the JSON `{"name","artifact","path","digest"}` of the best `argv`
entrypoint that lists the protocol for a `store::Platform` (Go's `GOOS` and `GOARCH`
names; `Platform::default()` is the platform the engine was built for). A package that
does not serve the contract, or has no entrypoint that fits, is `Error::UNSUPPORTED`.

`Store::install_archive` installs, or upgrades to, the package in a local archive file
(`ext_pledge_store_install_archive`): a zip, gzip-compressed tar or plain tar, told apart by its
content, that must have the pinned SHA-256 before anything is extracted. Extraction is bounded
by the store's `Limits` (`max_archive_bytes` bounds the file, 512 MiB by default) and writes
only directories and regular files. A successful install leaves a receipt, which
`Store::receipt` returns as `{"id","revision","artifact_sha256"}` JSON and which lets a repeat
install of the same archive skip it. Failures are the store's statuses plus `Error::MISMATCH`
for a digest that differs, `Error::UNSUPPORTED` for a format that is not read (zstd, xz,
bzip2) and `Error::MISSING` for an archive that is not there; a link entry, an unsafe path, a
zip64 zip or an archive over a limit is `Error::INVALID`. The receipt file is the one the Go
stores read and write. `tests/pledge_archive.rs` runs every case of
`lib/pledge/testdata/v1/archive-cases.json`.

The engine has no HTTPS, so downloading is the binding's: the `pledge-download` feature adds
`download::Downloader` (ureq 3 over rustls with ring; nothing else is added to the crate's
dependencies when the feature is off). `Downloader::download` fetches an `https` URL into a
new file under the shared rules: no user information, fragment or missing host, at most five
redirects, each checked by the same rules, `Authorization`, `Cookie` and `Referer` dropped at
the first redirect, a body limit enforced whatever `Content-Length` says, and no file left
behind on failure (an existing destination is never changed). `Downloader::install` downloads
into a private temporary directory under the store's archive limit, calls
`Store::install_archive` and removes the download. `DownloadError::Invalid` is a refusal by
the rules (`Error::INVALID` from `status()`), `Status` an HTTP status other than 200, `Io` a
transfer or file failure and `Store` the engine's status. The client trusts the Web PKI roots
bundled by webpki-roots unless `with_root_certificates` names others, uses a proxy named by
the environment, and has no timeout unless `with_timeout` sets one. `tests/pledge_download.rs` runs
every case of `lib/pledge/testdata/v1/download-cases.json` against a local TLS server with a
certificate made by rcgen for the test; it runs with that feature.

`Guest` snapshots its descriptor and dispatches through a Rust handler. It stays on
the typed author API (`ext_pledge_guest_*`), because `pledge-guest` links the
guest core alone, which has no described interface. Handlers
receive borrowed requests, remaining time and optional cancellation. Public
errors are explicit; panics/private failures are sanitized by the engine. Native
callbacks must cooperate with deadlines. Dropping a Guest requires that all
borrowed calls have finished, enforced by the safe API.

`service`, `sha256`, `verify_artifacts` and `directory_digest` bind shared C
services. `Host::with_observer` installs synchronous metadata observation.
`resources::Instances<T>` and borrowed `Lease<T>` pin values across replacement;
`resources::Streams<T>` owns scoped readers implementing `Stream`. Explicit close
reports errors; Drop joins cleanup. Factories and close callbacks must cooperate
and must not reenter their manager. `ffi` also exposes raw extension/resource APIs. See the
[shared service contract](../../lib/pledge/services.md).

Linux and macOS are the platforms the engine is built and tested on today.

Handlers call `CallContext::check()` around long work and honor its deadline.
`serve` takes caller-supplied blocking `BufRead`/`Write`: it cannot interrupt
arbitrary I/O or force a synchronous handler to stop (a threaded `serve` leaves its
reader thread blocked in a read when a violation ends the session; the process is
about to exit). The Go WASI backend can
terminate the containing module. Native host workers are excluded from WASI;
the guest, wire contract and abstract host Session remain portable.

## Build and test

From the repository root:

```sh
cargo test --locked --manifest-path pkg/ext-rust/Cargo.toml
cargo build --locked --manifest-path pkg/ext-rust/Cargo.toml --examples
# The engine binding, against a CMake build of lib/pledge (the scripted test guests are optional):
EXT_ENGINE_LIB_DIR=<build>/release EXT_REVERSE_TEST_GUEST=<build>/release/ext_reverse_test \
  EXT_REGISTRY_TEST_GUEST=<build>/release/ext_registry_test \
  cargo test --locked --manifest-path pkg/ext-rust/Cargo.toml --features pledge-download
rustup target add wasm32-wasip1
cargo build --locked --manifest-path pkg/ext-rust/Cargo.toml --target wasm32-wasip1 --example guest
scripts/plugin-crosslang.sh
scripts/pledge-cengine.sh    # EXT_CENGINE_BINDINGS=rust EXT_CENGINE_HOSTS=rust for Rust alone
```

`examples/frames` is the frames conformance guest of
[docs/plugin-guest-frames.md](https://github.com/webong/ext/blob/main/docs/plugin-guest-frames.md) (`frames_inline` is
the same guest forced into inline mode, and `--target wasm32-wasip1` builds it as a
WASI command); the cross-language script runs all three through the Go session and
the C engine. `tests/fixtures.rs` reproduces the shared frame, rate-limiter and model
fixtures and `tests/serve.rs` covers the router.

The addon examples share one fixture guest providing echo, wait and deliberate error
operations. `examples/guest.rs` is the command/WASI guest and `shared.rs` the
dynamic library. `pledge_host.rs` is the host `scripts/pledge-cengine.sh` runs beside
the other languages' hosts, and `pledge_peer_driver.rs` the live-peer conformance adapter.
It requires Zig 0.17.0 too; set `ZIG_BIN` if it is not on PATH.

Wire parsing rejects duplicate keys, unknown envelope fields, invalid UTF-8,
trailing JSON, nesting beyond 64 and frames over 24 MiB. Rust JSON values use
signed/unsigned 64-bit integers and finite floating-point numbers. Use decimal
strings for larger exact numbers and integers outside JavaScript's safe range
when a TypeScript peer is involved. ABI/version compatibility does not supply
domain authorization or imply that arbitrary Rust libraries are ext addons.

# ext for Rust (`ext-io`)

> **Why `ext-io`:** the bare name `ext` is taken on crates.io, PyPI and npm, so `ext-io` is the one package for all of ext's APIs, one module per area, each behind a Cargo feature of the same name. `system`, `web` and `int` are reserved names, added when someone needs them.

An *addon* is anything built on the ext libraries, its hosts and its guests. The crate has three areas:

- **`ext_io::addon`** (feature `addon`, on by default) authors an addon's guest side in pure
  Rust: typed operations, the serve loop over JSON lines, progress and reverse calls, and the C
  ABI export. It needs no C library and builds for `wasm32-wasip1`.
- **`ext_io::engine`** (feature `engine`) binds the engine, ext's C libraries (`lib/pledge`,
  `lib/ledger`, `lib/agenda`), through the one interface they share. It names none of them: a
  Rust host, package store, ledger store or supervisor is an object of the library the caller
  chooses by name, driven by that library's description. See [Use the engine](#use-the-engine-ext_ioengine).
- **`ext_io::download`** (feature `download`) downloads an archive over HTTPS under the shared
  rules, for a store to install.

The crate has not been published to crates.io yet: use a path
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
guest dispatch. Serde handles payload shapes; use
`deny_unknown_fields` on strict domain structs. Validators supply domain bounds.
This crate does not implement the separate `ext.schema/v1` schema interpreter.

## Choose the guest entry point

**Standalone or WASI command:**

```rust,ignore
ext_io::addon::guest::serve_stdio(&guest()?)?;
```

`serve_stdio` is `serve` on standard input and output; `serve` and `serve_with` take
any `BufRead + Send + 'static` and `Write + Send + 'static`.

## Event streams

`EventStreams` serves `ext.stream/v2`
([event streams](https://github.com/webong/ext/blob/main/docs/adr-event-streams.md)): work that
outlives one call, whose items are numbered and kept until the host acknowledges them, and that
takes input and a stop from the host.

```rust,ignore
let streams = EventStreams::new(EventStreamOptions::default(), |parameters| {
    let mut child = start(parameters)?;          // an Error::Remote reaches the host
    Ok(move |stream: EventStream| {              // on a thread of its own
        let id = child.id();
        stream.on_stop(move || kill(id));
        for line in child.lines() {
            stream.write(line?)?;                // waits while the host is behind
        }
        Ok(())
    })
})?;
streams.register(&mut registry)?;
```

`stream.input()` waits for the next value the host sends, and `write_timeout` and `input_timeout`
wait only so long. An `EventStream` can be cloned and used from several threads. The stream ends when
the work returns: `done`, `stopped` if the host asked, or `failed`. An `Error::Remote` reaches the
host as it is; of any other error, or a panic, it sees only that the work failed. A `StreamError`,
which `write` and `input` return once the stream is closed or stopped, may be passed on with `?`.
Dropping the guest and the last `EventStreams` closes the streams and waits up to five seconds for
their work.

`register` declares the contract's five operations and `ready` of `ext.stream.signal/v2`, so the
host need not poll. Streams need threads: `open` answers `unsupported` in `Mode::Inline` and in WASI.
`examples/streams.rs` is a whole addon; [a host reads it](#read-an-event-stream) through the engine.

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

## Use the engine (`ext_io::engine`)

Every library of the engine exports the same six functions under its prefix
(`<prefix>_abi_version`, `_open`, `_call`, `_close`, `_free`, `_code_name`), takes and
answers JSON, and describes itself: `describe` on handle 0 answers its `interface.json`, the
objects it opens, their operations and the events they raise. `ext_io::engine` binds those six
and reads the description, so the same code drives every library, and a library added to the
engine needs no Rust of its own.

A library is linked into the program or loaded at run time:

```sh
# Linked: EXT_ENGINE_LINK names each library by its prefix (a static archive or a shared library);
# EXT_ENGINE_LDFLAGS adds what they need (-l, -L, -framework).
EXT_ENGINE_LINK="ext_pledge=<build>/libext_pledge_host_static.a;ext_ledger=<build>/libext_ledger.a" \
EXT_ENGINE_LDFLAGS="-lpthread -lm -framework CoreFoundation -framework ApplicationServices" \
  cargo build --features engine
```

```rust,ignore
use ext_io::engine::{Handlers, Library};

let pledge = Library::open("ext_pledge")?;                     // linked
let ledger = Library::load("ext_ledger", "/path/libext_ledger.so".as_ref())?; // or loaded
let host = pledge.open_object("host", config, Handlers::new()
    .on("verify", |event| { /* review event.data */ Ok(Vec::new()) })
    .on("authorize", |_| Ok(Vec::new())))?;
host.call("start", b"")?;
let response = host.call("call", br#"{"call":{"contract":{"name":"a.b","version":"v1"},"operation":"run","payload":{}}}"#)?;
```

- `Library::call` runs one of the library's own operations; an operation its description lacks
  is `Error::UNSUPPORTED` before the library is asked. A failure is the library's code by its
  name in the shared vocabulary (`Error::INVALID`, `Error::NOT_FOUND`, ...); errors compare by
  name, since each library numbers its codes itself.
- `Library::open_object` opens an object from its config (`"object"` is set to the kind).
  Where the description gives the object the async model (`submit`, `results` and `cancel`, as
  every `lib/pledge` object has), one thread per object waits on its readiness descriptor,
  takes its results and serves its events, and each call is submitted and waited for: a
  `Call` gives it a time limit (sent as `timeout_ms` when the operation takes one), a
  `Cancel` (the call ends `Error::CANCELED`) and handlers for the events that operation raises
  for this call only (progress, say). Closing the object ends the calls still waiting, with
  `Error::CLOSED`. An object without the async model (`lib/ledger`'s) is called directly.
- Events are answered as their description says: an `allow` event is allowed when its handler
  returns `Ok`; a `result` event answers the handler's payload, a `Refusal::Public` error, or,
  for `Refusal::Private`, a panic or no handler, the library's own default error; an event
  that asks nothing is delivered in order on the object's thread. An event that asks runs on
  a thread of its own, and `Event::is_canceled` tells a slow handler its answer is no longer
  wanted.
- `Library::open_raw` opens an object with no thread of the binding's own, for a caller with
  an event loop: `notify_fd` is readable while it has results or events, and the async model's
  own operations (`results`, `events`, `answer`) are direct calls.
- An object that another depends on (a store under its watch, a registry its hosts name) is
  kept open with `Object::keep`; the library refuses to close it before (`Error::BUSY`).

### Read an event stream

`lib/pledge` reads an addon's event streams with its `stream` object, over a host that is started. The
engine keeps the position, checks that no item is missing and waits for the addon's signals:

```rust,ignore
let config = format!(r#"{{"host":{},"parameters":{{"path":"build.log"}}}}"#, host.handle());
let stream = pledge.open_object("stream", config.as_bytes(), Handlers::new())?;
stream.keep(&host);
stream.call("start", b"")?;
loop {
    let batch: Batch = serde_json::from_slice(&stream.call("read", b"")?)?; // waits for items
    for item in &batch.items {
        store(item)?;
        stream.call("ack", format!(r#"{{"seq":{}}}"#, item.seq).as_bytes())?;
    }
    if batch.state != "running" {
        break; // done, stopped or failed (with batch.error)
    }
}
stream.call("close", b"")?;                      // the addon forgets it
```

`send` gives the work an input and `stop` asks it to end, from any thread while another reads. A
`Call`'s time limit is how long a read waits, and its `Cancel` ends the wait; neither loses an item.
`position` answers what to keep to read on later, on this host or a new one, with `"id"`, `"after"`
and `"input"` in the config instead of `"parameters"`. `Object::close` releases the stream only here.

Typed APIs for one library (a `Host`, a `Store`) are not written here: they are generated from
its description, as `ext bundle bind` does for Go.

The tests hold the binding to every library: `tests/engine_core.rs` (the description, the
library's operations, the endpoint fixture, raw and driven objects), `tests/engine_host.rs`
(policy, reverse calls, progress, cancellation, closing a host under a waiting call, the
shared-library backend, run against the engine's scripted guest `ext_reverse_test`),
`tests/engine_stream.rs` (event streams, with `examples/streams.rs` as the addon),
`tests/engine_registry.rs` (the shared registry cases, with `ext_registry_test`),
`tests/engine_store.rs` (every archive case), `tests/engine_ledger.rs` (a memory store, a watch
and a supervised process) and `tests/engine_agenda.rs` (Agenda's shared checks). A test whose
library is neither linked nor named in `EXT_ENGINE_LOAD` (`ext_pledge=/path/lib...;...`)
skips.

The engine has no HTTPS, so downloading is the crate's: the `download` feature adds
`download::Downloader` (ureq 3 over rustls with ring; nothing else is added to the crate's
dependencies when the feature is off). `Downloader::download` fetches an `https` URL into a
new file under the shared rules: no user information, fragment or missing host, at most five
redirects, each checked by the same rules, `Authorization`, `Cookie` and `Referer` dropped at
the first redirect, a body limit enforced whatever `Content-Length` says, and no file left
behind on failure (an existing destination is never changed). `DownloadError::Invalid` is a
refusal by the rules, `Status` an HTTP status other than 200 and `Io` a transfer or file
failure. The client trusts the Web PKI roots bundled by webpki-roots unless
`with_root_certificates` names others, uses a proxy named by the environment, and has no
timeout unless `with_timeout` sets one. `tests/download.rs` runs every case of
`lib/pledge/testdata/v1/download-cases.json` against a local TLS server with a certificate
made by rcgen for the test. A store installs the file with its `install_archive` operation.

Linux and macOS are the platforms the engine is built and tested on today.

Handlers call `CallContext::check()` around long work and honor its deadline.
`serve` takes caller-supplied blocking `BufRead`/`Write`: it cannot interrupt
arbitrary I/O or force a synchronous handler to stop (a threaded `serve` leaves its
reader thread blocked in a read when a violation ends the session; the process is
about to exit). The Go WASI backend can
terminate the containing module. `ext_io::addon` (the guest SDK and wire
contract) builds for `wasm32-wasip1`, while hosting goes through
`ext_io::engine` against `lib/pledge` on native platforms.

## Build and test

From the repository root:

```sh
cargo test --locked --manifest-path pkg/ext-rust/Cargo.toml
cargo build --locked --manifest-path pkg/ext-rust/Cargo.toml --examples
# The engine, against CMake builds of lib/pledge, lib/ledger and lib/agenda (each optional, as are
# the scripted test guests):
EXT_ENGINE_LINK="ext_pledge=<build>/release/libext_pledge_host_static.a;ext_ledger=<ledger>/libext_ledger.a;ext_agenda=<agenda>/libext_agenda.a" \
  EXT_ENGINE_LDFLAGS="-lpthread -lm" \
  EXT_REVERSE_TEST_GUEST=<build>/release/ext_reverse_test EXT_REGISTRY_TEST_GUEST=<build>/release/ext_registry_test \
  cargo test --locked --manifest-path pkg/ext-rust/Cargo.toml --features engine,download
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
dynamic library. `engine_host.rs` is the host `scripts/pledge-cengine.sh` runs beside
the other languages' hosts.
It requires Zig 0.17.0 too; set `ZIG_BIN` if it is not on PATH.

Wire parsing rejects duplicate keys, unknown envelope fields, invalid UTF-8,
trailing JSON, nesting beyond 64 and frames over 24 MiB. Rust JSON values use
signed/unsigned 64-bit integers and finite floating-point numbers. Use decimal
strings for larger exact numbers and integers outside JavaScript's safe range
when a TypeScript peer is involved. ABI/version compatibility does not supply
domain authorization or imply that arbitrary Rust libraries are ext addons.

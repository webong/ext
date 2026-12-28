# The SDK switch: scope and options

> **Status: historical (2026-11-04 decision note).** The decision recorded below still guides guest SDK alignment, but several details in the snapshot table and prose have since moved on:
> - Go's production host now runs on `lib/pledge` via `pkg/ext-go/cengine/pledge`, and the pure-Go host session moved to the test-only `engine/plugin/plugintest/refhost` (2026-12-16).
> - The Rust engine binding is `ext_io::engine` behind the Cargo feature `engine` (not an `ext-io` `pledge` module).
> - Python (`ext_io.host`), Ruby (`EXT::IO::Host`), PHP (`EXT\IO\Host`), Lua (`ext_io.host`), and .NET (`EXT.IO.Host`) all now provide hosts backed by `lib/pledge`.
> - C engine and guest ABI symbols use the `ext_pledge_` namespace (`ext_pledge_guest_*`, `ext_pledge_host_*`, etc.) rather than `ext_guest_*`.
> - `pkg/ext-go/cgoengine` carries no vendored `_csrc` (the direct `ext_cengine` cgo build was removed on 2026-12-17).
> - Zig CI moved from `plugin-sdk.yml` into `.github/workflows/runtime.yml` (`scripts/ci/jobs/runtime/zig.sh`, with Zig 0.17.0 pinned in `scripts/ci/jobs/lib.sh`).

Status: decided on 2026-11-04 (see [Decision](#decision)); written against `main` at
`846af9b9`. The parity checklist ([plugin-engine-parity.md](plugin-engine-parity.md)) says the
common Go implementation is not retired, and the independent language SDKs are not replaced,
until the acceptance requirements are met. This note says what "replaced" means for each SDK,
what the C engine can serve a guest today, what each choice costs, and which choice was made. The host side is settled in
[Hosts and guests in every language](adr-hosts-in-every-language.md).

## Where each SDK stands

Line counts are the non-test source of the guest and host SDK at this commit.

| SDK | Guest today | Host today | Uses the C engine |
| --- | --- | --- | --- |
| Go | `engine/plugin/guest/*`, the oracle | `engine` sessions | Yes: a program reaches the C engine's library interface through its description (`cengine/library.Describe`, or a binding `ext bundle bind` generates; purego through `cengine/library`), beside `cgoengine` and `c2goengine`; the oracle stays until its users move ([ADR](adr-library-opener.md)). |
| Swift (`pkg/ext-darwin`) | `ExtPluginGuest`: `Guest.swift` calls `ext_pledge_guest_create`, `ext_pledge_guest_invoke` and `ext_pledge_host_validate_json`. The wire types (`Wire`), JSON lines (`JSONLine`, `Connection`), frames (`Frames`) and routing are Swift (about 1,600 lines beyond `Guest.swift`). | WebView and WAMR hosts, store through the engine | Dispatch and JSON validation only |
| Java (`pkg/ext-android`) | `Guest.java` calls `NativeEngine.create/invoke/descriptor/validateJson`. `JsonLine`, `Frames`, `Connection`, `Reporter` and the rest of the wire code are Java (about 1,500 lines with `Guest.java`). | WAMR host, store through the engine | Dispatch and JSON validation only |
| Rust (`ext-io`, `pkg/ext-rust/src`) | `wire.rs` (587), `serve.rs` (555), `frames.rs` (376), `guest.rs` (320), `capability.rs` (163): about 2,000 lines of its own | `host.rs`, `native.rs`, `cabi.rs` (about 590) | No. The engine binding is `ext-io`'s `pledge` module (it was the separate crate `pkg/ext-rust/engine`); `host.rs` and `native.rs` were removed on 2026-12-21 |
| Zig (`pkg/ext-zig/src`) | `wire.zig` (368), `frames.zig` (318), `author.zig` (225), `capability.zig` (172), `jsonline.zig` (126) | `host.zig`, `cabi.zig` | No. `build.zig` does not reference the engine; `pkg/ext-zig/engine` is a separate, additive package |
| TypeScript (`pkg/ext-ts`) | `index.mjs` (1,312 lines, no imports, so it runs anywhere JavaScript does) | the same file, plus `node.mjs` | No. The Node addon is the separate export `./plugin/engine` |
| Python (`pkg/ext-python`, `ext_io`) | `frames.py` (446), `guest.py` (412), `_core.py` (164), `capability.py` (156): standard library only, `requires-python >= 3.8` | none (guest only) | No, and it has no native dependency to build on |

So the switch is a real question for four SDKs, Rust, Zig, TypeScript and Python, and a
smaller one for Swift and Java, which already delegate the part that is easiest to share.

## What the C engine can serve a guest today

- **Dispatch (`ext_guest_*`)**: an immutable descriptor, request validation against it,
  deadlines, owned buffers, error sanitization, and the `invalid_request` answer. Bound in Go,
  Rust, Zig, Node, Swift and Java.
- **Services by name (`ext_pledge_services_call`)**: `descriptor.validate/match/select/requirements`,
  `request.validate`, `response.validate`, `frame.validate`, `schema.validate/check`,
  `endpoint.check/validate`, `protocol.negotiate`, `route.resolve`. These are the rules a guest
  SDK re-implements in `wire.*` today.
- **Packages and the store**: bound everywhere a store is wanted, including discovery.

What it does not have is the **guest side of a connection**: a loop that reads JSON lines from
standard input, the sender-side progress token bucket, and the reverse-call client (the `g<N>`
ids, the `parent` and deadline rules, the reader). The C engine implements the host half of
progress and reverse calls (`progress.c`, `reverse.c`). The guest half exists once per
language, six times, held to Go by the shared fixtures (`model-cases.json`, `frame-cases.json`,
`progress-limiter-cases.json`, `endpoint-cases.json`) and by the cross-language frames suite
([plugin-guest-frames.md](plugin-guest-frames.md)).

## Options

**A. Delegate validation and dispatch (the Swift and Java shape).** Rust, Zig and TypeScript
call the engine for the `wire.*` rules and for dispatch, through bindings that already exist
(`Guest` in the Rust and Zig engine packages, `guest` in the Node addon). The serve loop,
frames and capability helpers stay in the language. This removes the rules that have to change
whenever the contract does. It does not touch the frame code, which is where the six copies
are.

**B. A, plus frame state machines in C.** Add guest-side pieces with no I/O: the sender limiter,
the reverse id and parent rules, and the frame checks as `ext_guest_frames_*`. Each language
keeps its own reader and threading model, since they differ on purpose (a reader thread in
Rust, Java and Swift, with Rust reading inline as a WASI command must; the waiting thread
reads inline in Python and Zig; JavaScript keeps reading while a handler runs). This is an ABI addition and a real design task. It is where the largest
duplication goes away, and where an engine bug would reach every SDK at once.

**C. Keep the independent implementations.** The fixtures and the cross-language suites stay
the guarantee, as they are now. A contract change is made in `lib/pledge`, in the oracle, and
in up to six SDKs, and each can drift until a fixture catches it.

Python is a separate decision under any option. Switching it means shipping a native library
with `ctypes` (platform wheels) and dropping the standard-library-only promise. Staying pure
Python is consistent with how the parity doc already describes it (the guest reads only the
package's `descriptor` key on purpose).

## What a switch costs the user of the SDK

The code is the smaller part. The price is what an application needs to build or ship:

- **Rust.** `ext-io` today needs only crates (`serde`, `serde_json`, `time`, `libloading`) and
  builds for WASI. Its `engine` feature binds the engine's libraries through their shared
  interface, linked from what `EXT_ENGINE_LINK` names or loaded at run time, and compiles no C.
  Folding the C sources in means either vendoring them and compiling them from `build.rs` (a C
  toolchain for every user of `ext-io`) or shipping prebuilt libraries. Not tried.
- **Zig.** `build.zig` can compile C itself and cross-compile it, WASI included, so this is the
  cheapest. Today the engine package (`pkg/ext-zig/engine`) links a library built beforehand with
  CMake (`-Dengine-lib=`), and the SDK (`pkg/ext-zig`) does not use the engine at all. The Zig
  package published from `dist/ext-zig` (PR #82) has to carry the C sources it builds, which it now
  does (`pkg/ext-zig/csrc`, see the status below).
- **TypeScript.** Today there is nothing to build or install. The engine reaches JavaScript as a
  Node addon (a prebuilt binary per platform and Node version) or, as a candidate worth testing
  and not yet tried, the guest core compiled to WebAssembly, which would stay portable. Either
  breaks "no imports".
- **Python.** See above.

A second cost is behavior. TypeScript's fixture run lists exceptions that follow from JavaScript
numbers (the engine keeps exact number text). Delegating the parse to C would remove those
exceptions, which is a fix and a behavior change to release-note.

## Acceptance for one SDK

While ext is in development an SDK switches in one change and its old implementation is
deleted: no flag, no second path, no staged loader. Before that change:

1. Every shared fixture passes with no new exception, and the listed ones do not grow.
2. The cross-language suites that include the SDK (`TestFramesGuests`, `TestCapabilityGuests`,
   `TestCapabilityHosts`) pass unchanged.
3. A mutation check: change one rule in `lib/pledge`, and the SDK's test fails. That shows the
   SDK really runs the engine's rule.
4. It builds and runs on Linux, macOS and Windows, and for WASI where the SDK has a WASI
   guest today (Rust, Zig).
5. The dependency and build cost above is documented in the SDK's README and agreed.

## Decision

The owner asked for the best call to be made. This is it, with what would change it.

1. **The end state is A** for Rust, Zig and TypeScript: validation and dispatch come from the C
   engine, and the serve loop, frames and typed authoring stay in the language. The parity
   checklist already names the C engine as the base with the pure-Go engine as the oracle; Swift
   and Java already work this way; and it removes the rules that must change whenever the contract
   does. **C is the state until a step lands, not a destination.**
2. **B waits for evidence.** The parity doc records no case of a frame copy drifting, and B is an
   ABI addition whose bug would reach every SDK. Revisit it if a frame rule changes in more than
   two SDKs at once, or a fixture catches a divergence in one copy.
3. **Python stays independent.** The standard-library-only promise is kept; the shared fixtures
   and the frames suite are its guarantee.
4. **Each other SDK switches only after its build gate passes, in one change, with its old
   implementation deleted** (no flag, no second path):
   - **Zig first.** Gate: `build.zig` compiles the C guest sources itself (the list in
     `lib/pledge/CMakeLists.txt`, `core_sources`: ten portable files) for the host targets and
     `wasm32-wasi`, with no prebuilt library and no CMake. Smallest gate, and no new requirement
     for its users beyond Zig.
   - **Rust second.** Gate: `ext-io` builds with a generated copy of the C sources vendored in the
     crate (as `cgoengine` carries `_csrc`) and compiled from `build.rs`, on Linux, macOS, Windows
     and `wasm32-wasip1` in CI. If the WASI build needs more than a documented compiler setting,
     `ext-io` stays independent and the engine crate stays the C-backed path.
   - **TypeScript last.** Gate: the guest core compiled to WebAssembly passes the shared fixtures
     in Node with no native addon. The Node addon is rejected as the route: it would end the
     no-import portable guest and add a binary per platform and Node version. If the WebAssembly
     route fails, TypeScript stays independent.
5. **A step that fails its gate is recorded as that SDK's final state** (independent, held by the
   fixtures), not retried indefinitely.

## First step: Zig

1. `pkg/ext-zig/build.zig` compiles the ten guest sources with `addCSourceFiles` and exposes the
   engine services (`ext_pledge_services_call`) to the SDK.
2. `wire.zig` calls them for `descriptor.validate`, `descriptor.match`, `request.validate` and
   `response.validate` in place of its own copies (`validate`, `match`, `validateRequest`); the
   typed decoding it also holds stays.
3. Acceptance as above: every shared fixture with no new exception, `TestFramesGuests`,
   `TestCapabilityGuests` and `TestCapabilityHosts` unchanged, a mutation in `lib/pledge` that
   fails the Zig tests, and the WASI guest still building.

### Status (2026-11-04, branch `engine/zig-switch`)

Done:

- **The gate passes.** `build.zig` compiles the ten sources itself and renames the vendored parser
  with `-D` flags, as CMake does (checked by comparing the generated names with CMake's). The core
  builds for `wasm32-wasi`, Linux (gnu x86_64, musl aarch64), Windows (x86_64, aarch64) and macOS.
  It does not build for iOS (Zig has no iOS sysroot) or `wasm32-freestanding` (no libc); neither is
  a Zig SDK target. The build works from the package and from the repository root
  (`--build-file pkg/ext-zig/build.zig`, which is how `scripts/plugin-crosslang.sh` calls it).
- **Descriptor and request validation come from the engine.** `wire.validate`, `wire.match` and
  `wire.validateRequest` call `descriptor.validate`, `descriptor.match` and `request.validate`;
  the Zig copies of those rules (about 70 lines) are deleted.
- **Evidence.** The 31 SDK tests, with the shared descriptor and request fixtures judged by the
  engine, pass. The cross-language suites pass against the Zig guest and host: 54 Zig subtests of
  `TestFramesGuests`, `TestCapabilityGuests`, `TestForeignGuests` (JSON lines, C ABI, WASI),
  `TestForeignMalformedFrames`, `TestForeignHosts` and `TestCapabilityHosts`.
- **Mutation checks.** Removing the plugin-identity rule from `lib/pledge/src/wire.c` fails the
  fixture test. Removing the surface rule did *not* fail anything, because no shared fixture
  declares a `surface`: the rule was untested in every language. `tests.zig` now holds a test for
  it, which fails under that mutation. The fixtures themselves still lack the case.

Second slice (dispatch on the engine's guest):

- `Registry.guest` creates the engine's guest once (`ext_pledge_guest_create`, which validates the
  descriptor), and every call goes through `ext_pledge_guest_invoke`. The engine matches the request to the
  descriptor, bounds the call by time and builds the response. What the SDK keeps is the handler the
  engine calls (`handle_call`): decode the typed request, set up the context and the progress
  limiter, authorize, run the operation, and emit the payload or the operation's public error.
  Any other failure is a status the engine turns into the sanitized `operation_failed`.
- `Guest.invokeBytes` goes from the request line to the response line; the JSON-line server and
  the C ABI use it, so a request is no longer decoded, re-encoded and decoded again around the call.
  `invokeWith`, the SDK's deadline check after a handler and its per-request validation are gone.
- **Cost.** For a guest of 40 operations (release build, this machine): the byte path the server
  uses is 7.7 microseconds per call, against 18.3 for the previous `invoke` (and the previous server
  decoded and encoded around that figure); the typed `invoke`, which now encodes the request and
  decodes the response, is 13.6.
- **Evidence.** 31 SDK tests and 55 Zig subtests of the cross-language suites pass. Three mutations
  of `lib/pledge/src/guest.c` (the code of a failed validation, the sanitized message, the time bound
  after a handler) pass the SDK tests *before* a test for the engine's answers existed; with
  `the engine answers for a mismatch, a failure, a late handler and a public error` each fails them.
  The SDK's own copy of the time bound hid the third until it was removed.
- **A rule for the other SDKs.** The engine counts whole milliseconds and rounds a deadline up, so a
  handler told how much time it has can bind a reverse call past the call's real deadline.
  `TestFramesGuests/reverse-request-as-the-host-saw-it` caught it. The context's deadline is the
  earlier of the request's own deadline (to the nanosecond) and the time the engine left.

- **Build mode.** The engine is compiled optimized without Zig's undefined-behavior traps
  (CMake's release build, which its own CI also runs under the sanitizers), for size on
  WebAssembly, and position independent. A first version built it in the caller's mode: the WASI
  modules went from 1.9 to 3.6 MB, and on the Linux runner the harness's wazero compile of each
  module (about 0.9 s on `main`) took 3.5 s and three `TestForeignGuests/ZIG/wasi` subtests passed
  the harness's 3 s session limit. At 2.3 MB the module is 20 percent larger than before; a
  shared library on `aarch64-linux-musl` also failed to link until the engine was position
  independent. Both were found by CI and by building other targets, not on the macOS laptop.
- The Windows `host` example does not build with Zig 0.17 (`std.DynLib` has no Windows
  implementation), on `main` as well; the guests and the DLL do.

- **WASI start-up cost.** The engine adds about 270 KB of code to a Zig WASI guest (175 KB to
  445 KB; the vendored parser is 165 KB of that, and `yyjson_read_opts` alone 76 KB), and wazero
  compiles about 0.35 ms per KB of code: 54 ms became 154 ms on a laptop, and the harness's Zig WASI
  subtests went from 0.9 s to 2.9 s on the Linux runner and from 1.5 s to 3.4 s on the macOS one.
  The harness bounds a session to 3 s, compilation included, so #94 left the macOS Plugin SDK jobs
  failing and Linux passing by about 0.1 s. This is acceptance criterion 4 failing on macOS, and
  nothing at the time of the merge showed it: the local run was fast and the macOS jobs had been
  cancelled for want of a runner. Measured by replacing groups of function bodies with `unreachable`
  and timing wazero: the parser costs about 65 ms of the 100 ms added, the engine's own C 18 ms,
  libc 9 ms. Build flags do little: `YYJSON_DISABLE_NON_STANDARD` saves 27 KB and 17 ms;
  `YYJSON_DISABLE_FAST_FP_CONV` would change behavior (`services.c` reads a number with the
  parser's own routine so as not to depend on `strtod` or the locale), so it is not an option. The
  cost is the engine's and stays. What changed is that a host can now share a compilation cache
  (the `pkg/ext-go/core/wasm` options accept a cache from
  `pkg/ext-go/wasm/runtime`, also exported by `pkg/ext-go/wasm`): a later open of the same module takes about 3 ms, and the cross-language tests
  compile each WASI guest once, before the sessions that the harness times.

Left for the Zig SDK:

- `identifier` and `validateIdentity` (the frame ids and the registry identity), the strict decoders
  that build typed values from JSON, and the frame limiter are still Zig.
- **The package carries the C sources it is built from** (`pkg/ext-zig/csrc`, 30 files and about
  1 MB, nearly all of it the vendored parser), because a consumer fetches nothing outside the
  package. `scripts/ext-zig-sync.sh` makes it from `lib/pledge` (the files `core_sources` names and
  every header), `scripts/ext-zig-release.sh` refuses to stage a package whose copy differs, and
  `-Dengine-src` still points a build elsewhere. The first version of the switch did not do this:
  its package defaulted to `../../lib/pledge`, which a fetched package does not have, and the
  `Release Zig package` check failed on PR #94 for that reason. That check is a separate workflow
  from the seven that the pull request listed as pending, and it was not read before the merge.
  It now also starts on a change to `lib/pledge`.

Building it locally needs Zig 0.17.0, pinned with its checksum in `plugin-sdk.yml`.

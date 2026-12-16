# ADR: Layers, the rules of capability contracts, and language tiers

Status: accepted on 2026-11-10 and revised for the native-library/resource-guest split on
2026-11-26. It collects decisions that
were made one at a time ([hosts in every language](adr-hosts-in-every-language.md),
[engine selection](adr-engine-selection.md), [web layout](adr-web-layout.md),
[graph runtime](adr-graph-runtime.md)) into one picture. It adds three things: the rules every
capability contract follows, the plan for `res/graph` storage and the C graph `lib/ledger`, and the
support tier of each language.

## Layers

Each layer depends only on the layers above it in this table. `AGENTS.md` and
`src/ctx/internal/arch` hold the exact boundaries.

| Layer | What it is | Language |
| --- | --- | --- |
| 1. Contracts | `ext.io.pc/v1`, the package manifest, the `ext.system` vocabulary, and the shared fixtures (`lib/pledge/testdata`, `tests/fixtures/web`, and `tests/fixtures/system`) | Data |
| 2. Engines | `lib/pledge` (C, the main plugin engine), `pkg/ext-go/engine` (pure Go, kept in parity with it), `c2goengine`, `cgoengine`, and `lib/ledger` (the graph) | C, which the fixtures hold; the pure-Go engine follows the C one |
| 3. OS mechanisms | The platform packages `pkg/ext-darwin`, `pkg/ext-android`, `pkg/ext-windows` and `pkg/ext-linux`: access to OS-provided implementations for kernel, shell, web, intelligence, action and network capabilities | C where a common ABI is needed; Swift, Java and C# beside their native platform APIs |
| 4. Resource guests | `src/ctx/system`, `src/ctx/web`, `src/ctn/contract`: versioned Ext contracts, fixtures and guest entrypoints | The language of the library each guest serves; existing Go APIs remain during migration |
| 5. SDKs | `pkg/ext-*`: guests and hosts over the protocol; the platform packages also carry their platform's OS mechanisms (layer 3) | Every language |
| 6. Adapters | [Adapter repositories](adapter-repositories.md) outside ext (`xallet/tab`, `zip`, `vat`, `tip`): one product, provider, browser or native tool each, loaded as packages | Mostly Go |
| 7. Products | `ctx`, `ctn`, `ext`; Cymonkey and Xallet outside this repository | Selection, commands, policy |

The layers rest on three principles:

- **A contract is data.** What a library means is written down as versioned fixtures, not as the
  behaviour of one implementation. Go is the reference implementation, but where Go and a fixture
  disagree, the fixture decides and the fix lands in Go.
- **Native code goes where the OS is.** Code that talks to OS-provided implementations lives in its platform package and uses
  the language of the native platform API: Swift on Apple platforms, Java or Kotlin on Android,
  and C# on Windows. C is used for portable libraries with a common ABI. An Ext resource guest beside
  that library calls it and carries the protocol; native apps can also use the library directly.
- **Other languages cross the protocol.** A language reaches what another language implements
  through `ext.io.pc/v1`. It does not get a C ABI per library or a second implementation.

## The rules of capability contracts

These rules were written for `res/`, which held the contracts until 2026-11-28. The contracts now
live with the product that owns them (`src/ctx/system`, `src/ctx/web`, `src/ctn/contract`), their
fixtures in `tests/fixtures`, and their guests beside the platform library each serves; the rules
are unchanged.

A contract owns no policy. Authorization, approval UI, remote access, routing and policy belong to
consumers, as `AGENTS.md` already says. Every capability contract also follows five rules. The first
three apply to new code at once and to existing packages as they are next touched. Rule 5 is a
design obligation.

1. **Fixtures are the contract.** Behaviour meant to be identical in Go, Swift, Java and C# (data
   shapes, encodings, parsing, validation, normalisation and error codes) is covered by versioned
   fixtures under the module's `testdata/<area>/v<N>`. Every implementation runs them, as the
   cookie, userscript and bookmarklet rules already do (`scripts/web-differential.sh`). Native
   observation that cannot be reproduced on a runner is tested by each language. It is not forced
   into a fixture.
2. **Report capability, never branch on an OS name.** Each package can say what this platform
   supports and why something is missing. The reasons are fixed: unsupported on this platform,
   permission not granted, no device, or the native tool is not installed. A consumer asks once and
   never writes `if ios`. `src/ctx/system/capture/surface.DesktopDriver` is the model. A missing native
   tool is reported by the adapter that owns the tool. A collection status keeps its state
   (`complete`, `partial`, `permission-denied`, `unsupported`, `unavailable`) and adds a `reason`
   where something is missing: `unsupported`, `permission`, `no_device` or `tool_missing`
   (`tests/fixtures/system/capability`).
3. **One vocabulary of error codes.** Errors that cross a language boundary carry a stable code. The
   codes start from the engine's statuses (`ext_pledge_status` in `lib/pledge/include/ext_pledge_host.h`) and
   remote error codes, in lowercase: `invalid`, `denied`, `unsupported`, `not_found`, `exists`,
   `timeout`, `canceled`, `expired`, `busy` and `too_large`. A module adds a code only through a
   fixture. `tests/fixtures/system/codes.json` lists the codes the fixtures use, and adds three:
   `changed` (a compare-and-swap failed because the generation or state moved on, and the caller
   retries), `unavailable` (supported here but not usable now; the capability reason says why) and
   `io` (a native call failed; the engine's `EXT_PLEDGE_IO`).
   Error text is never part of a contract and never carries a value it was given.
4. **Bounded and cancellable.** Every operation that reads, waits or buffers has a stated bound on
   size, count and time, and can be cancelled. No package keeps hidden global state.
5. **Served over the protocol.** Rust, Python, TypeScript and the other SDKs reach a resource
   guest through `ext.io.pc/v1`, with a thin typed wrapper in the SDK for the calls a
   consumer needs. A desktop guest can be a private Ext package process or a guest library;
   a mobile app bundles and hosts its native guest. The guest depends on its platform
   package's mechanism and the Ext guest SDK; the mechanism imports neither. The service is designed
   before the first consumer asks, and built when one does. Until then the `ext-io` names
   `system`, `web` and `int` stay reserved
   ([module versioning](module-versioning.md#the-ext-io-language-packages)).

## `res/graph` storage and `lib/ledger`

The [Ext graph decision](adr-ext-graph.md) names the common entity/relationship
model used by both plugin and ledger. Ledger implements its store; plugin can
project resolved package facts into the same transaction contract without a
runtime dependency between the libraries.

The [graph runtime](adr-graph-runtime.md) says large installations need indexed persistence behind
the same interface. The first two steps were done in Go; on 2026-11-19 the graph moved to C.

1. **The store contract** (done). Vertices, edges, provenance, commits, changes, the naming and
   attribute rules, the secret-marker check, idempotency, history compaction and the error codes are
   fixtures under `lib/ledger/testdata/store/v1`. Schemas are declarative rules, so a schema can be
   checked in any language and stored with the graph.
2. **SQLite storage in Go** (done, `res/graph/store/sqlite`). It stays until the Go graph is
   replaced, and its layout (`tables.json`) is the optional SQLite form of the C store.
3. **`lib/ledger`: the graph in C.** The whole of `res/graph` (the store, a reader for programs and
   shells, and the recorder of the `ext.system` vocabulary with its collectors) is written once in C,
   so Linux, Darwin (macOS and iOS) and Windows programs embed one graph from any language. It
   follows the pattern of `lib/pledge`: CMake, no Go code in its tree, and no third-party code: its
   JSON reader and writer, SHA-256 and CRC-32 are its own. The fixtures stay the truth; where the C
   library and the Go store disagree, the fixture decides.
   - **Storage is files by default.** A directory holds an append-only log of framed, checksummed
     canonical-JSON lines and a checkpoint (`ledger.json`). An advisory lock serialises writers;
     readers never lock. It needs nothing beyond the C library and the OS.
   - **SQLite is optional**, a build option of the library, on the `tables.json` layout.
   - **The supervisor moves too.** `res/graph/supervisor` becomes part of `lib/ledger`, so a
     program that records its processes also supervises them without Go.
   - **Collectors call each OS's C interface.** On macOS that is CoreGraphics for displays and
     windows, the Accessibility API and CoreFoundation, called from C with no Swift. iOS has no
     system-wide view of screens or other apps' windows, so an iOS app gives the recorder what
     `ext-darwin`'s Swift code sees through its observe calls.
   - **The Go `res/graph` is deprecated.** Nothing new is added to it. Go reaches the C library as
     other languages do, through a standalone purego module that the plugin engine's Go bindings
     (`engine`, `cgoengine`) use as well, so no binding needs cgo. The Go `res/graph` is then
     removed with no compatibility layer; its `testdata` fixtures stay as the contract.

## Language tiers

The project carries more languages than one owner can hold to the same standard everywhere. A tier
sets what a change must keep working, and what a missing platform means.

| Tier | Languages | A change must keep | Published |
| --- | --- | --- | --- |
| 1 | Go, C (`lib/pledge`), Swift, Java/Kotlin, C# | Every check passing on every platform the language ships for. A gap is a bug. | Go proxy, SwiftPM, GitHub (AAR), NuGet |
| 2 | Rust, TypeScript, Python, Zig | The shared fixtures and host cases on Linux and macOS, and on Windows where the toolchain runs on a hosted runner. A Windows gap is tracked. | crates.io, npm, PyPI, `dist/ext-zig` |
| 3 | Ruby, PHP, Lua | The shared fixtures and host cases on Linux and macOS. Windows is best effort, and a gap is documented, not fixed by default. | Not published until a consumer asks |

Tier 1 is the platform base that Cymonkey and Xallet build on. Tier 2 holds the published `ext-io`
packages. Tier 3 proves the protocol is language-neutral. Its SDKs are complete, and its
guarantees are narrower. A language moves up a tier when a consumer depends on it.

## Consequences

- Fixtures for `src/ctx/system` and tests for `Ext.Audio.Windows` and `Ext.Clipboard.Windows` are the
  first work under rules 1 and 4. Each later contract change brings its package in line with rules 2
  and 3.
- The `res/graph` store contract (`lib/ledger/testdata/store/v1`) and the SQLite store
  (`res/graph/store/sqlite`) are the first two steps above. `lib/ledger` has the store with its
  memory, file and optional SQLite backends, the reader and the `ext-ledger` command; the C and Go
  stores open each other's SQLite databases. The recorder and the Go binding follow.
- The Ruby and Lua hosts on Windows (#119), and the PHP SDK and host on Windows, which are in progress,
  go beyond what tier 3 requires. They are done because the gaps were small. They are not a precedent
  that tier 3 must run everywhere.

### Go ledger API location

The C ledger's Go API is `pkg/ext-go/cengine/ledger`. CTX binds the C
library there, and the same package owns the shared records, contracts and validation
(`cengine/ledger/observation`, `cengine/ledger/supervisor` and `cengine/ledger/ledgertest` beside it;
they moved from `engine/ledger` on 2026-12-16). The dependency order is `engine -> cengine`; engine
never imports the native binding.
See [CTX ledger adoption](adr-library-opener.md#ctx-ledger-adoption) for storage
cutover details.

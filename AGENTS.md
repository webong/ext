# Adapter ownership

Anything specific to a product, provider, browser, or native tool belongs in its
adapter package, outside ext, in one of the adapter repositories (`xallet/tab`,
`zip`, `vat` and `tip`; see [adapter repositories](docs/adapter-repositories.md)).
This includes native protocols, installation and activation, executable and
profile discovery conventions, storage formats, signing tools, store URLs,
settings paths, and diagnostics.

Ext libraries own generic adapter contracts, validation, package trust, and
invocation. CTX, CTN and CTO are products built on Ext: each is a program of its own with its
own command line (`ctx`, `ctn`, `cto`), never an ext command, and owns its own selection. ext's
command line carries no product (decided 2026-12-24): there is no `ext ctx`, `ext ctn`, `ext cto`
or `ext sandbox`, and no product serves `ext.command/v1`. Every product is an Ext package that ext
installs, upgrades, trusts and removes (decided 2026-12-28): CTN and CTO serve their capability
contracts from theirs (CTN `ext.content.verify/v1`, CTO `ext.sandbox.admission/v1`), and CTX's serves
none and carries its program. Each declares its program in `ext.launcher/v1`, so trusting the package
puts `ctx`, `ctn` or `cto` beside `ext`, and each has a release of its own (`ctx-vX.Y.Z`,
`ctn-vX.Y.Z`, `cto-vX.Y.Z`). A product may also be installed as a program on `PATH` without ext; a
host routes a contract only to an installed, trusted package, never to a program it merely found.
The only libraries are the engine's: a host brings a product in as a package or a program, never as a
library. See [ext installs the products](docs/adr-products-as-programs.md#ext-installs-the-products-decided-2026-12-28),
whose steps land one pull request at a time (CTX's package and the launchers: #373). Adapters are ext adapters,
not owned by the interface invoking them. `ext` is the main installer
and the engine's command; the products consume declared capabilities
through Ext's libraries. Adapter management is `ext package` and `ext source`; no product has an adapter command of its own, and
CTX and CTN only consume the adapters installed. `ctn adapter ls` is read-only. See
[adapter management](docs/adr-adapter-management.md) and
[products as programs](docs/adr-products-as-programs.md).

Adapters may use any language that implements their Ext contract. Release them
as sealed Ext packages through the package registry. Adapter Go modules are
named `xallet.app/<repository>/<adapter>`, are not fetched with `go get`, and
carry no Go release tags. See
[registry releases](docs/source-management.md#publish-an-adapter-release).
Adapter repositories build against published or pinned ext modules, never paths
into an ext checkout. Do not add adapter code back to ext. The adapter
repositories own their tests: ext's checks against real adapters (including the
Core ML Swift guest) run only when the caller exports `EXT_ADAPTERS`, a directory
`scripts/adapters.sh` lays out, and ext's own CI never fetches them.

Shared libraries may
implement portable workflows and utilities, but must not choose native behavior
by adapter name or supply a browser-specific fallback. Adapters provide that
behavior through declared capabilities and backends.

Related adapters may reuse an engine from the adapter that owns the native
mechanism, such as `xallet.app/tab/chromium/engine`. Each product adapter supplies its
own paths, identifiers, capabilities, and policy through configuration.

Apply this boundary when bringing code into Ext: move provider-specific behavior
into the owning adapter before wiring it into shared workflows.

A platform implementation of a portable public-library API is not an adapter
merely because it calls a native framework. Keep those implementations beside
their portable contract in the owning library. An adapter represents a
selectable external product, provider, browser, or native service and supplies
that selection through an adapter capability or backend. For example, Safari
and Chrome integration belongs in their adapters, while the WKWebView and
Android WebView implementations of the public `src/ctx/web` workspace API belong in
`pkg/ext-darwin/web` and `pkg/ext-android/web`.

`pkg/ext-web` is ext's JavaScript/TypeScript package for code that runs inside a
browser extension. Ext owns it; Cymonkey and Xallet consume it. Like `pkg/ext-darwin` and
`pkg/ext-android` it is named for the platform it runs on, and unlike `pkg/ext-ts` it
is not a plugin SDK. Its extension-embedded runtime messaging, in-browser
management, themes, and `chrome`/`browser` compatibility are not adapters.
External browser installation, profile discovery, signing, and activation
remain adapter-owned, and `src/ctx/web/artifact/extension` inspects and packages the
extensions it builds. See [`pkg/ext-web`](pkg/ext-web/README.md).

# Public libraries

`pkg/` is the home for reusable libraries. Adapters, CTX, CTN, and other
ecosystem consumers build on them; `internal/` stays private to its owning
product and must not be imported by consumers.

The repository root is only the workspace: it holds `go.work` and no Go module or
package. The public binary release uses `ext-vX.Y.Z`; it is not a Go
module version. Bare `vX.Y.Z` tags are not used. The only bare tags are the `X.Y.Z` tags of one
distribution branch, `dist/ext-ios`, for SwiftPM; the others are tagged `<name>-X.Y.Z` (`dist/ext-macos` tags
`ext-macos-X.Y.Z`, so macOS consumers pin it by branch or revision, `dist/ext-zig` tags `ext-zig-X.Y.Z`, and every
language SDK, `dist/ext-python`, `dist/ext-rust`, `dist/ext-ts`, `dist/ext-ruby`, `dist/ext-php` and `dist/ext-lua`,
holds its package as it ships, tagged the same way).
Only the release workflow writes them and they are never merged; see [distribution branches](docs/module-versioning.md#distribution-branches).
`tests/` is a container for test-only Go modules that belong to no single library: `tests/crosslang` runs
every language's guests and hosts against each other, with `pkg/ext-go` as the host side. Its modules are
listed in `go.work`, are never tagged or published, and no library imports them. `tests/embed` is a CMake
project, not a Go module: it links the static ledger, Agenda and pledge into one shared library that exports none
of their API and loads it beside Ext's own shared libraries (`scripts/embed-test.sh`, CI area `engine/embed`). `tests/fixtures` holds the language-neutral contract fixtures (`content`, `envelope`, `intelligence`,
`sandbox`, `system` and `web`) that every platform package and Go run; a caller's binding of a contract is generated
from it (`scripts/contractgen.py`), as CTN's `ext.sandbox.admission/v1` wire is. `src/` is a container; the context manager is the module
`src/ctx` (with its private code in `src/ctx/internal`), the content manager is
`src/ctn`, and control is `src/cto`. Each product is a program, not a Go library:
the module root is `package main` and builds the executable `ctx`, `ctn` or `cto`
(`go build ./src/ctx`). That one binary is its own command line, and when a host starts it
as the installed package (its entrypoint declares `"transport": "socket"`, so `EXT_COMMAND_ADDR` and
`EXT_COMMAND_TOKEN` are set) it serves the capability contracts it declares over `ext.io.pc/v1`; the
ext plugin contracts are the product's API, and `ext.command/v1` is not one of them. The code behind
both is private (`internal/entry` and `internal/app`), and no product exports `Run`. `ext` is the
main installer and its release archive carries ext and the engine's libraries only; the products
come as their own packages, and from a checkout `scripts/install-product.sh` installs them as packages
(`--program` copies a program alone). Its `ext bridge --config` command owns the
JSON-line transport bridge in `bin/cmd`; it serves JSON lines only, and ext ships no HashiCorp bridge executable
(a HashiCorp host launches its plugin itself, with no ext command in the path). ext-go
retains only the reusable transport libraries. A product
never imports another product module, and products talk to each other only through Ext.
CTO is one module, with no exported package; its sandbox rules are `lib/pledge`'s, and CTN reaches it
only over the plugin protocol: it calls CTO's `ext.sandbox.admission/v1`, which the host routes to the CTO
package by the package plan (`lib/pledge/src/interface_graph.c`). The host is ext or any other that
honours the plan; with none, CTN is the host and asks the engine's execution graph
(`pkg/ext-go/cengine/pledge/graphcall`) to start the installed, approved package that serves it. Reusable native OS mechanisms go in their platform package
(`pkg/ext-darwin`, `pkg/ext-android`, `pkg/ext-windows` or `pkg/ext-linux`), with the
resource guests that serve them beside the library they serve. A capability's Go contract
belongs to the product that owns it: `src/ctx/system` and `src/ctx/web` (ctx) and
`src/ctn/contract` (ctn). They are packages of the ctx and ctn modules, which are not published
(decided 2026-12-28: a product ships as its binary, not as a Go module), so they get no new tags;
outside consumers that import them stay on the existing product tags until they move to the bindings
generated from `tests/fixtures`.
The retired `res/system`, `res/int` and `res/web/host` tags keep serving existing consumers.
`bin/` holds the executables ext ships, each in its own directory. `bin/cmd` is the C++
implementation of the `ext` command, built with CMake against `lib/pledge` and `lib/ledger`: it is
not a Go module and is not listed in `go.work`. It is the only implementation of the `ext` command:
there is no Go `ext`, no Go fallback and no `go tool ext`; a Go project reaches `ext bundle fetch` and
`ext bundle bind` through the installed `ext`. It reimplements nothing the engine owns (stores, trust,
verification, planning, the execution graph); it chooses policy and presents output, and it knows no
product: programs talk to each other over the plugin system, so nothing in it is named for ctx, ctn,
cto or an adapter. See `bin/cmd/README.md` for what it does.
`examples/` holds runnable teaching examples for every language and binding, grouped by
purpose (`plugins/`, `ledger/`, `web/`, plus the shell adapter and Android consumer).
It is a container, not a Go module. Related Go examples have their own unpublished
modules listed in `go.work`; they consume the public libraries. Conformance examples,
fixtures and test helpers stay with their owning packages or in `tests/crosslang`.
The product modules are programs and export no `Run`, `RunContext` or `Version`. Ext does not
import them, and neither does any other product; programs reach each other through Ext.
The contract packages inside them (`src/ctx/system`, `src/ctx/web`, `src/ctn/contract`
and their siblings) are still importable while consumers migrate; the
direction is that contracts are the JSON schemas and fixtures in `tests/fixtures` that every
language generates bindings from, and that no Go package of a product is imported from
outside it. See [products as programs](docs/adr-products-as-programs.md).

The layers, the rules every capability contract follows (fixtures as the contract, capability
reporting, one vocabulary of error codes, bounds) and the language support tiers are in
[the architecture ADR](docs/adr-architecture.md).

The capability contracts are versioned records, rules and provider interfaces, held to the
fixtures in `tests/fixtures`. Their Go packages live with their owning product; the native
implementations live in the platform packages under the same capability areas (`web`, `int`,
`act`, `net`). Ledger-owned host, program, process and surface observation have been removed
from Go. Do not move Go implementations into a platform package. Keep repo-wide tests in
`src/ctx/internal/arch`. `pkg/ext-go/core/wasm` defines the protocol-neutral WebAssembly host
contract without wazero or the plugin engine. The Go ledger binds C and uses ledger-owned wire records; it never requires `src/ctx/system` (`src/ctx/internal/arch` enforces it).

`src/ctx/web` is the Go web package subtree inside the `src/ctx` module (`github.com/webong/ext/src/ctx/web`); it was
`res/web/host`, whose published tags keep serving existing consumers. Its packages are
grouped by role and the group directories hold no Go files of their own: `contract`
(the shared vocabulary, which imports nothing else under `src/ctx/web`), `manage` (`cookie`,
`sqlite`, `guest` and `discovery`: the portable cookie rules and the kit browser adapters serve
the browser protocols with), `artifact` (`extension`, `userscript` and `bookmarklet`) and `engine` (`bundle`). `artifact` imports only `contract`, `engine` imports nothing else under
`src/ctx/web`, and `manage` may import `contract` and `artifact`; `src/ctx/internal/arch`
enforces it. The native iOS, Android and WebView2 libraries are in
`pkg/ext-darwin/web`, `pkg/ext-android/web` and `pkg/ext-windows/web`.
Its fixtures are `tests/fixtures/web`, which every runtime runs, and `docs` holds the guides for
the mobile modules. The fixtures are outside `src/ctx`, so its Go tests find them by walking up
to the repository root (`internal/fixtures`) and skip when run without the repository.

`lib/` holds libext, the portable C libraries every binding in `pkg/` is built on, and
the three things Ext does for programs: `lib/pledge` lets them talk to each other, `lib/ledger`
lets them find each other and `lib/agenda` lets them work together; those three are the engine.
*Addon* is the word for what is built on them, hosts and guests alike: an addon is a program that
makes its pledge (a contract) over `ext.io.pc/v1`, and every product, adapter and guest is one.
*Addon* replaces *plugin* (decided 2026-12-21); names that still say plugin are renamed as their
code is touched, and the wire (`ext.io.pc/v1`, `plugin.json`) keeps its names. The libraries and their bindings know no
product, and no command line; `ext` is the one command and the products are addons. Agenda
evaluates versioned workflow graphs and proposes Ext graph transactions. Consumers commit them
through ledger and dispatch authorized work through pledge. Code that talks to OS-provided implementations lives in
its platform package, in the platform's language: `pkg/ext-darwin` (Swift),
`pkg/ext-android` (Java), `pkg/ext-windows` (C#) and `pkg/ext-linux` (C). Each uses the
same capability areas: `web` for web, `int` for intelligence, `act` for actions such as
clipboard, share, capture and input, and `net` for networking. `lib/ledger` owns the C
host-resource collector; its Swift and Android Java bindings and wire models belong in
`pkg/ext-darwin` and `pkg/ext-android`. The platform mechanisms do not depend on the
capability contracts or the Ext guest SDK; their guest adapters depend on them and on the SDK for the
implementation language. Nothing lives at the `lib/` root. The repository-root
`util/` holds common portable C source. Agenda and Pledge compile private copies
of the pinned yyjson parser and the SHA-256 implementation.
`lib/pledge` is the portable C plugin
engine, built with CMake; all its public names are in the `ext_pledge_` name space with the side next
(`ext_pledge_host_*` for the host ABI, `ext_pledge_guest_*` for the guest ABI and the C guest API,
`ext_pledge_store_*`, `ext_pledge_services_call`, and `ext_pledge_surface_*` for the desktop contracts' rules and a
provider's desktops; see its README): it is not a Go module, has no `go.mod` and is not
listed in `go.work`. Its third-party code is pinned by version and SHA-256 with
the licences beside it. The yyjson parser lives in `util/yyjson`. The inflate
decoder in `lib/pledge/vendor/miniz` is used by the package store to install
from zip or tar.gz archives. Vendored sources stay unmodified and
their symbols are renamed at build time; adding one is a decision for the user. The compiled language bindings (`pkg/ext-go`, `pkg/ext-rust`, `pkg/ext-zig`, `pkg/ext-ts`) and the mobile SDKs (`pkg/ext-darwin`, `pkg/ext-android`) build on it.
The JSON-line guest SDKs (`pkg/ext-python`, `pkg/ext-ruby`, `pkg/ext-php`, `pkg/ext-lua`, and
`EXT.IO.Guest` in `pkg/ext-dotnet`) are written in their own language only: they speak `ext.io.pc/v1` as JSON lines over stdio,
need no C or native build, and are checked against the same fixtures. A host binding for one of
them binds `lib/pledge` through that language's own native extension mechanism, not a generated
wrapper, as the Python `ext_io.host` does with `ctypes`, the Ruby `EXT::IO::Host` with a native
extension, the Lua `ext_io.host` with a C module (`ext_io.host.core`) and the .NET `EXT.IO.Host`
(`pkg/ext-dotnet`) with P/Invoke, each loading the engine's shared library at run time, and the PHP
`EXT\IO\Host` with PHP FFI; importing the guest never loads it. Every host runs
the shared host cases (`lib/pledge/testdata/v1/host-cases.json`, `scripts/host-cases.sh`), which
the pure-Go host is held to as well. See [hosts in every language](docs/adr-hosts-in-every-language.md).
The engine's other libraries, `lib/ledger` and `lib/agenda`, are reached from every language through their one
library interface (`<prefix>_open`, `_call`, `_close`, JSON in and out) by one small generic binding that names
neither: `ext_io.engine` (Python, Lua), `EXT::IO::Engine` (Ruby), `EXT\IO\Engine` (PHP), `EXT.IO.Libraries` (.NET, in
`EXT.IO.Host`), `ext_io::engine` (Rust), `ext_engine_library` (Zig) and `ext-io/engine` (Node.js, Bun and Deno). A new
operation reaches them all with no change; do not add typed wrappers of one library to them. Each runs the cases of
`lib/<library>/testdata/binding/v1` (`scripts/library-cases.sh`).
The C engine in `lib/pledge` is the main plugin engine: every binding outside Go hosts on it. A new
engine or host feature (sessions, reverse calls, routing, the package store) is built in C first, with
its fixtures in `lib/pledge/testdata`, and then reaches `pkg/ext-go/cgoengine`, a regenerated
`pkg/ext-go/c2goengine` and the other bindings. Go binds the C libraries like every other language
(decided 2026-11-23, [the library opener ADR](docs/adr-library-opener.md), decision 8): Go hosts and the
Go ledger reach `lib/pledge` and `lib/ledger` through their library interfaces with the cgo, c2go and
purego drivers, and only the Go guest SDK and the shared data model stay pure Go. `pkg/ext-go/engine` has
no host session: the Go session that was `plugin.Open` is the test harness
`engine/plugin/plugintest/refhost` (2026-12-16), which only tests import; build nothing on it.
Go hosts reach the engine through `cengine/pledge` over a driver: purego (the shared library, including
`CGO_ENABLED=0` builds), cgo (`cgoengine/pledge/linked`, chosen by importing it) or c2go; the direct cgo
binding (the `ext_cengine` build of `cgoengine/pledge`) was removed on 2026-12-17. Where the two
disagree, the C engine and the fixtures decide. See
`docs/plugin-engine-parity.md`. A change to the plugin contract or the package manifest lands in the C
engine and the Go data model; the session checks (`engine/plugin/plugintest/enginetest`) hold every engine
to the outcomes recorded in `session-expectations.json` (`EXT_UPDATE_FIXTURES=1` records them again from the C engine).
`lib/ledger` is the ledger (the graph store, recorder, supervisor, host-resource collectors, inventory, resolve, govern and privilege mechanics) in C, built with CMake like `lib/pledge` and, like it, not a Go
module: memory and file backends plus the object backend contract, reader, recorder with per-kernel collectors, and supervisor. It has no third-party code at all (its
JSON, SHA-256 and CRC-32 are its own) and shares nothing with `lib/pledge`. It is held to the
`lib/ledger/testdata` fixtures. Go binds it through `cengine/ledger`, which also holds its records (see
[the architecture ADR](docs/adr-architecture.md#resgraph-storage-and-libledger)).

Each reusable library under `pkg/` is its own Go module, not a package inside
one repository-wide module. The root `go.work` keeps the repository building as
a single workspace while every module stays independently buildable. Keep each
library's dependencies pointing inward so it never depends back on its consumers;
`src/ctx/internal/arch` enforces that direction.

`pkg/ext-go/` is a tree of modules, not one module, so an application takes
only the parts it needs: `core` (the protocol-neutral WebAssembly host contract), `engine` (portable plugin contracts and guest authoring), `cengine` (the Go API of `lib/pledge`, `lib/ledger` and `lib/agenda`, with the shared-library purego driver), `cgoengine` (cgo drivers and compatibility forwarding), `c2goengine` (ccgo drivers), `wasm` (the plugin binding
for `pkg/ext-go/core/wasm`), `hashicorp` (go-plugin, grpc), and `yaegi` (Go source runtime), plus
`pkg/ext-go` itself as a thin umbrella module that requires the core engines at matching
versions. CTN owns the inference, model, perception, and realtime bridges as
packages of the `src/ctn` module. Nested modules are excluded
from the module that contains them, so an import path must belong to exactly one
module and never move between modules at a version a consumer may still resolve;
published paths are not reused by a different module.

Runtime backends that own a heavy runtime stay outside the engine module:
`pkg/ext-go/hashicorp` is a separate module for go-plugin/grpc, while
`pkg/ext-go/wasm/runtime` implements the contract in `pkg/ext-go/core/wasm`
with wazero, `pkg/ext-go/wasm` binds it to `engine.Backend`, and `pkg/ext-go/yaegi` interprets a guest shipped as Go source
(entrypoint runtime `go-source`, a tree artifact) in-process with yaegi, limited to the
standard library packages the host allows and the ext guest packages. A backend never
depends on `pkg/ext-go/cgoengine`, so a wazero, grpc or yaegi user needs no C toolchain and the engine binding is not in their
module graph. Tests that need
a backend belong in that backend's module, and tests or commands that need both
a backend and the engine belong in the umbrella module, not in `engine`, so
the core stays free of every runtime. `pkg/ext-go/engine/plugin` uses the standard
library only. `src/ctx/internal/arch` enforces both rules.

When adding a library module, list it in `go.work`, give it a `go.mod`, and add
matching `require` directives to a product module only if that product imports it
(adapters are loaded as ext packages, so product `go.mod` files never list them). Do not add
`replace` directives to library modules: Go ignores them for consumers, so they
only misrepresent what a published module resolves. `GOWORK=off go build` in a
library module is expected to fail until its dependencies are published.

Test each module in workspace mode, and note that `go test ./...` only covers the
module in the current directory. Versioning follows [module versioning](docs/module-versioning.md):
one shared `MAJOR` across all modules, independent `MINOR` and `PATCH`, and tags
named for each module path.

CTN owns its content verification workflow and durable file catalog in
`src/ctn/internal/content`. They are private product code, not a reusable module.

The reusable libraries are:

- `src/ctx/web` for ctx's Go web contracts: browser management, the kit browser adapters serve the browser protocols with, and the portable web artifact rules. Native WKWebView, Android WebView and WebView2 libraries live in `pkg/ext-darwin/web`, `pkg/ext-android/web` and `pkg/ext-windows/web`; `src/ctx/web` owns the Ext-facing web capability and shared fixtures.
- `pkg/ext-web` for the JavaScript/TypeScript library that runs inside a browser extension: peer messaging, in-browser management, workspace helpers, userscripts, a page bridge, themes, cookie reading, site blocking and video observation. It is built and tested with Node, is `private: true` under the npm name `ext-web`, and depends on neither the plugin engine nor any Go code.
- `lib/pledge` for the portable C plugin engine shared by the language bindings under `pkg/` (`ext-go`, `ext-rust`, `ext-zig`, `ext-ts`) and the mobile SDKs. The JSON-line guest SDKs (`ext-python`, `ext-ruby`, `ext-php`, `ext-lua`, and the .NET `EXT.IO.Guest`) do not link it; the Python and Lua hosts (`ext_io.host`), the Ruby host (`EXT::IO::Host`, gem `ext-io-host`), the PHP host (`EXT\IO\Host`, through FFI) and the .NET host (`EXT.IO.Host`, package `EXT.IO.Host`) load its shared library at run time.
- `src/ctx/system` for ctx's Go system contracts (clipboard, capture, surface, credentials, per-user services). Native Apple, Android, .NET and Linux system libraries live under `act` and `net` in their platform packages, with resource guests beside them; shared fixtures live in `tests/fixtures/system`; mobile bindings to the C ledger live in `pkg/ext-darwin` and `pkg/ext-android`. No resource chooses product policy or authorization.
- `lib/ledger` for the ledger in C, the main implementation: the store over its file layout (`lib/ledger/testdata/store/v1/ledger.json`) or an object backend the program that links it supplies, held to the same fixtures.
- `src/ctn/contract` for ctn's Go intelligence contracts (inference, model, perception, realtime). Native Core ML, Android model and .NET inference libraries live under `int/model` in `pkg/ext-darwin`, `pkg/ext-android` and `pkg/ext-windows`. The Core ML and ONNX Runtime provider guests live in `xallet.app/tab/coreml` and `xallet.app/tab/onnxruntime`; CTN chooses providers, models, credentials and policy.
- The sandbox contract ([the sandboxing ADR](docs/adr-sandboxing.md)): boundary levels, policy and lifecycle vocabulary, grants, capabilities, enforcement, reports and admission. Its rules are `lib/pledge`'s, in C (`src/sandbox_rules.c`, the `sandbox.*` services), held to `lib/pledge/testdata/v1/sandbox-cases.json`, which any runner a consumer chooses holds to as well. A change to a rule is made there. The Go copy, `src/cto/sandbox`, was deleted on 2027-01-01; outside consumers of it stay on the existing `src/cto` tags, and CTO asks the engine (`src/cto/internal/rules`). CTO admits runners for other products through `ext.sandbox.admission/v1` (`src/cto/internal/admission`); CTN calls it over Ext with its own copy of the wire, held to the same fixtures. Local confinement is the engine's launch (`lib/pledge/src/confine.c`), which `cto exec` is a command over; runners outside ext own their drivers, and ext names and depends on none. Consumers choose the policy.
- `pkg/ext-go/engine` for Go plugin sessions and guest authoring. It owns the shared plugin contracts (identities, descriptors, requests, responses, validation and backend interfaces) in `engine/plugin`, route metadata in `engine/plugin/interop`. It uses only the standard library and never imports `cengine`. The ledger records (the graph store's records, store interface and error vocabulary, the wire observation types in `cengine/ledger/observation`, the supervisor records in `cengine/ledger/supervisor` and store conformance in `cengine/ledger/ledgertest`) moved to `cengine/ledger` on 2026-12-16: no guest or runtime backend uses them, so they live with the binding that serves them. The duplicate Go memory store and supervisor have been removed; the compatibility ledger aliases have also been removed. The recorder wrapper module, Go recorder implementation and SQLite store were removed. The C-backed ledger API lives in `cengine/ledger`, including its native supervisor in `cengine/ledger/supervisor`. CTX uses that binding through its private `graphapi`, which owns store location (the library comes from `cengine/ledger.Default`); ledger mechanics execute in C.
- `pkg/ext-go/c2goengine` for the C libraries translated to Go by ccgo (no cgo, no C compiler): the c2go drivers. `c2goengine/pledge` is lib/pledge's: on 64-bit Linux and macOS the translation includes the library interface, registers the c2go driver when imported, and `cengine/pledge` runs on it (held to `pledgetest` like the other drivers); on every translated platform, Windows included, `EngineCall` serves the pure services. `c2goengine/ledger` is lib/ledger's. The translation is not committed: the `tools` module generates it on each platform, the binding beside it (`internal/ccgo`) builds only with `-tags ext_c2go`, the ext-pledge release translates, tests and publishes each platform's as the c2go driver's archive, and a project fetches it (`ext bundle fetch -lib ext_pledge -driver c2go`), which registers the driver when imported; it depends on `engine` and `cengine`.
- `pkg/ext-go/cgoengine` for the cgo drivers of the C libraries in `lib/` (`cgoengine/pledge/linked`, tag `ext_pledge_cgo`, and `cgoengine/ledger`, tag `ext_ledger_cgo`), each a transport that registers with `cengine/library` when imported, and `cgoengine/pledge`, the compatibility entry point that forwards to `cengine/pledge`. It carries no C: a cgo build points `CGO_CFLAGS` at the engine's headers and `CGO_LDFLAGS` at its library, the ones `ext bundle fetch -lib ext_pledge -driver cgo` brings into a project (in this repository, `lib/pledge/include` and a CMake build).
- `pkg/ext-go/core` for the WebAssembly host contract (`core/wasm`), its only package; the plugin contracts are `engine`'s and the ledger contracts are `cengine/ledger`'s. Driver selection moved to `cengine/driver`, where the drivers are, and the directory lock to the engine's `package_writer` (`cengine/pledge.AcquirePackageWriter`). Core uses only the standard library; host selection belongs to consumers. Core never imports either engine and has no root package, because the umbrella published the selection package at `pkg/ext-go/core` up to v0.12.0 (that package is gone: Go reaches lib/pledge through its description, `cengine/library.Describe` or a binding `ext bundle bind` generates).
- `pkg/ext-go/cengine/cguest/backend`, a package within the `cengine` module, for the plugin backend that runs plugin guests built as C shared libraries, like `yaegi`, `hashicorp` and `wasm`: `cguest` speaks `ext.io.pc/v1` over `cengine/cguest` (the frames, the frame limit, the default deadline, the descriptor and response checks, the engine's errors) and `cguest/guest` is the Go guest export (`-buildmode=c-shared`). It imports `engine/plugin` and the local loader, never `cgoengine`. Running such a guest is not loading a library of `lib/`: the plugin contract plays no part in how the drivers reach `lib/pledge` or `lib/ledger`.
- `pkg/ext-go/cengine` for the C side of every library of `lib/`, with generic loading packages that know none of them; the module requires purego and `engine` for the shared plugin contracts (and holds the ledger contracts in `cengine/ledger`): it serves the C drivers (purego, cgo and ccgo), and `cgoengine` and `c2goengine` stay their own modules and register with it, so a program downloads the ccgo translation only when it imports it. `cengine/driver` names how a program runs each library of `lib/` (one of the C drivers: purego, cgo, ccgo) and `cengine/library` chooses one by name, by `EXT_ENGINE` or as the best this program holds: a cgo or c2go driver registers from its package's `init` (`library.Register`), so a program has it exactly when it imports it, and purego is always there; each binding's `Default` (`cengine/pledge`, `cengine/ledger`) asks `library.Select` ([the library opener ADR](docs/adr-library-opener.md)). `cengine/library` is the opener purego needs: it finds, fetches, verifies and opens the built copy of the C library once per canonical path and binds its exports. `cengine/fetch` is how a Go project that uses ext-go brings a C library in before it builds: from the library's citation it downloads and verifies each target's archive and writes a Go package the project imports, for cgo (headers and a static library linked through `${SRCDIR}`), c2go (the translation) or purego (an embedded shared library); ext-go itself carries no C ([the library opener ADR](docs/adr-library-opener.md)). `cengine/bind` generates a typed Go binding of a library from the description of its interface (lib/pledge's `interface.json`). ext-go is a program SDK and has no command: `ext bundle fetch` and `ext bundle bind` are builtins of the installed C++ `ext` (`bin/cmd`), which a project runs from `go generate`; `cengine/fetch` and `cengine/bind` stay the libraries they describe. `cengine/cguest` loads C ABI guests (the `ext_pledge_guest_*` exports) and exchanges frames with them as bytes, with `cguest/abi` for the ABI's constants; what the frames mean is `pkg/ext-go/cengine/cguest/backend`'s. The module path is new; the old `pkg/plugin-go/cengine` module named the C plugin engine binding, now `cgoengine`, whose direct cgo binding (the `ext_cengine` tag) was removed on 2026-12-17.
- `pkg/ext-go/wasm` for the Go wazero implementation in `runtime` and the engine-facing WebAssembly backend; it depends on `pkg/ext-go/engine` and the contract in `pkg/ext-go/core/wasm`. The `runtime` package imports no plugin package.
- `pkg/ext-go/hashicorp` for the HashiCorp go-plugin backend.
- `pkg/ext-go/yaegi` for the Go source backend: a guest shipped as Go source, interpreted in-process by yaegi (`github.com/traefik/yaegi`); it depends on `pkg/ext-go/engine` and yaegi only, and the umbrella does not require it.
- `pkg/ext-go` for the umbrella module that requires the plugin engines; it has no root Go package and holds benchmarks that need several modules together. No package chooses between the engines, and ext-go holds no binding of a library of `lib/`: `tests/crosslang` holds lib/pledge's generated binding and holds it to the differential checks through purego.

CTN owns `src/ctn/inference`, `src/ctn/perception`, and `src/ctn/realtime` for
provider, perception, and duplex session contracts over Ext plugin sessions. They are
packages of the ctn module and version with it.
CTN owns the public `ext.intelligence.tensor/v1` bridge in `src/ctn/model`. Cymonkey
and other peers can import it and open an installed provider directly through
Ext. The portable model types and inference interfaces live in `src/ctn/contract/model`.

Plugin-specific runtime bindings, including HashiCorp go-plugin, the
WebAssembly `engine.Backend` and the yaegi interpreter, belong inside the plugin library
(`pkg/ext-go/hashicorp`, `pkg/ext-go/wasm`, `pkg/ext-go/yaegi`). The WebAssembly host contract
belongs to `pkg/ext-go/core/wasm` and imports neither wazero nor the plugin engine;
`pkg/ext-go/wasm/runtime` implements it, and `pkg/ext-go/wasm` adapts that implementation
to plugins. None of them is a product adapter. Keep the shared host/guest contract
independent of backend choice so existing and future plugin implementations can use it.

Product adapter engines and stores that are reused across adapters
(`xallet.app/tab/chromium` module, engine code in `xallet.app/tab/chromium/engine`, `xallet.app/tab/firefox/engine`, `xallet.app/tab/safari/native`,
`xallet.app/tip/keychain/store`, `xallet.app/tip/credman/store`, and
`xallet.app/tip/secret_service/store`) live in the adapter repositories.
ctx does not import them: it loads adapters as installed ext packages. Product adapter
executables use the same plugin library. `pkg/ext-go/engine` owns the
adapter process protocol and adapter descriptor helpers (`engine/plugin`), and holds the Go shared-library loader (`engine/plugin/host/nativego`); the C engine launches process plugins, and the Go child-process launcher is test-only (`engine/plugin/plugintest/refhost/process`). The pure-Go package store and trust file were removed on 2026-12-16; the store is the engine's (`cengine/pledge/host/store`), and its manifest layout, per-user roots and trust state are `cengine/pledge/storelayout`, `cengine/pledge/home` and `cengine/pledge/trust`.
Ext's binding has no adapter manager: the package store, digests, trust and the adapter
contract's arguments and environment are `lib/pledge`'s (`package_run` runs an adapter operation
once from a private copy; `adapter_invocation` lays one out for a host that streams it;
`package_seal` seals a template for one target, for `ext package pack|seal`, the products' release
build and every binding alike), and Go
reaches them through `cengine/pledge` (`RunPackage`, `AdapterCommand`, `SealPackage`; `cgoengine/pledge` forwards its package-level names). Each product reads the
adapter metadata it gives meaning to itself: ctx in `src/ctx/internal/adapter`, ctn in
`src/ctn/internal/adapter`. Adapters and other Go
programs import `pkg/ext-go/cengine/pledge`, the Go API of the plugin engine over any driver, or the
compatibility entry point `pkg/ext-go/cgoengine/pledge`, which re-exports the `engine/plugin` data model and
forwards sessions, digests, routes and the store to it. There is no separate `pkg/plugin` module: its code is
`pkg/ext-go/engine/plugin`. What a Go program needs to run plugins on a machine is grouped under `engine/plugin/host`:
`nativego` (loading a Go plugin built as a shared library); route resolution is `engine/plugin/interop`, and opening an
installed package is `cengine/pledge/host`. What a plugin implementation uses is grouped under
`engine/plugin/guest`: `author`, `capability`, `instance` and `stream`; the `Guest` type stays in
`engine/plugin` itself beside the `Options` a host session takes. How frames travel is grouped under `engine/plugin/transport` (`jsonline`, `inprocess`, `bridge`) and how values
are checked under `engine/plugin/validate` (`schema`, `jsonschema`). The groups are layered: `transport` and
`validate` import neither `host` nor `guest` nor each other, and `host` and `guest` never import each
other (`src/ctx/internal/arch` enforces it). `package` (declared name `packagekit`, since `package` is a Go keyword) and `plugintest` stay at
the top because both sides use them. `cengine/pledge/packages` covers manifests over the
engine in every build (validation, resolution, verification, and sealing an executable or source package;
`packagekit` itself computes no digest for an author). `cengine/pledge/host` is the one host that opens
an installed package as a running plugin, and `cengine/pledge/host/store` is the one installed package
store, routed through the engine (its `Download` and `ExtractArchive` are Go, since the engine leaves
fetching to its caller). Products, examples and `tests/crosslang` use it, and products
read and record package trust through the engine (`TrustStateOf`, `TrustRecord`, `TrustRevoke`, reporting a
`cengine/pledge/trust.State`) and find Ext's per-user roots with `cengine/pledge/home`. The backend that may not link the
engine (`yaegi`) opens no store: its caller passes the installed package (`yaegi.Package`).
`packagekit` has no dependency on the ledger. `lib/pledge` owns execution-graph
snapshots; `bin/cmd` publishes those observations through
`lib/ledger`. The umbrella module has no separate plan-to-graph conversion API. Runtime backends
(`pkg/ext-go/hashicorp`, `pkg/ext-go/wasm`) import `pkg/ext-go/engine`. The C ABI
backend in `pkg/ext-go/cengine/cguest/backend` imports `engine/plugin` too. All implement
the same backend contract, defined in `engine/plugin`. Hosts reach manifests, the installed
store, trust and adapter invocation in `lib/pledge` through `cengine/pledge` (with its `host`, `host/store`, `host/commandscope` and `packages`); a product keeps
only its own metadata, selection and commands.

A published Go module contains only its own directory, and ext-go carries no C: `pkg/ext-go/cgoengine`
compiles against the headers and links the library a project fetched from the `ext-pledge` release
(`ext bundle fetch`, by the release's citation), given to cgo as `CGO_CFLAGS` and `CGO_LDFLAGS`; the
repository's own scripts give it `lib/pledge/include` and a CMake build of `lib/pledge`. `lib/pledge`
is the canonical home that the iOS, Android, Rust and Zig bindings build from. The Zig package
(`pkg/ext-zig`) carries the portable guest core the same way, as `csrc`, made by `scripts/ext-zig-sync.sh`;
`scripts/ext-zig-release.sh` fails when that copy drifts.

Language SDKs and bindings belong under `pkg/<language>/` (Go, Rust, Zig and
TypeScript), with runnable teaching examples under root `examples/` and conformance examples alongside the bindings. `pkg/ext-web`
is not one of them: it is the package for code that runs inside a browser extension,
named for that platform like the mobile SDKs. The
mobile SDKs are named for their platforms because they are native to them:
`pkg/ext-darwin` (Swift, with Objective-C through the C headers, for iOS and macOS) and
`pkg/ext-android` (Java, with Kotlin through the same API). Each is the one package an app adds
for a platform. `pkg/ext-darwin` holds the sources of two Apple releases built from the same code:
`ext-ios` (the iOS and iOS Simulator slices, `ext-ios-vX.Y.Z`, `dist/ext-ios`) and `ext-macos` (the
macOS slice, `ext-macos-vX.Y.Z`, `dist/ext-macos`), each with a generated manifest that declares only
its platform; its own `Package.swift` stays multi-platform for development and CI. Both export the
same module names, so an app depends on one of them, or on `pkg/ext-darwin` from source. Each SDK ships both the plugin code (guest SDK, WebView and WAMR hosts), which is
written there, and the web code (the cookie, userscript and bookmarklet rules), which is not:
`src/ctx/web` holds the Go web packages inside the `src/ctx` module; the native web libraries are the iOS module (`pkg/ext-darwin/web`, the SwiftPM packages `ExtWeb`
and `ExtWebKit`) and the Android module (`pkg/ext-android/web`, the Java packages
`io.ext.kit.web` and `io.ext.kit.web.android`) of the same web library.
Portable rules are checked against one set of fixtures; native workspace targets and source sets
remain separate from those portable rules. The native mobile web libraries in `pkg/ext-darwin/web` and `pkg/ext-android/web` import nothing of
the plugin code or the C engine and build and test with Swift or a JDK/Android SDK
(`scripts/web-ios.sh`, `scripts/web-android.sh`, `scripts/web-differential.sh`).
The Go-only `pkg/ext-go/core/wasm` package defines the contract without wazero;
`pkg/ext-go/wasm/runtime` supplies the implementation and `pkg/ext-go/wasm` the plugin binding. `pkg/ext-darwin`
reaches `pkg/ext-darwin/web` through the links `Sources/ExtWeb` and `Sources/ExtWebKit` (a release stages
real copies), and `pkg/ext-android` compiles the portable and Android source sets from
`pkg/ext-android/web` into its AAR. Edit native web code in each platform package's
`web` and Ext contracts in `src/ctx/web`. `act/clipboard` follows the same ownership model: the
Swift target in `pkg/ext-darwin/act/clipboard` is linked into `pkg/ext-darwin`, and the
portable and Android Java source sets in `pkg/ext-android/act/clipboard` are compiled into
the `pkg/ext-android` AAR. `net` follows that ownership model too: `pkg/ext-darwin/net` is
linked into `pkg/ext-darwin`, and the Java source sets in `pkg/ext-android/net` are
compiled into the `pkg/ext-android` AAR.
`src/ctx/system/capture/clipboard` retains the portable Go contract; CTX on Windows
invokes the installed `system.clipboard.windows` Ext resource guest backed by
`pkg/ext-windows/act/clipboard`, with no Go Win32 fallback.
`pkg/ext-linux/net` owns Linux native network observation in C. The
private-volume creation, inspection and removal live in `lib/ledger` and are
reached from Go through `pkg/ext-go/cengine/ledger`; `src/ctx/system/device/volume`
has no Go implementation or fallback.
The Windows network resource guest in `pkg/ext-windows/net/Guest`
serves `ext.system.network/v1` using `pkg/ext-windows/net`.
The private Linux network guest is a nested, unpublished Go module at
`pkg/ext-linux/net/guest`; it uses Go only for Ext transport
and links the C mechanism from `pkg/ext-linux/net`.
`src/ctx/system/service/network` has no Go package (native network observation lives in the platform packages under `net`).
`act/share` follows the same ownership model for mobile share and
keyboard extensions: its Swift target ships through `pkg/ext-darwin` as `ExtShare`, and its Java source sets compile into the `pkg/ext-android` AAR.
The Android share and keyboard binding classes live in
`pkg/ext-android/act/share/src/android`, beside the portable model.
`act/capture/surface` (`ExtSurface`) and `act/capture/audio` (`ExtAudio`) follow the same
model. `act/terminal` runs a program in a terminal of its own, started and confined by the engine, in `pkg/ext-linux` (C),
`pkg/ext-darwin` (`ExtTerminal`, macOS only) and `pkg/ext-windows` (`EXT.IO.Windows.Terminal`); the guest beside each serves
`ext.system.terminal/v1`, held to `tests/fixtures/system/terminal` by `scripts/terminal-cases.py`. The mobile `ExtHostResources` binding belongs to `pkg/ext-darwin`; C owns its resource collection.
The C ledger owns host inventory, exact filesystem and access checks, named
executable checks, and per-user service definition rendering and safe
publication. CTX binds these through `pkg/ext-go/cengine/ledger` and keeps
installer declaration expansion and candidate merging in `src/ctx/internal/program`.
`src/ctx/system/service/host`, `src/ctx/system/service/program` and
`src/ctx/system/service/process` have no Go package;
the shared package-writer lock is the engine's `package_writer` (`cengine/pledge.AcquirePackageWriter`).
`src/ctx/system/service/user` retains the Go manager contract; CTX, its only user, owns the
macOS launchd and Windows Task Scheduler backends in `src/ctx/internal/service`;
`systemctl --user` remains a selectable native tool owned by
`xallet.app/tip/systemd`. Managers receive a ledger-backed definition interface.
`src/ctx/system/capture/audio` owns portable device observation and bounded PCM stream
contracts; `pactl`/`parec`/`pacat`, `aplay`/`arecord`, `grim`/`wtype`/`ydotool`, `import`/`xdotool`,
and `ffmpeg` are selectable native tools owned by `xallet.app/tip/pulseaudio`,
`xallet.app/tip/alsa`, `xallet.app/tip/wayland`, and `xallet.app/tip/x11`; `xallet.app/tip/ffmpeg` owns recording on
macOS and Windows, while installed `system.surface` resource guests use the
native Swift and .NET libraries for selected-window capture and input. `xallet.app/tip/pipewire`
implements the same contract with `pw-dump`, `pw-record`, and `pw-play`.
PipeWire and PulseAudio are separate adapters; no library selects between them
by name. `src/ctx/system/capture/surface.DesktopDriver` is the portable seam those adapters
implement, and the shared library never selects a driver by name.
The OS confinement drivers are `lib/pledge`'s (`src/confine.c`, `confine_landlock.c`, `confine_seatbelt.c`, and `egress.c`, the proxy a grant of named hosts goes through), and its process launch takes a grant as `sandbox` (decided 2027-01-01, [#415](https://github.com/webong/ext/issues/415)); they are a mechanism any host needs, and policy stays with the caller. A driver change is made there. The drivers are Seatbelt on macOS and Landlock with seccomp on Linux, and AppContainer with a job object on Windows (`confine_appcontainer.c`); they are platform implementations, not adapters, and never choose a policy. `src/ctx/system` has no CTO dependency.
`src/cto/internal/app` owns `cto exec|check`, run as the cto program; there is no `ext sandbox`.
Each product's private `internal/entry` chooses its command line or, for CTN and CTO, the guest of its
package; Ext's host dispatch of addon commands lives in `bin/cmd` and names no product.
`src/ctx/system` may also perform bounded local shell mechanisms such as capture,
media playback/capture and portable media framing, native input, and volume snapshot/restore; process
supervision is `pkg/ext-go/cengine/ledger/supervisor` (and `ext_ledger_supervisor_*` in `lib/ledger`). Remote clients, service discovery, routing services, authorization,
approval UI and consumer policy belong to consumers.
Keep
`pkg/ext-go` focused on the contract, the engine API and runtime backends. The Go-to-C guest binding belongs in
`pkg/ext-go/cengine/cguest/guest`. The language-neutral C ABI header
(`lib/pledge/include/ext_pledge_guest.h`) belongs to the engine; its constants and wire
envelope (`cguest/abi`) and the loader (`cguest`) live in `pkg/ext-go/cengine/cguest`, whose purego build opens
guests through the generic loader `pkg/ext-go/cengine/library`; the plugin backend over it is `pkg/ext-go/cengine/cguest/backend`. The loader has a
cgo build and, for `CGO_ENABLED=0`, a purego build (Linux, macOS and Windows on
amd64 and arm64; elsewhere it returns `ErrUnsupported`). On darwin/amd64 both builds refuse a Go
c-shared guest, since two Go runtimes there share the TLS slot for g. purego is a dependency
of `pkg/ext-go/cengine` only, never of `pkg/ext-go/engine` or `cgoengine`, and both builds run the
cshared tests and the shared host cases (`scripts/cshared-purego.sh`). `pkg/ext-go/core/wasm`
is a package of the `core` module, not a nested module. `pkg/ext-go/wasm`
remains a separate module because it implements that contract with wazero and
binds it to the plugin engine without reversing the dependency into `core`.

Moving a library into or out of `pkg/` changes public import paths. Update
`AGENTS.md`, the docs, and the language SDKs together, and verify with
`go build ./...` and `go vet ./...`.

Mobile browser workspaces are platform implementations of the public `src/ctx/web`
API, not product adapters. WKWebView code lives in `pkg/ext-darwin/web/Sources/ExtWebKit`
and is exposed by `pkg/ext-darwin`; Android WebView and optional AndroidX
document-start integration live in `pkg/ext-android/web/src/android` and are compiled
into the `pkg/ext-android` AAR. Portable reviewed-userscript preparation stays in
the portable targets and source sets. Keep Expo, app identity, storage policy,
and UI out of these libraries. Native changes are tested with
`scripts/web-workspace-ios.sh` and `scripts/web-workspace-android.sh`.

The same rule applies to an application-owned WebView2: its document-script and
profile-extension implementation lives in `pkg/ext-windows/web`, not in an Edge or
Chromium product adapter. The caller supplies source already prepared by the
portable userscript tooling and owns persistence, profile choice and approval.

## Go engine dependency direction

The allowed layering is `core -> engine -> cengine`: higher layers may consume
lower ones. Core holds the WebAssembly host contract and never imports an engine; the plugin contracts are defined in `engine` and the ledger contracts in `cengine/ledger`. Engine must not
import cengine; cengine may use core directly or consume engine functionality.
Native bindings stay in cengine. Mixed-implementation C guest conformance tests
live in `tests/crosslang/cguest`, so test dependencies do not create a
module cycle. `src/ctx/internal/arch` checks the direction.

## Native host migration (2026-11-25)

Production Go sessions use the C host. `cengine/pledge` binds its described
session and registry interfaces over every driver; `cgoengine/pledge` forwards
to it. Provision the native library explicitly or
through the executable's bundle. There is no production Go-host fallback.
`engine/plugin/host` moved to `cengine/pledge/host`; the old Go session is the
test harness `engine/plugin/plugintest/refhost` (2026-12-16). Runtime backends supply
transports and do not choose a session. `yaegi.PackageOptions` prepares source loading for a
caller-owned host; `bridge.New` wraps a caller-owned session.

`c2goengine/ledger` binds the C portable ledger profile on 64-bit Linux/macOS.
Memory/file storage, watches and recorder projections execute translated C.
Native collection and supervision return unsupported, and unavailable targets
fail explicitly. Regenerate and validate with `scripts/ledger-c2go.sh`.
The generic `cengine/library` remains library-neutral; the `cengine/pledge` and
`cengine/ledger` bindings own their respective contracts.

## Names in every language

`EXT.IO` is the root of ext's names, in each language's own form (decided 2027-01-01,
[#447](https://github.com/webong/ext/issues/447)): `EXT.IO` in .NET, `EXT::IO` in Ruby, `EXT\IO` in PHP,
`ext_io` in Python, Lua, Rust and Zig, `ext-io` in TypeScript and `io.ext` in Java. Never `Ext.*` or `webong`.
`pkg/ext-darwin`'s Swift modules are flat, so there it is the prefix `Ext` (`ExtGuest`, `ExtAudio`). Go is named by its import path.

Under the root are `guest` and `host`, or `addon` where one namespace holds both sides; `engine` for the
engine's other C libraries (`EXT.IO.Libraries` in .NET, where `EXT.IO.Host` has a class `Engine`); and `kit`
for native areas: `EXT.IO.Kit.Audio`, not `EXT.IO.Audio`. The namespace says what the code does; the
package says which system it runs on (`EXT.IO.Windows.Audio`). Android's areas are under `io.ext.kit` in the
same way (`io.ext.kit.audio`), and TypeScript's both-sides namespace is `ext-io/addon`. `scripts/dotnet/names.sh` checks the .NET names.

## CI areas

CI areas in `.github/ci/areas.json` are named for the workflow that runs them, in the repository's
own vocabulary: `engine/*` (`engine.yml`) tests the engine, the C libraries in `lib/`; `runtime/*`
(`runtime.yml`) every language and every machine: each language SDK, Go among them, and the native
platform packages of each OS; and `base/*` (`base.yml`) the products built on them (the `ext`
command, ctx, ctn and cto). An area's name is what puts its
jobs in a workflow, and its checks are named for the area, with the job first in the brackets when there are several
(`runtime/go (sdk, ubuntu-latest)`), and a job's script is `scripts/ci/jobs/<area>/<job>.sh`;
`scripts/ci/plan.py --check` enforces both. See [CI](docs/ci.md).

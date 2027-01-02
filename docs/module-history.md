# Module history

The renames, release rounds and migrations behind [module versioning](module-versioning.md), kept because
tags are immutable and published paths keep resolving: a consumer that meets an old path or version finds
here what it became. **Nothing here is current policy**; module-versioning.md is. Each section uses the names
of its time, so a path here may since have moved again (the last section says where things are now).

## Where the old paths are now

- `res/browser`, then `res/web`, then `res/web/host`, is now `src/ctx/web`, a package of the `src/ctx`
  module with no tags of its own. `res/web/host` keeps its tags for existing consumers; the `res/browser`
  and `res/web` tags were deleted on 2026-11-27.
- `res/system` and `res/int` are now `src/ctx/system` and `src/ctn/contract`, packages of their products.
  Their tags keep serving existing consumers.
- `pkg/plugin`, `pkg/plugin-go` and its submodules, `pkg/plugin-wasm`, `pkg/plugin-hashicorp` and
  `pkg/plugin-cshared` are the modules under `pkg/ext-go`. `pkg/plugin-go/contract` is `pkg/ext-go/engine`
  and `pkg/plugin-go/cengine` is `pkg/ext-go/cgoengine`. Their tags were deleted on 2026-11-27.
- `pkg/graph` and `res/graph` became the C ledger, `lib/ledger`, which Go binds through
  `pkg/ext-go/cengine/ledger`; the shared records are in `pkg/ext-go/engine/ledger`. Their tags were deleted.
- `pkg/ext-go/inference` keeps its tags while consumers still require it; inference is now
  `src/ctn/inference`. The `pkg/ext-go/model`, `perception` and `realtime` tags were deleted.
- The `adapters/...` modules moved to the [adapter repositories](adapter-repositories.md) and their tags
  were deleted on 2026-11-27. Adapters are now released through the Ext package registry.
- The `ctx-v*` and `ctn-v*` binary releases stopped; their last tags (`ctx-v0.8.0`, `ctn-v0.1.0`) were
  deleted. `ext-vX.Y.Z` replaces them.

The Go module proxy may still serve versions it cached before a tag was deleted; nothing in git provides them.

## Directory renames of the language and mobile SDKs

`pkg/ext-ios` and `pkg/ext-android` were `pkg/plugin-ios` and `pkg/plugin-android` until they
also carried the web code (cookie, userscript and bookmarklet rules) beside the plugin code. This
was a hard cut: the tag forms `plugin-ios-vX.Y.Z` and `plugin-android-vX.Y.Z` are retired and the
release workflow no longer watches them (the one tag made under the old form,
`plugin-android-v0.1.0`, was deleted on 2026-11-27), and the AARs are now
`ext-android-X.Y.Z.aar` and `ext-android-wamr-X.Y.Z.aar` (were `ext-plugin-…`). The scripts
`scripts/plugin-ios-*.sh` and `scripts/plugin-android*.sh` are `scripts/ext-ios-*.sh` and
`scripts/ext-android*.sh`; the SwiftPM package is `Ext` (scheme `Ext-Package`) and its plugin
products keep their `ExtPlugin…` names.

`pkg/ext-ios` then became `pkg/ext-darwin`, and `scripts/ext-ios-*.sh` became `scripts/ext-darwin-*.sh`,
when its releases split into `ext-ios` (iOS and the iOS Simulator) and `ext-macos` (macOS): the directory
holds the sources of both, so it is named for the platform family. This was a hard cut too. The release
packages, their tags (`ext-ios-vX.Y.Z`, `ext-macos-vX.Y.Z`) and branches (`dist/ext-ios`, `dist/ext-macos`)
keep their platform names, and the SwiftPM package is still `Ext`.

`pkg/plugin-rust`, `pkg/plugin-zig`, `pkg/plugin-ts` and `pkg/plugin-python` became `pkg/ext-rust`,
`pkg/ext-zig`, `pkg/ext-ts` and `pkg/ext-python` (a hard cut, like the mobile SDKs). The names of the packages
inside did not change at that point: the crates `ext-plugin` and `ext-plugin-engine`, the npm package `@ctx/plugin`, the
Python package `ext-plugin` and the Zig package `ext_plugin`. None of the four is a Go module, so no tag moved. The
first four have since become `ext-io` (see [the `ext-io` language packages](module-versioning.md#the-ext-io-language-packages)).
`pkg/plugin-go` kept its name at the time, because renaming it changed published Go module paths; it became `pkg/ext-go` later ([below](#pkgplugin-go-became-pkgext-go)).

## WebAssembly host contract and Go runtime

The initial split put protocol-neutral WebAssembly inspection, WASI execution,
byte streams and raw reactor hosting (the reactor ABI is now the [Wasm ABI](wasm-abi.md)) in `pkg/ext-go/core/wasm` inside the
`github.com/webong/ext/res/web/host` module (previously
`github.com/webong/ext/res/web`). The later split keeps the public options,
results, errors and runtime interfaces at that import path and moves the
wazero implementation to `pkg/ext-go/wasm/runtime`. The web host module now
depends on neither wazero nor the plugin engine.

The `github.com/webong/ext/pkg/ext-go/wasm` module implements the contract
with wazero and adapts it to `engine.Backend`, the JSON-line transport and the
Ext plugin reactor ABI (now the Wasm ABI). The first split releases were `res/web/v0.6.0` and
`pkg/ext-go/wasm/v0.3.0`. Existing plugin callers keep the `pkg/ext-go/wasm`
import; generic Go execution uses its `runtime` subpackage. The old
`pkg/ext-go/core/wasm` execution functions are removed, so consumers of
those functions must migrate to `pkg/ext-go/wasm/runtime`.

Clipboard, credential and local network-observation code were consolidated into
the `res/system` module as the platform packages' `act/clipboard` libraries, `res/system/service/credential` and
`res/system/service/network`. The historical `res/clipboard`, `res/credential` and
`res/network` module paths are retired rather than reused. Clipboard and
network Apple and Android source sets still reach applications through
`pkg/ext-darwin` and `pkg/ext-android`, so native-source changes are included in
the corresponding mobile SDK releases. `ExtNetwork` and the Java
`io.github.webong.ext.network` namespace remain stable even though their source
is owned by `res/system/service/network`.

## The v0.1.0 baseline

Every module is tagged `v0.1.0`. The original modules were tagged on the commit that introduced the split; `pkg/plugin-go`, `pkg/plugin-cshared`, `pkg/plugin-hashicorp` and `pkg/plugin-wasm` were tagged later, after they were renamed out of `pkg/go` and `pkg/plugin/*`. That
release was verified by resolving the tagged modules into a scratch module
outside this repository: a consumer requiring only `pkg/plugin-go` and
`res/browser` resolved `pkg/plugin` transitively and pulled in no HashiCorp or
WASI runtime, confirming the dependency isolation holds for real consumers.

`pkg/graph/supervisor` was a module of its own at the original split and is now
a package of the `pkg/graph` module. The unpublished `pkg/supervisor/v0.1.0` tag
was deleted and no `pkg/supervisor` tag is cut again.

Because nothing was published, the `pkg/graph`, `pkg/plugin` and `res/browser`
`v0.1.0` tags were moved from the original split commit to the tree that also
carries the `pkg/plugin-*` tags, so every library's `v0.1.0` resolves to one
coherent tree that includes the supervisor. Once any tag is pushed, tags are immutable:
never move one again, and release changes under a new version.

The repository is now `github.com/webong/ext`, and every module path moved with
it. Tags are named for the module's directory, so their names did not change,
but the unpublished `v0.1.0` tags were moved again to the commit with the new
paths so each one resolves to a `go.mod` that matches its own module path.

The `v0.1.0` tags were pushed to `origin` and are immutable.

## `res/browser` became `res/web`

The browser resources module was renamed `res/web`, because web is the broader
concept: browsers today and the web engine that runs web content through them.
A module path and its tags are a pair, so this is a new module, not a new version:

- `res/browser/v0.1.0` was already pushed. It is immutable, stays resolvable for
  anything that still requires `github.com/webong/ext/res/browser`, and is the last
  tag that path will ever have. Never move or delete it, and cut no further
  `res/browser` tags.
- `res/web/v0.1.0` is the first tag of the new path, cut on a tree whose `go.mod`
  declares `github.com/webong/ext/res/web`.
- A module that requires `res/web` cannot resolve it from the proxy until that tag is
  pushed. The published `v0.1.0` tags of the adapters still require `res/browser`
  and remain valid; their next release requires `res/web`.

## `res/web` became a container; its Go module is `res/web/host`

`res/web` is no longer a Go module. The Go module is `res/web/host`, with the module path
`github.com/webong/ext/res/web/host`. `ios`, `android` and `windows` stay beside it as non-Go
modules. `testdata` at the top holds the fixtures every runtime runs, and `docs` the guides
for the mobile modules. As with the
earlier renames, a module path and its tags are a pair, so this is a new module, not a new version:

- `res/web/v0.1.0` to `res/web/v0.6.0` are immutable, stay resolvable, and are the last tags
  `github.com/webong/ext/res/web` will ever have. Cut no further `res/web` tags. That path cannot be
  marked deprecated either, because that needs a new tag of it.
- `res/web/host/v0.1.0` is the first tag of the new path, and the version every `go.mod` that
  requires it already recorded before it was cut. It is cut on a tree whose `go.mod` declares
  `github.com/webong/ext/res/web/host`. A module that requires it cannot resolve it from the proxy until
  that tag is pushed. `res/web/host` requires no other module of ext, so it is in layer 0 of the round;
  the adapters, `pkg/ext-go/wasm` and `pkg/ext-go` come after it, and the product modules `src/ctx` and
  `cmd/ext` (which build with `replace` directives) already pin `v0.1.0`, so they needed no bump.
- The published tags of the adapters still require `res/web` and remain valid; the round below
  releases them against `res/web/host`. The release scripts take a module as a directory, so a round
  lists `res/web/host` in its versions file and the scripts need no change.

The round that follows the move has four layers:

| Layer | Modules | Version |
| --- | --- | --- |
| 0 | `res/web/host` | `v0.1.0`, new |
| 1 | `adapters/chromium` | `v0.4.3` |
| 1 | `adapters/wasm` | `v0.2.3` |
| 1 | `pkg/ext-go/wasm` | `v0.4.0` |
| 2 | `pkg/ext-go` | `v0.10.1` |
| 2 | `adapters/chrome`, `adapters/edge`, `adapters/firefox` | `v0.3.3` |
| 2 | `adapters/safari`, `adapters/brave`, `adapters/arc`, `adapters/atlas`, `adapters/comet`, `adapters/dia`, `adapters/helium`, `adapters/opera`, `adapters/vivaldi`, `adapters/whale` | `v0.2.3` |
| 3 | `adapters/floorp`, `adapters/librewolf`, `adapters/waterfox`, `adapters/zen` | `v0.2.3` |

The adapters and `pkg/ext-go` get patch versions: they only require the new path. `pkg/ext-go/wasm`
gets a minor version because its `Options` type is an alias of a type in the moved module, so the type
changes identity with the module path. The round tags no other module: `pkg/ext-go/engine` and `pkg/ext-go/cgoengine` changed only a test line and
a README since their last tags, and no module needs them. While the round was being tagged, `go.work` carried
version-pinned `replace` lines for `adapters/chromium`, `adapters/firefox` and `pkg/ext-go/wasm`, which other
workspace modules required at versions that had no tag yet; a commit after the last layer removed them.

The packages moved with it, and their import paths changed:

| Before (in `res/web`) | After (in `res/web/host`) |
| --- | --- |
| the root package, `package web`, imported by ctx as `browser` | `manage/cookie`, `package cookie` |
| `contract` | `contract` |
| `guest`, `sqlite`, `discovery` | `manage/guest`, `manage/sqlite`, `manage/discovery` |
| `policy` | `manage/policy` at that migration, then browser adapter-owned reads with an optional Chromium-family Go helper in `adapters/chromium/engine/policy` |
| `extension`, `userscript`, `bookmarklet` | `artifact/extension`, `artifact/userscript`, `artifact/bookmarklet` |
| `bundle`, `wasm` | `engine/bundle`, `engine/wasm` |

`contract` imports nothing else in the module, so `ProgressPrefix`, `MaxProgressLineBytes`,
`ProgressLine` and `ParseProgress` moved from `contract` to `artifact/extension`, next to the
`InstallResult` they encode. The fixtures in `tests/fixtures/web` are outside the `host` module zip, so
its Go tests find them by walking up and skip when the repository is absent.

## `pkg/plugin-go` became `pkg/ext-go`

The Go plugin library is `pkg/ext-go`, to match the other language packages (`pkg/ext-rust`, `ext-zig`,
`ext-ts`, `ext-python`, `ext-ios`, `ext-android`). A module in a subdirectory carries the directory in its
path, so seven modules changed path, as `cengine` and `contract` did before them: `pkg/ext-go` (the
umbrella), `pkg/ext-go/engine`, `cgoengine`, `c2goengine` (and its `tools` module), `hashicorp` and `wasm`.
Each is a new module, not a new version:

- The tags under `pkg/plugin-go/...` are immutable and stay resolvable for anything that requires the old
  paths; they are the last versions of those paths. Nothing is tagged under the new paths until a release
  round cuts them, on a tree whose `go.mod` files declare them.
- `v0.8.0` is the last version of the old ways (`pkg/plugin-go/contract`, `cengine` and the umbrella). The
  round prepared under the old layout was cut under the new paths as `v0.9.0`: `pkg/ext-go` v0.9.0,
  `engine`/`cgoengine`/`c2goengine` v0.1.0, `hashicorp` v0.3.1, `wasm` v0.3.0, `res/web` v0.6.0,
  `res/system` v0.2.0, the five new system adapters v0.1.0, `chromium` v0.4.1, `firefox` v0.3.1 and the
  remaining adapters as patch releases. `scripts/release-pins.sh` recomputed every sum, and
  `release-rehearse.sh`, `release-treehash.sh` and `release-standalone.sh` checked them.
- Every import path, `require`, `replace`, `go.work` entry, script, workflow and document that named
  `pkg/plugin-go` now names `pkg/ext-go`. The history in the sections below keeps the old names, because
  those are the paths the tags carry.
- The `go.sum` records of the renamed modules still hold the hashes of the old paths. A module zip's hash
  covers its path, so they are wrong for the new ones; `scripts/release-pins.sh` recomputes them for the
  round's versions file and `scripts/release-rehearse.sh` fails on any that is not right, so none can be
  tagged by mistake.

## `pkg/plugin-go/cengine` became `pkg/plugin-go/cgoengine`

The Go binding of the C engine was renamed because it is now one of three engines (the pure-Go
`contract`, now `engine` (next section), the C engine through cgo, and the C engine translated to Go by ccgo, `c2goengine`; see
[the engine selection ADR](adr-engine-selection.md)) and `cengine` did not say which. A module path
and its tags are a pair, so this is a new module, not a new version:

- The tags of `pkg/plugin-go/cengine` (`v0.2.0` to `v0.8.0`) are immutable, stay resolvable for
  anything that requires `github.com/webong/ext/pkg/plugin-go/cengine`, and `v0.8.0` is the last tag
  that path will ever have. Never move or delete them, and cut no further `cengine` tags. There is no
  forwarding module and no alias package. The v0.8.0 round was cut on the tree whose module was still
  `cengine`; the rename landed after it.
- `pkg/plugin-go/cgoengine/v0.1.0` is the first tag of the new path, cut on a tree whose `go.mod`
  declares `github.com/webong/ext/pkg/plugin-go/cgoengine`.
- A module that requires `cgoengine` cannot resolve it from the proxy until that tag is pushed. The
  `go.mod` files in the tree already require `cgoengine v0.1.0` (the umbrella and the 24 adapters, with
  no `go.sum` lines for it yet), so they build in the workspace and are skipped by the standalone check
  until the tag exists. The published releases of those modules still require `cengine` and remain
  valid; their next release requires `cgoengine`.
- The Go package was renamed with the directory, from `goengine` to `cgoengine`, so importers no longer
  need an alias. The build tags `ext_cengine` and `ext_cengine_shared`, the `EXT_CENGINE_*` variables
  and the `scripts/plugin-cengine*.sh` scripts name the C engine, not the module, and did not change.

The history below keeps the names of its time: a release row that says `cengine` means the module now
called `cgoengine`.

## `pkg/plugin-go/contract` became `pkg/plugin-go/engine`

The pure-Go module is the oracle the other two engines are held against, and the third engine beside
`cgoengine` and `c2goengine`, so it is called `engine`. The package that chooses between the three is
`core` (`pkg/plugin-go/core`, in the umbrella). Again a new module, not a new version:

- The tags of `pkg/plugin-go/contract` (`v0.2.0` to `v0.8.0`) are immutable and `v0.8.0` is the last tag
  that path will ever have. They are not deleted, and the path is not reused for anything else. Deleting
  a tag from GitHub would not remove the version: `proxy.golang.org` keeps what it has served and the
  checksum database `sum.golang.org` keeps its hash for good, so `go get` of the old path would still
  resolve it. That is why the selection package is `core` and not `contract`; it is the repository's rule
  that a published path is not reused by a different module (Go itself does not forbid it). A final
  `// Deprecated: use github.com/webong/ext/pkg/plugin-go/engine.` commit on the last tag, as for
  `pkg/plugin-cshared`, retires the path.
- `pkg/plugin-go/engine/v0.1.0` is the first tag of the new path, cut on a tree whose `go.mod` declares
  `github.com/webong/ext/pkg/plugin-go/engine`. Until it exists every module that requires it (the
  umbrella, `cgoengine`, `c2goengine`, `wasm`, `hashicorp`, the adapters and the products) is skipped by
  the standalone check, and the products resolve it in the workspace through their `replace`.
- The Go package was renamed with the directory (`contract` to `engine`). Importers named it `plugin`
  and are unchanged apart from the path. The contract itself, the data model (`ContractRef`, the
  `contract` field of the wire format, the `ext.*` contracts), keeps its name: only the module moved.
- The subpackages moved with it: `engine/host`, `engine/guest`, `engine/transport`, `engine/validate`,
  `engine/endpoint`, `engine/package` and `engine/plugintest` (with `enginetest`). Everything below this
  point in the document that says `contract` for the module means the module now called `engine`.

## Releases since the baseline

| Release | Modules | Why |
| --- | --- | --- |
| `v0.2.0` | `pkg/plugin`, `pkg/plugin-wasm` | additive: the adapter package, the reactor host, components and `Inspect` |
| `v0.1.0` (first tag) | `res/web`, `adapters/wasm`, `adapters/evm` | new modules; `res/web` was the renamed `res/browser` |
| `v0.1.1` | `res/web` | console output from a page is delivered in order, and an exit no longer overtakes it |
| `v0.1.1` | `pkg/plugin-hashicorp` | only its `go` line: it now declares `go 1.26.0`, which its dependencies already required |
| `v0.1.1` | `adapters/chromium`, `adapters/firefox`, `adapters/safari` and the other 15 browser adapters | they now require `res/web` instead of `res/browser` |

Modules that did not change in that release kept `v0.1.0`: `pkg/graph`,
`pkg/plugin-go`, `pkg/plugin-cshared`, the former `res/credential` module, and the `credman`, `git`, `keychain` and
`secret_service` adapters. Every tagged module requires the new versions of the modules it
uses. The first `res/web/v0.1.0` tag was local only, so it was re-cut at the release commit.

It was verified the way consumers meet it: from a scratch module outside the repository, with
no workspace and no `replace`, the new tags resolved from GitHub, the libraries imported, the
`wasm`, `evm` and `firefox` adapter programs built, and the old `res/browser` path appeared
nowhere in the resolved graph.

## The mislabeled `pkg/plugin-hashicorp` v0.1.0

`pkg/plugin-hashicorp/v0.1.0` was published declaring `go 1.23.0` while requiring those
dependencies, so it is mislabeled: a consumer on an older Go gets an error naming 1.26. Published
tags are immutable, so the correct floor ships in `pkg/plugin-hashicorp/v0.1.1`. Resolved from GitHub
in a clean module, v0.1.0 reports `go 1.23.0` and v0.1.1 reports `go 1.26.0`. Consumers on an
older Go should require v0.1.1 or newer, and the v0.1.0 tag stays as published.

## The plugin library, 0.2 to 0.13

The module was called `contract` until v0.8.0 because it is the contract plus tooling that needs
nothing beyond the standard library, not a runtime; it became `engine` once it was the oracle
among three engines (see above), and `core` is the package that chooses between them. `pkg/ext-go/wasm` and `hashicorp`
never depend on `cgoengine`, in code, tests or `go.mod`, so a wazero or gRPC user needs
no C toolchain; `src/ctx/internal/arch` enforces this.

### The translated engine

`c2goengine` is the same C as `cgoengine`, run as Go. Its translation of `lib/plugin`'s portable core is
generated, one file per platform (`internal/ccgo/generated_<goos>_<goarch>.go`), by the tools module
in its `tools` directory, which pins ccgo and runs only on the platform it writes for. It is not
committed, so neither the module nor a published version of it carries the translation: the ext-plugin
release publishes it, with its binding, as the c2go driver's archive for each platform, and a project
fetches it. The `c2goengine` workflow translates and tests each platform on every change. Tags follow the usual rule: `pkg/ext-go/c2goengine/vX.Y.Z`,
with an `engine` release that holds the `plugintest/enginetest` checks it runs below it (`engine` v0.1.0; `contract` v0.8.0 has the service checks only, and the instance, session and process checks came after).

### The C sources

This is how `cgoengine` was built until the [library opener](adr-library-opener.md): ext-go now carries no C,
and `cgoengine` compiles against the headers and library a project fetches from an `ext-plugin` release.

A published module contains only its own directory, so `cgoengine` carries the sources
it compiles as `_csrc`, a copy of `lib/plugin` generated by `scripts/cgoengine-sync.sh`.
`TestCSourcesMatchCanonical` fails when the two differ. `lib/plugin` stays canonical
for the iOS, Android, Rust and Zig bindings. The cgo preamble includes the headers
from `_csrc` and links the engine library, which is built from `_csrc` with CMake
(the default build tag set uses no C at all).

### Migration

| Old import path (module) | New import path (module) |
| --- | --- |
| `pkg/plugin` and its subpackages, including `store` and `host` (`pkg/plugin`, up to v0.6.0) | `pkg/plugin-go/contract` and `.../contract/<subpackage>` (`pkg/plugin-go/contract`); the packages that run plugins on a machine are grouped under `contract/host` (`store` becomes `contract/host/store`, `process` becomes `contract/host/process`, `adapter` becomes `contract/host/adapter`, `interop` becomes `contract/host/interop`, `nativego` becomes `contract/host/nativego`; what a plugin implementation uses is grouped under `contract/guest`: `author` becomes `contract/guest/author`, `capability` becomes `contract/guest/capability`, `instance` becomes `contract/guest/instance`, `stream` becomes `contract/guest/stream`; the transports and validators are grouped too: `jsonline` becomes `contract/transport/jsonline`, `inprocess` becomes `contract/transport/inprocess`, `bridge` becomes `contract/transport/bridge`, `schema` becomes `contract/validate/schema`, `jsonschema` becomes `contract/validate/jsonschema`); an application that wants the engine-routed behavior swaps `contract/host` and `contract/host/store` for `cengine/host` and `cengine/host/store`, which have an identical API |
| `pkg/plugin-go` root, the engine API (`pkg/plugin-go`, up to v0.1.1) | `pkg/plugin-go/cengine` (`pkg/plugin-go/cengine`) |
| `pkg/plugin-go/cshared`, `.../cshared/abi`, `.../cshared/guest` | `pkg/plugin-go/cengine/cshared`, `.../abi`, `.../guest` (`pkg/plugin-go/cengine`) |
| `pkg/plugin-cshared` (up to v0.1.0) | `pkg/plugin-go/cengine/cshared` (`pkg/plugin-go/cengine`) |
| `pkg/plugin-wasm` (up to v0.2.1), later `pkg/plugin-go/wasm` | `pkg/ext-go/wasm` (`pkg/ext-go/wasm`); its reusable mechanics are `pkg/ext-go/wasm/runtime` and its contract is `pkg/ext-go/core/wasm` |
| `pkg/plugin-hashicorp` (up to v0.1.1) | `pkg/plugin-go/hashicorp` (`pkg/plugin-go/hashicorp`) |
| `pkg/plugin-hashicorp/cmd/ext-plugin-bridge` | `pkg/plugin-go/cmd/ext-plugin-bridge` (`pkg/plugin-go`) |
| `pkg/plugin-go/contract` and `.../contract/<subpackage>` (`pkg/plugin-go/contract`, up to v0.8.0) | `pkg/ext-go/engine` and `.../engine/<subpackage>` (`pkg/ext-go/engine`, from v0.1.0); the subpackage paths below `contract` are unchanged below `engine` (`contract/host/store` becomes `engine/host/store`, `contract/package` becomes `engine/package`, and so on) |
| `pkg/plugin-go/cengine`, later `pkg/plugin-go/cgoengine`, and their subpackages (up to v0.8.0) | `pkg/ext-go/cgoengine` and `.../cgoengine/<subpackage>` (`pkg/ext-go/cgoengine`, from v0.1.0) |
| `pkg/plugin-go/c2goengine` | `pkg/ext-go/c2goengine` (`pkg/ext-go/c2goengine`, from v0.1.0) |
| `pkg/plugin-go/hashicorp` | `pkg/ext-go/hashicorp` (`pkg/ext-go/hashicorp`) |
| `pkg/plugin-go` umbrella and its packages, such as `core` and `cmd/ext-plugin-bridge` (up to v0.8.0) | `pkg/ext-go` and the same packages (`pkg/ext-go`, from v0.9.0) |
| `pkg/ext-go/core` (the engine selection package of the umbrella, up to v0.12.0) | removed: Go reaches lib/plugin through its description (`cengine/library.Describe`, `ext bundle bind`); the switcher's names (`Name`, `Choose`, `FromEnvironment`, `EXT_ENGINE`) are `pkg/ext-go/core/driver`'s |
| `pkg/ext-go/cguest` and `pkg/ext-go/cguest/guest` (former standalone module) | `pkg/ext-go/cengine/cguest/backend` and `pkg/ext-go/cengine/cguest/guest`, both in `pkg/ext-go/cengine`. Update imports and remove the old module requirement. The existing raw loader at `pkg/ext-go/cengine/cguest` keeps its API. |
| `pkg/ext-go/runtime/library`, `pkg/ext-go/runtime/cshared` (module `pkg/ext-go/runtime`, never tagged) | `pkg/ext-go/cengine/library` (module `pkg/ext-go/cengine`) `pkg/ext-go/cengine/cguest` and `.../abi` (the raw loader, same module), and `pkg/ext-go/cengine/cguest/backend` and `pkg/ext-go/cengine/cguest/guest` (the plugin backend and Go guest export, both in module `pkg/ext-go/cengine`). The module has no root package, so the import path `pkg/ext-go/core`, which the umbrella published up to v0.12.0, belongs to no other module: a program that still requires an old umbrella and the new `core` module builds without an ambiguous import |
| `pkg/graph` (v0.1.0) | the generic store, first `res/system/graph` in module `res/system` (v0.1.0 to v0.2.1), then `res/graph/store` in module `res/graph` (v0.2.0 to v0.3.0), now `pkg/ext-go/engine/ledger` (see below) |
| `res/graph` (v0.1.0, published for a short time) | `res/system` (module `res/system`): the discovery package that lived in `res/graph/system` (declared name `systemgraph`) became the module root, package `system`; the store, `res/graph`'s own package, became `res/system/graph`, and `res/graph/supervisor` became `res/system/supervisor`. Both have since moved back under `res/graph` (next rows) |
| `res/system/graph`, `res/system/supervisor` and the recorder in the root package of `res/system` (`Graph`, `Open`, `New`, `Scan*`, `Observe*`, `ResolveInventory`, `ReadHost`, `ResolveHost`, `PrepareHost`) (`res/system`, up to v0.2.1) | `res/graph/store`, `res/graph/supervisor` and the root package `res/graph` (module `res/graph`, from v0.2.0) |
| `res/graph/store` (package `store`), `res/graph/store/storetest`, `res/graph/supervisor` (module `res/graph`, v0.2.0 to v0.3.0) | `pkg/ext-go/engine/ledger` (package `ledger`), `pkg/ext-go/engine/ledger/ledgertest` (package `ledgertest`), `pkg/ext-go/engine/ledger/supervisor`, in module `pkg/ext-go/engine`: the pure-Go fallback of `lib/ledger`, standard library only |
| the root package `res/graph` (package `graph`) and `res/graph/store/sqlite` (module `res/graph`, v0.2.0 to v0.3.0) | `pkg/ext-go/engine/ledger/recorder` (package `recorder`) and `.../recorder/sqlite`, the module `pkg/ext-go/engine/ledger/recorder` (from v0.1.0), which requires `pkg/ext-go/engine` and `res/system`. Historical layout: the Go recorder and SQLite store have since been removed; use `cengine/ledger` |
| the collectors in the root package of `res/system` (`DiscoverShells`, `DiscoverFilesystems`, `DiscoverWebviews`, `DiscoverResources`, `DiscoverProcesses`, `InspectProcess`, `DiscoverSurfaces`, `DiscoverDesktop`, `DiscoverAccessibility`, `DiscoverPermissions`, window capture and input, `DesktopDriver`) | historically `res/system/service/host`, `.../service/process`, `.../capture/surface` (`res/system`, from v0.3.0); host, process and surface observation now execute in `lib/ledger` through `pkg/ext-go/cengine/ledger`, while `capture/surface` retains portable contracts and native action APIs |
| `res/system/audio`, `res/system/clipboard`, `res/system/share`, `res/system/media` | `res/system/capture/audio`, `.../clipboard`, `.../share`, `.../media` (`res/system`, from v0.3.0) |
| `res/system/network`, `res/system/program`, `res/system/credential/...`, `res/system/service` | `res/system/service/network`, `.../program`, `.../credential/...`, `.../user` (`res/system`, from v0.3.0) |
| `res/system/volume` | historically `res/system/device/volume` for private directories; that Go implementation is removed and `pkg/ext-go/cengine/ledger` binds ledger's native volume operations. Snapshot archives remain `res/system/device/image` (`res/system`, from v0.3.0) |

`res/graph` is the one path of this repository that is reused by a different module. Its tags v0.1.0
and v0.1.1 (v0.1.1 carries `// Deprecated: use github.com/webong/ext/res/system.`) belong to a module that was
renamed to `res/system` before anyone used it, which is why the rule that a published path is not reused
protects no consumer here. The new module starts at v0.2.0, above the old tags, and its `go.mod` carries no
`Deprecated` line (Go reads deprecation from the latest version). The same happened to `pkg/plugin-go`, whose
v0.2.0 is the umbrella. `res/graph` v0.2.0 and `res/system` v0.3.0 (the regrouped packages; breaking import
paths) are not tagged yet; until they are, `go.work` resolves those two versions to the workspace copies.
`res/graph` requires `res/system` and `res/system` never requires `res/graph`, so the layers are `res/system`
first, then `res/graph`, and `release-layers.sh` stops on a cycle.

Subpackages of the old `pkg/plugin-go` and `pkg/plugin` that move under `contract`:
`package` (the old `packagekit`: its import path is `contract/package`, and because `package` is a Go
keyword the declared package name stays `packagekit`) and `plugintest` at the top, with the transports grouped under `contract/transport`
(`transport/jsonline`, `transport/inprocess`, `transport/bridge`), the validators under
`contract/validate` (`validate/schema`, `validate/jsonschema`), the host-side ones grouped under `contract/host` (`host` itself and `host/adapter`, `host/interop`,
`host/nativego`, `host/process`, `host/store`) and the guest-side ones under `contract/guest`
(`guest/author`, `guest/capability`, `guest/instance`, `guest/stream`). `cgoengine`
holds `packages` (engine-only) and engine-routed variants of `host` and `host/store` whose exported API is
identical to `contract`'s; `src/ctx/internal/arch` enforces that, and
`TestContractStoreMatchesEngineStore` compares their behavior.

Import paths that existed in published `pkg/plugin-go` v0.1.x are `pkg/plugin-go`
(the root package) and `pkg/plugin-go/cshared/guest`. The new umbrella reuses the
root path `pkg/plugin-go` for a different package (`plugingo`), which is why every new
version starts at v0.2.0, above v0.1.1. No other path is shared between modules.

### Versions and tags

The release went out in two rounds because of one mistake, recorded here so it is not repeated, and
later rounds followed for new content.

| Round | Tags |
| --- | --- |
| First (`v0.2.0`) | `res/graph` v0.1.0, `pkg/plugin-go/contract`, `.../cengine`, `.../wasm`, `.../hashicorp` and `pkg/plugin-go` at v0.2.0, and the adapters as patch bumps (`adapters/chromium` v0.3.1, `adapters/firefox` v0.2.1, and so on) |
| Corrective (`v0.2.1`) | `res/system` v0.1.0 (the module was renamed from `res/graph` before anyone used it); `pkg/plugin-go/contract`, `.../cengine`, `.../wasm`, `.../hashicorp` and `pkg/plugin-go` at v0.2.1; and the adapters again (`adapters/chromium` v0.3.2, `adapters/firefox` v0.2.2, `adapters/safari` v0.1.4, the rest as listed by `git tag`) |
| Bounds and listing (`v0.3.0`) | `pkg/plugin-go/contract`, `pkg/plugin-go/cengine` and `pkg/plugin-go` at v0.3.0, and nothing else |
| Manifest names (`v0.4.0`) | `pkg/plugin-go/contract`, `pkg/plugin-go/cengine` and `pkg/plugin-go` at v0.4.0, and the 24 adapter modules at their next minor version: `adapters/chromium` v0.4.0; `adapters/firefox`, `adapters/chrome` and `adapters/edge` v0.3.0; and `adapters/safari`, `adapters/credman`, `adapters/keychain`, `adapters/secret_service`, `adapters/git`, `adapters/evm`, `adapters/wasm` and the Chromium- and Firefox-family adapters v0.2.0 |
| Reverse calls, progress and endpoints (`v0.5.0`) | `pkg/plugin-go/contract`, `pkg/plugin-go/cengine` and `pkg/plugin-go` at v0.5.0; `res/system` v0.1.1 and `res/web` v0.5.1 as patch releases; no adapter, `wasm` or `hashicorp` |
| Dependency security (`v0.5.1`) | `pkg/plugin-go/hashicorp` v0.3.0 and `pkg/plugin-go` v0.5.1; no other module |
| API additions (`v0.6.0`) | `pkg/plugin-go/contract`, `pkg/plugin-go/cengine` and `pkg/plugin-go` at v0.6.0; no other module |
| Engine parity (`v0.7.0`) | `pkg/plugin-go/contract`, `pkg/plugin-go/cengine` and `pkg/plugin-go` at v0.7.0; no other module |
| Engine test harness (`v0.8.0`) | `pkg/plugin-go/contract`, `pkg/plugin-go/cengine` and `pkg/plugin-go` at v0.8.0; no other module |
| Three engines (`v0.9.0`), cut under the new paths after the `pkg/ext-go` rename | `pkg/ext-go` v0.9.0; `pkg/ext-go/engine`, `pkg/ext-go/cgoengine` and `pkg/ext-go/c2goengine` v0.1.0 (new modules); `hashicorp` v0.3.1, `wasm` v0.3.0, `res/web` v0.6.0 and `res/system` v0.2.0; `adapters/systemd`, `adapters/pulseaudio`, `adapters/alsa`, `adapters/x11` and `adapters/wayland` v0.1.0 (new modules); `adapters/chromium` v0.4.1, `adapters/firefox` v0.3.1 and the other adapters as patch releases |
| Contracts in engine (`v0.13.0`) | `pkg/ext-go/core` and `pkg/ext-go/cengine` v0.1.0 (their first tags); `pkg/ext-go/engine`, `cgoengine` and `c2goengine` v0.5.0, which now hold the plugin and ledger contracts that moved out of `core`; `wasm` v0.6.0, `hashicorp` v0.4.0 and `yaegi` v0.2.0, which require that `engine`; and the umbrella `pkg/ext-go` v0.13.0. The products (`src/ctx`, `src/ctn`, `src/cto`) and `src/cto/sandbox` stay untagged |

`v0.3.0` is a minor version because `Store.ListUnverified` and `Layered.ListUnverified` are new API in
both `contract/host/store` and `cengine/host/store`. It also bounds the cost of validating and resolving
untrusted manifests in the C engine and in `contract/package`: a 4 MB manifest that took minutes (4096
artifacts) now takes a tenth of a second, and a directory digest stops at 250,000 files or 64 MiB of path
text. Only the modules whose own files changed are tagged: `contract` and `cengine` (which also carries the
engine's C sources in `_csrc`), plus the umbrella, whose `go.mod` now requires both at v0.3.0 so a consumer
of the umbrella takes the fixed engine and the new API. `wasm`, `hashicorp`, `res/system` and the adapters
have the same bytes as before and are not retagged. They still require `contract` v0.2.1, which is
fine: a build that also requires v0.3.0 (the umbrella does) resolves to it. A consumer that wants the
bounds in an adapter's binary requires `contract` v0.3.0 itself. A manifest whose tree overlaps another
artifact is rejected as before, but the error may name a different one of the overlapping artifacts.

`v0.4.0` renames the package manifest file from `package.json` to `plugin.json`
(`store.ManifestName`, in `contract/host/store` and `cengine/host/store`). It is a **behavioural break at the
same Go API**, which is why it is a new minor version of the three modules (a 0.x break) rather than a patch;
the exported names and signatures do not change. A package directory is read only through `plugin.json`:
a directory whose manifest is still named `package.json` is not read (it is reported as not found, with no
fallback and no dual support), so installed packages and package sources have to be regenerated or have their
manifest renamed. A `package.json` is now an ordinary file: a package can ship one as a declared artifact beside
`plugin.json`, a tree artifact can hold its own, and an unlisted top-level one is rejected like any unlisted file.
`plugin.json` is reserved as an artifact path in any case. A `plugin.json` is told apart from other files of that
name by its `apiVersion` (`ext.io/v1`). The reason is that npm and Node tooling own the name `package.json`,
and a package that carries a Node tree could not coexist with an ext manifest in the same directory.
`pkg/ext-python` is consumed from the repository, not published: its examples and docs now say `plugin.json`
(`serve_stdio` accepts a manifest, a bare descriptor file or a dict, by structure, so only the example strings
changed). `v0.3.0` stays published and still reads `package.json`; it has `ListUnverified` and the validation
bounds, and anything that adopted it only has to move to `v0.4.0` to rename its manifests. No adapter or other
module read the manifest by file name, so none of them changes or is retagged.

`v0.5.0` adds three features to the Go plugin contract, described in
[the decision record](adr-plugin-reverse-progress-endpoints.md): calls from a guest back into its host
(`Manifest.WithReverse`), bounded progress and log frames streamed from a call, and a standard declared
loopback data endpoint (`contract/endpoint`), plus `Session.Done`. It is a new minor version of
`contract`, `cengine` and the umbrella because the exported API grows and the descriptor gains optional
`reverse` and `progress` declarations: **a plugin that declares either needs a v0.5 host**, while a plugin
that declares neither runs on any host, and the wire version stays `ext.io.pc/v1`. The C engine does not
implement them and **fails closed**: its descriptor parser rejects a package that declares them, and the
C build of `cengine` refuses a host that enables reverse calls, instead of ignoring either
([the parity note](plugin-engine-parity.md)). `res/system` v0.1.1 carries the supervisor
fix that makes `Instance` never report a state the graph has not recorded, and the library examples
moved into it; `res/web` v0.5.1 carries the examples and the `wasm/reactor.js` asset that moved into it.
Both are patch releases, since neither changes an exported name. `wasm`, `hashicorp` and the 24 adapters
have the same bytes as before and are not retagged: they still require `contract` v0.4.0, which is fine,
because a build that also requires v0.5.0 (the umbrella and the products do) resolves to it.

The `v0.8.0` round publishes what the engine tests were moved into. `contract` gains `plugintest/enginetest`, the
engine-agnostic differential checks that the C-backed `cengine` runs under the same names as the pure-Go core, and
`instance.Manager` now reports a disposal before `Close` returns, where it used to tell `Close` it was done first, so
a host could see `Close` return with a disposal unreported (a behavior change, hence a minor version). `cengine`
changes with its tests and the engine sources it carries, and the umbrella follows because it pins both. The round
exists because the `cengine` tests import `enginetest`, which `contract` v0.7.0 does not contain, so a standalone
`go mod tidy` of `cengine` failed on `main` from the commit that moved the checks until this release. `wasm`,
`hashicorp` (one test fixture), `res/*` and the adapters have the same bytes as before and are not retagged.

The `v0.9.0` round publishes the three engines under their final names. `engine` is the renamed `contract` and `cgoengine`
the renamed `cengine`, so both are new modules at v0.1.0 (`contract/v0.8.0` and `cengine/v0.8.0` stay the last tags of the
old paths, and a `// Deprecated:` commit on each retires them); `c2goengine` is new at v0.1.0. `engine` also carries the
instance, session, open, drain and process checks of `plugintest/enginetest` with the `Session`, `Instances`, `Lease` and
`Launch` types and `MaybeServeGuest` that an engine passes to run them; the v0.8.0 harness had the service checks only,
which is why the engines could not build against it. The umbrella gains the `core` package, which chooses between the three
engines, and pins all of them. `hashicorp`, `wasm` and the 24 adapters changed because their imports and requirements moved
to `engine` and `cgoengine` (behavior is the same, hence patch releases), and their go.sum records for the new modules have
to exist before the tags do. `res/*` are not retagged; `src/ctx`, `src/ctn` and `cmd/ext` are products built with the
workspace and resolve `engine` through their `replace`.

The `v0.7.0` round brings the C engine to the behavior of the pure-Go baseline: reverse calls, progress frames,
endpoint validation and extension backends now run on both (see [engine parity](plugin-engine-parity.md)). `contract`
gains the `plugintest` frames conformance suite, and a call refused while the host drains is now reported to observers
as `draining` rather than `failed`, a behavior change that takes a minor version. `cengine` carries the engine
sources it is built from (`_csrc`), so its bytes change with every engine fix. The C ABI is additive and
`EXT_PLUGIN_HOST_ABI_VERSION` stays 2. The umbrella follows because it pins both. `hashicorp` differs from its `v0.3.0` tag
only in a test fixture, and `wasm`, `res/*` and the adapters have the same bytes as before, so none is retagged. The
Zig guest SDK gains capability contracts in the same round; it is not a Go module and has no tag here.

The `v0.6.0` round adds API found by a consumer using reverse calls, progress and endpoints in real code, and fixes
one defect. `contract` gains `endpoint.Decode`, `Endpoint.Check` and `endpoint.Key`; `Grant.AuthorizationHeader` and
`Grant.DialTCP`; `SplitProgressText` and `ProgressLimitsFrom`; and a handler that returns a `RemoteError` the peer would
reject no longer ends the peer's connection (the error becomes `operation_failed`). `contract/host` and `cengine/host`
gain `Options.Env` and `Process.Done`, with an identical exported API. All of it is additive, so the modules take a
minor version, and the umbrella follows because it pins them. `hashicorp` differs from its `v0.3.0` tag only in a test
fixture and keeps that tag. The C engine still refuses reverse calls and progress; see
[engine parity](plugin-engine-parity.md).

The `v0.5.1` round is a dependency-security patch, plus one small API move. `hashicorp` v0.3.0 and
the umbrella v0.5.1 move `google.golang.org/grpc` from v1.83.1 to v1.83.2 and `golang.org/x/net` from v0.59.0 to
v0.60.0. `govulncheck` on `main` reported GO-2026-6443 (grpc) and GO-2026-6603, GO-2026-6611, GO-2026-6612 and
GO-2026-6617 (x/net) for the umbrella; the same scan of the prepared tree reports none of them for either module.
The standard-library findings it still lists depend on the Go toolchain, not on `go.mod`. `hashicorp` pinned the
older versions as well, so the umbrella alone could not fix it, which is why both modules are tagged. A pin is only a
minimum: a consumer of `hashicorp` v0.2.1 or the umbrella v0.5.0 takes the vulnerable versions unless it requires the
patched ones itself, and `go get google.golang.org/grpc@v1.83.2 golang.org/x/net@v0.60.0` fixes that without
waiting. `v0.5.0` and `v0.2.1` stay published.

`hashicorp` also gains `Serve(guest, protocol)`, which builds the go-plugin server configuration that the bridge
command and the example each built by hand. That is a new exported function, so `hashicorp` takes a minor
version (v0.3.0, not a patch). The umbrella's own exported API is unchanged, so it stays a patch, and it no longer
imports `go-plugin` or `go-hclog`: the umbrella coordinates modules and leaves each runtime to the module that
owns it. Its `go.mod` still lists both as indirect, which is the go command's record of the module graph, not an
import.

`pkg/plugin-go/contract` v0.2.0 is correct: it needs no sibling checksums, because it has no sibling
dependencies. Its v0.2.1 differs from it only by one doc comment in `session.go`, which named
`res/graph/supervisor` before the rename; a consumer that pins `contract` alone can stay on v0.2.0. The first
round's other tags resolve and build for every consumer, but their `go.sum` files record checksums for sibling versions that are wrong, so a
checkout of one cannot build inside its own directory with the workspace off. The cause is that the module
proxy adds the repository's root `LICENSE` to the zip of a module in a subdirectory, and the zips used to
compute those checksums did not. The `v0.2.1` line carries the correct checksums; prefer it.

Every `go.sum` carries the real checksums of the sibling versions it requires, computed before tagging, in
dependency order, so one commit carries every tag. [Releasing a round](module-versioning.md#releasing-a-round) says how.

### Adapters as packages

The adapter manifest `adapter.toml` is replaced by `plugin.json`, the ext package manifest
([the decision](adr-adapter-package.md)). It is a hard cut at the same Go API: `contract/host/adapter`
reads only `plugin.json`, so an adapter installed under the old format fails to load (the error says
that `adapter.toml` is no longer read) until it is reinstalled, and because the trust digest covers
the files of the adapter's directory, every adapter is trusted again after that reinstall. Archives
built before the change contain `adapter.toml` and a `ctx-package.json` and cannot be installed; the
new archive is the sealed package directory and has no second record. The adapter API stays `2.0`.

This ships in the same round as the package manifest rename above (`v0.4.0`), so `contract` carries
both and users face one `contract` version and one adapter trust break. The change is in the
`contract` module (the adapter package), and the manifest sits inside each of the 24 adapter Go
modules, so each of them changes bytes and takes a new minor version with recomputed pins, tagged in
the layers `scripts/release-layers.sh` prints. `ctx` and `ctn` must be released with them, because an
older host cannot read the new manifests. A host that fixtures adapters in its tests writes
`plugin.json` (`adapter.WriteKeyValueManifest` takes the old compact text) instead of `adapter.toml`.

Rounds are released as [Releasing a round](module-versioning.md#releasing-a-round) describes.

### Deprecating the old modules

Each old module gets one final tag whose `go.mod` carries a deprecation comment above
the `module` line, then no further tags:

| Old module | Final tag content | Points to |
| --- | --- | --- |
| `pkg/plugin` | `// Deprecated: use github.com/webong/ext/pkg/plugin-go/contract.` | `pkg/plugin-go/contract` |
| `pkg/plugin-cshared` | `// Deprecated: use github.com/webong/ext/pkg/plugin-go/cengine.` | `pkg/plugin-go/cengine` |
| `pkg/plugin-wasm` | `// Deprecated: use github.com/webong/ext/pkg/plugin-go/wasm.` | `pkg/plugin-go/wasm` |
| `pkg/plugin-hashicorp` | `// Deprecated: use github.com/webong/ext/pkg/plugin-go/hashicorp.` | `pkg/plugin-go/hashicorp` |
| `pkg/graph` | `// Deprecated: use github.com/webong/ext/res/system.` (v0.1.2; v0.1.1 named `res/graph`, which was then renamed) | `res/system` |
| `res/graph` | `// Deprecated: use github.com/webong/ext/res/system.` (v0.1.1) | `res/system` |
| `res/graph` (the graph module, v0.2.0 to v0.3.0) | `// Deprecated: use github.com/webong/ext/pkg/ext-go/engine/ledger.` (v0.3.1) | `pkg/ext-go/engine/ledger` and `pkg/ext-go/engine/ledger/recorder` |

The old `pkg/plugin-go` v0.1.x keeps resolving for existing consumers; its replacement
at the same path is the umbrella v0.2.0 and its engine API is `cengine`. Tell every
consumer before any tag is pushed, because they migrate by rewriting imports.

The former `pkg/ext-go/cmd/ext-plugin-bridge` executable is now
`ext bridge --config <path>`, implemented privately in `cmd/ext/internal/bridgecmd`.
Ext-go ships reusable libraries; `cmd/ext` owns the public executable.

### Shared contracts and native ledger binding

`engine/plugin` owns the shared plugin model and backend interfaces, and
`engine/plugin/interop` the route metadata. `engine/ledger` owns store records and
errors, with observation types in `engine/ledger/observation`, supervisor
records in `engine/ledger/supervisor` and store conformance in
`engine/ledger/ledgertest`. Native bindings reuse these shared records.
They were briefly in `core` (`engine/plugin`, `engine/plugin/interop` and
`engine/ledger/...`), which now holds only `driver`, `wasm` and `dirlock`; consumers
rewrite those imports to the `engine` paths and the `engine` module no longer
requires `core`.
Native `Bind`, `Library`, `NativeStore`, `NativeWatch` and `Graph` now live in
`cengine/ledger`; `OpenNative` and its supervisor binding live in
`cengine/ledger/supervisor`. Native consumers must update those imports.
The allowed layering is `core -> engine -> cengine`, with no dependency back
from engine to cengine. Published paths are not reassigned to another module.

The Go recorder implementation and `engine/ledger/recorder/sqlite` have been removed.
The former recorder wrapper module has also been removed. Callers use
`cengine/ledger.NewGraph` directly with an explicitly opened native store. The old SQLite importer is removed; existing databases are left untouched.
The native SQLite backend and its frozen SQL fixtures were removed from `lib/ledger`
on 2026-12-21.

The ledger retirement also removes `NewMemory`, `NewMemoryWithOptions`, the Go
supervisor lifecycle API, and Go graph preparation/traversal/canonicalization
helpers. The `engine/ledger` record, supervisor and test-helper aliases are also
removed; use `engine/ledger` and its subpackages directly. Open C's memory backend through
`cengine/ledger.Library.OpenStore`, use its supervisor binding, and obtain
transaction canonical JSON and fingerprints through `Library.CanonicalTransaction`.
Attribute validation also runs in C through `Library.ValidateAttributes`; callers
must load a library that describes that operation.

### Native Go host migration

`engine/plugin/host` moves to `cengine/plugin/host`. The default
`cgoengine/plugin` host now opens the C library through purego; a missing
library is an error, including in no-cgo builds. Session admission and registry
routing execute in C. Go guests do not load a native library.

`bridge.Open` is removed: open a C session and pass it to `bridge.New`.
`yaegi.OpenPackage` becomes `yaegi.PackageOptions`, which prepares verified
source loading for a caller-selected host. The inference bridge's `Open`
uses the native host too. Consumers must provision the native library and
update these helpers before adopting the new module versions.

### Compatibility cleanup

The unused `engine/ledger` packages and `engine/plugin/host/interop` forwarding
package are removed. Import shared records and routes from `engine/ledger` and
`engine/plugin/interop` directly. Module roots and release tags are unchanged.

Ext now uses only its current home and package layout: old CTX home directories,
`EXT_INFERENCE_PACKAGE_ROOT`, legacy package/trust files and `graph.db` are not
imported. Existing files are left untouched. Reinstall reviewed packages and
approve their digests explicitly in the current store.

The default `cgoengine/plugin` package store, digest and trust operations execute
in C through the shared-library interface. Linked cgo uses the same C engine.
The Go reference store adapter exists only in conformance tests.

### Pledge (2026-12-15)

`lib/plugin` is `lib/pledge`, so that *plugin* can be the one word for what runs on Ext, with
pledge, ledger and agenda as the three libraries under it. The C names are `ext_pledge_*` and
`EXT_PLEDGE_*` (they were `ext_plugin_*` and `EXT_PLUGIN_*`), the libraries are `libext_pledge_host`
and `libext_pledge_guest`, the CMake package is `ext_pledge`, the environment variable is
`EXT_PLEDGE_LIBRARY`, the release is `ext-pledge-vX.Y.Z` (the `ext-plugin-v*` tags stay where they
are), the CI area is `engine/pledge`, and the Go bindings are `cengine/pledge`, `cgoengine/pledge`
and `c2goengine/pledge`, whose package clause is `pledge` too: code that imported one without an
alias now names it `pledge`. `engine/plugin`, the plugin data model, keeps its name. There are no
aliases for the old names.

### No adapter manager in ext-go (2026-12-15)

`pkg/ext-go/engine/plugin/host/adapter` is gone. It was a Go copy of what `lib/pledge` does (the
installed store, digests, trust, sealing, packaging, downloads) wrapped around ctx's `ctx.adapter/v1`
model. The engine now also owns invoking an adapter: `package_run` runs one operation once from a
private copy of the reviewed package, and `adapter_invocation` lays out the program, arguments and
environment for a host that streams the adapter itself. Go reaches both through `cgoengine/pledge`
(`RunPackage`, `PrepareAdapter`). The ctx model moved, as private code, to `src/ctx/internal/adapter`,
and CTN reads the little it needs in `src/ctn/internal/adapter`. Packing, indexing, installing from
a source and Go builds of adapters are `ext package`'s.

### Language namespaces drop github/webong; the guest side is `guest` (2026-12-15)

The Java packages and JNI symbols of `pkg/ext-android` (and the consumer examples) moved from
`io.github.webong.ext` to `io.ext`, with the source trees from `io/github/webong/ext` to `io/ext`. The
SDK namespaces now name ext alone, and the SDKs that split the two sides call them `guest` and `host`:
*plugin* is the word for both sides, so it no longer names the guest one.

| SDK | Guest, was | Guest, now | Host, now |
| --- | --- | --- | --- |
| Python | `ext_io.plugin` | `ext_io.guest` | `ext_io.host` |
| Lua | `ext_io.plugin` | `ext_io.guest` | `ext_io.host` |
| Ruby | `ExtIO::Plugin` (`ext_io/plugin`) | `EXT::IO::Guest` (`ext_io/guest`) | `EXT::IO::Host` |
| PHP | `ExtIO\Plugin` | `EXT\IO\Guest` | `EXT\IO\Host` |
| .NET | `ExtIO.Plugin` | `EXT.IO.Guest` | `EXT.IO.Host` |

The guest type keeps its name (`guest.Guest`, `EXT::IO::Guest::Guest`, `EXT\IO\Guest\Guest`,
`EXT.IO.Guest.Guest`). Java's `io.ext.plugin`, Rust's `ext_io::plugin` and the TypeScript `ext-io/plugin`
subpaths hold both sides and keep the word. Package names are unchanged: the Composer package
`webong/ext-io`, the gems `ext-io` and `ext-io-host`, the rocks, the PyPI package `ext-io` and the NuGet
packages `ExtIO` and `ExtIO.Host`. Go module paths still start with `github.com/webong/ext`.

### Sealing is the engine's (2026-12-16)

Sealing a package had three copies: `ext package pack|build|test` and `pack --descriptor` in
`bin/cmd/src/author.cpp` (with its own canonical manifest writer for the default revision), ctx's
`Seal` for adapter templates, and an unused Go `engine/plugin/package/author`. `lib/pledge` now owns it
as `ext_pledge_package_seal` (library operation `package_seal`): target filtering, artifact digests,
the target recorded on every artifact, the revision rule and the canonical manifest, which it returns.
The C++ command copies the declared files and writes the result, and ctx keeps only its template
conventions (dropping the other platform's launcher, listing the unlisted files, marking directories
as trees) before calling `pledge.SealPackage`. `engine/plugin/package/author` is removed. Two of ctx's
results changed to match the one rule: an adapter's revision is the bare digest of its launcher (it was
`sha256:<digest>`), and a declarative adapter's is the digest of its canonical manifest (it was the
digest of its `program_roots` file); and every file of a sealed adapter now carries the target, not
only its launcher.

The fourth copy, `scripts/package-product.py`, wrote the products' `ext.json` in Python for the release
bundle, the source installers and the acceptance scripts. It is removed: `src/<product>/package.json` is
now a package template, and those scripts run `ext package seal <dir> --version <version>`, which seals
a template in a directory in place. For the one template to serve every target, `lib/pledge` takes a
template for its target before checking it (`ext_pledge_package_template`, library operation
`package_template`), so targets' artifacts may share a name or path, and a template that keeps no
entrypoint for the target is `UNSUPPORTED`. `ext package pack|build|test` check templates that way too
(they checked every target's artifacts together), and take `--version`.

### Products install and trust through the engine (2026-12-16)

ctx and ctn opened, installed and verified packages with the pure-Go `engine/plugin/host/store` and read
trust with the Go `engine/plugin/host/trust` file, beside the engine-routed `cgoengine/pledge/host/store`
and the engine's trust calls. They, the agenda examples and `tests/crosslang` now use the routed store, and
products read and record trust with `TrustStateOf`, `TrustRecord` and `TrustRevoke`. Two more sealing
copies went with it: the Go store's `SealExecutable` (now only on the routed store, sealed by
`package_seal`) and `src/ctn/inference.PackageExecutable`, which hashed and wrote its own manifest. CTN's
bridges (`inference`, `model`, `perception`, `realtime`) no longer export `PackageExecutable` or
`ExecutablePackage`, since a bridge links no C: each gives its `Descriptor` and `Protocol`, and ctn's
`package` commands seal through the routed store. The architecture rule now asks the routed packages to
cover their references rather than match them. The pure-Go store and trust file remain as references for
the backends that must not link the engine (`yaegi` and `cengine/pledge/host`). `cengine/pledge/host` was
later removed: it had no importers outside its own tests, and `cgoengine/pledge/host` is the one host.

### core keeps only the WebAssembly contract (2026-12-16)

`core/driver` moved to `cengine/driver`, beside the drivers it chooses among (the import path changes;
the API does not). `core/dirlock` is removed: the package-writer lock is the engine's `package_writer`
object, the same `.package-write.lock` directory, which ctx and ctn now take through
`cengine/pledge.AcquirePackageWriter` (it fails with `ErrPackageWriterBusy`). `core` now holds only
`core/wasm`, and only the `wasm` module requires it.

### The ledger records move to cengine/ledger (2026-12-16)

`engine/ledger`, `engine/ledger/observation`, `engine/ledger/supervisor` and `engine/ledger/ledgertest`
moved into the `cengine` module: the records, errors and `Store` interface are now declared in
`cengine/ledger` itself (which had re-exported them as aliases, so code that used `cengine/ledger`
needs no change), and the others are `cengine/ledger/observation`, `cengine/ledger/supervisor` and
`cengine/ledger/ledgertest`. No guest or runtime backend used them, so `engine` no longer carries
them. Users of the old paths change the import; the names and types are the same.

### Host conventions move to cengine/pledge (2026-12-16)

`engine/plugin/host/home` moved to `cengine/pledge/home` unchanged. The trust state that hosts read
(`State`, `Untrusted`, `Trusted`, `Changed`) is now `cengine/pledge/trust`, and
`cgoengine/pledge.TrustStateOf` returns it; ctx and ctn take it from there. `engine/plugin/host/trust`
keeps the pure-Go trust file and its own `State` only for the pure-Go store, until that store is
removed. `engine/plugin/host/storelayout` stays in `engine` for now: the pure-Go store, and the routed
store's archive extraction that still calls into it, take a `storelayout.Layout`, and `engine` cannot
import `cengine`.

### The pure-Go store and trust file are removed (2026-12-16)

`engine/plugin/host/store` and `engine/plugin/host/trust` are gone. The package store in Go is
`cgoengine/pledge/host/store`, on the engine; it keeps `Download`, `NewDownloadClient`, `ExtractArchive` and
`SafeArchivePath` as Go (moved from the pure-Go store, with the archive fixture writer
`TestWriteArchiveFixtures`), since the engine leaves fetching to its caller. `engine/plugin/host/storelayout`
moved to `cengine/pledge/storelayout` unchanged. `yaegi.PackageOptions` takes the manifest and a
`yaegi.Package` (`Verify`, `ArtifactPath`), which the routed store's `Installed` satisfies, instead of the
pure-Go store's `Installed`. The tests that compared the C store with the pure-Go one were removed; the ones
that checked the engine alone (closed stores, refused arguments and roots, scoped trust, the store digest)
stay, written against the engine only. `engine/plugin/host/process` stays for now: it is still the
transport of many tests and of the guest checks in `plugintest`.

### The Go session becomes a test harness (2026-12-16)

`plugin.Open`, `plugin.Session` and the reverse session moved out of `engine/plugin` into the test
harness `engine/plugin/plugintest/refhost` (`refhost.Open`, `refhost.Session`), and the JSON-line process
launcher `engine/plugin/host/process` moved to `engine/plugin/plugintest/refhost/process`. `engine/plugin`
keeps the data model a session takes (`Options`, `State`, `ReverseOptions`) and has no host session: hosts
use `cgoengine/pledge` (`Open`, `OpenProcess`). Only tests, `plugintest`'s guest checks and the `go` engine
of `pkg/ext-go/bench` import the harness, which `src/ctx/internal/arch` enforces. The session checks in
`plugintest/enginetest` no longer run the Go session beside the engine under test: they hold it to the
outcomes in `enginetest/session-expectations.json`, recorded from the C engine (`EXT_UPDATE_FIXTURES=1`
records them again), and `TestRefhostMeetsTheRecordedSessionOutcomes` keeps the harness to the same
recording. They lost their `MatchGo` suffix (`SessionErrorCauses`, `OpenErrorCauses`, `DrainErrorCauses` and
the four observer checks); the instance checks, which compare with the Go guest SDK's manager, keep it.
CTN's bridge tests open the C session. Guest SDK and backend tests keep running on the harness without the
C library.

### Drivers register; bindings choose (2026-12-17)

A cgo or c2go driver of a library of `lib/` registers itself from its package's `init`
(`cengine/library.Register`), so a program has it exactly when it imports that package:
`cgoengine/pledge/linked` and `cgoengine/ledger` (cgo) and `c2goengine/ledger` (c2go). `library.Select`
binds a library's interface through the driver a program names or the best it holds, in the order cgo,
c2go, purego, and never another one; `cengine/pledge.Default` and the new `cengine/ledger.Default` ask
it with `EXT_ENGINE`, and `Select(name)` names one. purego's copy is found in one place,
`library.Shared` (`pledge.SharedLibrary`, `ledger.SharedLibrary`): the environment variable, a copy the
program carries, then `ext-lib` beside the executable. ctx (`graphapi`, `nativeprocess`,
`adaptersnapshot`) and cto (`processowner`) use the bindings' `Default` in place of their own copies of
that search; ctn keeps purego's copy because it hands the file to the packages it starts. The `go`
driver name is gone with the pure-Go host: `EXT_ENGINE=go` is an unknown driver.

### The host, store and package helpers move to cengine/pledge (2026-12-17)

`cgoengine/pledge/host` (with `host/store` and `host/commandscope`) and `cgoengine/pledge/packages` moved
to `cengine/pledge/host` and `cengine/pledge/packages`, unchanged in API. They run on the engine
`cengine/pledge.Default` binds, through whichever driver the program holds, instead of on
`cgoengine/pledge`. `cengine/pledge` gained the package store (`OpenPackageStore`,
`OpenLayeredPackageStore` and their records), `StoreDigest`, the trust calls, `EngineValue`,
`VerifyPackage`, `DirectoryDigest`, `ArtifactDigest`, `FileDigest`, `TreeDigest` and `SealPackage`;
`cgoengine/pledge`'s default build forwards its names to them. `host.Registry` makes the engine's
registry on first use. The package tests that ran only in the `ext_cengine` build
(`TestNamedDependencyFixtures`, `TestPackageDifferential`) now run on the interface.

### The direct cgo binding of the engine is removed (2026-12-17)

`cgoengine/pledge` built with the `ext_cengine` tag (and `ext_cengine_shared`) was a second,
hand-written Go binding that called lib/pledge's functions directly through cgo. It was removed with
its tests, its header (`ext_go_bridge.h`) and its fault guest. Go reaches the engine only through its
library interface: `cengine/pledge` over purego, cgo (`cgoengine/pledge/linked`, tag
`ext_pledge_cgo`, chosen by importing it) or c2go. `cgoengine/pledge` keeps its default API as a
forwarder (`Open`, `OpenProcess`, `GuestRegistry`, the store, digests, sealing, `RunPackage`,
`PrepareAdapter`, the data model), so importers keep building. The engine-only APIs (`New`,
`NewWithBackend`, `NewProcess`, `NewLaunch`, `Host`, `Policy`, `BackendOptions`, `Instances`,
`Streams`, `EngineCall`, `ValidateJSON`) are gone: no product used them, and the interface has no
guest, instance or stream object. The Go comparisons of the C guest dispatcher, instance manager and
stream service with the Go guest SDK went with them; lib/pledge's own tests still cover those.
The scripts that built with `ext_cengine` (`pledge-cengine.sh`, `pledge-test.sh`, `plugin-crosslang.sh`
and `ext-lua.sh` in their C mode) link the engine for the cgo driver instead, and the Go host of the
cross-language host check (`cgoengine/pledge/examples/host`) uses `cengine/pledge` over it. Running
crosslang over the interface found that a failing reverse handler was answered with the interface's
own default message, "the host's handler failed", where the engine and every other host say "host
service failed"; `lib/pledge/interface.json` now uses the engine's message.

### c2go is a driver of the engine's interface (2026-12-17)

The translation of lib/pledge now includes its library interface (`interface.c` and the objects it
serves: store, registry, trust, package run and seal, execution graph, command scopes, peers), on
64-bit Linux and macOS. `c2goengine/pledge/internal/ccgo.Driver` transports `ext_pledge_open`, `_call`
and `_close` through it and registers as the c2go driver when its package is imported (also when a
project fetches it with `ext bundle fetch -driver c2go`); `c2goengine/pledge.Bind` names it, and
`cengine/pledge` runs on it, held to `pledgetest` (`TestTranslatedDriver`). The hand-written c2go
sessions and instance manager (`Open`, `OpenProcess`, `Session`, `NewInstances`, `HostAvailable`,
`ProcessOptions`, `LaunchOptions`) are removed; `EngineCall` stays for the services, which is all the
Windows translation offers. The translation needed `strtok_r`, `mkdtemp`, `getpeereid` (refusing:
no peers), and on macOS `dirfd` and `fcntl` duplication, in its shims; the Go channel layer gained
`close_input` and the child's exit status. miniz's inflate decoder does not survive ccgo (gotos into
blocks), so the translated store installs plain tar archives only.

### The HashiCorp gRPC service is ext.io.v1.Runtime (2026-12-17)

`pkg/ext-go/hashicorp`'s gRPC service was renamed from `ext.plugin.v1.Runtime` to `ext.io.v1.Runtime`
(`runtime.proto`'s package is `ext.io.v1`), in line with the `ext.io.pc/v1` protocol and the `ext.io/v1`
manifest. The method paths change with it (`/ext.io.v1.Runtime/Handshake`, `/ext.io.v1.Runtime/Invoke`),
so a host and a plugin built on either side of the change do not talk over gRPC; net/rpc, the
handshake cookie and the `ext` dispense name are unchanged. `TestServiceNameMatchesTheProto` keeps the Go
service and the proto in step. The example host (`examples/plugins/go/plugin-hashicorp`) and the README
now open the session on `cengine/pledge` rather than the compatibility `cgoengine/pledge`.

### The reactor ABI is the Wasm ABI (2026-12-28)

The two forms of the guest ABI are named for what they run in: the C ABI (a native shared library)
and the Wasm ABI (a WebAssembly module), which was called the reactor ABI. "Reactor" now means only
the engine's event loop (`lib/pledge/src/reactor.c`), and a WASI command is still a JSON-line stdio
guest. The exports (`ext_pledge_guest_*`) and the `ext_pledge.reverse` import keep their names. The
backend profile name `wasm/reactor` became `wasm/abi`, with no fallback: a host or manifest that
names `wasm/reactor` must change to it. `docs/plugin-reactor-abi.md` became
[`docs/wasm-abi.md`](wasm-abi.md) and `pkg/ext-go/core/wasm/reactor.js` became `wasm-abi.js` (the
mobile page glue, `GeneratedAssets.wasmABIPage`). In Go, `wasm.OpenReactor`, `ReactorOptions`,
`ReactorBackend` and `ReactorProfile` became `OpenABI`, `ABIOptions`, `ABIBackend` and `ABIProfile`, and
the `runtime` and `core/wasm` types `ReactorABI`, `ReactorOptions` and `Reactor` became `ABI`,
`ABIOptions` and `ABIInstance` (with `Runtime.OpenABI`); the old names stay one release as deprecated
aliases. The Rust SDK's `reactor_alloc` and `reactor_free` became `wasm_alloc` and `wasm_free` (the old
names are deprecated), and its `reactor_reverse` example became `wasm_reverse`. The test variables
`EXT_RUST_REACTOR`, `EXT_RUST_REVERSE_REACTOR` and `EXT_REACTOR_REQUIRED` became `EXT_RUST_WASM_GUEST`,
`EXT_RUST_WASM_REVERSE_GUEST` and `EXT_WASM_REQUIRED`, and the WAMR CMake options
`EXT_WAMR_TEST_REACTOR` and `EXT_WAMR_TEST_REVERSE_REACTOR` became `EXT_WAMR_TEST_GUEST` and
`EXT_WAMR_TEST_REVERSE_GUEST`.

### The mobile SDKs are named for what they hold (2026-12-28)

`pkg/ext-darwin` and `pkg/ext-android` dropped the *plugin* prefix and the names that meant two things,
before 1.0 and with no aliases: an app updates its imports and its SwiftPM products on its next
`ext-ios`, `ext-macos` or `ext-android` release. The engine binary target `CExtEngine` became
`CExtPledge` (and `CExtPluginShim` became `CExtGuestShim`); `ExtPluginGuest` became `ExtGuest`
(`io.ext.guest`), `ExtPluginExports` `ExtGuestABI`, `ExtPluginStore` `ExtPackageStore` (`io.ext.store`),
`ExtPluginPeer` `ExtPeer` (`io.ext.peer`) and `ExtConformancePlugin` `ExtConformanceFixture`. The two
Wasm ABI hosts read as siblings: `ExtPluginWamr` became `ExtWasmWamr` (`io.ext.wasm.wamr`) and
`ExtPluginWebView` `ExtWasmWebView` (`io.ext.wasm.webview`), so *Web* now means only browsing, cookies
and userscripts (`ExtWeb`, `ExtWebKit`, `io.ext.web`), and `ExtWebViewPeer` became `ExtWebWorkspacePeer`
(`io.ext.web.peer`). `ExtHost`, the ledger's host-resource binding, became `ExtHostResources`
(`io.ext.resources`), and `ExtSystem`, the surface capture library, became `ExtSurface`
(`io.ext.surface`). Android's library packages under `io.ext.plugin` and `io.ext.system` split along the same lines,
with `io.ext.audio`, `io.ext.share` and `io.ext.keyboard` for the capabilities that shared them; the
JNI symbols and ProGuard rules follow. The mobile app-to-app peers ([ADR](adr-mobile-peers.md)) are
new beside them: `ExtPeerMobile` and `io.ext.peer` (with `io.ext.peer.android` for Binder).

### The Windows libraries' namespaces drop `Webong` (2026-12-30)

The .NET libraries in `pkg/ext-windows` kept the prefix that the other SDKs dropped on 2026-12-15.
`Webong.Ext.System.Windows` became `Ext.System.Windows`, and `Ext.Desktop.Windows`, `Ext.ML.Windows` and
`Ext.Web.Windows` follow; `Ext.Network.Windows` never had it. There are no aliases: a program updates its
`using` lines on its next `ext-windows` release. The NuGet package names are unchanged. A program whose own
namespace starts with `Ext.` writes `global::System` where it names `System` in full.

### The .NET names start with `EXT.IO`, and native areas are in `Kit` (2027-01-01)

`EXT.IO` is the root of every .NET name ([#447](https://github.com/webong/ext/issues/447)). It opens on
`EXT.IO.Guest` and `EXT.IO.Host` for Ext itself and `EXT.IO.Kit` for the operating system, with one
namespace per native area. The packages are named for the system they run on. There are no aliases: a
program updates its packages and `using` lines on its next `ext-dotnet` or `ext-windows` release.

| Package, was | Package, now | Namespace, was | Namespace, now |
| --- | --- | --- | --- |
| `ExtIO` | `EXT.IO.Guest` | `EXT.IO.Guest` | unchanged |
| `ExtIO.Host` | `EXT.IO.Host` | `EXT.IO.Host` | unchanged |
| `Ext.System.Windows` | `EXT.IO.Windows.Surface` | `Ext.System.Windows` | `EXT.IO.Kit.Surface` |
| `Ext.Audio.Windows` | `EXT.IO.Windows.Audio` | `Ext.System.Windows` | `EXT.IO.Kit.Audio` |
| `Ext.Clipboard.Windows` | `EXT.IO.Windows.Clipboard` | `Ext.System.Windows` | `EXT.IO.Kit.Clipboard` |
| `Ext.Privilege.Windows` | `EXT.IO.Windows.Privilege` | `Ext.System.Windows` | `EXT.IO.Kit.Privilege` |
| `Ext.Desktop.Windows` | `EXT.IO.Windows.Desktop` | `Ext.Desktop.Windows` | `EXT.IO.Kit.Desktop` |
| `Ext.Network.Windows` | `EXT.IO.Windows.Network` | `Ext.Network.Windows` | `EXT.IO.Kit.Network` |
| `Ext.ML.Windows` | `EXT.IO.Windows.ML` | `Ext.ML.Windows` | `EXT.IO.Kit.ML` |
| `Ext.Web.Windows` | `EXT.IO.Windows.Web` | `Ext.Web.Windows` | `EXT.IO.Kit.Web` |

The private guests' executables follow (`EXT.IO.Windows.Audio.Guest.exe`); their package names, such as
`system.audio.windows`, do not change.

### Android's native areas are in `kit`, TypeScript's SDK is `addon`, and no type says plugin (2027-01-02)

The rest of [#447](https://github.com/webong/ext/issues/447), again with no aliases.

- **Android:** the native areas moved from `io.ext.<area>` to `io.ext.kit.<area>`: `audio`, `clipboard`,
  `keyboard`, `ml`, `network`, `share`, `surface` and `web`, with everything under each. What talks over Ext or
  binds the engine stays where it was: `io.ext.guest`, `io.ext.peer`, `io.ext.resources`, `io.ext.store` and
  `io.ext.wasm`. No JNI symbol changed, because none of the moved packages has native methods.
- **TypeScript:** `ext-io/plugin`, `ext-io/plugin/node` and `ext-io/plugin/engine` are `ext-io/addon`,
  `ext-io/addon/node` and `ext-io/addon/engine`.
- **Apple and Android types:**

| Was | Now | Where |
| --- | --- | --- |
| `WamrPluginHost` | `WamrHost` | Swift, Java |
| `WebViewPluginHost` | `WebViewHost` | Swift, Java |
| `ObjCPluginExport`, `EXTPluginExport` | `ObjCGuestExport`, `EXTGuestExport` | Swift, Objective-C |
| `ObjCWebViewPluginHost`, `EXTWebViewPluginHost` | `ObjCWebViewHost`, `EXTWebViewHost` | Swift, Objective-C |
| `ObjCWebViewPluginHostError`, `EXTWebViewPluginHostError` | `ObjCWebViewHostError`, `EXTWebViewHostError` | Swift, Objective-C |
| `extPluginOpen`, `extPluginCall`, `extPluginClose`, `extPluginABIVersion`, `extPluginMaxFrameBytes` | `extGuestOpen`, `extGuestCall`, `extGuestClose`, `extGuestABIVersion`, `extGuestMaxFrameBytes` | Swift |

The exported C names (`ext_pledge_guest_*`) do not change.

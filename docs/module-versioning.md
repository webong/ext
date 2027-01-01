# Versioning and releases

How this repository versions, tags and releases what it publishes, as it stands now. Everything published is a
**package**: the `ext` binary, the C libraries, the platform SDKs, the language SDKs and the Go modules. They
share one set of version rules and differ only in how each kind is released. How each old path and version
came to be, and where it is now, is in [module history](module-history.md).

## Versions

All packages share one **MAJOR** version: they form one product with one compatibility promise, and consumers
use several at once. A major bump is a coordinated release of every package. For Go it also changes every
module path (the `/vN` suffix) and every `go.mod`, `require` and import with it, and bumping one path without
the others breaks resolution for every consumer.

**MINOR** and **PATCH** move per package, and only a package whose own content changed gets a new version.
While MAJOR is 0:

- a **patch** is a fix that keeps the API and behavior;
- a **minor** version is new API, or a change of behavior at the same API (a 0.x break);
- a package that only takes newer versions of its dependencies is a patch, unless that changes one of its own
  types (an alias of a moved type changes identity, for example), which is a minor version.

A package has one version, however many directories it is built from. `ext-ios` and `ext-macos` carry the
native web, clipboard, network, share and capture libraries of `pkg/ext-darwin`, and `ext-android` those of
`pkg/ext-android`, so a change to any of them is released with that SDK. Each package's build refuses a version
that does not match its source (the last column of [the package table](#packages)).

A Go module whose bytes did not change keeps its tag, even if its `go.mod` requires an older sibling: a build
that also requires the newer one resolves to it. The umbrella `pkg/ext-go` is the exception: it is retagged
whenever a module it requires is, so its consumers take a round as a whole.

## Tags

| Tag | Names | Where it points | Written by |
| --- | --- | --- | --- |
| `<package>-vX.Y.Z` | a package release | a commit on `main` | a maintainer; it starts `release.yml` |
| `<module dir>/vX.Y.Z` | a Go module version (`pkg/ext-go/engine/v0.7.0`) | a commit on `main` | [a Go release round](#releasing-a-round) |
| `<package>-X.Y.Z` | the same version as its ecosystem reads it | a commit on `dist/<package>` | `release.yml` only |
| `X.Y.Z` | an `ext-ios` version, for SwiftPM | a commit on `dist/ext-ios` | `release.yml` only |

Bare `vX.Y.Z` tags are not used. The bare `X.Y.Z` form belongs to `dist/ext-ios` alone, because SwiftPM reads
no other form and tags are repository-wide.

**Tags are never moved or deleted.** Consumers may already have resolved them, and the Go module proxy and
checksum database keep a version for good even if its tag were gone. A mistake in a published version is fixed
by a new version. Tag a version only after a dry run of it has passed on `main`.

## Packages

| Package | Tag | Sources | Ships | Registry | Version must equal |
| --- | --- | --- | --- | --- | --- |
| `ext` | `ext-vX.Y.Z` | `bin/cmd` | the `ext` binary and the engine's libraries (no product: CTX, CTN and CTO are installed on their own), and the sealed Linux network and desktop resource guests | none | the tag |
| `ctx` | `ctx-vX.Y.Z` | `src/ctx` | the `ctx` program for each target, alone and as its sealed Ext package (program and `ext.launcher/v1` launcher), and `index.json`, the package source that pins every package by digest (`ext source add`) | none | the tag, stamped into the program (`internal/app.Version`) |
| `ctn` | `ctn-vX.Y.Z` | `src/ctn` | the `ctn` program for each target, alone and as its sealed Ext package serving `ext.content.verify/v1`, and `index.json` | none | the tag, stamped into the program |
| `cto` | `cto-vX.Y.Z` | `src/cto` | the `cto` program for each target, alone and as its sealed Ext package serving `ext.sandbox.admission/v1`, and `index.json` | none | the tag, stamped into the program |
| `ext-pledge` | `ext-pledge-vX.Y.Z` | `lib/pledge` | the C plugin engine for Linux, macOS and Windows (shared and static libraries, headers, CMake package) and the ccgo translation, with the citation `ext bundle fetch` reads | none | `project()` `VERSION` in `lib/pledge/CMakeLists.txt` |
| `ext-ledger` | `ext-ledger-vX.Y.Z` | `lib/ledger` | the C ledger for Linux, macOS and Windows, with its interface description and citation | none | `project()` `VERSION` in `lib/ledger/CMakeLists.txt` |
| `ext-agenda` | `ext-agenda-vX.Y.Z` | `lib/agenda` | the C workflow library for Linux, macOS and Windows, with shared and static libraries, headers, a CMake package, an interface description, and a citation | none | `project()` `VERSION` in `lib/agenda/CMakeLists.txt` |
| `ext-ios` | `ext-ios-vX.Y.Z` | `pkg/ext-darwin` | the Apple SDK for iOS and the iOS Simulator | SwiftPM, through `dist/ext-ios` | the tag |
| `ext-macos` | `ext-macos-vX.Y.Z` | `pkg/ext-darwin` | the Apple SDK for macOS, and the sealed `system.surface.darwin`, `system.clipboard.macos`, `system.pointer.macos` and `system.audio.macos` guests | SwiftPM by branch or revision, through `dist/ext-macos` | the tag |
| `ext-android` | `ext-android-vX.Y.Z` | `pkg/ext-android` | the Android AARs `ext-android` and `ext-android-wamr` | none | the tag |
| `ext-windows` | `ext-windows-vX.Y.Z` | `pkg/ext-windows` | the NuGet packages of the Windows platform libraries, and the sealed Windows clipboard, network, surface, display-pointer and audio (`system.audio.windows`) guests | NuGet, when configured | the tag |
| `ext-dotnet` | `ext-dotnet-vX.Y.Z` | `pkg/ext-dotnet` | the NuGet packages `EXT.IO.Guest` and `EXT.IO.Host` | NuGet, when configured | the tag |
| `ext-zig` | `ext-zig-vX.Y.Z` | `pkg/ext-zig` | the Zig package `ext_io` | none (Zig fetches `dist/ext-zig`) | `.version` in `build.zig.zon` |
| `ext-web` | `ext-web-vX.Y.Z` | `pkg/ext-web` | the private npm tarball `ext-web`, installed from the release | none | `version` in `package.json` |
| `ext-python` | `ext-python-vX.Y.Z` | `pkg/ext-python` | the `ext-io` wheel and sdist | PyPI, when enabled | `version` in `pyproject.toml` |
| `ext-rust` | `ext-rust-vX.Y.Z` | `pkg/ext-rust` | the `ext-io` crate | crates.io, when enabled | `version` in `Cargo.toml` |
| `ext-ts` | `ext-ts-vX.Y.Z` | `pkg/ext-ts` | the `ext-io` npm tarball | npm, when enabled | `version` in `package.json` |
| `ext-ruby` | `ext-ruby-vX.Y.Z` | `pkg/ext-ruby` | the gems `ext-io` and `ext-io-host` | none yet | `VERSION` in `lib/ext_io/guest/version.rb` |
| `ext-php` | `ext-php-vX.Y.Z` | `pkg/ext-php` | a Composer zip of `webong/ext-io`, with the version set, for an `artifact` repository | none yet | the tag (`composer.json` names no version) |
| `ext-lua` | `ext-lua-vX.Y.Z` | `pkg/ext-lua` | the pure-Lua `ext-io` rock, both rockspecs, and the source archive both rockspecs fetch | none yet | the rockspecs' version and `source.url` (this release's archive) |
| Go modules | `<module dir>/vX.Y.Z` | `pkg/ext-go/*` | module versions the go command resolves; no GitHub release | the Go module proxy | the tag |

Every language SDK, and `ext-ios`, `ext-macos` and `ext-zig`, also has a
[distribution branch](#distribution-branches).

Some tags keep a package's old name, because tags cannot be renamed: `ext-engine-v*` and `ext-plugin-v*` (now `ext-pledge`) and
`ext-dotnet` up to `v0.2.0`, which also held the Windows packages. [Module history](module-history.md) has the
rest.

## Releasing

### GitHub releases

Every package except the Go modules is released by `.github/workflows/release.yml`, routed by
`.github/ci/releases.json`. Pushing a `<package>-vX.Y.Z` tag builds and tests the package, then publishes a
GitHub release of it with checksums and a provenance attestation. Every package except `ext` is published with
`--latest=false`, so the repository's latest release stays the `ext` binary, which `install.sh` and
`install.ps1` resolve by the newest `ext-v*` tag.

**Registries.** A registry upload runs only after the GitHub release, waits in the registry's environment for
a required reviewer, and is off until it is set up: crates.io, npm and PyPI each need the repository variable
`EXT_CRATES_PUBLISH`, `EXT_NPM_PUBLISH` or `EXT_PYPI_PUBLISH` set to `true`, and NuGet needs
`EXT_NUGET_SOURCE` with the secret `EXT_NUGET_API_KEY`. crates.io and npm take a token from the environment
(`CARGO_REGISTRY_TOKEN`, `NPM_TOKEN`) for a first publish and trusted publishing after it; PyPI uses trusted
publishing only, with a pending publisher for its first release. Without a registry, a tag makes the GitHub
release (and the distribution branch) only.

**Dry runs and recovery.** A pull request labelled `release:<package>`, or
`gh workflow run release.yml -f package=<package>`, builds and tests a package without publishing. GitHub
starts no run for a push of more than three tags, so push release tags one per `git push`; a tag whose push
started no run is published with `gh workflow run release.yml -f package=<package> -f tag=<tag>`. See
[CI](ci.md#releases).

**Tagging.** `scripts/release-tag.sh [--push] <package> X.Y.Z [revision]` tags a release and pushes that one
tag. It refuses a tag that exists, a revision that is not on `main`, and a package with no passed dry run at
that revision, and it waits while an Engine, Base or Runtime run on `main` or another Release run is queued or
in progress: those all ask GitHub for hosted macOS runners, and when too many wait at once GitHub cancels the
jobs no runner picked up. Without `--push` it only checks. If a release run still loses a job that way, re-run
its failed jobs by hand once it has finished (`gh run rerun <run> --failed`); that also publishes.

### Go modules

Go modules have no GitHub release: a module version is its tag, and the go command resolves it from the
module proxy.

#### Which modules are published

| Module | Holds | Requires |
| --- | --- | --- |
| `pkg/ext-go/core` | the WebAssembly host contract (`core/wasm`); no root package. Driver selection moved to `cengine/driver` and the directory lock to the engine (2026-12-16) | standard library only |
| `pkg/ext-go/engine` | the shared plugin model and contracts (`engine/plugin`) and the guest SDK; no host session (the Go session is the test harness `engine/plugin/plugintest/refhost` since 2026-12-16) | standard library only |
| `pkg/ext-go/cengine` | the C side of every library of `lib/`: driver selection (`driver`), loading (`library`), fetching and binding (`fetch`, `bind`), C ABI guests (`cguest`), and the `pledge`, `ledger` and `agenda` bindings | `engine`; purego |
| `pkg/ext-go/cgoengine` | the Go entry point to the C plugin engine, through cgo or purego | `engine`, `cengine` |
| `pkg/ext-go/c2goengine` | the binding of `lib/pledge` translated to Go by ccgo; the translation itself is fetched, not committed | `engine`, `cengine`; `modernc.org/libc` |
| `pkg/ext-go/wasm` | the wazero implementation of `core/wasm` (`runtime`) and its plugin backend | `core`, `engine`; wazero |
| `pkg/ext-go/hashicorp` | the go-plugin (gRPC) backend | `engine`; go-plugin, gRPC |
| `pkg/ext-go/yaegi` | the Go source backend, interpreted by yaegi | `engine`; yaegi |
| `pkg/ext-go` | the umbrella: requires `engine` and `cgoengine` at matching versions, and holds benchmarks that need several modules; no root package | `engine`, `cgoengine` |

Never tagged: `bin/cmd` (a C++ program, not a Go module; its binary is the `ext` release package), the example modules under `examples/`
and the test modules under `tests/`. The repository root is the workspace (`go.work`) and holds no module.

**The products are programs, not libraries** (decided 2026-12-28). `src/ctx`, `src/ctn` and `src/cto` are Go
modules so that they build, but they are not published and get no new tags: a product ships as its binary
and as the Ext package it seals, installed by `scripts/install-product.sh`. A round raises
their requirements like any other workspace module's, and `scripts/check-standalone-modules.sh` still builds
them on their own. `src/ctn/v0.1.0`, `src/ctn/v0.2.0`, `src/cto/v0.1.0` and `src/cto/v0.2.0` stay for the
consumers that require them: outside Go code that imports a contract package (`src/ctn/contract`,
`src/ctn/inference`, `src/cto/sandbox`) stays on those tags until it moves to the bindings generated from
`tests/fixtures`. `src/cto/sandbox` is no longer in the repository: its rules are `lib/pledge`'s `sandbox.*` operations.

Retired paths keep their tags for consumers that still require them: `res/system`, `res/int`, `res/web/host`
and `pkg/ext-go/inference`. Nothing new is tagged under them, and a published path is never reused by a
different module.

#### Local development

The root `go.work` lists every module, so work in the repository resolves local edits without a tag. Library
modules carry no `replace` directives: Go ignores `replace` outside the main module, so one in a library
would change nothing for consumers and would only misrepresent what they resolve. Each `go.mod` describes
exactly what a consumer gets.

So `GOWORK=off go build ./...` in a library fails until the versions it requires are published. That is the
right signal: the module is not yet consumable on its own. `scripts/check-standalone-modules.sh` makes the
same check for every module.

#### The Go version floor

A module's `go` line is the oldest Go that builds it, and it is at least what its dependencies require
(`go mod tidy` raises it when it is not). Today:

| `go` line | Modules |
| --- | --- |
| `1.25.0` | `core`, `engine`, `cengine`, `cgoengine`, `wasm`, `yaegi` |
| `1.26.0` | `c2goengine` (its runtime library, `modernc.org/libc`, needs it), `hashicorp` (gRPC and `golang.org/x/net`), the umbrella `pkg/ext-go`, and the products `src/ctx`, `src/ctn`, `src/cto` |

`go.work` declares the highest of them, and CI runs Go 1.27.x, whose Unicode tables match the version the engine's case-folding table pins (17.0.0), so the drivers' case-folding check runs in CI rather than standing aside.

#### Releasing a round

A round is one set of module versions, tagged together. Tags cannot be moved, and a `go.sum` that records a
wrong hash for a sibling makes every checkout of the module that holds it unbuildable, so a round is rehearsed
before its first tag and verified against the published bytes layer by layer.

The scripts are in `scripts/`. They need bash, git, awk, sed and Go, run on macOS and Linux from a clean
checkout, and each opens with a comment saying what it checks. They take a **versions file** of
`module version` lines, where the module is its directory (`pkg/ext-go/engine v0.8.0`; `#` starts a comment).

1. **Scope.** List only published Go modules whose own bytes changed, plus the umbrella. Choose each version
   by [the version rules](#versions).
2. **Layers.** `scripts/release-layers.sh VERSIONS` prints the dependency layers: a module sits one layer
   above the highest listed module it requires. It stops on a cycle.
3. **Pins and checksums.** `scripts/release-pins.sh VERSIONS` raises every requirement on a listed module to
   its release version and records the true hashes in each `go.sum`, layer by layer, resolving the lower
   layers from a throwaway repository with the go toolchain. Raise the products' requirements
   (`src/ctx`, `src/ctn`, `src/cto`) with `go mod edit -require` where they use a changed module.
   - A listed module that another workspace module requires at its new version has no tag yet, so every
     workspace build fails with `unknown revision`. Add a version-pinned `replace <module> <version> => ./<dir>`
     to `go.work` for it (Go rejects a workspace module replaced at all versions), and remove it in the
     commit after the last layer is tagged.
   - Update the docs and READMEs, open a pull request, merge it as a merge commit once its checks pass, and
     check that the merged tree is the one you prepared.
4. **Check the hashes on the commit you will tag.** Both checks must report no mismatch, and they share no
   code, so agreement rules out a mistake in either:
   - `scripts/release-rehearse.sh -o WANT VERSIONS REVISION` tags every module in a throwaway repository
     and lets `go mod download` compute each hash, the code path the module proxy runs.
   - `scripts/release-treehash.sh VERSIONS REVISION` computes them from the git tree with `zip.CreateFromVCS`.

   Then `scripts/release-standalone.sh VERSIONS REVISION` builds each listed module on its own from that
   commit: `go vet` for linux, darwin and windows and `go mod tidy -diff`, with the workspace off and a
   read-only `go.mod` and `go.sum`, resolving the round from the throwaway repository.
5. **Tag one layer at a time.** `scripts/release-layer.sh --push VERSIONS WANT LAYER REVISION` creates the
   layer's annotated tags on the merged commit, pushes them in one atomic push, and compares the published
   zip and `go.mod` hashes with `WANT`, from the remote with `GOPROXY=direct` and from `proxy.golang.org`.
   Without `--push` it only prints what it would do. After each layer, run
   `STANDALONE_ONLY="<the layer's modules>" scripts/check-standalone-modules.sh`, which builds and tidies them
   from the published tags with the workspace off. **Stop at the first difference**, tell whoever depends on
   the round, and fix the cause with a new version.
6. **After the last layer**, run `STANDALONE_ALLOW_SKIPS=0 scripts/check-standalone-modules.sh` for every
   module, and build a clean module that requires the released versions, with the default checksum database.

`check-standalone-modules.sh` fails on a skipped module by default. `STANDALONE_ALLOW_SKIPS=1` is for
development checks while sibling versions are unpublished, and such a pass is not release approval; a module
named in `STANDALONE_ONLY` is required even then.

**Why hashes come only from the go toolchain.** The module proxy, like `zip.CreateFromVCS`, adds the
repository's root `LICENSE` to the zip of a module in a subdirectory that has none of its own. A zip built any
other way (`zip.CreateFromDir` over the directory, for example) lacks it, so its hash is one no proxy will
ever serve. Recording such hashes made 28 tags of the first round unbuildable on their own. Use a fresh module
cache whenever a version is rehearsed twice; the scripts do.

## Distribution branches

Some ecosystems install from the root of a git repository, and this repository's root is not a package. A
release package for such an ecosystem gets a distribution branch, `dist/<package>`, that holds the package at
its root:

- **Name.** `dist/<package>`, one branch per package. It is permanent and never merged, unlike a
  `release/<topic>` branch, which prepares a release through a pull request into `main` and is then deleted.
- **Writer.** Only `release.yml`, through `scripts/dist-branch.sh`, which builds the commit from the
  release's staged archive and pushes the branch and its tag together or not at all. It never force-pushes,
  and nobody edits the branch by hand. A ruleset on `refs/heads/dist/**` blocks deleting and force-pushing.
  `scripts/dist-branch-test.sh` checks the script against a throwaway remote.
- **History.** The first release creates the branch with no history from `main`. Each later release adds one
  commit that replaces the whole tree, so every earlier tag stays reachable.
- **Tags.** The release tag stays on `main` (`ext-zig-v0.2.0`). The branch commit gets the form its ecosystem
  reads: `<package>-X.Y.Z` (`ext-zig-0.2.0`), or the bare `X.Y.Z` for `dist/ext-ios`. `dist-branch.sh` refuses
  any other form.
- **Archive.** The tree is also attached to the release as `<package>-X.Y.Z-package.tar.gz`.

| Branch | Holds | A consumer adds |
| --- | --- | --- |
| `dist/ext-ios` | the Swift package for iOS, whose binary targets are the release's assets by URL and checksum | `.package(url: "https://github.com/webong/ext", from: "X.Y.Z")` |
| `dist/ext-macos` | the same for macOS | `.package(url: "https://github.com/webong/ext", branch: "dist/ext-macos")`, or `revision:` the commit an `ext-macos-X.Y.Z` tag names |
| `dist/ext-zig` | `pkg/ext-zig` as its manifest's `.paths` list it, built and tested on its own | `zig fetch --save https://github.com/webong/ext/archive/refs/tags/ext-zig-X.Y.Z.tar.gz` |
| `dist/ext-python` | the unpacked sdist | `pip install "ext-io @ git+https://github.com/webong/ext@ext-python-X.Y.Z"` |
| `dist/ext-rust` | the unpacked crate | `ext-io = { git = "https://github.com/webong/ext", tag = "ext-rust-X.Y.Z" }` |
| `dist/ext-ts` | the unpacked npm tarball | `npm install github:webong/ext#ext-ts-X.Y.Z` |
| `dist/ext-ruby` | `pkg/ext-ruby` without its tests, with `ext_pledge_host.h` in `include/` | `gem "ext-io", git: "https://github.com/webong/ext", tag: "ext-ruby-X.Y.Z"`, and `ext-io-host` the same way |
| `dist/ext-php` | the Composer zip's tree, with the version in `composer.json` | a `vcs` repository `https://github.com/webong/ext` and `"webong/ext-io": "dev-dist/ext-php"`, or `dev-dist/ext-php#<commit>` |
| `dist/ext-lua` | `pkg/ext-lua` without its tests, with `ext_pledge_host.h` in `include/` and rockspecs that fetch GitHub's archive of the branch's tag | `luarocks install https://raw.githubusercontent.com/webong/ext/ext-lua-X.Y.Z/ext-io-X.Y.Z-1.rockspec`, and `ext-io-host` the same way |

What each branch's tree is, and how it is checked:

- **Python, Rust, TypeScript** hold exactly what their registry would receive, unpacked.
- **Ruby and Lua** carry the engine header, so the host's native code builds from the branch alone: the
  `ext-io-host` extension looks in `include/`, and so do the rockspecs on the branch. Their builds build the
  host from the staged tree before it is published.
- **Zig** runs `zig fetch` on the new tag's archive and checks that the hash is the one it tested. The
  language SDKs check that GitHub's archive of the new tag holds the staged files
  (`scripts/release/sdk-dist.sh`).

**Limits of sharing one repository.** Tags are repository-wide, so only `dist/ext-ios` can have the bare
`X.Y.Z` tags SwiftPM reads as versions. A macOS app therefore pins `dist/ext-macos` by branch or revision,
and Composer, which reads no prefixed tag as a version, takes `dist/ext-php` as the branch version
`dev-dist/ext-php`. `ext-ios` and `ext-macos` export the same module names, so one app depends on one of them,
or builds `pkg/ext-darwin` from source.

## The `ext-io` language packages

The Rust, TypeScript, Python, Ruby, PHP and Lua SDKs are each one package named `ext-io` (`webong/ext-io` on
Composer), because the bare `ext` is taken on crates.io, PyPI, npm and RubyGems; the Zig package is `ext_io`
and the .NET packages are `EXT.IO.Guest` and `EXT.IO.Host`. The host parts that Ruby and Lua build as native code are
separate packages, `ext-io-host`, so that a guest needs no native build.

**One namespace per area.** A package offers each area of ext as a namespace: `ext_io::addon` behind the
Cargo feature `addon` (on by default), `ext_io::engine` behind `engine` (every library of the engine through
the interface they share, linked or loaded at run time) and `ext_io::download` behind `download`, and the subpaths `ext-io/plugin`, `ext-io/plugin/node` and
`ext-io/plugin/engine`, which hold both sides; the SDKs that split the sides name them `guest` and `host`
(`ext_io.guest` and `ext_io.host`, `EXT::IO::Guest` and `EXT::IO::Host`, `EXT\IO\Guest` and `EXT\IO\Host`,
`EXT.IO.Guest` and `EXT.IO.Host`). Only the plugin area exists. The name `kit`
is reserved for native areas, the one .NET already uses on Windows (`EXT.IO.Kit.Audio`), but no area is scheduled: those libraries are Go with Swift, Java and .NET
platform code and export no C ABI. An area is added when a consumer in one of these languages needs it,
preferably as the Go implementation served over `ext.io.pc/v1` with a thin typed wrapper, and as an optional
part of the same package (a Cargo feature, a Python extra, a subpath export), so a plugin-only user pays
nothing for it.

**One version per package.** Every area of a package shares its version. Before 1.0 a breaking change in any
area is a minor version of the whole package, so an area that needs its own cadence becomes a package of its
own (for example `ext-io-web`). The packages of different languages version separately and need not match:
what lets a Rust host call a Python guest is the protocol version, `ext.io.pc/v1`.

These names do not change with the packages: the C ABI (`ext_pledge_guest_*`, `ext_pledge_guest.h`), the
`ext.io.pc/v1` protocol. The Rust engine binding was the unpublished crate `ext-pledge-engine`
(`pkg/ext-rust/engine`) until 2026-12-21; it is now `ext_io::engine` behind the Cargo feature `engine`.

# Module versioning

Every published Go library module versions independently on its
own `MAJOR.MINOR.PATCH`. Go's semantic import versioning means a module path is
only retrievable at a `vN` prefix matching its major version, so the path
`github.com/webong/ext/pkg/plugin` is served from tags named
`pkg/plugin/v1.2.3`.

## Shared major version

Published Go modules share one `MAJOR` version. The repository is a single product with a
single compatibility promise, and adapters and other
consumers depend on several modules at once.

Bumping the major version in any module bumps it everywhere. `v1` to `v2`
means every module path changes, every `require` line changes, and every
consumer must update together. That is deliberate: a breaking change to the
contract cannot leave one CTX module at `v2` while another stays at `v1`.

A major bump is a repository-wide, coordinated release.

## Independent minor and patch versions

`MINOR` and `PATCH` move independently per module. Only the modules that
actually changed get a new version, and a consumer resolves each module at
whatever version it needs.

Bump `PATCH` for a fix that keeps the existing API. Bump `MINOR` when a module
grows in a backward-compatible way, such as a new backend or a new exported
function. Bump `MAJOR` for a breaking API change, which bumps every module.

## Tagging

Tag each published Go module separately at its own version when it changes.
Adapters are not ext modules: they moved to the
[adapter repositories](adapter-repositories.md), which carry no Go tags, and
adapter releases use
[the Ext package registry](source-management.md#publish-an-adapter-release). Their
`adapters/...` tags were deleted on 2026-11-27; the release history below records
them only as history.

Tags of retired module paths were deleted at the same time: `pkg/plugin`,
`pkg/plugin-go` and its submodules, `pkg/plugin-wasm`, `pkg/plugin-hashicorp`,
`pkg/plugin-cshared`, `pkg/graph`, `res/graph`, `src/ctx/web` (now `src/ctx/web`),
`res/browser`, `res/credential`, and `pkg/ext-go/model`, `perception` and
`realtime`. The Go module proxy may still serve versions it has cached; nothing
in git provides them. `pkg/ext-go/inference` keeps its tags while consumers still
require it.

```bash
# fix in one module only
git tag res/system/v1.0.1

# additive change in one module
git tag pkg/plugin-go/v1.1.0

# coordinated breaking change across every module
git tag res/web/v2.0.0 res/system/v2.0.0 pkg/plugin-go/v2.0.0 \
        pkg/plugin-hashicorp/v2.0.0 pkg/plugin-wasm/v2.0.0
```

For a major bump, update the `/vN` path suffix in each affected `go.mod`, in
every `require` across the repository, and in documentation, then tag. Bumping
one path and not the others breaks resolution for every consumer.

## Local development

The root `go.work` lists every module, so in-repository work resolves local
edits without tagging anything. Library modules carry no `replace` directives.

That is deliberate. Go ignores `replace` in any module other than the main one,
so a `replace` in a published library does nothing for consumers: they resolve
the dependency from the proxy at the required version. Keeping them out avoids
the false impression that a published module can redirect consumers to a local
path, and it means each `go.mod` describes exactly what a consumer will get.

The product libraries `src/ctx`, `src/ctn` and `src/cto` use module paths that
match their directories (`github.com/webong/ext/src/<name>`). They carry no
`replace` directives, so other Go projects can resolve them after their module
versions and dependencies are published. The workspace resolves local edits.
Ext products load adapters as installed Ext packages. Any language that
implements the Ext contract can supply an adapter. Go adapter modules build
in the workspace, including when adapters share implementation code. The Go
teaching examples live under root `examples/` (for example `examples/plugins/go`)
in their own unpublished modules listed in `go.work`. Conformance examples stay
with their libraries. Example modules are never tagged or published. The repository root is not a module: it
holds `go.work` only, so it has no `go.mod` and Go resolves no module there.

The public binary release is tagged `ext-vX.Y.Z`; it is not a Go module
version. It contains the `ext` executable and installed CTX, CTN and CTO
packages. The old `ctx-v*` and `ctn-v*` standalone binary routes have stopped, and their
last tags and releases (`ctx-v0.8.0`, `ctn-v0.1.0`) were deleted.
`install.sh` and `install.ps1` resolve the newest `ext-v*` release rather than
the repository-wide `latest/download` URL.
The mobile SDKs follow the same dash form: `ext-android-vX.Y.Z` releases the Android AARs
(`.github/workflows/release.yml` (package `ext-android`), published with `--latest=false`), `ext-ios-vX.Y.Z` releases the
Apple SDK for iOS and the iOS Simulator (`.github/workflows/release.yml` (package `ext-ios`), same form) and
`ext-macos-vX.Y.Z` releases it for macOS (package `ext-macos`, same form). ext-ios and ext-macos are built from the same
sources, `pkg/ext-darwin`, each with only its platform's slices and a manifest that declares only that platform. Their `MINOR` and `PATCH` move
independently; their `MAJOR` follows the repository-wide `MAJOR`. `ext-zig-vX.Y.Z` releases the Zig package the same way
(`.github/workflows/release.yml` (package `ext-zig`), published with `--latest=false`); its version has to be the `.version` of
`pkg/ext-zig/build.zig.zon`, and the staging script refuses any other.
`ext-web-vX.Y.Z` releases the browser extension library `pkg/ext-web` the same way
(`.github/workflows/release.yml` (package `ext-web`), published with `--latest=false`); its version has to be the `version` of
`pkg/ext-web/package.json`, and the workflow refuses any other. It tests and type-checks the library, packs
`ext-web-X.Y.Z.tgz` with `npm pack`, checks that the tarball installs and that every entry point imports, and
attaches the tarball with its checksum and a provenance attestation to the GitHub release. The package is
private, so nothing is pushed to the npm registry; an app installs the tarball from the release.
`ext-plugin-vX.Y.Z` releases the prebuilt C engine (`lib/plugin`) the same way
(`.github/workflows/release.yml` (package `ext-plugin`), published with `--latest=false`); its version has to be the
`VERSION` of `project()` in `lib/plugin/CMakeLists.txt`, and the staging script refuses any other. For
Linux (x86-64 and aarch64, built on Ubuntu 22.04), macOS (one universal library) and Windows (x86-64 and
arm64, built with MSVC) it attaches `ext-plugin-X.Y.Z-<platform>.tar.gz`, holding the shared and static
libraries, headers, CMake package and licenses, with checksums and a provenance attestation. A host that
loads the engine at run time, such as `ext_io.host`, uses it instead of building with CMake. Releases
before 0.3.0 were named `ext-engine-vX.Y.Z` (assets `ext-engine-X.Y.Z-<platform>.tar.gz`); tags cannot be
renamed, so those two keep the old name.
The .NET code ships as two packages, through `.github/workflows/release.yml`, both published with
`--latest=false`. `ext-windows-vX.Y.Z` (package `ext-windows`) is the Windows platform package, the
counterpart of `ext-ios` and `ext-android`: the NuGet packages `Ext.Audio.Windows`
(`pkg/ext-windows/act/capture/audio`), `Ext.Clipboard.Windows` (`pkg/ext-windows/act/clipboard`),
`Ext.System.Windows` (`pkg/ext-windows/act/capture/surface`),
`Ext.Network.Windows` (`pkg/ext-windows/net`), `Ext.Web.Windows` (`pkg/ext-windows/web`)
and `Ext.ML.Windows` (`pkg/ext-windows/int/model`), at one version, built,
tested and packed on Windows.
Windows platform releases also attach sealed `system.clipboard.windows.zip`,
`system.network.windows.zip`, and `system.surface.windows.zip` Ext resource guests. These are installed
through `ext package`; their executables are private package artifacts.
The `ext-vX.Y.Z` release also attaches sealed
`system.network.linux-amd64.zip` and `system.network.linux-arm64.zip` resource
packages, built from the C network library on the matching Linux runners.
The macOS platform release also attaches `system.surface.darwin.zip`, a private
Ext guest over its native Swift surface library.
The `ext-dotnet-vX.Y.Z` release (package `ext-dotnet`) is the .NET language package, the
counterpart of `ext-rust`, `ext-ts` and `ext-python`: the guest SDK `ExtIO` (`pkg/ext-dotnet/ExtIO`) and the
cross-platform plugin host `ExtIO.Host` (`pkg/ext-dotnet/ExtIO.Host`), built, tested and packed on Linux. Releases up to `ext-dotnet-v0.2.0` held all
five packages; tags cannot be renamed, so those keep their name. Each release attaches its packages with their
checksums and a provenance attestation to the GitHub release, and pushes them to a NuGet feed only when the
repository variable `EXT_NUGET_SOURCE` names one and the secret `EXT_NUGET_API_KEY` can push to it; that push
job waits in the `nuget` environment for a required reviewer.
The version is the tag's; a local build is `0.0.0-dev`, and a pull request packs at `0.0.0-ci` to check the
package definitions. The C# namespaces did not change when the code moved beside its Go packages, so only
project and package references change for a consumer. The shared package metadata is
`scripts/dotnet/Ext.Package.props`.
Library modules never use these tags, and bare `vX.Y.Z` tags are not used. The only bare tags are the
`X.Y.Z` tags of a [distribution branch](#distribution-branches), which are not Go versions.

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
first four have since become `ext-io` (see [the `ext-io` language packages](#the-ext-io-language-packages)).
`pkg/plugin-go` keeps its name for now, because renaming it changes published Go module paths.

`pkg/ext-darwin/web` (the SwiftPM package `ExtWeb`) and `pkg/ext-android/web` (the Java package
`io.github.webong.ext.web`) sit beside the Go module `src/ctx/web`, not inside it: its module zip does
not carry them, and a change to them needs no `src/ctx/web/vX.Y.Z` tag.
They reach apps through `pkg/ext-darwin` and `pkg/ext-android`, so they are released with those, under
`ext-ios-vX.Y.Z`, `ext-macos-vX.Y.Z` and `ext-android-vX.Y.Z`.

## Distribution branches

Some consumers resolve a release from a repository root, and this repository's root is not a package
(SwiftPM is the first: it reads `Package.swift` at the root of a tagged commit, and only tags that
parse as semver, so `ext-ios-vX.Y.Z` is invisible to it). A release like that gets a distribution
branch, `dist/<name>`, that holds the staged tree at its root:

- **Name.** `dist/<name>`, one branch per ecosystem that needs its own root layout. `dist/` is not
  `release/`: a `release/<topic>` branch prepares a release through a pull request into `main` and is deleted
  afterwards, while a `dist/` branch is permanent and is never merged.
- **Writer.** Only the release workflow, through `scripts/dist-branch.sh`, which builds the commit from
  the release's staged archive and pushes the branch and the tag together or not at all. Nobody edits the branch
  by hand, it is not merged into `main`, and the script never force-pushes. A branch ruleset on `dist/*` that
  allows only GitHub Actions to push, and blocks deletion and force-push, is the intended protection; it is a
  repository setting, not part of the code.
- **History.** The first release creates the branch with no history from `main`. Every later release adds one
  commit on top of the previous one, replacing the whole tree, so every earlier tag stays reachable.
- **Tags.** The release keeps its dash-form tag on `main` (`ext-ios-vX.Y.Z`, which builds and attaches
  the assets). The ecosystem's own tag goes on the `dist/` commit, in the form that ecosystem reads. SwiftPM
  needs a bare `X.Y.Z`, and Go ignores a tag without a `v`, so it cannot be read as a module version. That bare
  namespace is single for the repository and belongs to `dist/ext-ios`. Every other branch uses a prefixed tag,
  `<name>-X.Y.Z` (`ext-zig-X.Y.Z`, `ext-macos-X.Y.Z`), and `scripts/dist-branch.sh` refuses any other shape. For
  Zig, which reads no tag name, that costs nothing; for a second SwiftPM package it means no version resolution.

`dist/ext-ios` is the first: `release.yml` (package `ext-ios`) publishes the GitHub release, and once it exists (the staged
package's binary targets are the release's assets, by URL and checksum) its last job puts
`ext-ios-X.Y.Z-package.tar.gz` on `dist/ext-ios` and tags the commit `X.Y.Z`. An app adds
`.package(url: "https://github.com/webong/ext", from: "0.1.1")`, for example. `ext-ios-v0.1.0` predates the branch
and has no bare tag; the next release is the first on SwiftPM. `scripts/dist-branch-test.sh` checks the script
against a throwaway remote.

`dist/ext-macos` is the second, from the same sources as `dist/ext-ios` with the macOS slice and a manifest
that declares only macOS. `release.yml` (package `ext-macos`) publishes the `ext-macos-vX.Y.Z` release and then
puts `ext-macos-X.Y.Z-package.tar.gz` on `dist/ext-macos`, tagged `ext-macos-X.Y.Z`. SwiftPM cannot read that tag
as a version, and the bare `X.Y.Z` it could read is taken by `dist/ext-ios`, so a macOS app cannot use `from:` or
`exact:`: it pins the branch, `.package(url: "https://github.com/webong/ext", branch: "dist/ext-macos")`, or the
commit an `ext-macos-X.Y.Z` tag names, `revision: "<commit>"`. This is a limit of sharing one repository, not
something the release works around. The two packages export the same module names (`ExtWeb`, `ExtSystem`, ...),
so one app cannot depend on both; a multiplatform app picks one, or builds `pkg/ext-darwin` from source.

`dist/ext-zig` is the third. Zig has no registry and fetches an archive whose root holds `build.zig.zon`, so
`release.yml` (package `ext-zig`) stages `pkg/ext-zig` (the files its manifest lists in `.paths`, plus `LICENSE`) with
`scripts/ext-zig-release.sh`, builds and tests the staged package on its own, attaches it to the `ext-zig-vX.Y.Z`
release with the hash Zig computed for it, puts it on `dist/ext-zig` tagged `ext-zig-X.Y.Z`, and then runs
`zig fetch` on that tag's archive to check that the hash is the one it tested. A consumer runs
`zig fetch --save https://github.com/webong/ext/archive/refs/tags/ext-zig-X.Y.Z.tar.gz`.
`scripts/install-zig.sh` installs the pinned toolchain after checking its checksum.

The language SDKs follow, one branch each, so that every SDK can be installed from git the same way whether
or not its registry has it: `dist/ext-python`, `dist/ext-rust`, `dist/ext-ts`, `dist/ext-ruby`, `dist/ext-php` and
`dist/ext-lua`, tagged `ext-python-X.Y.Z` and so on. Each holds the package as it ships, at the root: the
unpacked sdist, crate or npm tarball for Python, Rust and TypeScript, the Composer zip's tree for PHP (its
`composer.json` with the version set), and for Ruby and Lua the package directory without its tests, with
the engine header `ext_plugin_host.h` in `include/` so that the host's native code builds from the branch
alone (the `ext-io-host` extension looks there, and the Lua rockspecs on the branch fetch its tag and use
that `include/`). The build stages it as `<name>-X.Y.Z-package.tar.gz`, an asset of the release, and tests it
where the tree differs from what the registry would take (Ruby and Lua build their host from it);
`scripts/release/sdk-dist.sh` puts it on the branch and then checks that GitHub's archive of the tag holds
the same files. A consumer installs:

| SDK | From the dist branch |
| --- | --- |
| Python | `pip install "ext-io @ git+https://github.com/webong/ext@ext-python-X.Y.Z"` |
| Rust | `ext-io = { git = "https://github.com/webong/ext", tag = "ext-rust-X.Y.Z" }` |
| TypeScript | `npm install github:webong/ext#ext-ts-X.Y.Z` |
| Ruby | `gem "ext-io", git: "https://github.com/webong/ext", tag: "ext-ruby-X.Y.Z"` (and `ext-io-host` the same way) |
| PHP | a `vcs` repository `https://github.com/webong/ext` and `"webong/ext-io": "dev-dist/ext-php"`, or `dev-dist/ext-php#<commit>` to pin one; Composer does not read a prefixed tag as a version |
| Lua | `luarocks install https://raw.githubusercontent.com/webong/ext/ext-lua-X.Y.Z/ext-io-X.Y.Z-1.rockspec` (and `ext-io-host-X.Y.Z-1.rockspec`) |

## The `ext-io` language packages

The Rust, TypeScript and Python SDKs are one package each, named `ext-io` (the bare `ext` is taken on
crates.io, PyPI and npm); the Zig package is `ext_io`. Each offers one namespace per area: `ext_io::plugin`
behind the Cargo feature `plugin` (on by default), `ext_io.plugin`, and the subpaths `ext-io/plugin`,
`ext-io/plugin/node` and `ext-io/plugin/engine`. Only `plugin` is built. The names `system`, `web` and
`int` are reserved for the other areas of ext, but none is scheduled: those libraries (`src/ctx/system`,
`src/ctx/web`, `src/ctn/contract`) are Go with Swift, Java and .NET platform code and export no C ABI, and their
consumers use them through Go, NuGet, SwiftPM and the Android library. An area is added when a Rust,
Python, TypeScript or Zig consumer needs it, preferably as the Go implementation served over
`ext.io.pc/v1` with a thin typed wrapper rather than a second implementation or a new C ABI. It would be a
module of the same package (a Cargo feature, a Python extra, a subpath export), so that a plugin-only user
pays nothing for it. The names replace the crate and PyPI package `ext-plugin`,
the npm package `@ctx/plugin` and the Zig package `ext_plugin`; none of them was ever published, so there is
no compatibility alias. The Zig fingerprint keeps its 32-bit id, and its checksum half follows the new name.

Not renamed, because they name something else: the C ABI (the `ext_plugin_guest_*` symbols and `ext_plugin_guest.h`),
the `ext.io.pc/v1` protocol and the unpublished
`ext-plugin-engine` crate.

**One version per package.** Every area a package offers shares that package's version: `ext-io` 0.2.0 is
the plugin area and any other area added later, all at 0.2.0. Independent area versions would need
independent packages, which is what a single package rules out. Before 1.0 a breaking change in any area is
a minor bump of the whole package, so an area that needs its own release cadence leaves for a package of its
own (for example `ext-io-web`) instead of versioning inside this one. The packages of different languages
are versioned separately and need not match: what lets a Rust host call a Python guest is the
`ext.io.pc/v1` protocol version, not the package version.

**Releases.** Each package is released by its own tag and workflow: `ext-rust-vX.Y.Z`
(`.github/workflows/release.yml` (package `ext-rust`), crates.io), `ext-ts-vX.Y.Z` (`release.yml` (package `ext-ts`), npm) and
`ext-python-vX.Y.Z` (`release.yml` (package `ext-python`), PyPI). The tag's version must equal the manifest's. A pull
request or a manual run tests the package, builds what would be published and dry-runs the publish
(`cargo publish --dry-run`, `npm publish --dry-run`, `twine check`); only a pushed tag publishes. The tagged
run first attaches the tested files, their checksums and a provenance attestation to a GitHub release
(`--latest=false`), then, once the repository variable `EXT_CRATES_PUBLISH`, `EXT_NPM_PUBLISH` or
`EXT_PYPI_PUBLISH` is `true`, waits in the registry's environment (`crates`, `npm`, `pypi`) for a required
reviewer before it uploads. crates.io and npm take a token from that environment (`CARGO_REGISTRY_TOKEN`,
`NPM_TOKEN`) for the first publish and trusted publishing after it; PyPI uses trusted publishing only, with
a pending publisher for the first release. Tags cannot be moved or deleted, so a version is tagged only after
a manual run of its workflow on main has passed. `ext-plugin-engine` (`pkg/ext-rust/engine`) is never
published.

The Ruby, PHP and Lua SDKs have no registry upload yet. Their tags, `ext-ruby-vX.Y.Z`, `ext-php-vX.Y.Z` and
`ext-lua-vX.Y.Z` (`release.yml`, packages `ext-ruby`, `ext-php` and `ext-lua`), make a GitHub release
only: the gems `ext-io` and `ext-io-host`; a Composer zip of `webong/ext-io` whose `composer.json` carries
the tag's version, for an `artifact` repository; and the pure-Lua `ext-io` rock, both rockspecs and a
source archive the `ext-io-host` rock builds from. The gem version (`lib/ext_io/plugin/version.rb`) and
the rockspecs' version and `source.tag` must match the tag; `composer.json` names no version.

## WebAssembly host contract and Go runtime

The initial split put protocol-neutral WebAssembly inspection, WASI execution,
byte streams and raw reactor hosting in `pkg/ext-go/core/wasm` inside the
`github.com/webong/ext/src/ctx/web` module (previously
`github.com/webong/ext/src/ctx/web`). The later split keeps the public options,
results, errors and runtime interfaces at that import path and moves the
wazero implementation to `pkg/ext-go/wasm/runtime`. The web host module now
depends on neither wazero nor the plugin engine.

The `github.com/webong/ext/pkg/ext-go/wasm` module implements the contract
with wazero and adapts it to `engine.Backend`, the JSON-line transport and the
Ext plugin reactor ABI. The first split releases were `res/web/v0.6.0` and
`pkg/ext-go/wasm/v0.3.0`. Existing plugin callers keep the `pkg/ext-go/wasm`
import; generic Go execution uses its `runtime` subpackage. The old
`pkg/ext-go/core/wasm` execution functions are removed, so consumers of
those functions must migrate to `pkg/ext-go/wasm/runtime`.

Clipboard, credential and local network-observation code were consolidated into
the `src/ctx/system` module as the platform packages' `act/clipboard` libraries, `src/ctx/system/service/credential` and
`src/ctx/system/service/network`. The historical `res/clipboard`, `res/credential` and
`res/network` module paths are retired rather than reused. Clipboard and
network Apple and Android source sets still reach applications through
`pkg/ext-darwin` and `pkg/ext-android`, so native-source changes are included in
the corresponding mobile SDK releases. `ExtNetwork` and the Java
`io.github.webong.ext.network` namespace remain stable even though their source
is owned by `src/ctx/system/service/network`.

The Apple SDK's engine and WAMR archives are released under the `ext-ios-vX.Y.Z` and `ext-macos-vX.Y.Z` tags; see
[`pkg/ext-darwin`](../pkg/ext-darwin/README.md) and `scripts/ext-darwin-release.sh`. They are
not Go module versions either.

Because of this, `GOWORK=off go build ./...` inside a library module fails until
that dependency is published at the required version. That failure is the
correct signal: it means the module is not yet independently consumable.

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

## `res/browser` became `src/ctx/web`

The browser resources module was renamed `src/ctx/web`, because web is the broader
concept: browsers today and the web engine that runs web content through them.
A module path and its tags are a pair, so this is a new module, not a new version:

- `res/browser/v0.1.0` was already pushed. It is immutable, stays resolvable for
  anything that still requires `github.com/webong/ext/res/browser`, and is the last
  tag that path will ever have. Never move or delete it, and cut no further
  `res/browser` tags.
- `res/web/v0.1.0` is the first tag of the new path, cut on a tree whose `go.mod`
  declares `github.com/webong/ext/src/ctx/web`.
- A module that requires `src/ctx/web` cannot resolve it from the proxy until that tag is
  pushed. The published `v0.1.0` tags of the adapters still require `res/browser`
  and remain valid; their next release requires `src/ctx/web`.

## `src/ctx/web` became a container; its Go module is `src/ctx/web`

`src/ctx/web` is no longer a Go module. The Go module is `src/ctx/web`, with the module path
`github.com/webong/ext/src/ctx/web`. `ios`, `android` and `windows` stay beside it as non-Go
modules. `testdata` at the top holds the fixtures every runtime runs, and `docs` the guides
for the mobile modules. As with the
earlier renames, a module path and its tags are a pair, so this is a new module, not a new version:

- `res/web/v0.1.0` to `res/web/v0.6.0` are immutable, stay resolvable, and are the last tags
  `github.com/webong/ext/src/ctx/web` will ever have. Cut no further `src/ctx/web` tags. That path cannot be
  marked deprecated either, because that needs a new tag of it.
- `res/web/host/v0.1.0` is the first tag of the new path, and the version every `go.mod` that
  requires it already recorded before it was cut. It is cut on a tree whose `go.mod` declares
  `github.com/webong/ext/src/ctx/web`. A module that requires it cannot resolve it from the proxy until
  that tag is pushed. `src/ctx/web` requires no other module of ext, so it is in layer 0 of the round;
  the adapters, `pkg/ext-go/wasm` and `pkg/ext-go` come after it, and the product modules `src/ctx` and
  `cmd/ext` (which build with `replace` directives) already pin `v0.1.0`, so they needed no bump.
- The published tags of the adapters still require `src/ctx/web` and remain valid; the round below
  releases them against `src/ctx/web`. The release scripts take a module as a directory, so a round
  lists `src/ctx/web` in its versions file and the scripts need no change.

The round that follows the move has four layers:

| Layer | Modules | Version |
| --- | --- | --- |
| 0 | `src/ctx/web` | `v0.1.0`, new |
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

| Before (in `src/ctx/web`) | After (in `src/ctx/web`) |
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
| `v0.1.0` (first tag) | `src/ctx/web`, `adapters/wasm`, `adapters/evm` | new modules; `src/ctx/web` was the renamed `res/browser` |
| `v0.1.1` | `src/ctx/web` | console output from a page is delivered in order, and an exit no longer overtakes it |
| `v0.1.1` | `pkg/plugin-hashicorp` | only its `go` line: it now declares `go 1.26.0`, which its dependencies already required |
| `v0.1.1` | `adapters/chromium`, `adapters/firefox`, `adapters/safari` and the other 15 browser adapters | they now require `src/ctx/web` instead of `res/browser` |

Modules that did not change in that release kept `v0.1.0`: `pkg/graph`,
`pkg/plugin-go`, `pkg/plugin-cshared`, the former `res/credential` module, and the `credman`, `git`, `keychain` and
`secret_service` adapters. Every tagged module requires the new versions of the modules it
uses. The first `res/web/v0.1.0` tag was local only, so it was re-cut at the release commit.

It was verified the way consumers meet it: from a scratch module outside the repository, with
no workspace and no `replace`, the new tags resolved from GitHub, the libraries imported, the
`wasm`, `evm` and `firefox` adapter programs built, and the old `res/browser` path appeared
nowhere in the resolved graph.

## Verifying a release

Before tagging, confirm each module builds and tests on its own with the
workspace active, and that `src/ctx` resolves the intended versions:

```bash
for module in src/ctx src/ctn src/ctn/inference src/ctn/model src/ctn/perception src/ctn/realtime pkg/ext-go pkg/ext-go/engine pkg/ext-go/cgoengine \
              pkg/ext-go/hashicorp pkg/ext-go/wasm pkg/ext-go/yaegi pkg/ext-go/core pkg/ext-go/cengine src/ctx/system src/ctn/contract \
              adapters/wasm adapters/evm adapters/systemd adapters/pulseaudio adapters/alsa \
              adapters/x11 adapters/ffmpeg adapters/wayland adapters/pipewire adapters/openai \
              adapters/ollama adapters/anthropic adapters/gemini src/ctx/web; do
  (cd "$module" && go build ./... && go test ./...) || exit 1
done
```

## The Go version floor

Each module's `go` line is the oldest Go that builds it, so it must be at least what its own
dependencies require; `go mod tidy` raises it when it is not. Most light libraries
(`pkg/ext-go/cgoengine`, `pkg/ext-go/wasm`, and the `res/*`
modules other than `src/ctx/system`) declare `go 1.23.0`; `pkg/ext-go/wasm`
pins wazero at a version with that floor. `src/ctx/system` declares `go 1.25.0` because its bounded
volume operations use `os.Root`; `pkg/ext-go/engine` now also declares Go 1.25
because its C-backed ledger API requires `cengine` and `src/ctx/system`. adapters that import its credential packages
therefore declare at least Go 1.25. Four modules declare `go 1.26.0` because
`golang.org/x/net`, `x/sys` and `x/text` at the versions they use require it:
`pkg/ext-go/hashicorp` (gRPC), the umbrella `pkg/ext-go` (it requires `hashicorp`), `src/ctx`
and `src/ctn`. A fifth, `pkg/ext-go/c2goengine`, declares `go 1.26.0` because the runtime library the
translated code links against (`modernc.org/libc`) requires it. The workspace file
`go.work` declares the highest of them, and CI runs Go 1.26.x.

`pkg/plugin-hashicorp/v0.1.0` was published declaring `go 1.23.0` while requiring those
dependencies, so it is mislabeled: a consumer on an older Go gets an error naming 1.26. Published
tags are immutable, so the correct floor ships in `pkg/plugin-hashicorp/v0.1.1`. Resolved from GitHub
in a clean module, v0.1.0 reports `go 1.23.0` and v0.1.1 reports `go 1.26.0`. Consumers on an
older Go should require v0.1.1 or newer, and the v0.1.0 tag stays as published.

## The plugin library and product bridges

`pkg/ext-go/` is a directory tree in which each heavy part is its own module,
so an application imports only what it needs. CTN's provider bridges are
separate modules under its product tree:

| Module | Contents | Requires |
| --- | --- | --- |
| `pkg/ext-go/engine` | the pure-Go engine (the oracle): the contract, sessions, guests, packages, the package store and host, bridges and tooling (the old `pkg/plugin`); standard library only | nothing |
| `pkg/ext-go/cgoengine` | the Go binding of the C engine, a pure-Go build of the same API, engine-routed variants of `store` and `host` with the same API as the ones in `engine`, the C ABI loader (the old `pkg/plugin-cshared`) and a generated copy of the C sources | `contract` |
| `pkg/ext-go/c2goengine` | the C engine's portable core translated to Go by ccgo (`modernc.org/ccgo`), with no cgo and no C compiler: one generated file per platform, made on that platform (see its README) | `engine` |
| `pkg/ext-go/wasm` | wazero implementation of `pkg/ext-go/core/wasm` in `runtime`, plus the plugin-engine binding (the old `pkg/plugin-wasm`) | `engine`, `core`; third-party wazero |
| `pkg/ext-go/hashicorp` | the go-plugin (gRPC) backend (the old `pkg/plugin-hashicorp`) | `engine` |
| `pkg/ext-go/yaegi` | the Go source backend: a guest shipped as Go source (runtime `go-source`, a tree artifact) interpreted in-process by yaegi; not required by the umbrella | `engine`; third-party yaegi only |
| `pkg/ext-go/core` | shared plugin and ledger contracts, observation types, and driver selection; no root package | standard library only |
| `pkg/ext-go/cengine` | the C side: serves purego, cgo and ccgo (cgoengine and c2goengine register with it); `library` finds, verifies and opens the built copy purego needs, `cguest` holds the loader, ABI, plugin backend and Go guest exports; `ledger` binds the C ledger | `core`, `engine`; third-party purego |
| `pkg/ext-go` | the umbrella: aggregates the Ext Go plugin modules above except `yaegi` and holds benchmarks; no root Go package. The bridge command belongs to `cmd/ext`, and cross-language tests to `tests/crosslang` | Ext Go plugin modules; no product modules |

CTN's contracts (`src/ctn/contract`) and bridges (`inference`, `model`, `perception`,
`realtime`), and ctx's system and web contracts (`src/ctx/system`, `src/ctx/web`), are
packages of the `src/ctn` and `src/ctx` modules and version with their product; they carry
no tags of their own. CTO's sandbox contract (`src/cto/sandbox`) is likewise a package of the
`src/cto` module; it was a nested module until it was folded in, before it was ever tagged. The retired `res/system`, `res/int` and `res/web/host` tags keep
serving consumers that still require them. The former
`pkg/ext-go/inference` module tags remain available for consumers of that
historical path; the `pkg/ext-go/model` and `pkg/ext-go/perception` tags were
deleted.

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
| `pkg/graph` (v0.1.0) | the generic store, first `src/ctx/system/graph` in module `src/ctx/system` (v0.1.0 to v0.2.1), then `res/graph/store` in module `res/graph` (v0.2.0 to v0.3.0), now `pkg/ext-go/engine/ledger` (see below) |
| `res/graph` (v0.1.0, published for a short time) | `src/ctx/system` (module `src/ctx/system`): the discovery package that lived in `res/graph/system` (declared name `systemgraph`) became the module root, package `system`; the store, `res/graph`'s own package, became `src/ctx/system/graph`, and `res/graph/supervisor` became `src/ctx/system/supervisor`. Both have since moved back under `res/graph` (next rows) |
| `src/ctx/system/graph`, `src/ctx/system/supervisor` and the recorder in the root package of `src/ctx/system` (`Graph`, `Open`, `New`, `Scan*`, `Observe*`, `ResolveInventory`, `ReadHost`, `ResolveHost`, `PrepareHost`) (`src/ctx/system`, up to v0.2.1) | `res/graph/store`, `res/graph/supervisor` and the root package `res/graph` (module `res/graph`, from v0.2.0) |
| `res/graph/store` (package `store`), `res/graph/store/storetest`, `res/graph/supervisor` (module `res/graph`, v0.2.0 to v0.3.0) | `pkg/ext-go/engine/ledger` (package `ledger`), `pkg/ext-go/engine/ledger/ledgertest` (package `ledgertest`), `pkg/ext-go/engine/ledger/supervisor`, in module `pkg/ext-go/engine`: the pure-Go fallback of `lib/ledger`, standard library only |
| the root package `res/graph` (package `graph`) and `res/graph/store/sqlite` (module `res/graph`, v0.2.0 to v0.3.0) | `pkg/ext-go/engine/ledger/recorder` (package `recorder`) and `.../recorder/sqlite`, the module `pkg/ext-go/engine/ledger/recorder` (from v0.1.0), which requires `pkg/ext-go/engine` and `src/ctx/system`. Historical layout: the Go recorder and SQLite store have since been removed; use `cengine/ledger` |
| the collectors in the root package of `src/ctx/system` (`DiscoverShells`, `DiscoverFilesystems`, `DiscoverWebviews`, `DiscoverResources`, `DiscoverProcesses`, `InspectProcess`, `DiscoverSurfaces`, `DiscoverDesktop`, `DiscoverAccessibility`, `DiscoverPermissions`, window capture and input, `DesktopDriver`) | historically `src/ctx/system/service/host`, `.../service/process`, `.../capture/surface` (`src/ctx/system`, from v0.3.0); host, process and surface observation now execute in `lib/ledger` through `pkg/ext-go/cengine/ledger`, while `capture/surface` retains portable contracts and native action APIs |
| `src/ctx/system/audio`, `src/ctx/system/clipboard`, `src/ctx/system/share`, `src/ctx/system/media` | `src/ctx/system/capture/audio`, `.../clipboard`, `.../share`, `.../media` (`src/ctx/system`, from v0.3.0) |
| `src/ctx/system/network`, `src/ctx/system/program`, `src/ctx/system/credential/...`, `src/ctx/system/service` | `src/ctx/system/service/network`, `.../program`, `.../credential/...`, `.../user` (`src/ctx/system`, from v0.3.0) |
| `src/ctx/system/volume` | historically `src/ctx/system/device/volume` for private directories; that Go implementation is removed and `pkg/ext-go/cengine/ledger` binds ledger's native volume operations. Snapshot archives remain `src/ctx/system/device/image` (`src/ctx/system`, from v0.3.0) |

`res/graph` is the one path of this repository that is reused by a different module. Its tags v0.1.0
and v0.1.1 (v0.1.1 carries `// Deprecated: use github.com/webong/ext/src/ctx/system.`) belong to a module that was
renamed to `src/ctx/system` before anyone used it, which is why the rule that a published path is not reused
protects no consumer here. The new module starts at v0.2.0, above the old tags, and its `go.mod` carries no
`Deprecated` line (Go reads deprecation from the latest version). The same happened to `pkg/plugin-go`, whose
v0.2.0 is the umbrella. `res/graph` v0.2.0 and `res/system` v0.3.0 (the regrouped packages; breaking import
paths) are not tagged yet; until they are, `go.work` resolves those two versions to the workspace copies.
`res/graph` requires `src/ctx/system` and `src/ctx/system` never requires `res/graph`, so the layers are `src/ctx/system`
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
of the umbrella takes the fixed engine and the new API. `wasm`, `hashicorp`, `src/ctx/system` and the adapters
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
dependency order, so one commit carries every tag. [Releasing a round](#releasing-a-round) says how.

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

### Releasing a round

A tag can never be moved or reused, and a `go.sum` that records the wrong hash of a sibling makes every
checkout of the dependent module unbuildable, so a round is rehearsed before the first tag and verified
against the published bytes layer by layer. The scripts below live in `scripts/`; they need only bash, git,
awk, sed and Go, and run from a clean checkout on macOS and Linux. Each starts with a comment saying what it
checks. They take a **versions file** of `module version` lines (the module is a directory relative to the
repository root, for example `pkg/plugin-go/contract v0.4.0`; `#` starts a comment).

1. **Scope.** Include only published Go modules in the versions file. Adapter
   modules ship through the Ext package registry. Tag a module only if its own bytes changed, plus a thin umbrella whose `go.mod` must pin the
   modules that did. A module whose bytes did not change keeps its tag and keeps working. Choose a minor
   version for new API or a behavioural break (this is 0.x), a patch otherwise.
2. **Layers.** `scripts/release-layers.sh VERSIONS` prints the dependency layers: a module sits one layer above
   the highest listed module it requires.
3. **Pins and checksums.** `scripts/release-pins.sh VERSIONS` bumps every requirement on a listed module to its
   release version and records the true hashes in each `go.sum`, layer by layer, by resolving the lower layers from
   a throwaway repository with the real go toolchain. Bump product module requirements
   (`src/ctx`, `src/ctn`, `src/cto`) with `go mod edit -require` when they consume
   changed libraries. A listed module that another workspace module requires at its release
   version has no tag yet, so the go command cannot read its `go.mod` and every
   workspace build fails with `unknown revision`, on every platform. For such a module
   (in v0.5.0, `cengine`, required by the umbrella), add a version-pinned
   `replace <module> <version> => ./<dir>` to `go.work`. It must carry the version: Go rejects a workspace
   module replaced at all versions. Remove the line in the commit after the last layer is tagged. Update the
   docs and READMEs, commit, open a pull request, and merge it as a merge commit once its checks pass; check
   that the merged tree equals the prepared one.
4. **Two independent hash checks on the commit you will tag.** Both must report 0 mismatches.
   `scripts/release-rehearse.sh -o WANT VERSIONS REVISION` tags every module in a throwaway repository and lets
   `go mod download` compute each hash, which is the code path the module proxy runs.
   `scripts/release-treehash.sh VERSIONS REVISION` computes them from the git tree with
   `zip.CreateFromVCS`. The two share no code, so agreement rules out a mistake in either.
   `scripts/release-standalone.sh VERSIONS REVISION` then builds every listed module on its own from that
   commit (`go vet` on linux, darwin and windows, and `go mod tidy -diff`, with the workspace off and a read-only
   `go.mod` and `go.sum`), resolving the round's modules from the throwaway repository. It is the check
   `check-standalone-modules.sh` makes after tagging, made while a failure can still be fixed.
5. **Tag, one layer at a time.** `scripts/release-layer.sh --push VERSIONS WANT LAYER REVISION` creates the
   annotated tags on the merged commit, pushes them in one atomic push, and compares the published zip hash and
   `go.mod` hash with `WANT`, once from the remote with `GOPROXY=direct` and once from `proxy.golang.org`. Without
   `--push` it only prints what it would tag. After each layer run
   `STANDALONE_ONLY="<the layer's modules>" scripts/check-standalone-modules.sh`, which builds and tidies them from
   the published tags with the workspace off. **Stop at the first difference**; tell whoever depends on the round,
   and fix the cause with a new version, not a retag.
6. **After the last layer.** Run `STANDALONE_ALLOW_SKIPS=0 scripts/check-standalone-modules.sh` for every module, and build a clean module
   that requires the released versions with the default checksum database.

The standalone script fails on skipped modules by default. Only development checks may use
`STANDALONE_ALLOW_SKIPS=1` while sibling versions are unpublished; such a pass is not release
approval. Modules explicitly listed in `STANDALONE_ONLY` are always required, even with that opt-in, and
missing modules or product modules in that list fail instead of silently disappearing.

The zip layout is the reason for the two checks. The module proxy, and `zip.CreateFromVCS`, add the repository's
root `LICENSE` to the zip of a module that lives in a subdirectory and has no `LICENSE` of its own. A zip built
any other way (for example `zip.CreateFromDir` over the directory) lacks it, so its hash is one no proxy will
ever serve; recording that hash in a `go.sum` is what made 28 tags of the first round unbuildable on their own.
Hashes must therefore come from the go toolchain or from `zip.CreateFromVCS`, never from a hand-built zip. Use a
fresh module cache whenever a version is rehearsed twice (Go indexes cache directories by path and assumes they
never change); the scripts do. Because tags are immutable, anything wrong in a published layer is superseded by a
new version, which is why each layer is verified before the next one is tagged.

### Deprecating the old modules

Each old module gets one final tag whose `go.mod` carries a deprecation comment above
the `module` line, then no further tags:

| Old module | Final tag content | Points to |
| --- | --- | --- |
| `pkg/plugin` | `// Deprecated: use github.com/webong/ext/pkg/plugin-go/contract.` | `pkg/plugin-go/contract` |
| `pkg/plugin-cshared` | `// Deprecated: use github.com/webong/ext/pkg/plugin-go/cengine.` | `pkg/plugin-go/cengine` |
| `pkg/plugin-wasm` | `// Deprecated: use github.com/webong/ext/pkg/plugin-go/wasm.` | `pkg/plugin-go/wasm` |
| `pkg/plugin-hashicorp` | `// Deprecated: use github.com/webong/ext/pkg/plugin-go/hashicorp.` | `pkg/plugin-go/hashicorp` |
| `pkg/graph` | `// Deprecated: use github.com/webong/ext/src/ctx/system.` (v0.1.2; v0.1.1 named `res/graph`, which was then renamed) | `src/ctx/system` |
| `res/graph` | `// Deprecated: use github.com/webong/ext/src/ctx/system.` (v0.1.1) | `src/ctx/system` |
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
Frozen SQL fixtures continue to verify the native SQLite backend.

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

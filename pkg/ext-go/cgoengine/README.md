# Go plugin API

`github.com/webong/ext/pkg/ext-go/cgoengine` holds the Go bindings of the C libraries in `lib/`,
one package each. It carries no C and has no root package.

Import `github.com/webong/ext/pkg/ext-go/cgoengine/pledge` (package `pledge`): the Go entry point to the ext plugin engine. One API, two builds:

- **C engine.** With the `ext_cengine` build tag and cgo (Linux, macOS, and
  Windows with MinGW-w64) the engine functions run in the shared C engine in
  `lib/pledge`.
- **Shared-library driver.** Other builds open the canonical C host through
  `cengine/pledge`, using `EXT_PLEDGE_LIBRARY`, an embedded copy, or `ext-lib`
  beside the executable. `CGO_ENABLED=0` needs no compiler but still needs that
  library. A missing library fails explicitly. Guests remain language-native.

`CEngine` is true for both host drivers.

The data model (`Descriptor`, `Request`, `Response`, `Identity`, the `Err*`
classes, `Backend`, `BackendProfile` and the contract helpers) is `pkg/ext-go/engine`'s,
re-exported so a program imports this package alone. The common API is `Open`,
`OpenProcess`, `Session`, `NewGuest`, `Guest`, `NewRegistry`,
`GuestFromRegistry`, `ResolveRoute`, `ValidateSchema`, `CheckSchema`,
`DirectoryDigest`, `ArtifactDigest` and `SHA256`. Subpackages:

- [`host/commandscope`](host/commandscope): reviewed dependency snapshots and an
  authenticated shell-call broker. `Run` executes a reviewed artifact through the
  same native process nodes (`cengine/pledge/processgraph`); consumers supply selection and
  authorization policy.
- [`packages`](packages): validate, resolve and verify `ext.io/v1` manifests.
- [`pledge/linked`](pledge/linked): the cgo driver of the engine's library interface, for
  `cengine/pledge.BindInterface` (build tag `ext_pledge_cgo`; headers and library come from
  `CGO_CFLAGS` and `CGO_LDFLAGS`). Unlike the `ext_cengine` binding it is a transport only.
- [`host`](host): open an installed package as a running plugin, over the engine's process runtime
  and sessions.
- [`host/store`](host/store): the installed package store, with layered roots, `Verify` and
  `ListUnverified` (a manifest-only listing that hashes nothing; the result is unverified, see the
  [listing installed packages](#listing-installed-packages) below), routed through the engine's digests and
  validation. It is the only package store in Go: the pure-Go one was removed on 2026-12-16. `Download` and
  `ExtractArchive` are Go here, since the engine leaves fetching to its caller.

The old `engine/plugin/host` package has moved to `host`, which runs C-owned sessions and registry
routes.
The store APIs remain separately importable.

Manifest validation and plan resolution in the C engine are bounded by the manifest size: they sort
instead of comparing every pair, and a directory digest stops at 250,000 files or 64 MiB of path text
(`EXT_PLEDGE_INVALID`). Earlier versions took minutes on a 4 MB manifest; see `lib/pledge/services.md`.

The module depends on `core`, `engine` and `cengine`. `Host`, `Streams`, `Instances`, `NewProcess`
and `NewLaunch` are engine-only and need the C engine build.

## Packages

| Package | Role |
| --- | --- |
| `cgoengine` (this package) | The entry point: re-exports the data model; sessions, guests, digests and routes on the C engine or in pure Go |
| `engine` | The pure-Go engine and the portable contract: descriptors, requests, responses, errors, validation, selection, requirements, the pure-Go session and guest, and the adapter process protocol |
| `packages` | Validate, resolve and verify `ext.io/v1` manifests |
| `store` | The installed package store under a caller-supplied root, with layered roots and `Verify` |
| `host` | Opens an installed package as a running plugin and calls it by dotted method name |
| `packagekit` | The `ext.io/v1` manifest, dependency resolution and authoring helpers |
| `author`, `schema`, `jsonschema`, `stream`, `instance`, `capability` | Typed authoring, the manifest schema vocabulary, bounded JSON Schema validation, pull streams, instances and the configuration and health helpers |
| `process`, `jsonline`, `inprocess`, `nativego` | Runtime backends: child process over JSON lines, the JSON-line transport, trusted in-process endpoints, native Go plugins |
| `interop`, `bridge` | Route resolution and bridges between backends |
| `RunPackage`, `PrepareAdapter` | Run an installed package's operation once, or lay out an adapter invocation (lib/pledge's `package_run` and `adapter_invocation`) |
| `plugintest` | Shared conformance fixtures |

Runtime backends that own a heavy runtime stay outside the engine module:
[`pkg/ext-go/hashicorp`](../hashicorp/README.md) owns go-plugin, net/rpc and
gRPC, while [`pkg/ext-go/wasm`](../wasm/README.md) binds its wazero implementation
to the [`pkg/ext-go/core/wasm`](../core/wasm/README.md) contract and the plugin engine.
The portable C engine is [`lib/pledge`](../../../lib/pledge/README.md), and the shared conformance
fixtures are in `lib/pledge/testdata`.

## Building with the C engine

```sh
cmake -S lib/pledge -B /tmp/ext-cengine -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/ext-cengine --target ext_pledge_host_static
CGO_LDFLAGS='-L/tmp/ext-cengine' \
  go build -tags ext_cengine ./pkg/ext-go/cgoengine/pledge/examples/host
```

Static linkage is the default. To use the optional shared library, enable
`EXT_BUILD_SHARED` in CMake, add the `ext_cengine_shared` Go build tag and configure
the dynamic loader's library path. See the [engine guide](../../../lib/pledge/README.md)
for lifecycle, ownership, backend extension and current limitations.

- [`plugin/examples/host`](plugin/examples/host/main.go): host using the C engine.
- [`cshared/guest`](cshared/guest/guest.go): Go guest lifecycle for the public
  C plugin ABI; does not depend on the C host engine or its build tag.

The default build loads the canonical C host and package store through purego.
The `ext_cengine` build links C through cgo. Neither silently falls back to a Go
host or package store. The Go reference store adapter is compiled only in tests
for [shared-engine parity](../../../docs/plugin-engine-parity.md).

## Shared engine APIs

- `Open` provides C-owned session admission, calls, cancellation, observation and
  drain with existing Go runtime backends. Caller context values are preserved.
- `NewRegistry` and `GuestFromRegistry` provide typed authoring with C schema
  evaluation. `author.Call` also uses C schemas with a C-backed Host/Session.
- `NewInstances` binds Go factories to C revisions, replacement and leases.
- `NewStreams` binds Go readers to C scope, sequencing, capacity and expiry.
- Package validation/selection/resolution, route resolution, schemas, SHA-256,
  artifact verification and directory digests delegate to shared C services.

Backend, policy and resource callbacks remain Go application code. Their errors
are retained locally when the call carries a Go context; guest responses still
sanitize private failures. Resources require explicit close; guest/low-level host
handles require destruction after their users have joined.

## Building the C engine build

This module carries no C, and the default build uses none. For the C engine build, bring the
engine into the project from its release and point cgo at it:

```sh
ext bundle fetch -lib ext_pledge -driver cgo   # internal/extlib/pledge: include/ and lib/
CGO_CFLAGS="-I$PWD/internal/extlib/pledge/include" CGO_LDFLAGS="-L$PWD/internal/extlib/pledge/lib/<goos>_<goarch>" \
  go build -tags ext_cengine ./...
```

Inside this repository, the scripts give it `lib/pledge/include` and a CMake build of `lib/pledge`.

## Driver and backend boundaries

This module preserves its plugin API, build tags, and current implementation
selection: the tagged cgo build links the C engine, while the default build uses
the shared native host and store through `cengine/pledge` and the described C
interface. A missing native library is an error, never a Go implementation fallback.

A driver describes this access to the C library. Yaegi, WASM, and HashiCorp are
plugin backends: they describe guest execution and consume `engine/plugin` types,
which retain identity through the existing `engine/plugin` aliases.

## The package store

`host/store` owns installation, replacement, removal, and verification for sealed
packages, through the engine. `CopyOptions.PreserveExecutableArtifacts` is an explicit option for
hosts whose packages include executable helpers outside the declared entrypoint;
ordinary installs keep those files non-executable.

### Installing from a pinned archive

`Store.InstallArchive` installs a package, or upgrades the installed one of the same ID, from a
zip, `.tar.gz` or plain tar named by a local path or an HTTPS URL and pinned by its SHA-256:

```go
installed, err := s.InstallArchive(ctx, store.Archive{
    Source: "https://example.com/releases/reader-1.2.0.tar.gz",
    SHA256: "…", // required
    ID:     "example/reader", // optional: the package the archive must hold
}, store.ArchiveOptions{})
```

The format is read from the content, not the name, and an unrecognized one is `ErrUnsupported`.
Formats that need a dependency (zstd, xz) are not supported. The archive is checked against the digest before
anything is extracted; extraction is bounded by the store's `Limits` (`MaxArchiveBytes`,
`MaxTreeFiles`, `MaxTreeBytes`, `MaxArtifactBytes`) and refuses links, special files, absolute paths
and paths that leave the destination. The manifest may sit at the top of the archive or in one
top-level directory. What was extracted is then installed like a directory, so it is verified
against its manifest.

A successful install writes a `Receipt` (`Store.Receipt`) under `.receipts` in the root: the archive
digest and the package revision it produced. A repeated call with the same digest returns the
installed package without reading or downloading the archive, once that package has verified again.

`Download`, `NewDownloadClient` and `ExtractArchive` are the same steps on their own. The default
client follows at most `MaxDownloadRedirects` redirects, to HTTPS URLs without user information or a
fragment only, and removes `Authorization`, `Cookie` and `Referer` from a redirected request; pass
your own through `ArchiveOptions.Client`. The store runs the install in the C engine
(`ext_pledge_store_install_archive`: the digest check, the extraction, the install or upgrade and the
receipt), which the other language bindings share; it downloads an HTTPS source in Go first, since the
engine leaves fetching to its caller. `ExtractArchive` and `Download` are Go.

What an archive install and a download must do is fixed as fixtures every language's store runs:
`lib/pledge/testdata/v1/archive-cases.json` with the archives beside it, and `download-cases.json`.
`TestArchiveCases` and `TestDownloadCases` hold the store to them;
`EXT_UPDATE_FIXTURES=1 go test -run TestWriteArchiveFixtures ./pledge/host/store` rewrites them.

### The package manifest

A package directory holds `plugin.json`, the `ext.io/v1` manifest, and exactly the artifacts it lists
(`store.ManifestName`). A `package.json` is an ordinary file there: ship one as an artifact, or carry a Node
tree with its own. Manifests named `package.json`, as in releases before v0.4.0, are not read.

### Listing installed packages

`host/store` has two ways to enumerate a root. `List` and `Load` verify every package, hashing each
artifact, and fail closed on the first bad one. `ListUnverified` (also on `store.NewLayered`) reads
only each package's manifest, so its cost does not depend on artifact size, and reports packages it
could not read as `Check` values beside the good ones instead of failing the whole listing:

```go
packages, problems, err := s.ListUnverified()
for _, p := range packages {
    fmt.Println(p.Name(), p.Version(), p.Supports("example.read", "v1"), p.IsExecutable())
}
for _, c := range problems { // every c.Err is non-nil
    log.Printf("%s (%s): %v", c.ID, c.Directory, c.Err)
}
```

The result is **unverified**: use it to show what is installed, never to launch it. Content is checked
only by `Installed.Verify`, `host.Open` and `ArtifactPath`, against the manifest read at listing time,
and `host.Open` refuses a package whose content changed. With a 20,000-file tree package installed a
listing takes about 80 microseconds where `List` takes 1.7 s.

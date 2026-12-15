# ext, in C++

`bin/cmd` is the C++ implementation of the `ext` command: the same CLI as
[`cmd/ext`](../../cmd/ext), built with CMake on the canonical C engine in
[`lib/plugin`](../../lib/plugin). It is the path to an `ext` that is one native
binary with no Go runtime.

It reimplements nothing the engine owns. Package stores, digests, archive
extraction, trust records, dependency planning, the execution graph and process
supervision are `lib/plugin`, reached through its described interface
(`ext_plugin_open` / `ext_plugin_call`). This code chooses policy (what is trusted,
what a guest inherits, which source runs a command) and presents output.

It shares `EXT_HOME` with the Go `ext`: the package store and the trust ledger are the
engine's own files, so a package installed or trusted by one is seen by the other
(checked both ways), and `ext package list` prints the same table.

## Build and test

```sh
cmake -S bin/cmd -B build/ext-cli -DCMAKE_BUILD_TYPE=Release
cmake --build build/ext-cli
ctest --test-dir build/ext-cli --output-on-failure
build/ext-cli/ext help
```

`-DEXT_CLI_BUILD_SHARED_ENGINE=ON` also builds the shared engine and places it in
`ext-lib/` beside the executable, where the release bundle puts it. The CLI links the
engine statically for its own use; the shared copy is what it hands to guests as
`EXT_PLUGIN_LIBRARY`. `-DEXT_VERSION=x.y.z` sets the version `ext version` reports.

The tests are plain C++ (no framework): unit tests for the JSON value, registry, config
and dispatch; `support_test` (SHA-256 vectors, URL and archive-path rules, Go-compatible JSON
text); `package_test` and `source_test` against the real engine (sources, catalog import, zip
round trip, bundle install and resume); and three end-to-end scripts on the real binary:
`tests/e2e.sh` (a real guest process, a Python script on `pkg/ext-python`: install,
not-run-until-trusted, trust, output and exit codes, pins, interrupt, revoke, remove),
`tests/e2e_source.sh` (`ext source` and `ext bundle` through the CLI), `tests/e2e_resource.sh`
(a Python guest serving `ext.resource/v1`, and `install --manifest`) and `tests/e2e_bridge.sh`
(a relayed guest, the allow list, configuration review, interrupt, backend lifetime) and
`tests/e2e_download.sh` (real TLS to a local server with a self-signed certificate: redirects,
the https-only redirect rule, the size cap, an untrusted server, no file left on failure).
CI runs the same build and `ctest` as the `base/cmd` area (`scripts/ci/jobs/base/cmd.sh`), on Linux and macOS.

HTTPS downloads use the system's **libcurl**, found by CMake when it is there (nothing is
vendored). Without it ext still builds, and anything that needs the network says so and
fails; `file` installs, sources over local paths and bundles of local archives do not
need it.

## Layout

| File | Role | Go counterpart |
| --- | --- | --- |
| `src/app.cpp` | dispatch: `help`, `version`, `commands`, `which`, `install`, `package`, `--source` | `internal/app` |
| `src/registry.cpp` | commands by source, pins, typo suggestions | `internal/registry` |
| `src/config.cpp` | `ext.json` (strict: unknown fields are errors) | `internal/config` |
| `src/engine.cpp` | the engine's JSON interface and its event pump | `nativeplugin`, `cengine/library` |
| `src/package.cpp` | store, trust ledger, `ext.command/v1` declarations | `pkgcmd`, `host/trust` |
| `src/plan.cpp` | dependency plan, replacement and removal checks | `pkgcmd/plan.go` |
| `src/discover.cpp` | registers commands of trusted and bundled packages | `pkgcmd/discover.go` |
| `src/command_graph.cpp` | runs a package command on the execution graph | `pkgcmd/socket.go` |
| `src/manage.cpp` | `ext package ...`, archive preview | `pkgcmd/manage.go`, `preflight.go` |
| `src/source.cpp` | `ext source`: snapshots in `sources.json`, catalog import, selection | `sourcecmd` |
| `src/peer.cpp`, `src/publication.cpp`, `src/execution.cpp` | live peers, ledger publication, the execution graph | `nativeplugin`, `resourcecmd` |
| `src/serve.cpp`, `src/index.cpp`, `src/graph.cpp`, `src/relay.cpp`, `src/adapter.cpp`, `src/author.cpp` | `package serve \| index \| graph`, the relay, adapter projection, pack/build/test/doctor | `pkgcmd` |
| `src/bridge.cpp` | `ext bridge`: JSON-line relay of a pinned backend | `bridgecmd` |
| `src/resource.cpp` | `ext resource`: providers, list, inspect, call, grants | `resourcecmd` |
| `src/bundle.cpp` | `ext bundle plan \| inspect \| install` with the resume journal | `bundlecmd/bundle.go` |
| `src/download.cpp`, `src/url.cpp` | https-only fetch (libcurl), URL resolution and policy | `store.Download` |
| `src/zip.cpp`, `src/sha256.cpp`, `src/fsutil.cpp`, `src/lock.cpp` | store-zip writer, digest, files and locks | |
| `src/json.cpp` | a small JSON value (strict parse, ordered objects) | `encoding/json` |

## What is ported

Ported and checked against the Go `ext`:

- `help`, `version`, `commands`, `which`, `--source`, pins in `ext.json`, "did you mean".
- `ext package install | upgrade <dir>`, `install | upgrade <archive> --sha256 <digest>` (local
  file), `trust`, `untrust`, `remove [--force]`, `list`, `inspect`, `verify`, `plan
  [--without | --with]`, and `install | upgrade --source <name>`. An archive, local or
  `https://`, is extracted into a scratch store first so its effect on the installed set is
  previewed before anything is published.
- `ext source add | list | inspect | refresh | remove | import-catalog`. `sources.json`
  and the catalog names and archives it writes are byte-compatible with the Go `ext`: a source
  imported by one is listed, refreshed and installed from by the other.
- `ext package install | upgrade <dir> --manifest <path>`: a package whose manifest is not
  at `ext.json` is copied (regular files and directories only; a link is refused rather than
  followed), the manifest moved to the managed path, and the normal install checks run.
- `ext resource providers | list | inspect | call [--allow-dependency <grant>]...`: offline
  discovery from the manifests, then bounded live calls through the execution graph under the
  writer lock, with the package approval, explicit reverse-call grants, response validation
  and SIGINT cancellation of the Go `ext`. Output and exit codes were compared with the Go
  `ext` on its own `resourceguest` fixtures (paging, inspect, call, every error path,
  cancellation that stops the provider, a three-package graph where a reverse call needs a
  grant at each hop).
- `ext bridge --config <path>` with a JSON-line frontend and a JSON-line backend: the reviewed
  configuration (strict keys, descriptor and allow list checked against each other, executable
  pinned by SHA-256) is read, the backend runs as an engine host session, and the hello,
  request and response frames are relayed with the allow list, `invalid_request` for off-contract
  requests, remote errors passed through, and an interrupt or a host that disconnects cancelling
  the call in flight. Frames, exit codes and error lines were compared with the Go `ext` (the
  descriptor is re-marshalled in Go's member order), and the backend dies with the bridge, also
  when the bridge is killed. One process serves, where the Go `ext` starts a supervising worker;
  the engine's process backend provides the parent-death guard. Where the Go `ext` hangs on a
  protocol error with its input still open, this one exits 1.
- `ext bundle plan | inspect | install`. The plan, digest, journal and output are
  byte-identical to the Go `ext`'s for a bundle of packages, and an interrupted install resumes.
- `ext package pack | build | test | doctor`. `pack <dir>` seals the declared artifacts for one
  target into a new zip (never overwriting), `pack --descriptor` seals one executable into a
  directory, `build` runs an explicit command (never a shell) in a copy of the source and
  packs the result, `test` checks without writing, and `doctor` reports an installed package.
  The sealed manifests, default revisions and error lines were compared with the Go `ext`
  and match, the manifests byte for byte. The zip holds its files uncompressed (no deflate
  is vendored), so its bytes differ from the Go `ext`'s, though it installs and verifies the same.
- `ext package serve <id> <contract>@<version>` publishes one contract of an installed package
  as a live peer in the ledger until interrupted (exit 0), and `ext package graph migrate
  --store <path> [--backend file|sqlite]` migrates a graph store. `ext package index` writes a
  registry index from archives, byte-identical to the Go `ext`'s.
- Live peers and ledger publication. A graph (`ext resource`, a package command, `serve`) is
  published to the ledger in `ext.execution.<hash>` as the Go `ext` records it, apart from
  process ids, and a peer advertised in the ledger by any process satisfies a `requires` or
  an `--allow-dependency` grant (checked against the Go `ext` in both directions).
- Adapter dependency projection (`ctx.adapter/v1` metadata, share spaces and legacy
  per-platform dependencies) for bundles, plans and requirement checks.
- The command-scope relay: with `EXT_SCOPE_ADDR` and `EXT_SCOPE_TOKEN` set, `ext` sends its
  arguments, stdin and settings to the broker and mirrors the reply (request bytes identical
  to the Go `ext`'s).
- Discovery of installed (trusted) and bundled (`ext-packages/` beside the executable)
  packages, with the same notes `ext commands` prints for what was skipped.
- Running a command, exercised by `tests/e2e.sh` and by running the Go `ext`'s own fixture
  guest: review and trust of the reachable packages under the writer lock, private
  snapshots, progress output on stdout/stderr, exit codes, the caller's working directory,
  and interrupt (the guest and ext both stop).

Implemented from the Go code but **not yet exercised by any test**, because they need a
guest that speaks the command-socket handshake: `transport: "socket"` commands with
inherited standard streams, `fdFlags` descriptors beyond the flag parsing (which is
unit-tested), the environment guests receive (`EXT_PLUGIN_LIBRARY`, `EXT_LEDGER_LIBRARY`,
`EXT_COMMAND_*`, the `ext/ctx` host variables), the exit code 141 of a closed pipe, and
dependency checks at launch for packages with `requires`. Treat them as unverified.

## Not yet ported

These answer with a clear "not yet available" message instead of a wrong result:

- The HashiCorp (go-plugin gRPC and net/rpc) half of `ext bridge`, as frontend or backend: it
  needs go-plugin, so a configuration that selects one is refused with a message saying so.
- `ext bundle fetch | bind` and a bundle's `native` jobs: they generate Go source and Go
  package names, so they stay with the Go `ext` (a bundle with native jobs is refused, not
  half installed).
- Adapter sources (`adapter.LoadSource`) and adapter activation: installing or trusting an
  adapter source directory stays with the Go `ext` (`ext package` / `ext ctx adapter`).
- Self-bootstrapping of the shared engine from an embedded citation. The Go `ext`
  downloads the pinned release when `ext-lib/` is missing; this one does not, and passes
  `EXT_PLUGIN_LIBRARY` to guests only when it can find a shared engine.
- Windows: the sources avoid POSIX-only calls where they can, but running package
  commands (pipes, descriptors, handles) is POSIX-only for now and says so.

`ext package inspect` prints the manifest as the engine returns it, so key order can
differ from the Go output.

Digests of sources and bundles are taken over Go's compact JSON text (`Json::dump_go`: `<`,
`>`, `&` and U+2028/9 escaped, key order kept). A number written in a form Go re-renders
(`1.0`, `1e3`) in a manifest could therefore digest differently from the Go `ext`; the
manifests in use have none, and the fixtures above agree byte for byte. The download code
refuses http, credentials, fragments, more than five redirects and any redirect that leaves
https, but TLS itself is libcurl's: on macOS that is the platform's own TLS stack.

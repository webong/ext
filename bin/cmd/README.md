# ext, in C++

`bin/cmd` is the `ext` command: a native binary built with CMake on the canonical C engine in
[`lib/pledge`](../../lib/pledge) and the ledger in [`lib/ledger`](../../lib/ledger).

It reimplements nothing the engine owns. Package stores, digests, archive extraction, trust
records, dependency planning, the execution graph and process supervision are `lib/pledge`,
reached through its described interface (`ext_pledge_open` / `ext_pledge_call`). This code chooses
policy (what is trusted, what a guest inherits, which source runs a command) and presents output.

It keeps its state in `EXT_HOME` (the package store and the trust ledger are the engine's own
files).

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
`EXT_PLEDGE_LIBRARY`. `-DEXT_VERSION=x.y.z` sets the version `ext version` reports.

The tests are plain C++ (no framework): unit tests for the JSON value, registry, config,
dispatch, governance (`govern_test`) and privilege grants (`privilege_test`); `support_test` (SHA-256 vectors, URL and archive-path rules, HTML-safe JSON
text); `package_test` and `source_test` against the real engine (sources, catalog import, zip
round trip, bundle install and resume); and end-to-end scripts on the real binary:
`tests/e2e.sh` (a real guest process, a Python script on `pkg/ext-python`: install,
not-run-until-trusted, trust, output and exit codes, pins, interrupt, revoke, remove),
`tests/e2e_source.sh` (`ext source` and `ext bundle` through the CLI), `tests/e2e_resource.sh`
(a Python guest serving `ext.resource/v1`, and `install --manifest`), `tests/e2e_bridge.sh`
(a relayed guest, the allow list, configuration review, interrupt, backend lifetime),
`tests/e2e_download.sh` (real TLS to a local server with a self-signed certificate: redirects,
the https-only redirect rule, the size cap, an untrusted server, no file left on failure), `tests/e2e_peer.sh`
(serving a contract as a live peer, trust that follows it, graph migration and the command-scope relay),
`tests/e2e_author.sh` (pack, build, test, doctor and index), `tests/e2e_library.sh` (gzip and tar decoding
checked against Python, a library fetched over local TLS, bundle native jobs and `bundle fetch|bind`),
`tests/e2e_inventory.sh` (`ext package inventory` scan and view), `tests/e2e_resolve.sh`
(`ext package claims` and `resolve`), `tests/e2e_launcher.sh` (launcher installation and cleanup),
and `tests/e2e_products.sh` (confirming products are standalone programs, not `ext` commands).
CI runs the same build and `ctest` as the `base/cmd` area (`scripts/ci/jobs/base/cmd.sh`), on Linux and macOS.

HTTPS downloads use the system's **libcurl**, found by CMake when it is there (nothing is
vendored). Without it ext still builds, and anything that needs the network says so and
fails; `file` installs, sources over local paths and bundles of local archives do not
need it.

## Layout

| File | Role |
| --- | --- |
| `src/app.cpp`, `src/main.cpp` | dispatch: `help`, `version`, `commands`, `which`, `install`, `package`, `--source` |
| `src/registry.cpp`, `src/config.cpp` | commands by source, pins, typo suggestions; `ext.json` (strict) |
| `src/engine.cpp` | the engine's JSON interface and its event pump |
| `src/package.cpp`, `src/plan.cpp` | store, trust ledger, `ext.command/v1` declarations; dependency plans |
| `src/discover.cpp`, `src/command_graph.cpp` | registers commands of trusted and bundled packages; runs one on the execution graph |
| `src/manage.cpp`, `src/author.cpp`, `src/index.cpp`, `src/graph.cpp`, `src/serve.cpp` | `ext package` lifecycle, authoring, indexing, graph migration and serving |
| `src/inventory.cpp`, `src/resolve.cpp`, `src/govern.cpp`, `src/privilege.cpp`, `src/launcher.cpp` | `ext package inventory`, `claims`, `resolve`, `govern`, `grant`/`revoke`, and `ext.launcher/v1` shims |
| `src/peer.cpp`, `src/publication.cpp`, `src/execution.cpp`, `src/ledger.cpp` | live peers, ledger publication, the execution graph |
| `src/source.cpp`, `src/bundle.cpp`, `src/native.cpp` | `ext source`; `ext bundle` with its resume journal and native jobs |
| `src/libcmd.cpp`, `src/fetchlib.cpp`, `src/citation.cpp`, `src/targz.cpp`, `src/bindgen.cpp` | `ext bundle fetch \| bind`: library citations, verified downloads, tar.gz reading, binding generation |
| `src/nativelib.cpp` | finds (or downloads, from the pinned citation) the libraries handed to programs |
| `src/bridge.cpp`, `src/resource.cpp`, `src/relay.cpp` | `ext bridge`, `ext resource`, the command-scope relay |
| `src/download.cpp`, `src/url.cpp` | https-only fetch (libcurl), URL resolution and policy |
| `src/zip.cpp`, `src/sha256.cpp`, `src/fsutil.cpp`, `src/home.cpp`, `src/lock.cpp`, `src/json.cpp`, `src/canonical.cpp`, `src/text.cpp` | store-zip writer, digest, paths, files and locks, ordered/canonical JSON and text helpers |

## What it does

- `help`, `version`, `commands`, `which`, `--source`, pins in `ext.json`, "did you mean".
- `ext package install | upgrade <dir>`, `install | upgrade <archive> --sha256 <digest>`,
  `trust`, `untrust`, `remove [--force]`, `list`, `inspect`, `verify`, `plan [--without | --with]`,
  `install | upgrade --source <name>` and `--manifest <path>`. An archive, local or `https://`, is
  extracted into a scratch store first so its effect on the installed set is previewed before
  anything is published.
- `ext package pack | build | seal | test | doctor`: `pack <dir>` seals the declared artifacts for one
  target into a new zip (never overwriting), `pack --descriptor` seals one executable into a
  directory (sealing, the digests and the revision, is lib/pledge's `package_seal`; ext copies the
  declared files into a private directory and writes the sealed manifest), `seal <dir>` seals the
  template in a directory in place for one target (`--version` records the identity's version), which
  is how a build seals what it just built, `build` runs an explicit command (never a shell) in a copy of the source and packs
  the result, `test` checks without writing and `doctor` reports an installed package. The zip
  holds its files uncompressed (no deflate is vendored).
- `ext package serve <id> <contract>@<version>` publishes one contract of an installed package as a
  live peer in the ledger until interrupted; `ext package graph migrate --store <path>
  [--backend file]` migrates a graph store; `ext package index` writes a registry index.
- Live peers and ledger publication: a graph (`ext resource`, a package command, `serve`) is
  published to the ledger in `ext.execution.<hash>`, and a peer advertised in the ledger by any
  process satisfies a `requires` or an `--allow-dependency` grant.
- `ext source add | list | inspect | refresh | remove | import-catalog`.
- `ext resource providers | list | inspect | call [--allow-dependency <grant>]...`: offline
  discovery from the manifests, then bounded live calls through the execution graph under the
  writer lock, with the package approval, explicit reverse-call grants, response validation and
  SIGINT cancellation.
- `ext bridge --config <path>` with a JSON-line frontend and backend: the reviewed configuration
  (strict keys, descriptor and allow list checked against each other, executable pinned by
  SHA-256), the backend as an engine host session, `invalid_request` for off-contract requests,
  and an interrupt or a disconnected host cancelling the call in flight.
- `ext package inventory [scan] [--installer N] [--scope ID] [--json]`: what each trusted installer
  adapter has put on this machine. `scan` runs an adapter's `inventory` through pledge's `package_run`
  (a private copy of the approved package, 30 seconds, 4 MiB), and the ledger's C functions validate, key and merge the
  report; the view reads the `ext.inventory.<installer>` namespaces and never runs an adapter. A
  failed, malformed or oversized run records the failure and changes no record.
- `ext package claims [scan]`, `ext package resolve`: record and query capability claims backed by
  observed installations, and resolve capability requirements (including version ranges, prereleases
  and `--package <id>` manifest requirements).
- `ext package grant | revoke` and `ext package inspect --grants`: record, revoke and inspect
  per-action elevation grants (`ext.grants/v1`) separately from package trust.
- `ext package govern <bind|unbind|bindings|rule|rules|drift|audit>`: bind consumer capabilities
  in `ext.govern`, pinned or following updates, set rules that require a pin or a version range
  (`rule set|unset`, `rules`), detect drift against `ext.inventory.*` and the installation's live
  paths, and audit package trust, elevation grants, privilege records, rules and bindings together
  ([govern](../../docs/govern.md)).
- `ext bundle plan | inspect | install`: the plan, digest and journal; an interrupted install
  resumes. A bundle's `native` jobs lay a pinned C library build out for a Go project under
  `<home>/artifacts/native/<target>`, publishing under a receipt so a destination a user changed
  is never replaced.
- `ext bundle fetch | bind`: `fetch -lib <name>` reads a library citation, downloads and verifies
  each target's build and lays out a Go package (cgo, purego or c2go); `bind -lib <name>` writes a
  typed Go binding from the description of a library's interface. Both find the module through
  `go env`, and write where the flags, `EXT_GO_DIR`, `ext-go.json` or the default
  (`internal/extlib/<library>`) say.
- Launchers: a package that declares `ext.launcher/v1` (named file artifacts) has them copied beside
  `ext` (or into `EXT_BIN_DIR`) when it is trusted, and removed on `untrust` and `remove`. A file ext
  did not install is never replaced; what ext wrote is recorded in `<home>/.package-launchers.json`.
  A launcher may be the package's own program (each product's is), up to 512 MiB.
- The command-scope relay: with `EXT_SCOPE_ADDR` and `EXT_SCOPE_TOKEN` set, `ext` sends its
  arguments, stdin and settings to the host's broker and mirrors the reply.
- Discovery of installed (trusted) and bundled (`ext-packages/` beside the executable) packages.
- Running a command: review and trust of the reachable packages under the writer lock, private
  snapshots, progress output, exit codes, the caller's working directory and interrupt.
- Finding the libraries programs load: `EXT_PLEDGE_LIBRARY` / `EXT_LEDGER_LIBRARY` / `EXT_AGENDA_LIBRARY`, else `ext-lib/`
  beside the executable, else the release pinned by the citations in `citations/` (embedded when
  ext is configured), downloaded once into the user cache unless `EXT_OFFLINE` is set.

Implemented but **not yet exercised by any test**, because they need a guest that speaks the
command-socket handshake: `transport: "socket"` commands with inherited standard streams, `fdFlags`
descriptors beyond the flag parsing (which is unit-tested), the environment guests receive
(`EXT_PLEDGE_LIBRARY`, `EXT_LEDGER_LIBRARY`, `EXT_AGENDA_LIBRARY`, `EXT_COMMAND_*`, `EXT_HOST_EXECUTABLE`), the exit code
141 of a closed pipe, and dependency checks at launch for packages with `requires`.

`tests/e2e_products.sh` builds ctx, ctn and cto and checks that none is an ext command: `ext` lists and
dispatches to none of them, each runs as its own program, ctn and cto seal (`ext package seal`), install and
trust as packages with no `ext.command`, and a changed executable is refused.

## What the host does not know

The host knows no product. It reads declared requirements, the contracts a package serves and the
trust of each, and nothing named for ctx, ctn, cto or any adapter: a package's own metadata is its
own, and programs reach one another through the plugin system. Every command is given
`EXT_HOST_EXECUTABLE` (where `ext` is), so a program that starts `ext` again can find it; a
product sets any other variable of its own.

## Not supported

- Any `ext bridge` frontend or backend but JSON lines (a HashiCorp go-plugin one, for example): a
  configuration that selects one is refused with a message saying so.
- Descriptors passed to a command by number (`extra_fds`) on Windows, where the engine has no such
  channel: a command that declares them is refused with a message saying so.

## Windows

The sources build for Windows (MinGW-w64; MSVC is untested) and use no POSIX-only calls outside
`src/platform.cpp`, which holds what differs: file facts without following links, directories,
signals, the pipes and null device a command's standard streams are, and running a build command in
a job object so nothing it started outlives it. The relay speaks Winsock. HTTPS downloads need
libcurl, as elsewhere; a build without it refuses `https:` sources and says so.

This path has only been compiled, never run: no Windows machine has exercised it yet, so treat it
as unverified until the `base/cmd` job has a Windows cell.

`ext package inspect` prints the manifest as the engine returns it.

Digests of sources and bundles are taken over compact JSON text (`Json::dump_go`: `<`, `>`, `&`
and U+2028/9 escaped, key order kept). A number written in a form that re-renders (`1.0`, `1e3`)
in a manifest could digest differently from its writer's text. The download code refuses http,
credentials, fragments, more than five redirects and any redirect that leaves https, but TLS
itself is libcurl's: on macOS that is the platform's own TLS stack.

# lib/ledger

The ledger in C: one library that Linux, Darwin (macOS and iOS) and Windows
programs embed, from any language with a C FFI, with nothing beyond the C library and the OS.
It is the ledger implementation; the contract is the data in
[`lib/ledger/testdata`](testdata), and this library is held to it.

Ledger implements storage and machine observations for the shared
[Ext graph model](../../docs/adr-ext-graph.md). Pledge (`lib/pledge`) uses that same model for
package and dependency facts; ledger accepts its schema and transaction without
depending on pledge or owning execution.

`store.migrate_namespace` takes a source namespace and a destination schema.
It publishes destination records with the same IDs, repoints live
`attributes.reference` records to the destination, then clears the source.
The operation uses ordinary store commits and resumes from the current graph.
For the package migration, see [Migrating package facts](../../docs/adr-ext-graph.md#migrating-package-facts).

| Part | State |
| --- | --- |
| Store | Done: `include/ext_ledger.h`, memory and file backends, the whole store contract |
| Object backends | `ext_ledger_backend`, the `objects.json` layout over it, collection, and an in-memory backend, for storage the program that links ledger supplies. The v1 file backend stays the default local store |
| Reader | Done: `ext_ledger_store_open_reader`, which never locks or writes, and the `ext-ledger` command |
| Recorder | Done for what it is given: `ext_ledger_recorder_open` and `ext_ledger_recorder_record`, shells, web origins, host inventory, processes and adapter contexts, held to `lib/ledger/testdata/recorder/v1` |
| Collectors | Done: `ext_ledger_collect` and `ext_ledger_recorder_scan`, through each kernel's own interface, so the recorder reads the machine itself |
| Private volumes | POSIX create, inspect and bounded remove use fd-relative, no-follow traversal through the described `volume_*` operations. Go binds them in `pkg/ext-go/cengine/ledger`; the caller selects paths and authorizes removal. |
| Mobile host resources | The C collector reads app-visible resources. Swift `ExtHostResources` in `pkg/ext-darwin` and Java `SystemResourcesObserver` in `pkg/ext-android` bind it and decode its wire record. The platform SDKs ship these bindings and the C library. |
| Supervisor | Done: `ext_ledger_supervisor_*`, checked by the native supervisor suite |
| Library interface | Done: `ext_ledger_open`, `ext_ledger_call`, `ext_ledger_close` and `ext_ledger_abi_version`, every object behind four functions, described by `interface.json` (`describe`) |

## Inventory reconciliation

The described library operations `inventory_validate`, `inventory_key` and
`inventory_plan` implement the version-1 inventory profile. They are available
through `ext_ledger_call(0, ...)` to C++, Go, and other hosts, including the
portable build. They invoke no adapters and choose no installer or namespace.

`inventory_plan` takes `{namespace, installer, snapshot, report, run}`. `run`
is `{status: "ok", at: "<RFC3339>"}` for a report, or
`{status: "failed", code: "<error code>", at: "<RFC3339>"}` with a null/omitted
report. It returns a desired snapshot retaining the input revision. Register the
inventory schema in the selected namespace, read its snapshot, call the planner,
then commit with `store.reconcile`. On `changed`, read again and recompute; never
apply a stale plan over newer observations.

The workflow of one installer's namespace is in the library too, so every host runs the same
rules over the same graph. `inventory_namespace` (library level, `{installer}`) returns the
namespace, `ext.inventory.<name>` or, for a name the ledger does not take as it is,
`ext.inventory.x-<first 16 bytes of its SHA-256 in hex>`, with the schema that registers it.
`inventory_record` (on a store, `{installer, report, run}`) registers the namespace, reads it,
plans and commits with a revision check, planning once more on `changed`; a null report records a
failed run. `inventory_view` (on a store, `{installer}`) returns whether the installer was
scanned, its last run and its scopes with their installations and instances. A host only runs the
adapters (the library invokes none) and renders what it gets back.

A complete scope replaces its records. Partial coverage only adds/updates;
missing scopes survive unless `all_scopes` explicitly closes the set. Failed runs
record their outcome without deleting observations. Identity, coverage validation,
and graph relationships execute in C. CTX supplies its schema/namespace and owns
scan scheduling and presentation. Portable Go report validation remains available
to adapter authors; it does not replace C validation at publication.

`ledger_inventory` runs the shared report, identity and publication fixtures from
`tests/fixtures/system/inventory/v1` directly through the C ABI. Go's publication
suite additionally applies those plans to memory and file stores.

## Platforms

| OS | Tested |
| --- | --- |
| macOS (arm64) | locally, with the address, undefined-behaviour and thread sanitizers |
| Linux | CI (`engine/ledger/posix`): GCC with the sanitizers |
| Windows | CI (`engine/ledger/windows`, `engine/ledger/windows-msvc`): MinGW-w64 and MSVC |
| iOS | built for devices and the simulator (`-DCMAKE_SYSTEM_NAME=iOS`); every test passes in the iOS 18 simulator (`xcrun simctl spawn`) |
| Android | built with the NDK (arm64-v8a, API 24); every test and `ext-ledger` pass on an Android 11 emulator |

The file backend is available on iOS and Android. iOS and its relatives build no `ext-ledger`, since there is no shell to
run it from. In CI, `runtime/darwin/swift` builds the Apple xcframework across all Apple platforms (including iOS); iOS simulator and Android emulator test runs remain separate/manual.

## Building

```bash
cmake -S lib/ledger -B build/ledger
cmake --build build/ledger
ctest --test-dir build/ledger --output-on-failure
```

Options: `EXT_LEDGER_SHARED` (also build the shared library), `EXT_LEDGER_SANITIZE` (address and
undefined-behaviour sanitizers), `EXT_LEDGER_TESTS` (build the fixture and test runners; on by
default), `EXT_LEDGER_COMMAND` (build the `ext-ledger` CLI; on by default outside Apple embedded
and portable builds), `EXT_LEDGER_BENCH` (build `bench/store.c`), and `EXT_LEDGER_PORTABLE` (store
and recorder profile without native collectors or supervision). C11, no third-party code: the JSON
reader and writer, SHA-256 and CRC-32 are the library's own.

The static library is position-independent and exports nothing: `EXT::ledger_static` defines
`EXT_LEDGER_STATIC` for its consumers, which leaves `EXT_LEDGER_API` empty, so a shared library that
links it in, as a program that carries Ext inside does, keeps the ledger's API to itself. Manual consumers of the
archive define `EXT_LEDGER_STATIC`. `scripts/embed-test.sh` checks it with Agenda and pledge.

## The API

Values cross the API as JSON in the wire form of `entities.schema.json`, and everything the
library returns is canonical JSON (the contract's README, Canonical JSON). Every call returns one
of the contract's codes (`ext_ledger_code`, named by `ext_ledger_code_name`). A call takes an
optional `ext_ledger_context` for cancellation and a deadline.

```c
ext_ledger *store;
ext_ledger_store_open(NULL, "/path/to/graph", NULL, &store);
ext_ledger_store_register(store, NULL, schema, strlen(schema));
char *commit; size_t len;
ext_ledger_store_apply(store, NULL, transaction, strlen(transaction), &commit, &len);
ext_ledger_free(commit);
ext_ledger_store_close(store);
```

A watch (`ext_ledger_store_watch_open`, `_next`, `_close`) has no thread of its own: `_next` waits on
the store, and on a file store it also looks for other processes' commits every 150 ms.

## The library interface

Every object of the ledger is also reachable through four functions, so a binding in any language
binds these and nothing else (ext-go's purego, cgo and ccgo drivers do): `ext_ledger_open` opens a
store, a watch, a recorder or a supervisor from a JSON config and returns a handle, `ext_ledger_call`
runs an operation by name with a JSON object in and a JSON value out, and `ext_ledger_close` frees it.
Handle 0 is the library itself (collect, the vocabulary, canonical transactions, code names).
It also exposes `program_scan` and `program_inspect` for named executable
discovery and checking a caller-declared path, `host_path` for exact filesystem
and access checks, `process_start` for rechecking an observed PID's birth token,
`volume_create`, `volume_inspect` and `volume_remove` for bounded private
directories,
`service_render` for launchd, systemd and Task Scheduler definitions, and
`service_publish`, `service_inspect` and `service_remove` for non-replacing
publication in a caller-selected directory. The ledger checks the expected
definition before removal. A selected platform manager or Ext adapter performs
registration, start, stop and status; no service-manager command runs in the
ledger.

Additional operation families across handle 0 and store handles cover capability
claims (`claims_namespace`, `claims_validate`, `claims_plan`, `claims_record`,
`claims_view`), capability resolution (`resolve_select`, `resolve_inventory`,
`resolve`), elevated-action audit records in `ext.privilege`
(`privilege_namespace`, `privilege_validate_intent`, `privilege_validate_outcome`,
`privilege_record_intent`, `privilege_record_outcome`, `privilege_view`),
consumer bindings and drift checks in `ext.govern` (`govern_namespace`,
`govern_validate_binding`, `govern_bind`, `govern_unbind`, `govern_bindings`,
`govern_drift`), and live peer directory leases in `ext.peer` (`peer_list`,
`peer_publish`, `peer_withdraw`).

```c
uint64_t store, recorder;
ext_ledger_open("{\"object\":\"store\",\"backend\":\"file\",\"path\":\"/var/lib/app/graph\"}", ..., &store);
ext_ledger_call(store, "register", "{\"schema\":{...}}", ..., &out, &out_len);
ext_ledger_open("{\"object\":\"recorder\",\"store\":1,\"machine\":true}", ..., &recorder);
ext_ledger_call(recorder, "scan", "{\"what\":\"processes\",\"timeout_ms\":5000}", ..., &out, &out_len);
```

`include/ext_ledger.h` lists the configs and operations; an input's `timeout_ms` bounds the call.
The library's `collect` operation owns machine inventory, including process
PID, parent PID, start identity, host identity, and coverage status. Its
`{"what":"processes"}` input accepts `limit` from 1 to 65536 (default 4096);
the typed C `ext_ledger_collect` function keeps the default bound. The
`{"what":"process","pid":123,"resource_limit":1024}` input collects one
process's bounded usage, files, mappings, sockets and IPC, then checks its
start identity and executable again. `ext_ledger_collect_process` exposes the
same operation to C callers, and `ext_ledger_recorder_scan_process` records
the targeted snapshot. Each resource kind reports its own coverage, including
partial or denied native reads. Linux resolves socket descriptors through the
process's `/proc` socket tables; macOS uses `libproc`, and Windows uses process
snapshots and the TCP/UDP owner tables.
`{"what":"windows"}` is `surfaces` for a caller that follows windows: it also
holds the ones that are minimized or otherwise hidden now, with `on_screen`
false, and `focused`, the ID of the window that has the keyboard, when that is
known. It is not part of `host`.
`{"what":"host"}` collects the host kinds this build supports. The
recorder owns the persisted `ext.system` graph IDs derived from observations.
Handles are never reused, an object is freed once no call holds it, and a store with a watch, recorder
or supervisor open on it refuses to close (`EXT_LEDGER_BUSY`). The typed functions stay for C callers:
`ext_ledger_store_*`, `ext_ledger_recorder_*`, `ext_ledger_supervisor_*` and `ext_ledger_collect*`.

[`interface.json`](interface.json) describes the interface: its objects and their configs, each
operation's input and output as JSON Schema, and the code names (code 0 is `ok`, as in lib/pledge).
CMake compiles it into the library, `describe` on handle 0 serves it as it is, and the interface test
holds the two equal. A binding is driven by it (ext-go's `cengine/library.Describe`, whose test calls
every operation it lists and requires an answer) or generated from it (`ext bundle bind`), so adding an
operation here and in `src/interface.c` is all a new operation takes.

## From a shell

`ext-ledger` (built by default, `EXT_LEDGER_COMMAND`) answers every read through a reader and
opens the store only to register or apply:

```bash
ext-ledger register ~/.config/ext/graph '{"namespace":"my.app","version":"1"}'
ext-ledger apply ~/.config/ext/graph '{"namespace":"my.app","vertices":[{"id":"a","kind":"my.app/node"}]}'
ext-ledger snapshot ~/.config/ext/graph my.app
ext-ledger watch ~/.config/ext/graph my.app --after 0
```

Output is canonical JSON on standard output, one value per line (`watch` prints one change per
line until it ends). A failure prints `{"error":"<code>"}` on standard error and exits with the
code's number; a usage error exits with 64. A JSON argument of `-` is read from standard input.

## The supervisor

`ext_ledger_supervisor_open` takes a store and runs local component processes, projecting what
it sees of each into the `ext.runtime` namespace: the artifact, the process instance, the runtime
that supervises it, and its endpoints, connections and dependencies. It decides nothing about
trust or authority. A spec is JSON (see the header).

The supervisor never calls back into its caller, so every language drives it the same way,
including one that cannot take a call from a C thread:

- **Readiness is reported.** With `await_readiness`, each launch stays `running` until the caller,
  having checked its endpoints and protocol handshake, calls `ext_ledger_supervisor_ready` with the
  launch's pid; no report within `readiness_timeout_ms` crashes it.
- **Health is reported.** `ext_ledger_supervisor_health` records the caller's check, healthy only
  while the instance is ready and its process alive.
- **Waiting needs no polling.** `ext_ledger_supervisor_await` blocks until an instance reaches one
  of the states named, or the context ends.

- **Process trees.** A child leads its own process group (POSIX) or starts suspended inside a job
  object that ends every process in it (Windows), so stopping it, or its exit, ends what it started.
  On Windows the child joins its job before its first instruction runs.
  Stopping sends `SIGTERM`, then `SIGKILL` after 5 s.
- **Graph first.** A state change is applied to the store before the instance's lock is released,
  so a state seen through `ext_ledger_supervisor_instance` is already in the graph.
- **Secrets.** The caller resolves secrets and passes them to `ext_ledger_supervisor_start`; they
  go only into each launch's environment, are never projected and are wiped when the instance is
  freed, and the output of a process given any is discarded.
- **Leases, orphans and adoption.** An active instance's fact carries `lease_until`, renewed every
  third of the lease. A supervisor opened while another of the same runtime holds a live lease
  answers `EXT_LEDGER_BUSY`; processes whose lease expired are recovered according to
  `orphan_policy`: `mark` (default) blocks new starts until `ext_ledger_supervisor_resolve_orphan`
  ends them (never a reused PID: the process identity is a digest of its PID and start time);
  `terminate` ends identity-matched trees at once; `adopt` takes over identity-matched running
  processes as live instances with their state, endpoints, connections, dependencies and log tail,
  never adopting a reused or unverified PID. With `outlive` set, processes start detached from the
  host's lifetime (in their own session on POSIX, without `KILL_ON_JOB_CLOSE` on Windows, with
  output appended to per-instance files in `log_dir` or `<store>.supervisor-logs` when no secrets
  are passed) and survive host exit or `ext_ledger_supervisor_close` until stopped explicitly.
  Omitting `restart` (or setting `max_attempts: 0`) leaves restart decisions completely to the caller.
- **Bounds.** Each instance keeps the tail of its output (`log_limit`), and stopped or crashed
  instances beyond `retain_terminal` leave both the supervisor and the graph.

iOS lets no application start processes: a start there crashes as a failed start. Sandboxing and
platform resource controls are outside the supervisor and have their own contracts
([the decision](../../docs/adr-sandboxing.md)).

## Backends

- **memory** (`ext_ledger_store_open_memory`): one process's state.
- **file** (`ext_ledger_store_open`): a directory laid out as
  [`ledger.json`](testdata/store/v1/ledger.json) says. An append-only log of
  framed, checksummed canonical-JSON lines and a checkpoint; an advisory lock (`flock`,
  `LockFileEx`) serialises writers, and readers never lock. Every handle keeps the state in memory
  and catches up by reading what other handles appended. Handles in one process and in many
  processes share a directory.
- **backend** (`ext_ledger_store_open_backend`): storage the caller supplies as an `ext_ledger_backend`:
  objects named by their SHA-256 and refs moved by compare-and-swap, laid out as
  [`objects.json`](testdata/store/v1/objects.json) says. The backend only stores bytes; the ledger builds
  and checks every object, so the graph rules hold in one place whatever the storage. Stores in one
  process or several may share a backend: a writer that loses the compare-and-swap catches up and
  writes again (`LL_RETRY` in `store.c`). `ext_ledger_backend_memory` is a backend in this process's memory.
  Opening a store reads the commit chain and each namespace's root and schema; a namespace's records
  are read the first time a call needs them and then kept, so a program that uses a few namespaces
  of a large store reads only those.
  `ext_ledger_store_collect` removes what the head no longer needs, from a version-2 backend, when the
  caller asks; its grace keeps whatever a racing writer stored but has not yet committed.
  `ext_ledger_store_head` reads the current commit hash, `ext_ledger_store_diff` computes the
  changes between two commits by descending only into subtrees whose hashes differ, and
  `ext_ledger_store_sync` fast-forwards a store to another backend's head by copying only missing
  objects, verifying every hash and advancing `head` with compare-and-swap.

## Layout

| Path | What it is |
| --- | --- |
| `include/ext_ledger.h` | The public API |
| `src/json.c` | JSON reading and canonical writing |
| `src/hash.c` | SHA-256 and CRC-32 |
| `src/model.c` | The entities: decoding their wire form and writing it |
| `src/rules.c` | The rules of `rules.json`, and the hash map |
| `src/state.c` | The in-memory graph and the change a transaction makes |
| `src/store.c` | The public API over the state and a backend |
| `src/migrate.c` | Namespace migration (`store.migrate_namespace`) |
| `src/file.c` | The file backend |
| `src/objects.c` | The object backend over an `ext_ledger_backend`, and the in-memory backend |
| `src/tree.c` | The Merkle map of the object layout |
| `src/inventory.c`, `src/resolve.c`, `src/privilege.c`, `src/govern.c` | Inventory reconciliation, capability claims and resolution, `ext.privilege` audit records, and `ext.govern` consumer bindings and drift |
| `src/service_definition.c`, `src/service_store.c` | Per-user service definition rendering and non-replacing publication |
| `src/volume_interface.c`, `src/volume_posix.c`, `src/volume_none.c` | Bounded private directory creation, inspection, and removal |
| `src/interface.c`, `src/portable.c` | The four-function library interface (`interface.json`) and portable-profile stubs |
| `src/platform_posix.c`, `src/platform_win32.c` | Threads, time, files and locks |
| `src/recorder.c`, `src/record_*.c` | The `ext.system` recorder: its environment and helpers, and one file per kind of observation |
| `src/vocabulary.h` | The `ext.system` vocabulary, from `vocabulary.json` |
| `src/collect*.c`, `src/android_resources_jni.c` | The collectors, one file per kind and kernel, plus the Android JNI host-resource binding |
| `src/supervisor.c` | The supervisor: specs, the lifecycle, projection, leases and recovery |
| `src/process_posix.c`, `src/process_win32.c` | Starting, waiting for and ending process trees; threads and random IDs |
| `cmd/ext-ledger.c` | The `ext-ledger` command |
| `bench/store.c` | The store benchmark, built with `EXT_LEDGER_BENCH`: the file backend against the object layout; results in `bench/results` |
| `tests/fixtures.c` | Runs `cases.json` and `fingerprints.json` on every built-in backend |
| `tests/behaviour.c` | What the cases cannot hold: watches, concurrency, rewrites, torn writes, readers |
| `tests/objects.c` | The object layout: the map and diff vectors of `objects.json`, the shape of maps, stores racing on one backend, checked hashes, collection alone and while stores write, namespaces read on demand, diff and sync |
| `tests/recorder.c`, `tests/collect.c` | Runs `recorder/v1` against the recorder and exercises the native collectors |
| `tests/inventory.c`, `tests/resolve.c`, `tests/privilege.c`, `tests/govern.c` | Fixture runners for inventory, capability claims/resolution, `ext.privilege`, and `ext.govern` |
| `tests/volume.c` | Native private-volume bounds and no-follow checks |
| `tests/supervisor.c` | Native lifecycle, recovery and containment tests, with the test binary as its own child |
| `tests/interface.c`, `tests/portable.c` | Verifies the library interface against `interface.json` in full and portable builds |
| `tests/command.cmake` | Drives `ext-ledger` as a shell would |

Like `lib/pledge`, the tree holds no Go code.

### Reconciling an owned graph

The described store's `reconcile` operation replaces a complete caller-owned
namespace at `expected_revision`. Its transaction requires `namespace`,
`expected_revision`, `vertices` and `edges`; omitted records are deleted in the
same atomic write. Empty arrays clear the namespace. Stale revisions return
`changed`, and partial observations must use `apply`. Other namespaces remain
untouched. `process_identity` on handle zero exposes the recorder's canonical
process reference from a collected host ID, PID and nonempty birth token.
See [Ext graph](../../docs/adr-ext-graph.md) for cross-library correlation.

## Portable translation profile

`-DEXT_LEDGER_PORTABLE=ON` builds the canonical store and recorder without native
collectors or process supervision. It supports POSIX store primitives; those
omitted operations return `EXT_LEDGER_UNSUPPORTED`. This source set is also
translated by `pkg/ext-go/c2goengine/tools -library ledger`. The portable C
suite and translated binding both run in `scripts/ledger-c2go.sh`.

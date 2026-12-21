# The ledger object store: git's model, SQLite's guarantees, no SQLite in C

Status: accepted on 2026-12-21. Steps 1 and 2 are built (`src/objects.c`, `src/tree.c`, `testdata/store/v1/objects.json`). Revised the same day after [the benchmark](../lib/ledger/bench/results/macos-arm64.md): the v1 file backend stays the default local store, step 3 is deferred, and step 4 is next. The rest is the order in [Steps](#steps).

## Context

`lib/ledger` is the graph store, written in C. It is generic: namespaces, kinds and relationship
types belong to whoever uses it, and its contract is the data in `lib/ledger/testdata/store/v1`.
Today it has three backends:

- **memory**: the state of one process.
- **file** (`ledger.json`): a directory holding an append-only log of CRC-framed JSON lines, a
  checkpoint the log is rewritten into, and a lock file. One writer holds an advisory lock and
  readers never lock. It needs nothing beyond the C library and the OS.
- **sqlite** (`tables.json`): one SQLite database laid out the way the retired Go store wrote it.
  It is compiled in when `EXT_LEDGER_SQLITE` is set and linked against the system's SQLite.

The three already share a seam: `ll_backend_ops` in `src/ledger_internal.h` (`refresh`,
`begin_write`, `end_write`, `write_schema`, `write_commit`, `maintain`, `close`). The graph logic sits
above it: the rules, validation, canonical JSON, idempotency, indexes, queries, traversal and
watches. Every backend keeps the whole state in memory and only persists and reloads it.

Three things are wrong with that arrangement:

1. **SQLite is on the wrong side of the seam.** A third-party database engine is part of an engine
   library, selected by a build flag. Its CMake option, its `find_package`, the `--sqlite` switch in
   `ext-ledger` and the `sqlite` backend name in `interface.json` all make ledger aware of one storage
   product. [Adapter ownership](../AGENTS.md#adapter-ownership) puts storage formats of a selectable
   product in an adapter.
2. **The seam is private.** No addon can supply a store, so every new place to keep a graph (an app
   group container, IndexedDB, an object store in the cloud) would mean more code in `lib/ledger`.
3. **The whole graph is held in memory.** That is fine for the graphs ext records today. It sets
   the ceiling for everything above them, and none of the backends can load a namespace on demand.

Two well-known C libraries each solve part of this, but neither fits as is. libgit2 has the data
model: immutable, content-addressed objects; trees whose root hash names a whole state; commits
chained by hash; refs that move atomically. Its object database and ref database are pluggable
(`git_odb_backend`, `git_refdb_backend`), and other projects already put Git objects in SQLite,
Redis and MySQL through them. SQLite has the transaction guarantees ledger already promises: ACID
commits, one writer with many readers, a cheap "did another connection write?" check
(`data_version`), and indexes. Ledger needs git's model and SQLite's guarantees. It does not need
either engine: no working tree, merges, delta packing or SHA-1 from git, and no SQL or query
planner from SQLite.

## Decisions

**1. Ledger stores content-addressed objects.** A record (vertex or edge), a namespace tree and a
commit are each an object: canonical JSON (the RFC 8785 form ledger already produces for
fingerprints) named by its SHA-256 (already in the library). An object never changes. Equal content
is stored once.

**2. A namespace's state is a Merkle tree.** A namespace has a root object that names its schema and
the trees of its vertices and edges, keyed by ID. Changing a record writes new objects along one
path to the root. With that:

- the snapshot at any retained revision is its root hash;
- the difference between two revisions comes from walking only the subtrees whose hashes differ;
- two ledgers can sync by hash, and a reader can check what it received;
- a namespace can be loaded on demand rather than whole (see step 5).

**3. Commits form one linear chain, advanced by compare-and-swap on a ref.** A commit object names
its parent commit, the namespace roots it changed, the cursor, the committed time, the transaction
fingerprint and the idempotency key. The head of the store is a ref. A commit is durable when the
ref moves from the parent's hash to the new commit's hash, and a writer that loses the race gets
`changed`, then refreshes and retries the way it does today. There is one writer and no merges, so
the global cursor survives unchanged: `changes(after)`, watches and the history floor keep their
meaning. Branching and merging are not part of ledger. A consumer that needs them, such as Agenda,
builds them on top.

**4. Ledger keeps all of the mechanism; a backend only stores bytes.** The public storage contract
is a small table of functions over opaque objects and named refs. It carries no graph meaning:

```c
typedef struct {
  uint32_t version; /* EXT_LEDGER_BACKEND_VERSION: the members below */
  void *user;       /* passed to every function */
  int (*get)(void *user, const uint8_t hash[32], uint8_t **bytes, size_t *len); /* not_found if absent */
  void (*release)(void *user, uint8_t *bytes);
  int (*put)(void *user, const uint8_t hash[32], const uint8_t *bytes, size_t len); /* idempotent */
  int (*ref_read)(void *user, const char *name, uint8_t out[32]);
  /* Moves name from expected (NULL: absent) to desired; changed when it no longer holds expected. */
  int (*ref_cas)(void *user, const char *name, const uint8_t *expected, const uint8_t desired[32]);
  /* Optional: a token that moves whenever any ref may have moved, from this handle or another. */
  int (*changed)(void *user, uint64_t *token);
  void (*close)(void *user); /* optional, for the caller; a store never calls it */
} ext_ledger_backend;

EXT_LEDGER_API int ext_ledger_store_open_backend(const ext_ledger_context *ctx,
    const ext_ledger_backend *backend, const ext_ledger_store_options *options,
    ext_ledger_store **out);
EXT_LEDGER_API int ext_ledger_backend_memory(ext_ledger_backend *out);
```

Version 1 has what a store needs to read and write. Version 2 adds what collection needs: `each`
lists every object with when it was last stored, `remove` removes one, and `put` of an object that
is there already marks it as stored now (as git freshens an object it writes again). A later version
may add batched `get` and `put` if measurements call for them. `version` says which members a
backend fills, so a version-1 backend keeps working; it cannot be collected. The contract is
C function pointers, so it is part of `ext_ledger.h` and not of `interface.json`, whose JSON calls
cannot carry a callback; a binding that only speaks `interface.json` reaches an addon's storage
through its host (decision 8). Everything that gives the bytes meaning stays in ledger:

- hashing and canonical form;
- building trees and the commit chain;
- the naming, secret and size rules and the bounds of `rules.json`;
- idempotency;
- indexes by kind, type, source and target;
- queries and traversal;
- watches;
- collecting objects nothing reaches once the history floor moves.

Because every backend goes through the same code, `testdata/store/v1/cases.json` and
`tests/behaviour.c` test the mechanism once, plus a short conformance suite for the backend contract
itself (`put` twice, a `ref_cas` race, `changed` moving across handles).

**5. Indexes are derived and can be rebuilt.** The source of truth is objects plus refs. An index
is a cache that ledger rebuilds from the objects, so a backend never has to keep an index correct.
Ledger may later persist an index as objects of its own. A second contract that lets an addon serve
queries from its own index (SQLite FTS, say) is out of scope here, and if it comes it stays derived
and rebuildable.

**6. Ledger ships the backends that need only the OS, and the v1 file backend stays the default
local store.** Ledger keeps its memory and file backends and the in-memory object backend
(`ext_ledger_backend_memory`); once SQLite leaves (decision 7), a build of ledger has no third-party
code at all, since its JSON, SHA-256 and CRC-32 are already its own. The file backend keeps its v1
layout (`ledger.json`: the CRC-framed log, the checkpoint and the advisory writer lock) and is not
rebuilt on objects.

The first plan rebuilt it as `ledger.json` v2 (an append-only pack synced once per commit, an index,
rewriting the pack after collection). [The benchmark](../lib/ledger/bench/results/macos-arm64.md)
measured a prototype of that pack against v1. It wins nothing: a durable commit costs the same
(about 3 ms, the one sync), and it uses more CPU, stores 4 to 6.5 KB for a one-record commit
where the log appends 341 bytes, reopens about twice as slowly, bulk loads two to three times as slowly, and needs collection
and repacking that v1 does not. The object layout pays for itself where its other properties are
the point: storage an addon supplies, a backend several processes share by compare-and-swap instead
of a file lock, objects checked against their hash, and later snapshots, diffs and sync. None of
those is needed by a local store today. A file layout on objects comes back only when a feature
needs objects locally, such as syncing two ledgers (step 6), or on-demand loading (step 5) is
measured to make it open faster than v1. One file per object (git's loose objects) was measured
as well and is ruled out in any case: it syncs every new object and made a durable commit ten
times slower.

**7. SQLite becomes an addon.** `src/sqlite.c`, `src/sqlite_none.c`, the `EXT_LEDGER_SQLITE` option,
`ext_ledger_store_open_sqlite`, `ext-ledger --sqlite` and the `sqlite` backend name leave
`lib/ledger`. A SQLite backend is an adapter in `xallet/vat`, beside `mysql` and `postgres` (for
example `xallet.app/vat/sqlite`). It implements the contract with two tables, `objects(hash PRIMARY
KEY, body, stored_unix_ms)` and `refs(name PRIMARY KEY, hash)`. It omits the optional `changed`
token, so ledger reads the head ref: SQLite's `data_version` is local to a connection and does
not cover that connection's own writes.
The adapter also owns reading the `tables.json` layout so existing databases can be migrated, and
`tables.json` and `legacy-go.sql` move with it as its fixtures. Other stores, such as IndexedDB, an
app-group container or a cloud object store, are adapters the same way.

**8. The caller wires an addon backend to ledger; ledger knows no addon.** In-process, a host passes
`ext_ledger_backend` directly; Go reaches it through `cengine/ledger`, with callbacks registered
through the driver. For a backend that runs as a separate process, the host (`bin/cmd`, or any other
that honours the package plan) opens the addon's storage capability over `ext.io.pc/v1` and adapts
the session into an `ext_ledger_backend`. Ledger never includes or links `lib/pledge`, so the C
libraries stay independent: callers compose them, and none names another. Ext names the capability (for example
`ext.ledger.objects/v1`) and defines it with fixtures in `tests/fixtures` when step 4 lands.

## Consequences

- No engine library links a database. The c2go ledger profile and the static embed build
  (`tests/embed`) lose a conditional dependency.
- Any addon can host a graph by implementing about ten byte-level functions; the graph semantics
  stay in one implementation and one set of fixtures.
- Snapshots at a revision, diffs between revisions and verified sync become cheap operations of
  the mechanism rather than features of a backend.
- File stores (`ledger.json` v1) do not change. Existing SQLite stores migrate through the adapter
  and `ext package graph migrate`. A build that opened SQLite stores directly now needs the adapter
  installed.
- The object layout is not faster than the v1 file backend and is not chosen for speed. Each record
  costs a hash, and each commit writes the path to the root of the namespace it changes. Measured
  against the v1 file backend ([the benchmark](../lib/ledger/bench/results/macos-arm64.md)):
  a durable commit costs the same (about 3 ms, the one sync), the layout adds 25 to 35 µs of CPU,
  a reopen takes about twice as long, and a one-record commit stores 4 to 6.5 KB where the log
  appends 341 bytes. Collection reclaims the difference, so a durable object store collects
  regularly. The map leaf size is 64, not the 256 first chosen: in the size ranges where 256 lets
  leaves grow large (16,000 to 65,000 and 262,000 to 1,000,000 records) it stored two to three
  times the bytes and took twice the CPU, and it was never cheaper.
- A backend that goes through Go, a host binding or another process adds a call per object. A
  commit writes only the objects on the paths it changed, and a later version of the contract may
  batch `get` and `put` if an out-of-process backend measures too slow.
- Content addressing shows when two records are equal. The rules already refuse secrets in
  records; nothing that was confidential before becomes visible.

## Steps

1. **Contract.** Built. `ext_ledger_backend` is public in `ext_ledger.h`, with an in-memory
   backend (`ext_ledger_backend_memory`) shared by every store opened on it. The memory and file
   stores keep their own backends (decision 6).
2. **Object model.** Built. Objects, Merkle maps and the commit chain over the contract
   (`objects.json`), still loading the whole state into memory. `cases.json` runs unchanged on
   it, and `tests/objects.c` checks the map vectors, the shape of maps, stores racing on one
   backend and refused objects. A writer that loses the compare-and-swap answers `LL_RETRY`
   inside the library, and every write path in `store.c` catches up and runs again, up to
   `LL_WRITE_ATTEMPTS` times before `busy`. Collection is built too: `ext_ledger_store_collect`
   marks what the head needs (its state, the commits a reader replays and their changes) and
   removes the rest from a version-2 backend, keeping anything stored within a grace the caller
   gives, which must exceed the longest write. It runs only when the caller asks; a reader whose
   last head was collected reads the whole state again. Measured against the v1 file backend in
   `lib/ledger/bench` (see Consequences).
3. **File layout v2.** Deferred (decision 6). The v1 file backend stays; a pack-based layout on
   objects is built only when a feature needs local objects, with v1-to-v2 migration and its layout
   recorded beside `testdata/store/v1/ledger.json`.
4. **SQLite out.** Next. Write the SQLite adapter in `xallet/vat` with migration from `tables.json`.
   Define the out-of-process capability and its fixtures, and the adaptation in `bin/cmd`. Remove
   `src/sqlite.c`, the build option, `ext_ledger_store_open_sqlite` and `--sqlite`. Update
   `scripts/ledger-test.sh`, `scripts/ledger-sqlite-cross.sh`, `scripts/package-acceptance.sh`, the
   `engine/ledger` SQLite CI job, `bin/cmd/CMakeLists.txt`, `lib/ledger/README.md`,
   `lib/agenda/README.md`, `examples/agenda/go/README.md` and the migration section of
   [the Ext graph ADR](adr-ext-graph.md).
5. **On-demand loading.** Load namespace trees lazily and cache them, replacing "every backend
   keeps the whole state in memory". This is the largest change to `store.c` and is independent of
   the other steps.
6. **Sync and diff.** Add the operations over two roots (`diff`, and fetching the objects missing
   between two ledgers) to the store API once there is a consumer for them.

## Alternatives considered

- **Make only the current `ll_backend_ops` public.** This removes SQLite from the C library at the
  lowest cost. But that seam is record- and commit-shaped. Every backend would re-implement
  persistence of graph state, and none would get snapshots, diffs or on-demand loading. It is the
  fallback if step 2 measures too slow.
- **Link libgit2.** It brings the model but adds a large third-party dependency with a linking
  exception. Ledger would still have to map graph records onto blobs and trees, and it would carry
  everything ledger does not use (working tree, merges, the network protocols). Ledger keeps its own
  small implementation, as it already does for JSON and hashing.
- **Rebuild the file backend on objects (step 3 as first planned).** Measured and deferred; see
  decision 6.
- **Keep SQLite as an optional in-tree backend.** That is today's arrangement, and it is the
  boundary [adapter ownership](../AGENTS.md#adapter-ownership) exists to remove.

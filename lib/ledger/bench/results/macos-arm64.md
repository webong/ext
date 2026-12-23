# Store benchmark: macOS arm64

Apple M3 Pro, macOS 27.2.1, APFS on the internal SSD, a Release build. Durable backends sync with
`F_FULLFSYNC`. Medians of three runs, measured on 2026-12-21. The raw runs are in
`macos-arm64.jsonl`, each line naming the map leaf size it ran with. How to run it is in
[the benchmark README](../README.md).

## The file backend against the object layout

The object layout as it is fixed in `objects.json`, with a map leaf size of 64.

| Backend | Records | Load µs/record | Commit p50 µs | p95 µs | Mean µs | Objects/commit | Stored bytes/commit | Disk bytes/commit | Reopen ms | Disk MiB |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| memory | 1000 | 2.1 | 4 | 6 | 4 | – | – | – | – | – |
| objects/memory | 1000 | 5.7 | 29 | 37 | 30 | 8.0 | 4168 | – | 31.5 | – |
| file | 1000 | 10.1 | 2969 | 3472 | 2691 | – | – | 341 | 10.5 | 0.3 |
| objects/loose | 1000 | 3468.3 | 30179 | 45489 | 31859 | 8.2 | 5471 | 5471 | 51.9 | 1.0 |
| objects/pack | 1000 | 20.7 | 3113 | 4301 | 3219 | 8.3 | 4949 | 5287 | 25.6 | 2.0 |
| memory | 20000 | 2.1 | 5 | 6 | 5 | – | – | – | – | – |
| objects/memory | 20000 | 9.8 | 37 | 48 | 39 | 9.0 | 5178 | – | 136.9 | – |
| file | 20000 | 8.0 | 2942 | 3417 | 2624 | – | – | 341 | 70.0 | 3.7 |
| objects/loose | 20000 | 4077.8 | 38057 | 43581 | 37927 | 8.9 | 5302 | 5302 | 2592.8 | 21.8 |
| objects/pack | 20000 | 19.8 | 3005 | 4008 | 2911 | 8.9 | 5304 | 5667 | 137.9 | 24.0 |

Stored bytes are what the layout handed the backend; disk bytes are what the directory grew by.
`objects/memory` makes ten times as many commits as the durable backends, so its maps grow larger
during the run and its stored bytes per commit differ from `objects/pack`'s at the same size.

### What it shows

1. **A durable commit costs its syncs.** The file backend and the pack prototype both sync once per
   commit and take about 3 ms; the layout's own work is about 1% of that. One file per object
   syncs every new object (about nine syncs a commit) and takes 30 to 38 ms, and reopening 20,000
   records from 20,000 files takes 2.6 s. A file layout on objects would write a commit's objects
   and its head with one sync, as the pack prototype does, and not use loose objects.
2. **The layout costs 25 to 35 µs of CPU a commit**, six to eight times the in-memory graph alone.
   That matters for a store that never syncs, not for a durable one.
3. **Writes are 12 to 16 times larger.** A one-record commit stores 4 to 5.3 KB of objects where
   the file log appends 341 bytes: the leaf that holds the record and every branch above it. Before
   collection a pack grows to 2.0 MiB where the log is 0.3 MiB at 1,000 records, and to 24 MiB
   against 3.7 MiB at 20,000. Collection reclaims the superseded nodes, so a durable object store
   has to collect regularly, and a pack has to be rewritten without its garbage (as git repacks).
4. **Reopening takes about twice as long** as the file backend (138 ms against 70 ms at 20,000
   records, 2.4 s against 1.2 s at 400,000): every record is its own object, read, checked against
   its hash and parsed.
5. **Loading in bulk costs 2 to 3 times as much per record** (20 µs against 8 to 10 µs), all of it CPU.

The object layout wins none of these against the v1 file backend, so the file backend stays the
default local store and rebuilding it on objects is deferred
([the ADR](../../../../docs/adr-ledger-object-store.md), decision 6).

## Leaf size

A map node branches once it holds more than the leaf size, so the size decides how large a leaf a
commit rewrites. It was 256 until these measurements and is now 64. Both, from builds with the
constant changed for the purpose, medians of three runs:

| Records | Leaf size | Stored bytes/commit | CPU µs/commit (`objects/memory`) | Pack reopen ms | Pack MiB before collection |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 40,000 | 256 | 16,266 | 92 | 255 | 83 |
| 40,000 | 64 | 5,461 | 39 | 266 | 50 |
| 100,000 | 256 | 6,643 | 43 | 701 | 271 |
| 100,000 | 64 | 6,643 | 45 | 712 | 168 |
| 400,000 | 256 | 12,490 | 83 | 3,006 | 1,756 |
| 400,000 | 64 | 6,305 | 46 | 2,422 | 1,103 |

A map's shape follows from its size: a leaf holds about `records / 16^depth` entries. With a leaf
size of 256 a store spends the ranges 16,000 to 65,000 and 262,000 to 1,000,000 records with leaves
of 64 to 256 entries, up to 20 KB rewritten for one record; at 64 every leaf stays under 5 KB. At
100,000 records both sizes give the same shape (about 24 entries a leaf) and cost the same, but the
256 pack is still larger, because loading passed through the range where every transaction
rewrote large leaves. Reopening costs the same at either size.

An earlier single run at 1,000 and 20,000 records also tried 32 and 128: 32 stored no fewer bytes
than 64 (4,056 and 5,062 bytes a commit), because below 64 the cost is the branch nodes, sixteen
hashes of 64 hex digits or about 1.2 KB each, one per level.

## On-demand loading

Measured on 2026-12-23 after step 5 of the ADR, which leaves a namespace's records in storage
until a call needs them. The same build of `store.c` was run against `main` before the change and
against the change, alternately, twice each, three runs a time; the table gives the medians of the
six. The machine was also running CI jobs, so the absolute times are noisier than the tables above;
the file backend, which the change does not touch, is the control. Their raw runs are the lines of `macos-arm64.jsonl` with a `build` of `before-step-5` or `step-5`. "First read" is the first
`get_vertex` after the reopen.

| Backend | Records | Reopen ms before | Reopen ms after | First read ms after |
| --- | ---: | ---: | ---: | ---: |
| file | 1000 | 4.6 | 4.5 | 0.0 |
| objects/pack | 1000 | 13.0 | 6.2 | 4.2 |
| file | 20000 | 58.5 | 59.3 | 0.0 |
| objects/pack | 20000 | 138.0 | 64.0 | 81.2 |

A reopen now reads the commits since the floor and each namespace's root and schema, and costs
about what the file backend's does. The records are read at the first call that needs them, so a
store with one namespace does the same work as before, later (64 + 81 ms against 138 ms), and a
store with many does only the work for the namespaces a program uses. A reopen followed by a read
is still not faster than the file backend, so the file layout on objects stays deferred.

## Not measured

Several processes sharing a store, the cost of collection and of rewriting a pack, memory use,
stores beyond 400,000 records, stores with many namespaces, and Linux and Windows.

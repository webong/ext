# Store benchmark

`store.c` compares the v1 file backend with the object layout of
[the object store ADR](../../../docs/adr-ledger-object-store.md). It is not a test and is not
built by default.

```sh
cmake -S lib/ledger -B build/ledger-bench -DCMAKE_BUILD_TYPE=Release -DEXT_LEDGER_BENCH=ON
cmake --build build/ledger-bench --target ledger_bench
build/ledger-bench/ledger_bench /path/on/the/disk/to/measure results.jsonl 3
```

The first argument is a scratch directory on the disk being measured; each run makes and removes
its own store there. The second appends one JSON line per run, the third is the number of
repetitions (the table shows medians), and an optional fourth limits the backends, for example
`objects/memory,objects/pack`.

| Backend | What it measures |
| --- | --- |
| `memory` | The graph rules alone, nothing persisted |
| `objects/memory` | The object layout over `ext_ledger_backend_memory`: hashing and serialising, no I/O |
| `file` | The v1 file backend: one framed log line and one sync per commit |
| `objects/loose` | The object layout over a prototype directory backend with one file per object, every new object synced before the head moves |
| `objects/pack` | The object layout over a prototype append-only pack with the head in the same file: one sync per commit, as `file` |

The two directory backends are prototypes of a file layout on objects (step 3 of the ADR, deferred
because of these measurements), in this file only. They keep the head in the
process, so they measure what a layout costs, not how processes share one.

Each run registers a namespace, loads the records in transactions of 1000, then times commits of
one record each, alternately new records and updates of loaded ones, and finally reopens the store
(for the directory backends, the storage too), and times the first read after it, when the
object layout reads the namespace's records. Durable backends make 300 commits (`objects/loose`
100) and the others 3000.

Results are in `results/`, one Markdown report and the raw JSON lines per host.

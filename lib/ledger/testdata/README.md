# ledger fixtures

The language-neutral contract of the ledger, written as versioned data. Every store
implementation runs it; where an implementation and a fixture disagree, the fixture is right
and the implementation changes (`docs/adr-architecture.md`, rule 1). The layout follows
`tests/fixtures/system`.

```
testdata/
  store/v1/     the graph store: entities, rules, file and object layouts, operation cases, fingerprints
  binding/v1/   what a language's binding of the library interface must carry: cases of open, call and close
  recorder/v1/  the ext.system recorder: its vocabulary, and observations in with the graph out
```

A change that alters an existing case makes a new `v<N+1>` directory, so an implementation that
has not caught up keeps running the old one. A new case that existing implementations already
satisfy may join the current version.

## Running them

| Language | Entry point | How |
| --- | --- | --- |
| Go | `cengine/ledger/ledgertest` runs store and canonicalization fixtures against `cengine/ledger` bindings | `EXT_LEDGER_LIBRARY=/path/to/library go test ./ledger/...` from `pkg/ext-go/cengine`; the fixtures are found by walking up |
| C (`lib/ledger`) | `lib/ledger/tests/fixtures.c` runs `store/v1` on the memory, file and object backends | `scripts/ledger-test.sh`, or `ctest` in a `lib/ledger` build |
| Other languages | each binds the library interface (`ext_ledger_open`, `_call`, `_close`) and adds no rule of its own, so it runs `binding/v1`, which checks what a binding can get wrong: values, codes, and the life of an object. The stores' rules stay the C and Go runners' | `scripts/library-cases.sh [language ...]` |

`EXT_GRAPH_TESTDATA` points a runner at a copy elsewhere (it holds `store/v1`).

## Codes

Every step states the error code it expects, or none when it must succeed. The codes are the
shared vocabulary in `tests/fixtures/system/codes.json`; the store uses a subset and adds none
(`store/v1/rules.json` says what each one means here). Each implementation keeps its native error
type and maps it to the code: `ledger.Code(err)` in Go. Error text is never part of a case.

## Areas

| Area | Versions | Run by |
| --- | --- | --- |
| `store` | v1 | Go: the native memory/file bindings; C: `lib/ledger` on every backend |
| `binding` | v1 | Python, Ruby, Lua, PHP, .NET, Rust, Zig and JavaScript (Node.js, Bun and Deno): `scripts/library-cases.sh`. `lib/agenda/testdata/binding` has the same format and the same runners |
| `recorder` | v1 | Go wire decoding: `TestRecorderWireRecords` in `cengine/ledger/observation`; canonical C behavior: `lib/ledger/tests/recorder.c` |

# cto fixtures

The language-neutral contracts CTO serves over Ext. A contract is data, and every implementation and
every caller is held to it; a binding in a language is generated from it, never written beside it.

```
<contract>/v<N>/
  contract.json   the name, version, operations (their request and result definitions) and error codes
  schema.json     JSON Schema 2020-12, the definitions under "$defs"
  cases.json      the cases every implementation runs
```

A change that alters an existing case makes a new `v<N+1>` directory. A case that old
implementations already satisfy may join the current version.

| Contract | Versions | Served by | Called by |
| --- | --- | --- | --- |
| `admission` (`cto.admission`) | v1 | the CTO package | CTN, through Ext |

## How each side uses it

- **The schema** states the shape and every bound that a schema can. Rules it cannot state (canonical
  paths, which classes a grant needs enforced) stay in the implementation's validation and in the
  cases.
- **CTO** (`src/cto/internal/admission`) checks that the schema compiles with the engine's validator,
  that every valid case passes it and every invalid case fails it (the policy's own rules aside), that
  the declared error codes are the ones the implementation returns, and that the types it decodes
  into accept the cases.
- **A caller** generates its binding: `scripts/contractgen.py go tests/fixtures/cto/admission/v1
  --package ctoadmission --out src/ctn/internal/ctoadmission/wire.go` writes CTN's, and `--check`
  fails when the file is not what the contract generates (CTN's CI job runs it). The binding is types
  and constants, not behaviour; its tests decode and re-encode every case.
- **Another language** adds a target to `scripts/contractgen.py`, and runs the same cases.

`src/cto/sandbox/testdata/v1/cases.json` still carries the `admissionRequest` and `admissionResult`
sections, for consumers that run that file whole (workload). A CTO test fails when they differ from
`admission/v1/cases.json`.

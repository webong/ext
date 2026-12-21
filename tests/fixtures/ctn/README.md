# ctn fixtures

The language-neutral contracts CTN serves over Ext. The layout, and how a binding is generated, are
those of [`../cto`](../cto/README.md).

| Contract | Versions | Served by | Called by |
| --- | --- | --- | --- |
| `verify` (`ctn.verify`) | v1 | the CTN package | any program, through Ext; `ctn verify` is its command line |

`ctn.verify/v1 run` takes the absolute path of content on the serving machine, an optional evaluator
(`engine`) and `selection`, and a timeout, and returns a verdict (`PASS`, `FAIL`, `UNSUPPORTED` or
`TIMEOUT`) with the content's digest and what confined it. A request that cannot be served fails with
`invalid`, `unavailable` or `canceled`; content that could not be checked is an `UNSUPPORTED` verdict, not an error.

- **CTN** (`src/ctn/internal/app`) holds `Verify` to the schema and cases (`verify_contract_test.go`), and
  the package guest (`src/ctn/internal/entry`) serves it and declares it in `src/ctn/package.json`.
- **A caller** generates its binding: `scripts/contractgen.py go tests/fixtures/ctn/verify/v1 --package
  ctnverify --out src/ctn/internal/ctnverify/wire.go` (`--check` in CTN's CI job).

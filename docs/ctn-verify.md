# ctn verify

`ctn verify FILE` runs content through a sandboxed [evaluator](evaluator-adapters.md) admitted by
CTO and says whether it ran cleanly. It is the first consumer of verified evaluator execution:
CTN never relies on discovery metadata alone to decide whether untrusted content may run.

```sh
ctn verify module.wasm
ctn verify --timeout 5s --json contract.hex
ctn verify --engine wasm --selection wasmtime component.wasm
```

CTN is a standalone program (`src/ctn`, `package main`) that consumes evaluator capabilities
from ext adapters in the configured home; CTX does not need to be running. When started by a
host as an installed Ext package, CTN also serves `ext.content.verify/v1` over `ext.io.pc/v1`
using the same verification flow: an `ext.io/v1` envelope with the verb `verify`, answered by one
whose outcome is the verdict (`pass`, `fail`, `unsupported`, or `unknown` for a timeout). `ext` is the main installation entry point, through
`ext package install`. `ctn adapter ls` lists installed adapters; CTN still applies its own
capability, trust, and sandbox-admission checks before use.

## Rules

- **Only sandboxed evaluators admitted by CTO run content.** `ctn` invokes the evaluator's
  `run-verified` operation through CTO's `ext.sandbox.admission/v1` contract rather than
  relying on `observe` reporting `isolation: sandboxed`. Before guest code executes, the
  evaluator writes its live sandbox report and waits for approval. CTO approves only an
  accepted boundary (`runtime`, `confined`, `container`, or `kernel`) enforcing every required
  class with fresh state and no host access.
- **Both the evaluator and CTO must be installed and trusted**, with `ext package trust NAME`.
  CTN reaches CTO through `ext.sandbox.admission/v1` (via the host when started as a package,
  or via the engine's execution graph when run standalone). If no trusted CTO package is
  installed, or if the evaluator is untrusted or cannot supply accepted sandbox evidence, `ctn`
  does not run the content and reports `UNSUPPORTED`.
- **The evaluator is chosen by the file's extension** (`.wasm` is `wasm`; `.evm` and `.hex`
  are `evm`), or named with `--engine`. Anything else needs `--engine`.
- **`--timeout`** (default 30 seconds) is passed to the evaluator, and `ctn` adds its own
  outer limit a few seconds longer, so an evaluator that ignores its timeout cannot hang
  the check.

## Verdicts

| Verdict | Exit | Meaning |
| --- | --- | --- |
| `PASS` | 0 | the content ran and exited 0 |
| `FAIL` | 1 | the content ran and failed; its own exit status is reported as `exitCode` |
| `UNSUPPORTED` | 3 | it could not be checked: CTO or the evaluator is missing or untrusted, sandbox admission was denied, or the evaluator cannot run this input (exit 126 or 127) |
| `TIMEOUT` | 124 | it did not finish in time |
| (usage) | 2 | the arguments or file are wrong, or no evaluator adapter is installed |

`UNSUPPORTED` is deliberately not `FAIL`: content the evaluator cannot run, such as a web
module, says nothing about whether the content is good.

Every verdict carries the SHA-256 of the file, so a result names exactly what was
checked. With `--json` it is one object: `verdict`, `file`, `sha256`, `engine`,
`selection`, `isolation`, `boundary`, `sandbox`, `exitCode`, `millis` and `reason`.

## What it does not do

It reports that content ran cleanly in a confined evaluator, not that the content is
correct or safe: a program that exits 0 can still be wrong, and a sandbox is only as
strong as the evaluator's promise (see isolation in the evaluator contract). It keeps no
records, and the web engine is not an evaluator adapter, so web bundles are not covered.

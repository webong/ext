# Evaluator adapters

An **evaluator** is an adapter that executes programs at the boundary of a process or
a language: a Java virtual machine, a WebAssembly runtime, an EVM, a PHP interpreter.
This page is the contract every evaluator adapter follows, so a user, ctx, ctn or
another tool can treat any evaluator the same way. It builds on the
[adapter API](adapter-api.md); the maintained evaluators are `jvm`, `wasm`, `evm`, `php`, `python`
and `node`.

An evaluator is one type of **engine**, defined by the boundary it virtualizes (see
[Program discovery](adr-program-discovery.md#vocabulary)). The others are the
`executor` (the operating system, with a shared kernel: Docker) and the `emulator` (a
whole system: QEMU, VMware ESXi). The **plugin engine**, `lib/pledge`, is the shared C library that the language
SDKs bind to host or author `ext.io.pc/v1` plugins; it is not an adapter. Mobile
support belongs to it: see [`pkg/ext-darwin`](../pkg/ext-darwin/README.md) and
[`pkg/ext-android`](../pkg/ext-android/README.md).

## Declaration

An evaluator is an adapter, so its manifest is the `ext.json` of an ext package
(`plugin.json` remains a historical fallback; [the adapter API](adapter-api.md#manifest)
maps every field). The block below uses
the compact `key = "value"` notation that page defines, where a list is comma
separated: `capabilities` are the operations of the `ext.adapter` contract, and the
other keys belong to the `ext.adapter/v1` metadata object (lists are JSON arrays
there). There is no `adapter.toml`.

```toml
runtime = "computer"
engine = "evaluator"
role = "virtualizer,<role>..."                    # for example virtualizer,compiler
supports = "<kind>"                               # for example jvm
selector_key = "<kind>"
capabilities = "list,observe,validate,run,doctor"
```

An evaluator provides the `evaluator` engine, plays the `virtualizer` role and any
other roles that describe what it does with code (`interpreter`, `compiler`,
`transpiler`, `bundler`, `renderer`), and supports exactly one kind (`jvm`, `wasm`, `evm`, `php`, `python`, `node`).
With `ctx graph resolve all --engine evaluator` a tool finds every evaluator,
`--role virtualizer` finds every virtualizer of any engine, and `--supports <kind>`
narrows to one. When two adapters support the same kind, `ctx default <kind> <adapter>`
states which one `--pick` returns (see [the adapter API](adapter-api.md)). A built-in evaluator has no native executable
to find, so it also sets `self_contained = "true"` and names its command in
`computer_commands`.

## Selections

The selection names the one thing that varies between installations of the evaluator:

| Evaluator | A selection is | Default with no selection |
| --- | --- | --- |
| `jvm` | a major Java version (`21`) | the first installation found |
| `php` | a major.minor version (`8.3`) | the PHP on `PATH` |
| `python` | a major.minor version (`3.12`) | the Python on `PATH` |
| `node` | a major version (`22`) | the Node.js on `PATH` |
| `wasm` | an engine (`embedded`, or an installed `wasmtime` or `wasmer`) | `embedded` |
| `evm` | a rule set (`cancun`) | the newest (`prague`) |

**An evaluator must work with no selection,** using a documented default, so a project
can run a program without choosing anything. A selection that is not available is
refused with exit status 1 and a message that lists what is.

## Operations

All five are required.

- **`list`** prints one selection per line.
- **`observe`** prints the graph JSON, with these attributes on every context:
  - `kind`: the evaluator kind, the same name used in `supports`.
  - `version`: the version of that evaluator or installation.
  - `isolation`: `sandboxed`, `restricted` or `host` (below).
  - `boundary`: where that isolation is enforced, one of the sandbox boundaries of
    [the sandboxing ADR](adr-sandboxing.md): `in-process`, `process`, `confined`,
    `runtime`, `container` or `kernel` (below).

  An evaluator may add more, such as `home`, `source` or `engine`.
- **`validate`** succeeds when the selection is available.
- **`doctor`** proves the evaluator can run something, not only that it exists: it runs
  a trivial program and reports the result.
- **`run`** executes a program. The adapter receives `run [selection] -- ARGUMENTS`.

## Isolation

`isolation` states honestly what the program can reach.

- **`sandboxed`** (`wasm`, `evm`): the program gets nothing from the host (no
  environment, filesystem or network) unless a flag grants it. A fresh, in-memory
  environment is created for each run.
- **`restricted`**: the program runs in a mainstream sandbox that the evaluator does
  not control (a browser's), and the evaluator narrows what it can reach by policy
  rather than by capability. The [web engine](web-engine.md) is the example: a
  content security policy denies the network by default, but a policy cannot stop a
  page from navigating its window away, and the page runs in whichever browser
  profile the host opened. It sits between the other two. The web engine is a
  library, not an adapter, so no maintained adapter reports this value yet; an
  evaluator that does must say what its policy cannot prevent.
- **`host`** (`jvm`): the program runs as a normal process with the user's full
  privileges. The evaluator selects and launches it and does not confine it.

A tool that runs untrusted content needs evidence from the selected runner.
Use `restricted` for content the user chose to run and wants kept off the network.

`boundary` says what has to fail for the program to reach the host, so a `sandboxed`
claim can be checked rather than trusted:

| Evaluator | `isolation` | `boundary` |
| --- | --- | --- |
| `wasm` (wazero and the external runtimes) | `sandboxed` | `runtime`: no syscall ABI, only the imports the evaluator grants |
| `evm` | `sandboxed` | `runtime`: bytecode interpreted in memory |
| `jvm` | `host` | `process` |

### Verified execution

An evaluator that can gate execution declares `run-verified` on its adapter
contract. Its argv form is `run-verified [selection] -- ARGUMENTS`. The trusted
adapter selects and prepares the runner for that invocation. Before it can
execute guest code, it writes one newline-terminated JSON sandbox `Report` to
stdout, limited to 64 KiB including the newline. The report includes an explicit
grant and the classes the prepared runner enforces. The runner proceeds only
after reading `run\n` on stdin. EOF or any other response denies execution.
Stdin is reserved for the handshake. After approval, stdout and stderr carry
the normal run output. A runner that cannot prepare the input can exit with a
diagnostic on stderr before sending a report.

CTN verifies the selected adapter's package trust, then asks CTO to run this
operation through `ext.sandbox.admission/v1` ([the sandboxing ADR](adr-sandboxing.md#9-admission-through-cto-extsandboxadmissionv1)).
CTO reads the report and approves only an accepted boundary (`runtime`,
`confined`, `container` or `kernel`), enforcement of every required class, and
fresh state with no host access, the requirements CTN sends. The `observe` attributes describe discovery, so they have no role
in admission. CTN shows the accepted boundary in text and the accepted report
in the JSON verdict's `sandbox` field. Embedded WASM and EVM support this
operation. External WASM runtimes require their own enforcement evidence to
participate in verified execution.

A consumer can ask CTO to admit the runner through `ext.sandbox.admission/v1`, as CTN
does. A Go consumer that runs the handshake itself can call
`sandbox.ReadAdmissionReport` (from the `src/cto` module) with a buffered reader
on the trusted launcher's stdout and decide with `sandbox.Admit`. The
consumer can then apply `sandbox.Accept` with its own boundary set and inspect
the grant and enforced classes before writing `sandbox.AdmissionApproval` to
stdin. Use the same reader to drain stdout after approval. Consumers own the
launch timeout and close the approval channel when they deny or cancel a run.
[Sandbox contract](../src/cto/sandbox/admission.go)

## Flags for `run`

Evaluators that grant host access use these spellings, so the same words mean the same
thing everywhere:

| Flag | Meaning |
| --- | --- |
| `--timeout DURATION` | stop the program after this long; `0` means no limit |
| `--env KEY=VALUE` | give the program one environment variable; repeatable |
| `--dir GUEST=HOST` | mount a host directory read-write; repeatable |
| `--ro-dir GUEST=HOST` | mount a host directory read-only; repeatable |

A resource bound has the name its evaluator's own unit gives it, and is documented
with the evaluator: `--memory-pages` (`wasm`), `--gas` (`evm`). An evaluator does not
invent a second spelling for something in the table. Flags come before the program
and are parsed by the adapter; everything after the program belongs to the program.

## Exit status

| Status | Meaning |
| --- | --- |
| `0` | the program succeeded |
| `1` | the program ran and failed, or the evaluator failed |
| `2` | usage error: the adapter's own arguments are wrong |
| `124` | `--timeout` stopped the program |
| `126` | the evaluator cannot run this input (a kind of program it does not support) |
| `127` | the evaluator or a tool it needs is not installed |

An evaluator whose programs have their own exit status (`wasm`) passes it through when
the program ran, so a program that itself exits 124 or 126 is indistinguishable
from the evaluator doing so. Diagnostics from the adapter go to standard error with
the adapter's name as a prefix (`wasm: …`).

## Output

- An evaluator whose program streams output (`jvm`, `wasm`) connects the program's own
  standard streams.
- An evaluator whose program produces a value (`evm`) prints **one JSON object** on
  standard output with a `status`, and the exit status above still applies, so a
  caller can use either. The object never mixes in diagnostics.

## Preflight (optional)

An evaluator that can tell, without running anything, whether it can run an input
offers `--inspect`. It prints a JSON object with at least a `runnable` boolean and
exits 0 whether or not the input is runnable. `wasm` does this: it reports what a
module imports and whether the built-in engine can supply them.

## Determinism

A sandboxed evaluator documents which sources of variation it gives the program, and
gives none by accident. `evm` gives none: its block context (timestamp, number,
origin, coinbase) is fixed unless a flag changes it, so two runs of the same input
give the same result. `wasm` gives the WASI clocks and random source, because WASI
programs expect them, and nothing else from the host.

## Discovery on the host

An evaluator that finds installations on the machine (`jvm`) prefers the user's own
over the system's, and an explicit environment variable such as `JAVA_HOME` over
both, so a developer's choice wins and the result does not change between runs.
Product-specific conventions such as those variables belong in the adapter, not in
ctx.

## Adding an evaluator

1. Declare it as above and implement the five operations.
2. Decide `isolation` honestly and apply the defaults for it.
3. Use the flag names and exit statuses in this page.
4. Document the selection, its default and the evaluator-specific flags in
   the README of the adapter's repository ([xallet/zip](https://github.com/xallet/zip) for the existing evaluators).
5. Add a test that runs a real program through `run`, covering a success, a
   failure, the timeout and an invalid input.

The repository's architecture tests check the parts that can be checked from the
manifest: the declaration and the required operations.

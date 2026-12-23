# Adapter actions and the CTX approval workflow

Status: implemented for `install`, `update`, `remove` and `run`, with local pinned sources, pinned
HTTPS network sources, and granted elevated plans.

CTX owns the `ext.action/v1` wire contract in `src/ctx/system/service/action`.
Its language-neutral fixtures live in `tests/fixtures/system/action/v1`. An
installer adapter opts in with the `action` capability beside `inventory` in its
`ext.adapter/2.0` contract. Invocation is `action -- prepare|execute|verify`, with
one bounded JSON request on stdin and one JSON result on stdout. Native package
formats, scope discovery, installation commands and verification belong to the
adapter. CTX never chooses them by adapter name.

## Actions

An intent names an `action`, an opaque manager-owned `scope`, a package and an exact
version. The action decides what else it carries and what verification must show:

| Action | `version` | `source` | `args` | Verified effect in the complete target scope |
|---|---|---|---|---|
| `install` | the version to install | required | refused | the expected installation is present |
| `update` | the target version | required | refused | the expected installation is present at the target version |
| `remove` | the installed version to remove | refused | refused | the expected installation is absent |
| `run` | the installed version to run | refused | optional | the expected installation is present |

An update installs a pinned artifact like an install does; the adapter's precondition
records the installed version it replaces, so preparation refuses an update of something
absent and a recheck refuses one whose starting point changed. A removal names the exact
version so approval covers what is taken away; another version of the package left in the
scope does not contradict it. A run passes `args` to the installed program as given, never
through a shell: at most 256 single-line strings of at most 1024 bytes. A run changes no
inventory, so its verification establishes only that the installation it ran is still the
expected one; its `execute` response may carry the program's `exit_code` (a signed or, as
Windows reports it, unsigned 32-bit status), which the host records with the resolved step.
An empty `args` array is the same as none, so it does not change an approval digest.

## Source profiles

`install` and `update` carry a pinned source:
- **Local source:** `{path, sha256}` where `path` is absolute and `sha256` is lowercase 64-hex.
- **Pinned HTTPS network source:** `{url, sha256}` where `url` starts with `https://` (plaintext
  `http://` is rejected) and `sha256` is lowercase 64-hex. `path` and `url` are mutually exclusive.
  The host downloads the URL via its configured fetcher into a private scratch file bounded by
  64 MiB and verifies the exact SHA-256 before handing a local snapshot to `execute`.

Every message has `apiVersion: ext.action/v1`. Unknown envelope fields, duplicate
JSON keys, trailing data, invalid UTF-8 and oversized messages are rejected.
Envelopes are bounded to 4 MiB; text fields to 1024 bytes; sources to 64 MiB.
Prepare and verify have a 30-second deadline; execution has a five-minute
budget. Phase failures exit nonzero and may write diagnostics to stderr. The host does
not interpret diagnostic prose as verification evidence. A nonzero exit, malformed result or
lost execute response is an uncertain outcome, never evidence of no effect.

## Generic envelope (`ext.io/v1`)

Per [contract normalization](adr-contract-normalization.md), the same four actions map onto
the universal 4-verb **`ext.io/v1`** envelope (`observe`, `prepare`, `execute`, `verify`), with
the intent as the capability `data`, validated by `tests/fixtures/system/action/v1/data-schema.json`
through `lib/pledge`'s `envelope.validate` service and pinned by
`tests/fixtures/system/action/v1/envelope-cases.json`. The host does not speak that envelope
yet: the phases below are still `ext.action/v1` messages, and moving CTX and the adapters onto
the envelope is the next step. The action rules above hold in both.

## Operations

`prepare` receives `{apiVersion, intent}`. It is read-only and returns a plan:
`{apiVersion, intent, summary, precondition, expected, privilege}`. `precondition`
is an opaque fingerprint owned by the adapter. `expected` contains the exact
inventory installation identity (`id`, `scope`, `package`, `version`). CTX
requires the returned intent to equal the requested intent and the expected
scope/package/version to agree. `privilege` is `none` or `elevated`. Hosts without a configured grant checker and OS elevator
refuse elevated plans; hosts with both verify the per-digest grant (`ext.grants/v1`), pass
`privilege_granted: true` to Agenda's `action_admit`, and dispatch `execute` through the host's
elevator with `ext.privilege` audit records. Preparation must not install, resolve a different version
or silently widen the scope. Plans contain no credentials or executable shell
recipes.

`execute` receives `{apiVersion, plan, claim, source}`; `source` is present exactly when the
plan's intent has one. `claim` identifies the
committed Agenda attempt. `source` is a host-private copy whose hash matches the
plan's source. The adapter checks the input bytes at use and rechecks its live
precondition before mutation. It returns `{apiVersion, outcome, exit_code?}` with `applied`,
`not_applied` or `unknown`. Even `applied` is not sufficient to finish the run.
Adapters must not interpret a claim string as an authorization token: the trusted
host authorizes invocation, and execution confinement remains a separate concern.

`verify` receives `{apiVersion, plan, claim}` and is read-only. It returns
`{apiVersion, outcome, inventory}`. Outcome is `satisfied`, `not_satisfied` or
`unknown`. The inventory uses the existing version-1 inventory report. A
`satisfied` response must contain a complete target scope that holds the exact expected
installation, or for `remove` does not hold it. CTX independently validates that evidence before completing the
claim. A verifier reports exactly the target scope and must not claim `all_scopes`
coverage. CTX rejects evidence that includes any other scope. Failed or partial evidence cannot imply removal.

## CTX ownership

The public `src/ctx/action` application workflow uses Agenda and the same C ledger
as inventory. CTX's command surface is supplied by its installed product package:
`ctx action plan --installer NAME --request FILE`, `ctx action approve RUN DIGEST`,
`ctx action execute RUN`, `ctx action resume RUN`, and `ctx action status RUN`.
It does not add a product-specific built-in command to Ext.

Planning reviews the trusted installed adapter, captures its dependency-closure
digests and the current inventory revision, invokes prepare, and persists the
proposal. The printed approval digest covers all those facts. Approval is an
explicit decision by the local user running the command; embedded hosts must
authenticate their approver before recording it. Ledger records are not grants.
Approval does not transfer across runs, package changes or input changes.

Execution rechecks trust and the reviewed package closure, snapshots the pinned
source, and durably claims work before dispatch. Ledger revision conflicts never
become replayed dispatch authority. The host calls verify even after a successful
execution response. Only matching evidence resolves the original claim. A final
read-only inventory step publishes the verification report with inventory's
existing coverage/deletion semantics, then completes the workflow. A crash during
inventory publication can safely repeat that observation step.

On restart, a dispatched action remains uncertain until verification resolves
it. CTX never automatically dispatches it again. If the expected effect is absent
or cannot be established, the run remains blocked for investigation. Operators
may create a new inspected proposal; this contract promises neither exactly-once
external effects nor automatic rollback. Callers must not run recovery while the
original executor is still live; process ownership and distributed leases are
outside this initial single-controller workflow.

## Native decision ownership

Agenda now owns the approved-action profile's proposal digest, matching approval,
selection and precondition comparisons, execute-versus-recover decision,
expected-effect check, and fresh-commit dispatch guard. CTX calls those C
operations through `cengine/agenda`; it keeps user policy, the workflow definition,
trusted Plugin sessions, private source copies, Ledger commits and command output.
Ledger validates inventory reports and plans their reconciliation. Installer
mechanics remain in the external adapter. A C++ host can use the same described C
operations without importing CTX's Go coordinator.

The exported Go `Digest` helper remains for existing callers and is tested against
C, including escaping and large revisions. Runtime approval and status use C.
No persisted proposal or approval format changes. Deploy this coordinator with
the matching Agenda and Ledger libraries: missing native operations are errors.

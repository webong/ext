# Adapter actions and the CTX approval workflow

Status: initial implementation, local-source installation profile.

CTX owns the `ext.action/v1` wire contract in `src/ctx/system/service/action`.
Its language-neutral fixtures live in `tests/fixtures/system/action/v1`. An
installer adapter opts in with the `action` capability beside `inventory` in its
`ext.adapter/2.0` contract. Invocation is `action -- prepare|execute|verify`, with
one bounded JSON request on stdin and one JSON result on stdout. Native package
formats, scope discovery, installation commands and verification belong to the
adapter. CTX never chooses them by adapter name.

## Initial profile

An intent names `action: install`, an opaque manager-owned `scope`, a package and
exact version, and a local source `{path, sha256}`. The path is absolute and the
SHA-256 is lowercase hex. This profile is deliberately an offline, pinned-source
install, not a universal package-manager command line. Network resolution,
updates, removals and elevated actions require further contract decisions.

Every message has `apiVersion: ext.action/v1`. Unknown envelope fields, duplicate
JSON keys, trailing data, invalid UTF-8 and oversized messages are rejected.
Envelopes are bounded to 4 MiB; text fields to 1024 bytes; sources to 64 MiB.
Prepare and verify have a 30-second deadline; execution has a five-minute
budget. Phase failures exit nonzero and may write diagnostics to stderr. The host does
not interpret diagnostic prose as verification evidence. A nonzero exit, malformed result or
lost execute response is an uncertain outcome, never evidence of no effect.

## Operations

`prepare` receives `{apiVersion, intent}`. It is read-only and returns a plan:
`{apiVersion, intent, summary, precondition, expected, privilege}`. `precondition`
is an opaque fingerprint owned by the adapter. `expected` contains the exact
inventory installation identity (`id`, `scope`, `package`, `version`). CTX
requires the returned intent to equal the requested intent and the expected
scope/package/version to agree. `privilege` is `none` or `elevated`; CTX currently
refuses elevated plans. Preparation must not install, resolve a different version
or silently widen the scope. Plans contain no credentials or executable shell
recipes.

`execute` receives `{apiVersion, plan, claim, source}`. `claim` identifies the
committed Agenda attempt. `source` is a host-private copy whose hash matches the
plan's source. The adapter checks the input bytes at use and rechecks its live
precondition before mutation. It returns `{apiVersion, outcome}` with `applied`,
`not_applied` or `unknown`. Even `applied` is not sufficient to finish the run.
Adapters must not interpret a claim string as an authorization token: the trusted
host authorizes invocation, and execution confinement remains a separate concern.

`verify` receives `{apiVersion, plan, claim}` and is read-only. It returns
`{apiVersion, outcome, inventory}`. Outcome is `satisfied`, `not_satisfied` or
`unknown`. The inventory uses the existing version-1 inventory report. A
`satisfied` response must contain a complete target scope and the exact expected
installation. CTX independently validates that evidence before completing the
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

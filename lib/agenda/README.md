# Ext Agenda

Agenda evaluates workflow definitions and turns events into Ext graph
transactions. A host applies proposed transactions to its graph store and
dispatches authorized work; `ext.workflow` records workflow state. Agenda does
not link or load any graph store or execution library.

## Build and test

Agenda builds with `lib/agenda`, the shared C sources in `util/yyjson` and
`util/sha256`, and the repository license for installation. The build compiles
private copies of both utilities into each Agenda library.

```sh
cmake -S lib/agenda -B build/agenda -DEXT_AGENDA_SHARED=ON
cmake --build build/agenda
ctest --test-dir build/agenda --output-on-failure
```

CMake installs `EXT::agenda_static`, optional `EXT::agenda_shared`, and
`ext_agenda.h`. The `ext-agenda-vX.Y.Z` release workflow packages both libraries
with the CMake metadata, interface description, licenses, and a citation.
The static library exports nothing: `EXT::agenda_static` defines `EXT_AGENDA_STATIC`, which leaves
`EXT_AGENDA_API` empty, so a shared library that links it in keeps Agenda's API to itself
(`scripts/embed-test.sh`).
Applications can load a supplied shared library through the
[Go binding](../../pkg/ext-go/cengine/agenda/binding.go) or the C ABI. The
[signal workflow](../../examples/agenda/go/README.md#signal-workflow-from-releases)
uses the published libraries in a standalone Go app. The
[Pledge-backed recovery example](../../examples/agenda/go/README.md#pledge-backed-recovery-from-a-checkout)
runs the host and guest executables directly.

The [native fixtures](testdata/v1/cases.json) exercise the public C API,
including definition validation, claims, deferred results, cancellation,
retries, and output bindings. The package acceptance script also builds Pledge
and Ledger and runs the shared graph store recovery test. To repeat that test,
set `EXT_AGENDA_LIBRARY`, `EXT_PLEDGE_LIBRARY`, and `EXT_LEDGER_LIBRARY`
to the shared library paths and run:

```sh
go test ./tests/crosslang -run '^(TestAgendaPluginRecovery|TestAgendaWASIRecovery)$' -count=1
```

The recovery suite uses Ledger's file backend.

The fixture runs a reviewed process or WASI guest and uses a test file to record the
install effect. The first host exits after the guest changes the file and before
it records the outcome. A fresh host reopens the same graph store, checks the
effect with a read-only operation, and completes verification. The test checks
that Pledge package facts, Agenda workflow records, and a Ledger recorder
observation share one change cursor before and after reopening the store.
The first recovery commit advances that cursor. The test also exercises
competing and replayed claims.

## Use the C API

Include [ext_agenda.h](include/ext_agenda.h). Library handle `0` serves
`describe`, `schema`, `validate`, `ready`, `resolve_inputs`,
`evaluate_condition`, and `transition`, plus the seven approved-action
operations (`action_validate`, `action_proposal`, `action_approve`,
`action_admit`, `action_recheck`, `action_verify`, and `claim_dispatch`;
see [Approved-action decisions](#approved-action-decisions)).
Release returned JSON buffers with `ext_agenda_free`.
[interface.json](interface.json) describes the operation inputs and outputs.

1. Open a graph store (for example `lib/ledger`) and register the result of `schema`.
2. Read `store.snapshot` for `ext.workflow` and pass it with a `start` event to
   `transition`. The definition contains an ID, a version, and an ordered
   list of steps. Steps invoke named contract operations, wait for named
   signals, or ask the host to start child runs. A run pins the definition
   and its digest.
3. With `dispatch: "explicit"` on start, read `ready` and send an `advance`
   event for a chosen step. Independent steps can be advanced and claimed
   from the same run. By default, Agenda stages the next eligible step after
   start or completion and keeps a single work item active per run.
4. Apply each proposed transaction to the graph store with `store.apply`. A
   `changed` commit response means that the namespace revision advanced.
   Read a fresh snapshot and reevaluate the event. A null transaction means
   Agenda already accepted that event.
5. Commit a `claim` before dispatch. Require a fresh commit that puts that
   work in `claimed` with the caller’s claim ID. The store’s `replayed: true`
   acknowledges an earlier commit. Use `invocation.input` when present. A host
   that stops after the commit and before dispatch can send the same claim
   event, with the same context, again: while that claim is current, Agenda
   returns a null transaction and the same `invocation`.
6. Report results through `complete` or `signal`. Use the original work ID
   and attempt. A completion also carries the claim ID. Each retry increments
   the attempt when claimed and keeps the logical work ID. Host-owned timers
   send `timeout` or recheck `ready` with the current Unix time in seconds.

`complete` can succeed, skip, fail, defer, or mark the outcome unknown. A
skip satisfies dependencies. A deferred attempt holds its identity until
completion or timeout. A failed step can retry when its policy permits it
and its backoff has elapsed. An unknown outcome blocks new claims pending
reconciliation. The host can resolve it with a result for the original claim.
When a step fails without a retry, the unstarted steps that depend on it can
never run. If they are all optional the run can still complete; if one is
required the run fails. Cancellation preserves completed effects and closes
the run to new work. The outcome of a claim that was already dispatched
(claimed, deferred or unknown) is still recorded, without staging more work.

For a step guarded by `metadata.when`, Agenda returns the next condition leaf
and its JSON Pointer before committing a claim. The host evaluates that leaf
against the resolved context and input, then supplies `guard_outcomes` to the
claim. Agenda short-circuits `all`, `any`, and `not` and stages a skipped or
failed outcome when applicable. Child steps return a child-run request with a
stable ID derived from the parent attempt. The host uses ordinary completion
events for awaited children and acknowledges detached child dispatches.

## Graph data

The [v1 schema](testdata/v1/schema.json) defines vertices for definitions,
steps, runs, work, event receipts, and package references. Work IDs remain
stable across retries. Graph links retain the step’s prerequisites, the run’s
pinned definition, and the optional package selected by the host. A package
reference points to the package ID in `ext.package`.

Agenda accepts up to 64 steps per definition, 8 MiB per request, and 16,384
vertices or edges per snapshot. Every run lives in the one `ext.workflow`
namespace, so the host retires runs it no longer needs: a `retire` event for
a completed, failed or cancelled run with no outstanding claim deletes the
run, its work, event receipts and package references, and keeps the shared
definition. The store's change history keeps what was deleted. Retire a run
only once callback replay for it is no longer possible; a retired run is not
found, and its run ID should not be reused. In explicit dispatch, callback receipts
are scoped to the run, step, attempt, and event ID.

Successful results can carry a JSON `output` or an application-owned
`result_ref`. Explicit JSON null is present output. A binding can read context
or a direct prerequisite’s output using a JSON Pointer. Context and resolved
inputs used during a claim are ephemeral. Persisted definitions and outputs
follow [Ext graph attribute rules](../ledger/testdata/store/v1/rules.json).

## Approved-action decisions

The `ext.action/v1` profile is evaluated in C through `ext_agenda_call` on
handle zero. It does not execute an installer or commit a transaction:

| Operation | Input | Result |
| --- | --- | --- |
| `action_proposal` | `proposal`, optional requested `intent` | Stable proposal `digest`; changed intent is rejected |
| `action_approve` | `proposal`, approved `digest` | Reject a nonmatching digest |
| `action_admit` | `proposal`, approval work attributes, current `selection`, execution `work` attributes, `resume` | `next`: prepare, recover or verify; `resolve_execution` indicates whether the original claim needs completion |
| `action_recheck` | `proposal`, fresh `plan` | Reject a changed live plan |
| `action_verify` | `proposal`, the adapter's `ext.io/v1` verify response as `evidence` | `next: publish` only when one completely observed target scope holds the expected installation, or for remove does not |
| `action_validate` | `kind` (`plan`, or `prepare`, `execute` or `verify` followed by `-request` or `-response`) and `message` | Reject a message outside the action profile |
| `claim_dispatch` | Proposed `transaction`, durable `commit`, `work_id`, `claim_id`, `attempt` | Reject acknowledgments, replayed commits, stale revisions or mismatched claims |

These operations evaluate host-supplied facts. The host must authenticate its
approver, obtain the current trusted package selection, and pass the actual
graph commit. Before `action_verify`, validate the full inventory report
against the graph store's inventory schema; Agenda checks the expected effect,
not the inventory schema. This keeps the libraries independent. The action profile admits privilege `elevated`
only with `privilege_granted: true` from a host that checked the grant. An uncertain mutation can be verified on resume but is
never dispatched again. Recovery assumes one controller and a stopped original
executor; this is not a distributed lease or an exactly-once effect guarantee.

Proposal digests retain the original encoding: ordered proposal/selection/plan
fields, sorted digest-map keys, omitted empty identity version, exact unsigned
inventory revision, UTF-8 JSON with Go-compatible HTML and Unicode separator
escaping, and SHA-256. `src/action.c` defines that ordering; shared
`testdata/v1/action-cases.json` and the Go digest compatibility test pin it.
Existing approvals remain valid. Hosts using these operations need an Agenda
build that exposes them; they must fail closed on an older library, not emulate
the decisions locally.

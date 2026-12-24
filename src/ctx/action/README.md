# Approved installer actions

`action` connects CTX inventory to an explicit approval workflow over C Agenda
and Ledger. Installer adapters own native preparation, installation and evidence;
CTX owns approval, trust checks, durable claims and publication.

The `ext.action/v1` profile installs, updates, removes or runs an exact version in an
explicit adapter-owned scope. Install and update take a hashed local or pinned HTTPS
source; remove takes nothing more; run may take `args`. See the [contract ADR](../../../docs/adr-adapter-actions.md)
and [wire fixtures](../../../tests/fixtures/system/action/v1/cases.json).

## Through the installed CTX product

Start with `ext package inventory scan` and `ext package inventory --json` to inspect known scopes.
Write the `ext.io/v1` prepare request, its intent in the chosen installer's scope and package
vocabulary. CTX forwards it to the adapter as given:

```json
{
  "apiVersion": "ext.io/v1",
  "kind": "request",
  "verb": "prepare",
  "capability": "ext.action/v1",
  "data": {
    "action": "install",
    "scope": "<adapter-owned scope>",
    "package": "<exact package name>",
    "version": "<exact version>",
    "source": {"path": "/absolute/path/to/package", "sha256": "<64 lowercase hex digits>"}
  }
}
```

The other actions use the same request with their own inputs, for example:

```json
{"apiVersion": "ext.io/v1", "kind": "request", "verb": "prepare", "capability": "ext.action/v1", "data": {"action": "remove", "scope": "<scope>", "package": "<package>", "version": "<installed version>"}}
{"apiVersion": "ext.io/v1", "kind": "request", "verb": "prepare", "capability": "ext.action/v1", "data": {"action": "run", "scope": "<scope>", "package": "<package>", "version": "<installed version>", "args": ["--version"]}}
```

```sh
ctx action plan --installer NAME --request intent.json
# Review the returned proposal, then supply its run and exact approval_digest:
ctx action approve RUN DIGEST
ctx action execute RUN
ctx action status RUN
ext package inventory --installer NAME --json
# After the original executor has stopped, recover uncertain effects:
ctx action resume RUN
```

`ctx` above denotes the product command supplied by its installed Ext package.
The only public executable is `ext`; hosts route product commands dynamically.
These are not new Ext built-ins. Planning is read-only at the installer; it
persists a proposal in the ledger. Execution requires the exact approved plan,
unchanged adapter closure, a matching live precondition and pinned input bytes.
Verification must establish the expected installation in a complete scope (or, for a
removal, its absence from one) before inventory is published. A partial or failed verifier leaves existing inventory
untouched. Other scopes are retained.

## Embedded hosts

Open the C Agenda library and a C ledger store, then construct `action.Host`:

```go
host := action.Host{
    Agenda: agendaLibrary,
    Store: ledgerStore,
    Open: func(ctx context.Context, name string) (action.Session, error) {
        return action.OpenInstalled(ctx, installedStore, name, projectDirectory)
    },
}
planned, err := host.Plan(ctx, installerName, request)
// Render planned.Proposal and obtain an authenticated user's decision.
// Only after approval:
err = host.Approve(ctx, planned.Proposal.Run, planned.Digest)
err = host.Execute(ctx, planned.Proposal.Run, false)
// After interruption, with the original executor stopped:
err = host.Execute(ctx, planned.Proposal.Run, true)
```

Handle every returned error in application code. `OpenInstalled` snapshots the
trusted dependency closure using the C plugin library (`EXT_PLEDGE_LIBRARY` or a
provided library). A shell adapter's nested call runs ctx itself (`EXT_EXECUTABLE`), since ctx is
a program and not an ext command. A custom `Session` must provide equivalent
trust/snapshot guarantees and respect cancellation and output bounds.

The CLI locates Agenda through `EXT_AGENDA_LIBRARY`, a registered provided library,
or `ext-lib` beside the ctx executable. Ledger uses CTX's existing location
policy (`EXT_LEDGER_LIBRARY`, `EXT_LEDGER_PATH`). Embedded hosts supply both
library handles explicitly.

## Repeatable acceptance

`scripts/package-acceptance.sh` requires the contract tests and native-backed
workflow tests, including a process that exits after its effect and before claim
completion. Missing or skipped required tests fail the gate.

For an installed real adapter, run:

```sh
EXT_ADAPTERS=/path/to/caller-supplied/adapters scripts/ctx-action-acceptance.sh
```

The adapter directory must contain Python's updated action implementation and
`agenda_acceptance.py`. The script builds the native libraries and product,
seals/installs/trusts packages, uses fresh local virtualenvs, and exercises both
the CLI and embedded API. It fetches no adapters and installs no global packages.
It retains its temporary evidence directory and prints the location.

This is a single-controller workflow. It does not grant elevation, coordinate
distributed executors, automatically retry uncertain mutations, or roll back
native installations. An unresolved effect remains blocked for investigation.

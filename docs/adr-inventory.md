# ADR: Inventory across installers

Status: proposed on 2026-12-03, accepted on 2026-12-05. This is the contract for the first milestone of the
[product direction](adr-product-direction.md#first-milestone). It covers a read-only
inventory of what the six first-class installers have put on a machine, published into the
ledger and shown from the shell and from an embedded host. Its fixtures are
`tests/fixtures/system/inventory/v1`, and the Go reference is
`src/ctx/system/service/inventory`. Ledger's described C API now owns publication
validation, identities and coverage-aware graph planning (`inventory_validate`,
`inventory_key`, `inventory_plan`, and over a store `inventory_namespace`, `inventory_record`
and `inventory_view`). `ext package inventory` is the command line: it runs the adapters and
hands each outcome to the ledger (decision 7).

## Context

[Program discovery](adr-program-discovery.md) already answers "which copies of this
executable exist, and what installed them?". It is deliberately narrow. An installer
adapter's `programs` operation reports only the executables someone has declared interest in,
and never everything it owns.

The product direction asks a broader question: what has each installer put on this machine,
in which scope, at which version, and from where? That question needs four things program
discovery does not have:

- a full listing per installer;
- records that are not executables, such as a cask, a Python distribution, a container image
  or an Android SDK platform;
- a statement of how much of each scope the installer could see;
- a deletion rule that never mistakes a failed scan for removed software.

This ADR uses the word **installer** from program discovery, where `manager` already means a
workload manager such as Docker or Podman. "Package managers" in the product direction means
the same thing.

## Decisions

1. **The contract is a new installer-adapter operation, `inventory`** (decided
   2026-12-03; the caller changed on 2026-12-15, decision 7). It sits beside `programs` and does
   not widen it. The host calls it, checks it and publishes the result. The contract's Go package is `src/ctx/system/service/inventory`, and
   its fixtures are `tests/fixtures/system/inventory/v1`.
2. **The shell view is a read-only `ext package inventory`** (decided 2026-12-03 as
   `ext ctx inventory`; moved by decision 7). It reads what
   the ledger holds and never scans on its own. For each installer and scope it shows the
   coverage and the time of the last scan. It has a `--json` form for scripts and agents.
   Program discovery's rule "there is no command that lists programs" stays true for
   programs; it does not extend to the inventory.
3. **Container engines report images and containers** (decided 2026-12-03). An image is an
   installation. A container is an instance linked to the image it was made from, when the
   engine still lists that image.
4. **An installer can report every scope it manages** (decided 2026-12-05). A report that sets
   `all_scopes` lists all of them, so a scope CTX held before and the report leaves out is gone
   and is removed with its records. There is no `forget` command: a correct report makes manual
   repair unnecessary.
5. **The adapter view of the graph is no longer called inventory** (decided 2026-12-05). The
   ledger operations `observe_inventory` and `resolve_inventory` became `observe_adapters` and
   `resolve_contexts`, and in Go `ObserveInventory`, `ResolveInventory` and `Inventory` became
   `ObserveAdapters`, `ResolveContexts` and `Contexts`. "Inventory" now means installed software
   only. The host inventory (shells, filesystems, webviews) keeps its name.
6. **Keg-only and unlinked Homebrew installs are installations** (decided 2026-12-05), with
   `linked: false` as an attribute and their programs at their Cellar paths.
7. **The inventory is a workflow of `ext`, not of CTX** (decided 2026-12-15).
   `ext package inventory` shows what the ledger holds, and `ext package inventory scan` runs each
   trusted installer adapter and records the answer. A product is a program and the `ext`
   host is the one installer, so a view of what installers put on the machine belongs beside
   `ext package`, whichever product a user has installed. The C++ `ext` asks pledge's `package_run` to run each adapter
   from a private copy of the bytes that were approved, bounded in time (30 seconds) and output
   (4 MiB), and leaves everything about the graph to the ledger library: validation, keys,
   merging, the namespace and schema (`inventory_namespace`), the revision-checked publication
   (`inventory_record`) and the view (`inventory_view`). The namespaces are
   `ext.inventory.<installer>`, with no product in the name. CTX has no inventory command and
   `ctx graph scan` no longer runs the installers; its actions still publish what they verify
   through the Go package `src/ctx/inventory`, a thin layer over the same three operations that
   an embedded Go host also uses. Nothing in C++ or Go repeats a rule of the ledger. An
   adapter that declares requirements on other packages is not run by this command yet.

The product direction's decisions apply as written. The inventory observes and never acts
(decision 1 there). An installation is keyed by installer, scope and the installer's own ID,
and it is never merged with another installer's (decision 2). The first installers are
Homebrew, nvm/npm, pip/python, Docker/Podman, Xcode and the Android SDK (decision 3). Scans
run unprivileged (decision 4).

## The `inventory` operation

An adapter that declares the optional `inventory` capability is called as `inventory`, with no
arguments, under the same process protocol as `observe` and `programs`. It writes one UTF-8
JSON object to stdout:

```json
{
  "version": 1,
  "scopes": [
    {"id": "prefix", "kind": "system", "location": "/opt/homebrew",
     "coverage": {"state": "complete"}, "observed_at": "2026-12-03T10:00:00Z"}
  ],
  "installations": [
    {"id": "formula/php@8.3", "scope": "prefix", "kind": "formula", "package": "php@8.3",
     "version": "8.3.12", "provenance": {"source": "homebrew/core", "requested": true},
     "programs": ["/opt/homebrew/Cellar/php@8.3/8.3.12/bin/php"]}
  ],
  "instances": []
}
```

- A **scope** is one place the installer manages: a prefix, a user's home, a virtual
  environment, a container engine or an SDK root. Its `kind` is `system`, `user`, `project` or
  `environment`. Its `coverage` is a collection status from
  [the capability rule](adr-architecture.md#the-rules-of-capability-contracts): `complete`,
  `partial`, `permission-denied`, `unsupported` or `unavailable`, with a reason where something
  is missing. Only a `complete` or `partial` scope lists records.
- An **installation** is something the installer put in a scope, under the installer's own
  name for it. `id` is stable for the installer and unique within the scope. `kind`
  (`formula`, `cask`, `distribution`, `image`, `runtime`, `platform`) and `package` are the
  installer's own vocabulary. `version` is optional, because some installers cannot say.
  `programs` lists the executables it ships, as absolute paths.
- An **instance** is a copy made from an installation that runs or can run, such as a
  container. Its `state` is `running`, `paused`, `stopped` or `unknown`.
- `all_scopes`, when true, says the report lists every scope the installer manages
  (decision 4). An adapter sets it only when it knows the full set, such as every virtual
  environment it tracks.
- Records may carry an `attributes` object. As with `observe`, an attribute never holds a
  credential.

The bounds are 4 MiB, 64 scopes, 20,000 installations, 5,000 instances, 256 programs per
installation and 1,024 bytes per field, with 30 seconds per call. A report over a bound is
`too_large`. An adapter that would exceed one reports what fits and marks the scope `partial`.
The fixtures pin every other rule, including that unknown fields are invalid.

An adapter that declares `inventory` takes the role `installer`. A container engine adapter
such as `docker` keeps its engine and its `virtualizer` role and adds `installer`.

## Identity

An installation's vertex ID is the hex SHA-256 of `installation`, the installer adapter's
name, the scope ID and the installation ID, joined by NUL bytes. An instance's ID is formed the
same way with `instance`. The version is not part of the key, so an upgrade in place updates the
vertex instead of replacing it. Side-by-side versions, such as `nvm`'s `node/20.18.0` and
`node/22.11.0`, are separate IDs that the installer chooses.

Several things follow from this key:

- The same image in Docker and in Podman is two installations.
- `requests` in two virtual environments is two installations.
- Postgres from Homebrew and a Postgres image are unrelated records.
- Nothing merges records across installers or scopes.

What links an installation to a capability is the program it ships. The graph already relates a
context to the program it uses (`uses-program`). An installation's `programs` connect that
program to the installation that shipped it. An explicit `provides` relation, from an
installation to a contract requirement, waits for a consumer that needs one.

## Coverage and deletion

CTX keeps, for each installer, the last coverage and time of each scope and the records of
each scope. A valid report changes them scope by scope:

| The scope's coverage | Effect |
| --- | --- |
| `complete` | The scope becomes exactly what the report lists. Records it no longer lists are removed. |
| `partial`, `permission-denied`, `unavailable` | Listed records are added or updated. Nothing is removed. |
| `unsupported` | Records are kept. Only the coverage changes. |
| Not in the report | Nothing changes, unless the report sets `all_scopes`: then the scope and its records are removed. |

A failed run changes nothing. That covers a timeout, a non-zero exit, output that is not a
valid report, and a report over a bound. The failure is recorded against the installer, and the
records keep their original `observed_at`. This differs on purpose from `observe`, where a
failing collector loses its contexts at the next successful scan.

`Merge` in `src/ctx/system/service/inventory` is the reference for this rule, and the
`publication` fixtures pin it.

## Publication in the ledger

Each installer has its own namespace, `ext.inventory.<adapter>`. An adapter name the ledger does not accept in a namespace (one with an underscore, such as `docker_desktop`) becomes `ext.inventory.x-` followed by the first 16 bytes of the name's SHA-256 in hex. The installer vertex `installer` records the last run: `ok`, or `failed` with its code and time. Its vertex kinds are
`scope`, `installation` and `instance`, and its edge types are:

- `in-scope`, from an installation or an instance to its scope;
- `instance-of`, from an instance to its installation.

The host applies the merged state with `store.reconcile`, giving the namespace revision it read. Per
the [graph ADR](adr-ext-graph.md), only a complete snapshot of a namespace may drive deletion.
The merged state is that snapshot: the ledger's `inventory_plan` builds it from what the ledger
holds and from the report, so scopes that were not complete carry their records forward
unchanged. A `changed` result means another writer moved the namespace. The host reads the
namespace again and plans once more. Edges stay within the namespace, so program paths are attributes. A reader joins them
to `ext.system` program vertices by path, as program discovery joins an `executable`
attribute.

Every record is an observation. Nothing in this namespace grants trust, approves a call or
authorizes a change to the software it describes.

## Scanning

`ext package inventory scan [--installer NAME]` calls `inventory` on every trusted adapter that
declares it, four at a time, and publishes each valid report. Scans run as the user. A scope the
user cannot read is reported as `permission-denied`, never by asking for elevation. Adapters
are trusted through the package trust of `ext package trust`: `ext` runs no installer that has
not been approved, and one whose bytes changed since is not run.

## The shell view and embedded hosts

`ext package inventory [--installer NAME] [--scope ID] [--json]` reads the namespaces. For each
installer it prints each scope with its coverage, time of last scan and number of records, and
then the installations with their package, version, scope and source. When an installer has
never been scanned, or its last run failed, the view says so instead of showing an empty list.
`--json` gives the same records with their keys.

An embedded host uses the same contract without the CLI. It runs the adapters through the
plugin engine, checks reports with the contract package, merges them, and reconciles its own
ledger. The milestone runs the same fixtures and workflow through both paths (product
direction, decision 5).

## The first installers

Each adapter owns its native behaviour; the table records what it is expected to report. The
adapters live in the [adapter repositories](adapter-repositories.md).

| Installer | Scopes | Installations | Instances |
| --- | --- | --- | --- |
| `homebrew` (`xallet/zip`) | the prefix | formulae and casks, with tap and whether requested | — |
| `nvm` (`xallet/zip`) | the nvm directory | Node versions; each version's global npm packages as their own scope | — |
| `python` (`xallet/zip`) | each interpreter's site and each known virtual environment | distributions | — |
| `docker`, `podman` (`xallet/vat`) | each engine context or machine | images, keyed by digest | containers |
| `xcode` (`xallet/zip`) | the Xcode applications and the simulator runtimes | Xcode versions, simulator runtimes | — |
| Android SDK (new, `xallet/zip`) | the SDK root | SDK packages | — |

Every installer above is held to conformance tests against the real tool in its own
repository.

`nvm` and `xcode` are declarative installers today: they carry only `program_roots` and no
executable, and a declarative adapter cannot have one. Each gains an executable (and stops
being declarative) to serve `inventory`.

## Non-goals

- Installing, updating, removing or running anything. Those are later verbs, each a host
  opt-in.
- Privileged scans, or a helper that has privilege.
- Watching installers continuously. A scan is a dated observation.
- Merging records across installers into one "software" identity.

## Open questions

None. The three questions raised on 2026-12-03 were decided on 2026-12-05 (decisions 4 to 6).

## Steps

1. This ADR, the fixtures and the Go contract package. Done.
2. `inventory` in the scan and the ledger publication, with the fixtures run end to end
   on memory and file stores. Done: `src/ctx/inventory` publishes, and its tests run the
   publication fixtures on the C ledger.
3. The shell view. Done as `ext ctx inventory`, and moved to `ext package inventory` (decision 7).
4. The six installers in their repositories, each with conformance tests against the real tool.
   Done: xallet/zip#1 (`homebrew`, `nvm`, `python`, `xcode`, `android`) and xallet/vat#1
   (`docker`, `podman`), merged on 2026-12-04. They declare `stability = "stable"`; the other
   xallet adapters are experimental (product direction, decision 6).
5. The embedded-host path, running the same workflow. `src/ctx/inventory` takes the runner and the
   ledger store from its caller, so an embedded host uses it without the CLI;
   `examples/inventory` shows one.
6. Release the adapters as sealed packages and an `ext` binary with `ext package inventory`.
   Done: the adapters' `v0.1.0` releases in xallet/zip and xallet/vat (2026-12-06) and `ext-v0.4.0`
   (2026-12-21).

## Repeatable installed-adapter acceptance

Run `scripts/inventory-acceptance.sh` with `EXT_ADAPTERS` pointing to caller-supplied
adapter package sources. The default pair is Homebrew and Python; both must have
real installations visible to the current user. For example, with a local checkout
of the `xallet/zip` adapter repository:

```sh
EXT_ADAPTERS=/path/to/zip scripts/inventory-acceptance.sh
```

`EXT_INVENTORY_INSTALLERS="installer-a installer-b"` selects a different pair (or
more). Each must declare `inventory` and have a usable packaged entrypoint; this
script does not build adapter code or test native-manager-specific behavior.
`EXT_INVENTORY_BUILD_DIR` optionally retains the Ext build for reuse. Without it,
the temporary build is removed on exit. The runtime home, installed package store
and ledgers are isolated from the user's Ext state. Native inventories are read
with the current user's access; no native software is installed or removed.

The gate builds the native libraries and the CLI, then:

- Seals and installs the supplied adapter packages using `ext package`, verifies
  that installation did not grant trust, and explicitly trusts the test copies.
- Runs the real `ext` executable: checks that reading the inventory does not
  initiate a scan, and runs `ext package inventory scan`.
- Requires a successful, nonempty inventory from **every** selected installer.
- Uses the public `inventory.Scan` API with a caller-owned runner and separate C
  file ledger, then reopens that store and compares installation identities,
  versions, provenance and instance relationships with the CLI's records.
- Replays an incomplete version of each real report at the embedded runner
  boundary, omitting its installations and instances, then simulates a failed
  invocation. Neither case may delete previous records. Fresh CLI processes read
  the reopened ledger and must expose partial coverage and failure respectively.

The incomplete-report replay is controlled fault injection, not a claim that a
real native manager failed during the run. The adapter repositories own their
native-tool failure tests. Ext's scripted CLI regression independently checks
partial and failed adapter responses through its actual scan/invocation path
(`bin/cmd/tests/e2e_inventory.sh`).
The publication fixtures additionally cover scope replacement and deletion on
complete scans, including preservation of omitted scopes.

The script uses the acceptance result checker: missing prerequisites, skipped
required tests, empty inventories and failed scans cannot produce a passing gate.
Ordinary Go tests skip the real-adapter case unless the script supplies its
inputs. Ext CI never fetches adapters; run this gate explicitly with adapter
sources and appropriate native tools available. This proves runtime use of staged
packages, not independently published Go module resolution or every platform.

## Native publication boundary (2026-12-09)

`src/ctx/inventory` delegates the namespace, the planning, the commit and the view to the C
ledger through `cengine/ledger.NativeStore` (`InventoryNamespace`, `InventoryRecord` and
`InventoryView`; `InventoryPlan` stays for a caller that commits itself). There is no Go
publication fallback. Its `Store` interface is those two calls, and a decorator used for
publication must forward them to its native store. Older C libraries without them return
unsupported and must be upgraded alongside this host change.

The Go contract's types, author-side validation, key helpers and compact fixture
merge model stay portable for guest authors. Native publication independently
validates the evidence and executes the graph reconciliation rules. The shared
fixtures hold both to the same contract. No published module paths change.

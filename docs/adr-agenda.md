# ADR: Agenda workflows on the shared Ext graph

**Status** Accepted for Ext on 2026-12-05.

Recorded in [GitHub issue #257](https://github.com/webong/ext/issues/257).

## Context

Ext needs durable workflows that can coordinate authorized Plugin operations
and resume when a host loses the outcome of an external call. The
[Ext graph ADR](adr-ext-graph.md) defines the graph contract that these
workflows share with package facts and host observations.

## Decision

- Agenda is a portable C library in `lib/agenda`. It evaluates a versioned
  workflow definition using an Ext graph snapshot and an event, then returns
  a proposed transaction for `ext.workflow`.
- The host opens one Ext graph store through Ledger. It commits Agenda's
  workflow records, Plugin's package facts in `ext.package`, and Ledger's
  recorder observations in `ext.system` to that store. Each library links
  independently.
- The host chooses the provider and authorizes the operation. It dispatches
  work only after a fresh claim commit. A revision conflict calls for a fresh
  snapshot and reevaluation. A replayed claim acknowledges an earlier commit.
- If a call's result is lost, the host reconciles the outcome for the original
  work and attempt. Agenda blocks another claim until that outcome is resolved.
  The host also supplies timers, external condition results, and child-run
  dispatch.

## Build independence

The standalone build landed on `main` in
[PR #266](https://github.com/webong/ext/pull/266) at `fe38ac0`. Agenda now builds
and installs without the `lib/plugin` tree. Agenda and Plugin each compile
private copies of the pinned parser in `util/yyjson` and the SHA-256
implementation in `util/sha256`. Plugin keeps the public `ext_plugin_sha256`
entry point.

Agenda's fixtures passed in an isolated source tree containing `lib/agenda`,
the two shared utility directories, and the repository license. Both installed
static libraries also linked into one smoke-test executable.

## Alternatives considered

A workflow-specific database would give the host a second persistence and
recovery model. Putting workflow transitions in Plugin or Ledger would couple
them to execution or storage mechanics. A shared graph lets each library keep
its own contract while the host coordinates all three.

## Compatibility

Existing file and SQLite stores can migrate package facts from `ext.plugin` to
`ext.package` with `ext package graph migrate`. The command preserves record
IDs and retained history, updates live references, and resumes after
interruption. Stop legacy package writers before migrating.

## Verification

Native Agenda fixtures cover the workflow contract. Package acceptance requires
both durable backends when SQLite is enabled. The crash test reopens the same
store after a Plugin guest performs an install and the host exits before
recording the outcome. It verifies that the three libraries share one change
history and that recovery completes without repeating the install. Migration
coverage includes fresh stores with legacy facts, interrupted copy and
reference-rewrite phases, and the CLI entry point.

# inventory v1

`cases.json` holds the contract of an installer adapter's `inventory` operation
([the inventory ADR](../../../../../docs/adr-inventory.md)): the report an installer gives of what it
has installed, the graph keys of its records, and how a report changes what CTX stores for that
installer. The Go reference is `src/ctx/system/service/inventory`.

**Wire form**: one JSON object, `version` (1), `scopes`, and optionally `all_scopes` (a boolean), `installations` and
`instances`, in snake case. A scope has `id`, `kind`, an optional `location`, `coverage` (`state` and
an optional `reason`) and `observed_at`. An installation has `id`, `scope`, `kind`, `package`, and
optionally `version`, `provenance` (`source`, `requested`), `programs` and `attributes`. An instance has
`id`, `scope`, `kind`, `state`, and optionally `installation` and `attributes`. Unknown fields are
invalid.

**Rules**:

- There is at least one scope, scope IDs do not repeat, and a scope's kind is `system`, `user`,
  `project` or `environment`.
- Coverage follows `capability/v1` (without the process-only `exited`). `observed_at` is RFC 3339.
- Only a scope whose coverage is `complete` or `partial` lists installations or instances.
- Installation and instance IDs do not repeat within a scope; the same ID in two scopes is two records.
- IDs, kinds, packages, versions and sources are non-empty, at most 1024 bytes, valid UTF-8 and free of
  control characters. A program is an absolute POSIX or Windows path, listed once per installation;
  two installations may list the same program.
- `attributes` is a JSON object.
- An instance's `installation`, when given, names an installation of the same scope in the same report.
- `limits` gives the bounds. A report over a bound is `too_large`; a field over 1024 bytes is `invalid`.

**Keys**: an installation's vertex ID is the hex SHA-256 of `installation`, the installer adapter's
name, the scope ID and the installation ID, joined by NUL bytes. An instance's uses `instance`, and a scope's is the hex SHA-256 of `scope`, the installer's name and the scope ID. The
version is not part of the key, so an upgrade in place keeps the vertex.

**Publication**: each step is a report or a failed run, with the code it gets, the stored state after
it (scopes, each with its last coverage and time, installations by ID with their version, and instance
IDs sorted) and what it removed. A complete scope is replaced by what it lists. A partial,
permission-denied or unavailable scope only adds and updates. An unsupported scope, a scope the report
leaves out, a failed run and an invalid report change nothing. The one exception is a report that sets
`all_scopes`: it lists every scope the installer manages, so a scope it leaves out is gone and is
removed with its records (`removed.scopes` names it).

# ADR: Privilege as a separate per-action grant

Status: proposed and accepted on 2026-12-05. This turns decision 4 of the
[product direction](adr-product-direction.md#decisions) into a contract. Steps 2–5 are
implemented in `ext` (manifest `privilege` in C and Go, grant store and CLI commands,
`ext.privilege` ledger namespace, and POSIX/macOS/Windows elevators with OS logging);
Step 6 (first elevated operation in an external installer adapter) is tracked in
`xallet/zip#8`.

## Context

The first milestone only reads, and it runs unprivileged
([inventory ADR](adr-inventory.md#scanning)). The next verbs change a machine: install, update,
remove. Some of them need more than the user has. A Homebrew formula usually installs as the
user. An Xcode command-line tools install, a system Python package, a `.pkg` installer, or an
Android SDK under `/opt` may need root, polkit or UAC.

Decision 4 settled the principles on 2026-12-03:

- An adapter declares which operations need elevation.
- Elevation is approved separately from package trust and from permission to invoke.
- The OS does the escalating (sudo, polkit, UAC), and ext never holds root.
- Inventory runs unprivileged.
- The ledger records every elevated action.

Ext already has two separate approvals. **Package trust** (`EXT_HOME/packages/.package-trust.json`)
says a reviewed package may run at all, and changes to the package undo it. **Selection and
invocation** say which adapter a product calls for which work. Neither one says the package may
run as another user. A manifest value never grants authority
([plugin contract](adr-plugin-contract.md#manifest-license-and-metadata)), and neither can a
declaration of elevation.

## Decisions (accepted 2026-12-05)

1. **Elevation is declared per operation in the package manifest.** An operation of a contract
   may set `"privilege": "elevated"`. That makes it a field of `ext.io/v1`, so it is decoded and
   checked by both the C engine and Go, and the trust digest covers it. A declaration only
   says the operation *may* run elevated. It grants nothing. An operation that does not declare
   it is never elevated, and `inventory`, `observe`, `list` and `programs` may not declare it.
   This is not product metadata (`ext.adapter/v1`), because CTN and CTO packages need the same
   rule and ext enforces it, not a product.

2. **The grant is its own record, per package digest and operation.** `ext package grant
   <package> <operation>` records an elevation grant beside trust, in its own file under
   `EXT_HOME/packages`. It names the package's sealed digest, so a new version needs a new grant,
   just as it needs new trust. `ext package revoke` removes it, and `ext package inspect` lists
   the grants. Trust is required first. A product may ask the host to grant through its own
   approval UI, but the record is the same, and no product can write it on its own.

3. **The OS escalates, every time.** A grant lets ext *ask*; it never makes the OS skip asking.
   Ext starts the elevated operation through the platform's mechanism, so the user sees the OS's
   own prompt and ext never sees a password:
   - macOS: `sudo` when there is a terminal; Authorization Services (in `pkg/ext-darwin`) for
     an embedded host or a GUI;
   - Linux: `pkexec` (polkit), or `sudo` when there is a terminal;
   - Windows: UAC through `ShellExecute` with `runas` (in `pkg/ext-windows`).

   Ext never reads a password, never uses `sudo -S` or `NOPASSWD` rules it wrote, installs no
   setuid helper and runs no privileged daemon. With no terminal and no host mechanism, the call
   fails as `permission-denied` with reason `permission`, without trying.

4. **The elevated process is narrow.** It runs the artifact from the sealed package store,
   checked against its digest just before escalation, with only the operation's arguments, an
   allowlisted environment and the operation's time bound. It inherits no ext state, store
   handle or open descriptor beyond the protocol's pipes. Output comes back through the same
   adapter protocol and is checked as usual.

5. **Every elevated call is written to the ledger, before and after.** The namespace
   `ext.privilege` gets an intent record (package, digest, operation, a digest of the arguments,
   the grant, the invoking user and product, and the time) before ext asks the OS, and an outcome
   record (exit status, duration, result code) after it. If ext cannot write the intent, it does
   not run the operation. A declined OS prompt is recorded as an outcome too.

6. **An embedded host supplies the mechanism.** The engine takes an elevator from its caller,
   just as `src/ctx/inventory` takes its runner and store. A host without one cannot elevate,
   and elevated operations are `unsupported` there. The platform packages provide the native
   elevators. No library picks one by adapter name.

## Non-goals

- Running anything privileged during a scan.
- Caching OS credentials or keeping an elevated session alive between calls.
- Deciding *whether* an install is wise. That is host policy, taken before ext is called.
- Sandboxing the elevated process. [CTO](adr-sandboxing.md) may confine it later; this ADR does
  not depend on that.

## Decided on 2026-12-05

The four questions this ADR first left open were decided on 2026-12-05.

7. **A grant lasts until the package changes or is revoked** (decided 2026-12-05). It has no
   timer and is not used up, because the OS prompt on every call is already the per-use check.
   A new sealed digest needs a new grant, as it needs new trust.
8. **A grant does not constrain arguments** (decided 2026-12-05). It names a package digest and
   an operation, nothing more. Whether a particular install is wise is host policy, decided
   before the host calls ext, and ext does not interpret an installer's arguments.
9. **The intent also goes to the OS log** (decided 2026-12-05). Besides the `ext.privilege`
   ledger record, ext writes the intent record to the platform's log: unified logging on macOS,
   journald on Linux and the event log on Windows. The user cannot easily rewrite that log, and
   the ledger stays the copy that can be queried. If the OS log cannot be written, the call
   still runs; if the ledger cannot, it does not (decision 5).
10. **On Windows, the elevated child talks back over a named pipe** (decided 2026-12-05). Ext
    creates a pipe whose security descriptor admits only itself and the elevated child, passes
    its name on the command line, and the child speaks the usual adapter protocol over it.

## Open questions

None.

## Steps

1. Accept this ADR. Done on 2026-12-05.
2. `privilege` in the `ext.io/v1` manifest, in C first and then in Go, with fixtures in
   `lib/pledge/testdata/v1/privilege-cases.json`. Done (2026-12-23).
3. The grant store (`ext.grants/v1` in `lib/pledge`) and `ext package grant|revoke` and
   `ext package inspect --grants` (`bin/cmd`). Done (2026-12-23).
4. The `ext.privilege` ledger namespace (`lib/ledger`) and its fixtures
   (`lib/ledger/testdata/store/v1/privilege-cases.json`). Done (2026-12-23).
5. The elevators: `sudo` and `pkexec` with OS logging (`os_log` on macOS, `syslog`/journald on
   Linux) in `bin/cmd/src/privilege.cpp`, macOS Authorization Services in
   `pkg/ext-darwin/act/privilege` (`ExtPrivilege`), and Windows UAC with its restricted
   named-pipe relay and Event Log audit in `pkg/ext-windows/act/privilege`
   (`EXT.IO.Windows.Privilege`). Done (2026-12-23).
6. The first elevated operation in a first-class installer, after install under approval
   (decision 5) works unprivileged with Homebrew. Tracked in `xallet/zip#8`.

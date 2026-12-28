# ADR: Resolve a requirement to an installation

Status: accepted on 2026-12-21 for v1. This is the contract for
verb 2 of the [product direction](adr-product-direction.md#the-four-verbs), "resolve and
install", tracked in [#332](https://github.com/webong/ext/issues/332) under
[#231](https://github.com/webong/ext/issues/231). It builds on the
[inventory](adr-inventory.md), which lists what installers have put on a machine, and leaves
installing to [adapter actions](adr-adapter-actions.md) under the
[privilege ADR](adr-privilege.md). Its fixtures are `tests/fixtures/system/resolve/v1`, and
`lib/ledger` owns claim validation, claim publication, selection, live binding checks and
explanations.

## Context

The inventory answers "what has each installer put on this machine?". It records each
installation under its installer, scope and the installer's own ID, and it never acts. Nothing
yet answers the next question, "which of these may this program use, and where is it?". Each
consumer still runs its own lookup, and when that lookup misses, someone fixes the
environment by hand.

One session on 2026-12-17 missed three times while running Ext's own scripts:

| Requirement | Installed by | Why the consumer missed it | Workaround |
| --- | --- | --- | --- |
| JDK 17 or later | Homebrew `openjdk@17`, keg-only | It is not linked, so it is not on `PATH` | `JAVA_HOME=/opt/homebrew/opt/openjdk@17` by hand, rather than `brew link` |
| `xcodebuild` | Xcode 16.2, beside newer Command Line Tools | `xcode-select` points at the Command Line Tools, which have no `xcodebuild` and an SDK the older toolchain cannot read | A wrapper that sets `DEVELOPER_DIR` for `xcodebuild` only |
| Android NDK 27.2.12479018 | The Android SDK | `scripts/ext-android-release.sh` takes `ls -d $sdk/ndk/* \| sort -V \| tail -1`, whichever version that is | Installing the command-line tools, then the NDK |

The inventory already records all three. Keg-only Homebrew installs are installations, with
`linked: false` ([inventory, decision 6](adr-inventory.md#decisions)), and the `homebrew`,
`xcode` and `android` installers exist (xallet/zip#1). The software was on the machine, or one
step away. What was missing was a way to hand a recorded installation to the program that
needed it.

The inventory ADR anticipated this: "An explicit `provides` relation, from an installation to a
contract requirement, waits for a consumer that needs one"
([identity](adr-inventory.md#identity)). Resolve is that consumer.

The product direction's distinctions settle most of the shape:

- **A capability is distinct from an installation** (distinction 2, decision 2). "JDK 17" is a
  capability. Homebrew's `openjdk@17` is one installation that can provide it. An SDKMAN JDK or
  the one inside Android Studio would be others. They stay separate records.
- **An observation is distinct from permission** (distinction 3). The ledger knowing about
  `openjdk@17` gives Ext no right to link it, relink it or change what `java` on `PATH` means.
- **Observe first; authoritative only by opt-in** (decision 1). The installer still owns its
  installation. Resolve reads what the installer did. It never redoes it in Ext's own way.

### Not package dependencies

An Ext package manifest already has `requires`, which names the contracts a package needs from
other Ext packages ([CLI package model](adr-cli-package-model.md)). That is a dependency between
Ext packages, resolved in the package registry. A requirement in this ADR is on software that
some installer put on the machine, which is not an Ext package (distinction 1). The two must
not share a field or a resolver.

## Vocabulary

- A **requirement** names a capability and a constraint on it, such as `jdk >=17`,
  `android-ndk =27.2.12479018` or `xcode` with the program `xcodebuild`. A consumer declares it.
- A **consumer** is whatever declares the requirement: an Ext package, a script, or an embedded
  host acting for one of its own programs.
- A **claim** is an adapter's statement that an inventory installation provides a capability at
  a version, and what a consumer needs in order to use it there.
- A **binding** is the answer to a requirement: a set of variables and paths for one consumer,
  such as `JAVA_HOME`, `ANDROID_NDK_ROOT`, `DEVELOPER_DIR`, a `PATH` prefix or a program's
  absolute path.

## Decisions

Decided on 2026-12-21 for v1:

1. **Adapters make claims; Ext never knows a capability by name.** Knowing that `openjdk@17`
   is a JDK, that a JDK's binding is `JAVA_HOME`, or that an Xcode's binding is `DEVELOPER_DIR`
   is native knowledge. Under `AGENTS.md`, that belongs in adapters. An adapter that declares
   the new optional capability `claims` is called with the inventory installations on stdin as
   a bounded version-1 JSON object (`{"version": 1, "installations": [...]}`), and it writes a
   bounded version-1 claims report to stdout. Two kinds of adapter make claims:
   - an installer for its own installations (`android` claims its `ndk;27.2.12479018` as
     `android-ndk 27.2.12479018`; `xcode` claims each Xcode as `xcode`);
   - a runtime adapter, as in [program discovery](adr-program-discovery.md), for its family
     across installers (a `java` adapter claims Homebrew's `openjdk@17`, an SDKMAN JDK and a
     JDK bundled in Android Studio, by checking each one's `release` file).

   So a capability is learned once per family, not once per installer and family, which is the
   problem program discovery solved for programs.

2. **Claims are observations in the ledger, in a namespace of their own.** Each claiming adapter
   publishes into `ext.capability.<adapter>` (or `ext.capability.x-<sha256[:32]>` when the
   adapter name cannot appear directly in a namespace), with the same coverage and deletion
   rules as the inventory. A claim refers to its installation by the installation's vertex ID,
   as an attribute, since edges stay within a namespace. A claim carries the capability, its
   version and the binding template, with paths absolute or relative to `{root}`. Like every
   record in the ledger, a claim grants nothing.

3. **Resolve is a read-only query of the ledger, under host policy.** Given a requirement,
   resolve collects the claims for that capability whose version satisfies the constraint and
   whose required programs are present. It drops any claim whose installation is no longer in
   the inventory or whose binding paths fail live verification, and chooses one in this order:
   1. a host pin for this consumer or capability (missing or ineligible pin is `unsatisfied`,
      never falling back; `require_pin` with no pin yields `ambiguous` when eligible candidates
      exist, and `unsatisfied` when none do);
   2. the narrowest scope kind (`project`, then `environment`, then `user`, then `system`, the
      inventory's four scope kinds);
   3. the host's installer preference, if it has one;
   4. the highest version that satisfies the constraint;
   5. the installation's vertex ID, then the claim ID, so the answer is the same every time.

   Resolve performs no ledger writes in v1; recording consumer bindings is deferred to verb 3
   (govern). The answer always says which claim won, which rule decided it, what alternatives
   also satisfied the requirement, and why excluded claims were dropped. An answer nobody can
   explain is a regression to `sort -V | tail -1`.

4. **A binding is handed to one consumer and changes nothing else.** Resolve never runs
   `brew link`, `xcode-select -s`, `sdk default` or `nvm alias`, never writes a shim, and never
   edits a shell profile. The binding is given to the consumer: printed for a script, set in a
   child's environment when `ext` starts the consumer (`--exec`), or returned to an embedded
   host. Two consumers on one machine can hold different bindings for the same capability at
   the same time.

5. **A binding is checked when it is used, not trusted from the scan.** Before handing over a
   binding, resolve expands `{root}` from the installation and checks each binding path and
   absolute environment path against the filesystem (`host_path`) and each program with
   `program_inspect`. A path that is gone makes that claim ineligible for this answer and is
   reported as `path-missing`. It does not remove the claim: only a complete scan does that,
   as in the inventory.

6. **Installing is the fallback, and only by opt-in (network installs deferred).** When no
   claim satisfies a requirement, resolve reports what it searched, which claims came close and
   why each one failed, and changes nothing. Automatic or network-backed install proposals wait
   until [adapter actions](adr-adapter-actions.md) decides network installs; resolve never
   installs by itself.

7. **Resolve is a workflow of `ext`, and its rules are the ledger's.** As with the inventory
   (inventory, decision 7), no product owns it. The ledger's C API owns the claim records,
   validation, publication (`claims_namespace`, `claims_validate`, `claims_plan`,
   `claims_record`, `claims_view`, `resolve_inventory`), the selection rules (`resolve_select`),
   and live store resolution (`resolve`). The C++ `ext` (`ext package claims` and
   `ext package resolve`) and embedded hosts only run the adapters and present the answer.
   Nothing in C++ or Go repeats a rule of the ledger. The caller composes the libraries, and
   none of them names another: pledge runs each claiming adapter (`package_run` with bounded
   `stdin`), and the ledger records claims and resolves.

8. **Requirements are declared via CLI arguments and requirements files in v1.** Consumers pass
   requirements on the command line or through `--file <path>` (a version-1 JSON requirements
   file for scripts and projects). Adding a package manifest field is deferred until needed.

9. **The command names follow `ext package inventory`.** `ext package claims [scan]` manages
   claim observations and `ext package resolve` resolves requirements and optionally runs a
   child command (`--exec`) with those bindings.

## Capability naming and fixture profile

Capability names describe what a consumer can use, independently of the adapter or
installer that found it. Reuse a program-discovery `supports` family when its meaning
matches; do not mechanically copy `supports`, `engine` or `role`. In particular,
`jvm` does not imply `jdk`: the latter promises both `java` and `javac`.

The v1 shared vocabulary is recorded in
[`capabilities.json`](../tests/fixtures/system/resolve/v1/capabilities.json).
Family owners define the meaning and adapter conformance cases; this shared catalog records
agreement, not native detection code. New names remain open to extension. Core treats names
as opaque, case-sensitive identifiers and never infers aliases or capabilities from an
adapter name. Standard names use lowercase ASCII letters, digits and hyphens, beginning
with a letter. Private extensions use a reverse-domain prefix followed by `/` and that
same local-name grammar; promotion to a shared name is an explicit contract change.

In v1, adapters supply a separate numeric `version` with one or more unsigned decimal
components separated by dots (no leading zeroes except `0`). Comparison uses arbitrary-length
integer components, padding missing trailing components with zero. Constraints are `=` and
`>=` (or omitted to accept any valid version). Original vendor versions can remain in
`reported_version`; normalization belongs to the adapter. Prereleases, ranges and cross-scheme
comparison remain deferred, rather than silently imposing semantic versioning on Java, NDK or
Xcode.

Fixtures also make these selection details explicit: pins never bypass eligibility; a
missing or ineligible pin is unsatisfied, with no silent fallback. Partial scans retain
previous observations and report their coverage; a complete scan may delete them. A retained
claim is usable only if its installation still exists and its paths pass current checks.
Scope ranking uses scope **kind** (`project` > `environment` > `user` > `system`), not the
installer's scope ID. Equal installations are finally ordered by claim ID after installation
ID, so multiple claimants remain deterministic. An explicitly required but absent pin yields
`ambiguous` when eligible candidates exist, and `unsatisfied` when none exist.

## Shape of the records

The wire format is for the fixtures to pin. A first sketch shows the parts.

A claim, as one claiming adapter reports it:

```json
{
  "installation": "<vertex ID of homebrew formula/openjdk@17>",
  "capability": "jdk",
  "version": "17.0.13",
  "binding": {
    "env": {"JAVA_HOME": "{root}/libexec/openjdk.jdk/Contents/Home"},
    "path": ["{root}/bin"],
    "programs": {"java": "{root}/bin/java", "javac": "{root}/bin/javac"}
  }
}
```

`{root}` is the installation's root as its installer reported it. A requirement and its answer:

```json
{"capability": "jdk", "constraint": ">=17"}
```

```json
{
  "status": "resolved",
  "chosen": {"claim": "...", "installer": "homebrew", "scope": "prefix", "version": "17.0.13"},
  "rule": "highest-version",
  "binding": {"env": {"JAVA_HOME": "/opt/homebrew/opt/openjdk@17/libexec/openjdk.jdk/Contents/Home"},
              "path": ["/opt/homebrew/opt/openjdk@17/bin"]},
  "alternatives": [],
  "evidence": {"inventory_observed_at": "2026-12-17T09:12:00Z", "coverage": "complete"}
}
```

`status` is `resolved`, `unsatisfied` or `ambiguous`. `ambiguous` arises only when the host
requires a pin and has none.

## The shell view

Following `ext package inventory`:

- `ext package claims [--adapter NAME] [--json]` reads recorded claims from the ledger without
  scanning.
- `ext package claims scan [--adapter NAME] [--json]` runs trusted claiming adapters with the
  ledger's current inventory installations on stdin and records each outcome.
- `ext package resolve [REQUIREMENT...] [--file PATH] [--pin ID] [--require-pin] [--prefer-installer NAME]... [--json]`
  resolves each requirement from the ledger with live path verification and changes nothing.
- `ext package resolve [REQUIREMENT...] [--file PATH] [POLICY...] --exec -- COMMAND [ARGS...]`
  runs `COMMAND` directly with the resolved bindings applied to its environment only.

An embedded host calls the same ledger operations and gets the same answer.

## Acceptance

- The three cases in [Context](#context) resolve from the ledger with no `brew link`, no
  `xcode-select` change and no edited profile:
  - `JAVA_HOME` points into the keg-only `openjdk@17`;
  - `DEVELOPER_DIR` points at Xcode 16.2 for `xcodebuild` while the Command Line Tools stay
    selected;
  - `ANDROID_NDK_ROOT` is exactly 27.2.12479018, with other NDK versions installed beside it.
- An unsatisfied requirement reports what was searched and what came close. With the host's
  approval it installs through the owning adapter's action, and without approval it changes
  nothing.
- `scripts/ext-android-release.sh`, the Android media-device fixture and the macOS audio script
  declare their requirements and take their bindings from `ext`, instead of their own lookups.
- The fixtures (`tests/fixtures/system/resolve/v1`) pin a tie between two satisfying claims, a
  claim from an incomplete scan, a claim whose path disappeared after the scan, and the absence
  of any change to installer or system state.

## Non-goals

- Activating software for a shell or the whole machine: global defaults, shims and `PATH`
  management belong to the user's installer or shell, not to Ext.
- Merging installations into one "software" identity. Claims point at installations. They
  do not join them.
- Reading other tools' version files (`.nvmrc`, `.java-version`, `.tool-versions`). A later
  decision may map them to requirements.
- Resolving dependencies between Ext packages. That is the package registry's `requires`.

## Remaining open questions (post-v1)

1. **Manifest requirement field.** Done (2026-12-23): `capabilityRequirements` in `ext.io/v1`
   manifests (C and Go) and `ext package resolve --package <id>` in `bin/cmd`.
2. **Capability vocabulary governance.** Decided (2026-12-28): a name with a reverse-domain prefix
   (`app.xallet.zip/ndk-sysroot`) is its owner's, and an adapter uses one without asking anyone. A
   shared name, one without a prefix that adapters of different owners are meant to claim alike
   (`jdk`, `xcode`, `android-ndk`), exists only once it is in
   [`capabilities.json`](../tests/fixtures/system/resolve/v1/capabilities.json), added by a pull request
   to ext that ext's maintainers approve, with its meaning and, from its family owner, conformance
   cases. A shared name's meaning only widens compatibly; an incompatible change is a new name, and the
   old one stays in the catalog marked as replaced, since claims and bindings recorded under it stay
   valid. `ext package claims` and `ext package resolve` will report a claim under a name that is
   neither prefixed nor in the catalog as unregistered; core still treats names as opaque and does not
   refuse them.
3. **Extended constraint syntax.** Done (2026-12-23): comma-separated ranges (`=`, `>=`, `>`,
   `<=`, `<`, `^`, `~`) and SemVer prereleases (prereleases excluded unless requested by the
   constraint) in `lib/ledger/src/resolve.c` and `bin/cmd/src/resolve.cpp`.
4. **Recording consumer bindings.** Done in verb 3 (govern, #354): `ext package govern bind`
   records them in the `ext.govern` namespace; resolve itself stays read-only.
5. **Network installs.** Decided for pinned sources: [adapter actions](adr-adapter-actions.md)
   accepts a pinned HTTPS `{url, sha256}`; resolving an unpinned version over the network
   remains out of scope.

## Steps

1. Draft and v1 decisions on #332. Done (2026-12-21).
2. The `claims` operation, its fixtures and the ledger's claim namespace, with selection and its
   explanation in the ledger's C API (`lib/ledger`) and Go binding (`pkg/ext-go/cengine/ledger`).
   Done (#329).
3. `ext package claims` and `ext package resolve` (including `--file` and `--exec`) in `bin/cmd`,
   and wiring Ext's scripts to declared requirements. Done (#329), released in `ext-v0.4.2`.
4. Claims from the `android` and `xcode` installers and from a `java` runtime adapter, in
   `xallet/zip`, held to conformance tests against the real tools. Done (xallet/zip#6), released
   as `android-v0.2.0`, `xcode-v0.2.0` and `jvm-v0.1.0`.
5. The install fallback: `ext package resolve` reports the installed adapters that offer
   `action` under `install_fallback` for an unsatisfied requirement (#356). Installing from it
   stays an explicit, approved `ctx action` run.

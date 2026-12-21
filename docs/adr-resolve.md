# ADR: Resolve a requirement to an installation

Status: draft, started 2026-12-21. Nothing here is decided or built. This is the contract for
verb 2 of the [product direction](adr-product-direction.md#the-four-verbs), "resolve and
install", tracked in [#332](https://github.com/webong/ext/issues/332) under
[#231](https://github.com/webong/ext/issues/231). It builds on the
[inventory](adr-inventory.md), which lists what installers have put on a machine, and leaves
installing to [adapter actions](adr-adapter-actions.md) under the
[privilege ADR](adr-privilege.md).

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

## Proposed decisions

These are proposals. Each becomes a decision when it is accepted, with its date.

1. **Adapters make claims; Ext never knows a capability by name.** Knowing that `openjdk@17`
   is a JDK, that a JDK's binding is `JAVA_HOME`, or that an Xcode's binding is `DEVELOPER_DIR`
   is native knowledge. Under `AGENTS.md`, that belongs in adapters. An adapter that declares
   the new optional capability `claims` is called with the inventory installations it asks
   about, and it returns a claim for each one it recognises. Two kinds of adapter make claims:
   - an installer for its own installations (`android` claims its `ndk;27.2.12479018` as
     `android-ndk 27.2.12479018`; `xcode` claims each Xcode as `xcode`);
   - a runtime adapter, as in [program discovery](adr-program-discovery.md), for its family
     across installers (a `java` adapter claims Homebrew's `openjdk@17`, an SDKMAN JDK and a
     JDK bundled in Android Studio, by checking each one's `release` file).

   So a capability is learned once per family, not once per installer and family, which is the
   problem program discovery solved for programs.

2. **Claims are observations in the ledger, in a namespace of their own.** Each claiming adapter
   publishes into `ext.capability.<adapter>`, with the same coverage and deletion rules as the
   inventory. A claim refers to its installation by the installation's vertex ID, as an
   attribute, since edges stay within a namespace. A claim carries the capability, its version
   and the binding template, with paths relative to the installation. Like every record in the
   ledger, a claim grants nothing.

3. **Resolve is a read of the ledger, under host policy.** Given a requirement, resolve collects
   the claims for that capability whose version satisfies the constraint. It drops any claim
   whose installation is no longer in the inventory, and chooses one in this order:
   1. a host pin for this consumer or capability;
   2. the narrowest scope (`project`, then `user`, then `system`, the inventory's scope kinds);
   3. the host's installer preference, if it has one;
   4. the highest version that satisfies the constraint;
   5. the installation's vertex ID, so the answer is the same every time.

   The answer always says which claim won, which rule decided it, and what else would have
   satisfied the requirement. An answer nobody can explain is a regression to `sort -V | tail -1`.

4. **A binding is handed to one consumer and changes nothing else.** Resolve never runs
   `brew link`, `xcode-select -s`, `sdk default` or `nvm alias`, never writes a shim, and never
   edits a shell profile. The binding is given to the consumer: printed for a script, set in a
   child's environment when `ext` starts the consumer, or returned to an embedded host. Two
   consumers on one machine can hold different bindings for the same capability at the same
   time.

5. **A binding is checked when it is used, not trusted from the scan.** Before handing over a
   binding, resolve checks each of its paths with the ledger's exact filesystem check
   (`host_path`) and each program with `program_inspect`. A path that is gone makes that claim
   ineligible for this answer and is reported. It does not remove the claim: only a complete
   scan does that, as in the inventory.

6. **Installing is the fallback, and only by opt-in.** When no claim satisfies a requirement,
   resolve reports what it searched, which claims came close and why each one failed. Only when
   the host allows it does resolve propose an install through the owning installer's
   [action](adr-adapter-actions.md), with the action workflow's approval, privilege under the
   [privilege ADR](adr-privilege.md), verification and inventory publication. The installed
   software is then claimed and resolved like anything else. Resolve never installs by itself.

7. **Resolve is a workflow of `ext`, and its rules are the ledger's.** As with the inventory
   (inventory, decision 7), no product owns it. The ledger's C API owns the claim records,
   validation, the selection rules and the explanation. The C++ `ext` and an embedded host only
   run the adapters and present the answer. Nothing in C++ or Go repeats a rule of the ledger.
   The caller composes the libraries, and none of them names another: pledge runs each claiming
   adapter (`package_run`), the ledger records claims and selects, and Agenda carries an approved
   install. The ledger's selection takes the claims and the host's policy as input. It does not
   reach into pledge or Agenda for them.

## Proposed capability naming and fixture profile

Capability names describe what a consumer can use, independently of the adapter or
installer that found it. Reuse a program-discovery `supports` family when its meaning
matches; do not mechanically copy `supports`, `engine` or `role`. In particular,
`jvm` does not imply `jdk`: the latter promises both `java` and `javac`.

The draft vocabulary is recorded in
[`capabilities.json`](../tests/fixtures/system/resolve/v1/capabilities.json).
Family owners define the meaning and adapter conformance cases; this shared catalog records
agreement, not native detection code. New names remain open to extension. Core treats names
as opaque, case-sensitive identifiers and never infers aliases or capabilities from an
adapter name. Standard names use lowercase ASCII letters, digits and hyphens, beginning
with a letter. Private extensions use a reverse-domain prefix followed by `/` and that
same local-name grammar; promotion to a shared name is an explicit contract change.

For these draft fixtures, adapters supply a separate numeric `version` with one or more
unsigned decimal components separated by dots (no leading zeroes except `0`). Comparison
uses integer components, padding missing trailing components with zero. Constraints are
only `=` and `>=`. Original vendor versions can remain in `reported_version`; normalization
belongs to the adapter. Prereleases, ranges and cross-scheme comparison remain open, rather
than silently imposing semantic versioning on Java, NDK or Xcode.

Fixtures also make these selection details explicit: pins never bypass eligibility; a
missing or ineligible pin is unsatisfied, with no silent fallback. Partial scans retain
previous observations and report their coverage; a complete scan may delete them. A retained
claim is usable only if its installation still exists and its paths pass current checks.
Scope ranking uses scope **kind**, not the installer's scope ID. Equal installations are
finally ordered by claim ID after installation ID, so multiple claimants remain deterministic.
An explicitly required but absent pin yields `ambiguous` when eligible candidates exist.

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

A first proposal, following `ext package inventory`:

- `ext package resolve REQUIREMENT... [--json]` prints the answer for each requirement and
  changes nothing.
- `ext package resolve --exec REQUIREMENT... -- COMMAND` runs `COMMAND` with the bindings in its
  environment, and only its environment.
- `ext package claims scan` runs the claiming adapters, as `ext package inventory scan` runs the
  installers.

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

## Open questions

1. **Where are requirements declared?** Candidates are a manifest field for Ext packages, a file
   beside a script or project, and arguments on the command line. If it is a manifest field, it
   needs a name that cannot be confused with `requires`.
2. **Capability vocabulary governance.** The proposed naming profile and fixture catalog above
   establish shared meanings. Who approves new shared names and incompatible revisions remains open.
3. **Which constraint syntax?** Versions differ across families: Java's `17.0.13+11`, the NDK's
   `27.2.12479018` and Xcode's `16.2 (16C5032a)`. The constraint either needs a comparison
   that the claiming adapter supplies, or claims must normalise versions.
4. **Are bindings recorded?** Recording which consumer received which binding would let govern
   (verb 3) answer "what uses this JDK?" before an upgrade or a removal. It would also turn
   every resolve into a write.
5. **The name of the command.** `ext package resolve` follows the inventory, but "resolve" next
   to "package" may read as resolving package dependencies.
6. **Network installs.** The action profile today installs from a local pinned source only.
   Installing the NDK with `sdkmanager` downloads, which needs the "network resolution" decision
   that the actions ADR leaves open.

## Steps

1. This draft, discussed on #332 until the open questions are decided.
2. The `claims` operation, its fixtures and the ledger's claim namespace, with selection and its
   explanation in the ledger's C API.
3. Claims from the `android` and `xcode` installers and from a `java` runtime adapter, in
   xallet/zip, held to conformance tests against the real tools.
4. `ext package resolve`, its `--exec` form, and the same workflow through an embedded host.
5. Ext's own scripts move to declared requirements.
6. The install fallback, once the actions ADR decides network installs.

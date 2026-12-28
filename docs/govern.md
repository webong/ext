# Govern: bindings, rules and drift

Govern is the third verb of [the product direction](adr-product-direction.md#where-each-verb-stands-2026-12-28):
it records which installation each consumer uses for a capability, the rules those choices must follow, and
whether the machine still matches them. The records live in the ledger's `ext.govern` namespace
(`lib/ledger/src/govern.c`, held to `lib/ledger/testdata/store/v1/govern-cases.json`), and `ext package
govern` is the command over them. Govern knows no product: a consumer is any name the caller chooses, such
as a repository or a service.

## Bindings

`ext package govern bind <consumer> <requirement> [--pin ID]` resolves the requirement the way
[`ext package resolve`](adr-resolve.md) does and records the claim it chose: the claim, its installation and
installer, the version, the requirement's constraint, and whether it was pinned. A requirement is a
capability with an optional constraint and programs (`jdk>=17,<22`, `jdk:java,javac`).

A binding is **pinned** when it is bound with `--pin`. A pinned binding must stay at the version it was
bound at. An unpinned binding follows its requirement: the installation may update, and the binding is
still kept as long as the new version satisfies its constraint.

A binding's ID is the SHA-256 of its consumer and capability, so a consumer has one binding per
capability, and binding again replaces it.

## Rules

A rule applies to a consumer and a capability, and either may be `*`. It requires a pin, a constraint, or
both:

```sh
ext package govern rule set '*' jdk --require-pin          # every consumer of jdk must pin it
ext package govern rule set repo/app jdk --constraint '>=21' # repo/app's jdk must be 21 or later
ext package govern rules --consumer repo/app               # the rules that apply to repo/app
ext package govern rule unset '*' jdk
```

Every rule that applies is enforced; they are not ranked. `bind` refuses a binding a rule forbids (the
ledger returns `denied`): an unpinned binding where a rule requires a pin, or a version outside a rule's
constraint. Before resolving, `bind` adds the applicable rules' constraints to the requirement, so it
chooses a claim the rules allow. A rule set after a binding was recorded does not remove the binding:
`drift` reports it.

## Drift

`ext package govern drift` compares every binding with the inventory, its own pin and constraint, the
rules that apply to it, and the filesystem. Each binding gets one status:

| Status | Meaning | Reason |
| --- | --- | --- |
| `ok` | as bound | |
| `updated` | unpinned, and the installation moved to a version its constraint still allows | `version-changed` |
| `drifted` | pinned, and the installation's version changed | `version-changed` |
| `drifted` | unpinned, and the new version is outside its constraint | `constraint-violated` |
| `drifted` | a rule requires a pin it lacks | `pin-required` |
| `drifted` | its current version is outside a rule's constraint | `rule-constraint-violated` |
| `drifted` | a path or program of its claim no longer exists | `path-missing` |
| `drifted` | the claim's adapter records claims, but no longer this one | `claim-missing` |
| `missing` | the installer was scanned and the installation is gone | `installation-removed` |
| `unscanned` | the installer has not been scanned, so nothing can be compared | `installer-not-scanned` |

A rule's violations are listed on the item (`violations`), with the rule each comes from.

**Live paths.** For an installation that is still there, drift resolves the binding's capability pinned to
its claim, with the same live checks `resolve` makes: the claim's paths exist and its programs can be
inspected. The item's `paths` says what was found: `ok`, `missing`, `unclaimed` (the adapter records
claims, but not this one), or `unchecked` (the adapter has recorded no claims, or this build of the ledger
cannot see the filesystem, as with the portable profile the c2go translation uses).

`drift` and `audit` exit 1 when any binding is `drifted` or `missing`; `updated` and `unscanned` do not
fail. `ext package govern audit` adds package trust, elevation grants and `ext.privilege` records, and
counts the rules.

## Storage

The `ext.govern` schema is at version 2, which adds the `ext.govern/rule` kind to version 1's
`ext.govern/binding`. A store registered at version 1 is upgraded the first time a newer ledger opens the
namespace; binding IDs do not change. An older ledger that registers version 1 again afterwards keeps
the rules in the store but does not enforce them, and the next newer ledger registers version 2 again.

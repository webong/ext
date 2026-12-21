# Resolve draft fixtures

These are reviewable acceptance examples for [the draft ADR](../../../../../docs/adr-resolve.md),
not a shipped wire contract or evidence of an implemented resolver. No current test runner
consumes them. `capabilities.json` records shared meanings; `cases.json` records selection
inputs and expected outcomes. Adapter-native detection remains outside Ext.

Each case is independent. Installation IDs are symbolic, not ledger-generated IDs.
`installation_present`, `paths_valid` and `coverage` model inventory and current path-check
results supplied by a future harness; they are not fields adapters may assert as authority.
Bindings are already expanded fixture inputs. All listed programs and environment paths are
assumed valid unless `paths_valid` is false. Paths are synthetic and must never be probed on
the test machine. A future harness must provide these observations through test doubles.

`expected.effects: []` prohibits installer actions, global environment changes, shell-profile
writes and changes to system defaults. In particular Xcode selection and Homebrew linking
stay unchanged. The fixture does not authorize installation. Approved installation and
rescan belong to the separate action workflow, whose network policy is still undecided.

A future runner must compare the chosen ID, deciding rule, binding, exclusions and effects,
and repeat selection with reversed input order. Partial coverage retains the supplied claim;
its absence from a partial scan is not deletion. Complete deletion is represented by
`installation_present: false`. Scan reconciliation itself remains inventory's contract.

The version profile and pin behavior are proposals in the ADR. These files deliberately do
not settle requirement-file placement, network installs, or vendor prerelease comparison.

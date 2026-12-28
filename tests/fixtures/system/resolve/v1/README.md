# Resolve v1 fixtures

These are the language-neutral contract fixtures for [the resolve ADR](../../../../../docs/adr-resolve.md).
`lib/ledger` (`ledger_resolve`) and `pkg/ext-go/cengine/ledger` run them directly.
`cases.json` records selection inputs and expected outcomes. The capability names in it are
opaque to Ext; adapter-native detection and what a name promises remain outside Ext.

Each case is independent. Installation IDs are symbolic, not ledger-generated IDs.
`installation_present`, `paths_valid` and `coverage` model inventory and current path-check
results supplied by the fixture harness; they are not fields adapters may assert as authority.
Bindings are already expanded fixture inputs. All listed programs and environment paths are
assumed valid unless `paths_valid` is false. Paths are synthetic and must never be probed on
the test machine.

`expected.effects: []` prohibits installer actions, global environment changes, shell-profile
writes and changes to system defaults. In particular Xcode selection and Homebrew linking
stay unchanged. The fixture does not authorize installation. Approved installation and
rescan belong to the separate action workflow ([the adapter actions ADR](../../../../../docs/adr-adapter-actions.md),
which permits pinned local and pinned HTTPS sources).

Runners compare the status, chosen ID, deciding rule, binding, exclusions and effects, and
repeat selection with reversed input order. Partial coverage retains the supplied claim;
its absence from a partial scan is not deletion. Complete deletion is represented by
`installation_present: false`. Scan reconciliation itself remains inventory's contract.

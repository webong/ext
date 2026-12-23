# Content contracts

Language-neutral schemas and fixtures for Ext's content capability contracts
([contract normalization](../../docs/adr-contract-normalization.md)).

- `verify/v1` — `ext.content.verify/v1` (replaces the legacy product-prefixed
  `ctn.verify/v1` alias in `tests/fixtures/ctn/verify/v1`). Any installed, trusted addon
  that serves `ext.content.verify/v1` satisfies content verification requirements.

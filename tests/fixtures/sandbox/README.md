# Sandbox contracts

Language-neutral schemas and fixtures for Ext's sandbox capability contracts
([contract normalization](../../docs/adr-contract-normalization.md)).

- `admission/v1` — `ext.sandbox.admission/v1` (replaces the legacy product-prefixed
  `cto.admission/v1` alias in `tests/fixtures/cto/admission/v1`). Any installed, trusted
  addon that serves `ext.sandbox.admission/v1` satisfies sandbox admission requirements.

# Content contracts

Language-neutral schemas and fixtures for Ext's content capability contracts
([contract normalization](../../../docs/adr-contract-normalization.md)).

- `verify/v1` — `ext.content.verify/v1`: any installed, trusted addon that serves this
  contract satisfies content verification requirements.

Requests and results travel in [`ext.io/v1` envelopes](../envelope/v1/README.md) with the verb
`verify`; `envelopes` in `cases.json` has examples. The `claim` is optional. The result's `outcome`
is its verdict, as `contract.json` maps it: `PASS` is `pass`, `FAIL` is `fail`, `UNSUPPORTED` is
`unsupported` and `TIMEOUT` is `unknown`. An envelope whose outcome is not its verdict's is invalid.

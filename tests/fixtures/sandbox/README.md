# Sandbox contracts

Language-neutral schemas and fixtures for Ext's sandbox capability contracts
([contract normalization](../../../docs/adr-contract-normalization.md)).

- `admission/v1` — `ext.sandbox.admission/v1`: any installed, trusted addon that serves
  this contract satisfies sandbox admission requirements.

Requests and results travel in [`ext.io/v1` envelopes](../envelope/v1/README.md) with the verb
`execute`; `envelopes` in `cases.json` has examples. The caller makes up the `claim`, an ID of the
run and never an authorization. A refusal has no envelope: it is one of the contract's error codes.

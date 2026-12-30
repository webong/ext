# `ext.peer.directory/v1`

The contract a directory app serves to introduce mobile peers to other apps: one operation, `list`,
that answers with the `MobilePeerBinding` records it knows, each introduced in its own name. Why it
works this way, and what a consumer does with an answer, is in
[the peer directory](../../../../../docs/peer-directory.md).

- `contract.json` names the operation, its schema types and its error codes.
- `schema.json` holds `Request`, `Result` and the binding record a directory introduces.
- `cases.json` holds request cases and result cases. A result case is a directory's answer
  and what the consumer's checks make of it.

Who runs them:

- `lib/pledge/tests/fixtures.c` runs every case through the engine's `peer.directory.request.validate`
  and `peer.directory.result.check` (`lib/pledge/services.md`). The engine's own cases of
  `peer.directory.answer`, the directory's side, are in `lib/pledge/testdata/v1/mobile-peer-cases.json`.
- `pkg/ext-go/engine/plugin/validate/jsonschema` checks every valid case against `schema.json`.
- The Swift (`ExtPeerMobile`) and Java (`io.ext.peer`) SDKs run both files through their own
  bindings of the services.

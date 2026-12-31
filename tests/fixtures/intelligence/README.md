# Intelligence contracts

Language-neutral schemas and cases for the contracts between a host and a model
provider ([contract normalization](../../../docs/adr-contract-normalization.md)).

- `inference/v1`: `ext.intelligence.inference/v1`, generation, embeddings, transcription and speech.
- `tensor/v1`: `ext.intelligence.tensor/v1`, one inference over tensors.
- `realtime/v1`: `ext.intelligence.realtime/v1`, a duplex model session.
- `perception/v1`: `ext.intelligence.perception/v1`, findings about content and observations in an image.
- `model/v1`: cases for the installed-model format `content.model/v1` (manifest, reference and
  digests). It is a file format, not a contract, so it has no schema or operations.

Each contract has a `contract.json` (operations and error codes), a `schema.json` and a
`cases.json`. A case is a value of one definition. An invalid case with `"rule": true` passes the
schema and breaks a rule only an implementation can check, such as a tensor's data matching its
shape.

Every request and result travels in an `ext.io/v1` envelope ([envelope](../envelope/v1/README.md)),
and `envelopes` in `cases.json` has examples. A result's `outcome` is `ok`:

```json
{"apiVersion": "ext.io/v1", "kind": "request", "verb": "execute", "capability": "ext.intelligence.inference/v1",
 "claim": "call-1", "data": {"model": "m", "messages": [{"role": "user", "parts": [{"kind": "text", "text": "hi"}]}]}}
```

- `contract.json` gives each operation's verb. The operation itself is the one the call names.
- `data` is the operation's request or result, the definition `contract.json` names.
- `execute` has a `claim`, `observe` does not. The host makes one up for each call. In a realtime
  session every call has the claim `open` had. It is an ID, never an authorization.
- A failed call has no envelope. It fails with one of the contract's error codes.

A stream carries its items over `ext.stream/v1`: `stream` and `synthesize` return a `StreamHandle`,
and the host opens it with a `StreamOpen`.

`src/ctn` is held to these by `src/ctn/internal/contracttest`. To generate a Go binding:

```sh
python3 scripts/contractgen.py go tests/fixtures/intelligence/inference/v1 --package inference --out wire.go
```

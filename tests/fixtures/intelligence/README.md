# Intelligence contracts

Language-neutral schemas and cases for the contracts between a host and a model
provider ([contract normalization](../../../docs/adr-contract-normalization.md)).
The names are the ones in use; they were not renamed when the contracts moved here
from `src/ctn`.

- `inference/v1`: `inference.provider/v1`, generation, embeddings, transcription and speech.
- `tensor/v1`: `model.tensor/v1`, one inference over tensors.
- `realtime/v1`: `intelligence.realtime/v1`, a duplex model session.
- `model/v1`: cases for the installed-model format `content.model/v1` (manifest, reference and
  digests), and `store`, a model store that holds one model. They are file formats, not a
  contract, so they have no schema or operations.

Each contract has a `contract.json` (operations and error codes), a `schema.json` and a
`cases.json`. A case is a value of one definition. An invalid case with `"rule": true` passes the
schema and breaks a rule only an implementation can check, such as a tensor's data matching its
shape.

A stream carries its items over `ext.stream/v1`: `stream` and `synthesize` return a `StreamHandle`,
and the host opens it with a `StreamOpen`.

## Model store

`model.tensor/v1` names a model by the store's `root` and a `provider/name@version` reference, so the
host that installs a model and the provider that loads it share this layout:

```text
<root>/<provider>/<name>/<version>/manifest.json
<root>/<provider>/<name>/<version>/<artifact file>
```

`manifest.json` is a `content.model/v1` manifest of at most `maxManifestBytes` (64 KiB). Its
provider, name and version are those of its path, and it lists every artifact beside it with its
SHA-256. A model without a `manifest.json` is not installed. A provider checks the digests before it
loads the model. The root is an absolute path to a real directory that other users cannot write to.

`src/ctn` is held to these by `src/ctn/internal/contracttest`. To generate a Go binding:

```sh
python3 scripts/contractgen.py go tests/fixtures/intelligence/inference/v1 --package inference --out wire.go
```

`intelligence.perception/v1` still has its examples in `src/ctn/perception/testdata`.

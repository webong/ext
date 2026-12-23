# Universal capability envelope (`ext.io/v1`)

Language-neutral JSON Schema and fixture cases for `ext.io/v1`
([contract normalization](../../../../docs/adr-contract-normalization.md)).

Every capability contract (`ext.<capability>/v1`) keeps its own contract name for exact
routing, trust scoping, and independent versioning, while sharing one 4-verb
(`observe`, `prepare`, `execute`, `verify`) request/response envelope pattern. The envelope
shares `apiVersion: "ext.io/v1"` with package manifests and is told apart from them by
`kind`: a manifest is `"kind": "package"`, an envelope is `"kind": "request"` or
`"kind": "response"`.


- **`Request`**: `apiVersion`, `kind: "request"`, `verb`, `capability`, optional `claim` (required for `execute`,
  forbidden for `observe`/`prepare`), and optional `data` (validated by the capability's own
  JSON Schema).
- **`Response`**: `apiVersion`, `kind: "response"`, `verb`, `outcome`, optional `privilege` (`"none" | "elevated"`,
  never `"elevated"` for read-only `observe`/`verify`), `coverage`, `precondition`, `expected`,
  `evidence`, and optional `data`.

`lib/pledge` validates this envelope and optional capability `data` schema via the
`envelope.validate` service.

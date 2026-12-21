# Ledger object storage capability

`v1` defines `ext.ledger.objects/v1`, the JSON form of the public
`ext_ledger_backend` byte contract. A host adapts these operations to the C
callbacks; the addon stores bytes and refs without parsing the graph objects.

- `contract.json` declares the operations and error codes.
- `schema.json` defines the request and result shapes.
- `cases.json` covers validation and ordered storage behavior. An addon that
  omits an optional operation skips its sequence.

Hashes are lowercase SHA-256 hex and bytes are padded base64. Each request
includes the addon-defined store location so one process can serve several
stores. The `each` operation pages objects in hash order for the C backend's
version-2 callback; `remove` completes collection support. An addon may omit
`changed`, in which case the ledger reads the `head` ref to detect changes.

Real adapters own their conformance tests. Ext runs one against an installed
adapter only when `EXT_ADAPTERS` points to a directory containing it.

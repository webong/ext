# ADR: Product-agnostic contracts owned by the engine libraries

Status: accepted (2026-12-23); `ext.sandbox.admission/v1`, `ext.content.verify/v1`,
`ext.adapter/v1` metadata, `ext.io/v1`, and `lib/agenda` `action_validate`
(`ext.action/v1`) are live and the legacy `cto.admission/v1`, `ctn.verify/v1`, and
`ctx.adapter/v1` names and fixtures have been removed. Builds on
[products as programs](adr-products-as-programs.md) and [contract names](contract-names.md).

## Context

Ext's architecture separates the engine (`lib/pledge`, `lib/ledger`, `lib/agenda`) from
products (`ctx`, `ctn`, `cto`) and external adapters (`xallet/tab`, `zip`, `vat`, `tip`).
The engine libraries already own the core runtime, packaging, ledger, and workflow
mechanics, and know no product.

However, several contracts still carry **product prefixes** or **live inside product Go
modules**:

- `cto.admission/v1` (sandbox runner admission, named for CTO; fixtures under
  `tests/fixtures/cto/admission/v1`)
- `ctn.verify/v1` (content verification, named for CTN; fixtures under
  `tests/fixtures/ctn/verify/v1`)
- `ctx.adapter/v1` (legacy adapter metadata, named for CTX)
- `ext.action/v1` (already `ext.*`-named, but its Go wire package still lives in
  `src/ctx/system/service/action` rather than being generated from engine-owned fixtures)
- `src/ctx/system`, `src/ctx/web`, and `src/ctn/contract` (Go contract packages still housed inside
  `src/<product>`; `src/cto/sandbox` was one until 2027-01-01)

Naming a contract after a product couples callers to that product's identity even when
they only need a capability ("admit a sandboxed runner", "verify content", "install a
pinned package"). Any addon should be able to serve or call a capability contract without
knowing whether CTX, CTN, or CTO exists.

## Decision

1. **No product owns a contract.** CTX, CTN, and CTO are providers and consumers of
   contracts, never contract owners. No new contract may use a `ctx.`, `ctn.`, or `cto.`
   prefix, and no product module may remain the canonical home of a shared contract's
   schema or fixtures.
2. **The engine libraries own contract mechanics and validation.**
   - **`lib/pledge`** owns the addon wire, manifests, schema validation, trust, elevation
     grants, routing, and package store (`ext.io/v1`, `ext.io.pc/v1`, `ext.adapter/2.0`,
     `ext.command/v1`, `ext.resource/v1`, `ext.launcher/v1`, `ext.trust/v1`,
     `ext.grants/v1`, `ext.bundle/v1`, `ext.library.citation/v1`).
   - **`lib/ledger`** owns graph storage, observation namespaces, capability claims,
     resolution, and audit trails (`ext.inventory.*`, `ext.capability.*`,
     `ext.privilege`, `ext.peer`, `ext.execution.*`, `ext.system.*`).
   - **`lib/agenda`** owns workflow evaluation, approval digests, recovery, and action
     coordination (`ext.action/v1`).
3. **Every shared capability contract is named by capability under `ext.<capability>/v1`**
   and defined by language-neutral JSON schemas and fixtures under `tests/fixtures/`
   (grouped by capability area, never by product name). Every language — Go included —
   generates its bindings from those schemas (`scripts/contractgen.py` / `ext bundle bind`).
4. **Products stay interchangeable.** Any installed, trusted addon that declares a
   capability contract satisfies a caller's requirement via the package plan, regardless
   of which product or third-party author built it.
5. **One universal verb + envelope pattern (`ext.io/v1`).** While each capability
   keeps its own contract name (`ext.<capability>/v1`) for exact `lib/pledge` routing,
   per-capability trust, and independent versioning, every capability conforms to one
   shared 4-verb (`observe`, `prepare`, `execute`, `verify`) request/response envelope
   under the same `apiVersion` as package manifests, told apart by `kind` (`package`,
   `request` or `response`)
   (`tests/fixtures/envelope/v1`, validated by `lib/pledge`'s `envelope.validate` service
   with optional capability `data` JSON Schema checking). This lets `lib/agenda`,
   `lib/ledger`, and `ext` handle approval, elevation, claim-guarded execution,
   verification, and audit for any future capability without adding domain-specific engine
   code.

   An operation keeps its own name in the call (`generate`, `infer`): the engine routes,
   authorizes and trusts by contract and operation, and the envelope is the call's payload.
   `contract.json` says so with `"envelope": "ext.io/v1"` and a `verb` for each operation:
   `observe` for one that only reads, `execute` for one that acts or spends. The operation's
   request and result are the envelopes' `data`, always objects. A result has the outcome `ok`;
   a failed call has no envelope, it fails with an error code of the contract. The host chooses
   the `claim` of an `execute`: an ID of the work, and in a session every call has the one the
   session was opened with. An operation that judges something has the verb `verify`, and its
   outcome is what it found (`pass`, `fail`, `unsupported` or `unknown`) in place of `ok`: its
   `outcome` in `contract.json` says which field of the result decides it, so the two never
   differ. A `verify` may have a claim. The items of an `ext.stream/v1` stream are not wrapped. `ext.action/v1`,
   `ext.intelligence.*`, `ext.sandbox.admission/v1` (`execute`) and `ext.content.verify/v1`
   (`verify`) use the envelope.

## Normalization table

| Current name / home | Normalized contract | Owning engine library | Canonical fixtures | Provider(s) |
| --- | --- | --- | --- | --- |
| `cto.admission/v1` (`tests/fixtures/cto/admission/v1`) | `ext.sandbox.admission/v1` | `lib/pledge` (schema/route) | `tests/fixtures/sandbox/admission/v1` | CTO, or any sandbox addon |
| `ctn.verify/v1` (`tests/fixtures/ctn/verify/v1`) | `ext.content.verify/v1` | `lib/pledge` (schema/route) | `tests/fixtures/content/verify/v1` | CTN, or any verifier addon |
| `ctx.adapter/v1` (legacy metadata) | `ext.adapter/v1` (plus `ext.adapter/2.0`, `ext.launcher/v1`, `ext.io/v1`) | `lib/pledge` | `lib/pledge/testdata/v1` | All adapters |
| `ext.action/v1` (`src/ctx/system/service/action`) | `ext.action/v1` (unchanged name) | `lib/agenda` + `lib/ledger` | `tests/fixtures/system/action/v1` | Installer adapters; driven by any host |
| `src/ctx/system`, `src/ctx/web` | `ext.system.*`, `ext.web.*` | `lib/pledge` + `lib/ledger` | `tests/fixtures/system/`, `tests/fixtures/web/` | Platform packages & addons |
| `src/ctn/contract/*` (`inference.provider`, `model.tensor`, `intelligence.perception`, `intelligence.realtime`) | `ext.intelligence.inference/v1`, `ext.intelligence.tensor/v1`, `ext.intelligence.perception/v1`, `ext.intelligence.realtime/v1` | `lib/pledge` (schema/route) | `tests/fixtures/intelligence/` | Model/inference adapters |
| `src/cto/sandbox` (deleted 2027-01-01) | `ext.sandbox/v1` | `lib/pledge` (the rules, `sandbox.*`) | `lib/pledge/testdata/v1/sandbox-cases.json`, `tests/fixtures/sandbox/` | CTO, or any runner or sandbox addon |

Third-party consumer contracts (such as Cymonkey's `content.provider/v1`,
`device.provider/v1`, `display.engine/v1`) remain owned by their external consumers and
stay outside `ext.*`.

## Migration plan (non-breaking)

1. **Freeze product-prefixed names.** No new `ctx.*`, `ctn.*`, or `cto.*` contracts or
   product-named fixture directories. Done (2026-12-23).
2. **Move schemas & fixtures to capability directories** (`tests/fixtures/sandbox/admission/v1`,
   `tests/fixtures/content/verify/v1`; `tests/fixtures/intelligence/` next) and publish the
   normalized `ext.<capability>/v1` contract schemas. Done for `sandbox/admission/v1` and
   `content/verify/v1` (2026-12-23), and for the four `ext.intelligence.*` contracts
   (2026-12-31), which were `inference.provider`, `model.tensor`, `intelligence.perception` and
   `intelligence.realtime`. The old names are gone, without aliases.
3. **Cut over CTO and CTN to normalized contracts & drop legacy aliases.** CTO now
   serves `ext.sandbox.admission/v1`, CTN serves `ext.content.verify/v1` and requires
   `ext.sandbox.admission/v1`, and the legacy `cto.admission/v1` and `ctn.verify/v1`
   aliases and `tests/fixtures/cto` / `tests/fixtures/ctn` directories have been removed
   (2026-12-23).
4. **Move validation into the C engine libraries.** `lib/agenda` now exposes `action_validate`
   for the `ext.action/v1` plan record and its `ext.io/v1` exchanges (prepare, execute and
   verify requests and responses), held directly to `tests/fixtures/system/action/v1/cases.json`
   (2026-12-23).
5. **Generate bindings & retire product Go contract imports.** Replace remaining outside
   imports of `src/ctx/system`, `src/ctx/web`, and `src/ctn/contract` (`src/cto/sandbox` is gone)
   with generated bindings from `tests/fixtures/`, make the product packages private, and
   enforce the boundary in `src/ctx/internal/arch`.

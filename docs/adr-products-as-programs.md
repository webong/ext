# ADR: CTX, CTN and CTO are programs, not Go libraries

Status: accepted 2026-12-15. Phase 1 is done in the source; phases 2 and 3 are the direction.
Amended 2026-12-24: products are not ext commands (decisions 2 and 3, and the section below).
Amended 2026-12-28: products are released on their own and ext installs them; only the engine is a library
(decision 2 and [the section below](#ext-installs-the-products-decided-2026-12-28)).

## Context

CTX, CTN and CTO were Go modules whose root packages exported `Run`, `RunContext` and `Version`,
with a private `plugin/` guest beside them that adapted `Run` to `ext.command/v1`. Their contract
packages (`src/ctx/system`, `src/ctx/web`, `src/ctn/contract`, `src/cto/sandbox` and siblings) were
imported by adapters, tests and examples. That made each product a library first and a program
second, and made the Go import path a second API next to the Ext contracts.

## Decision

1. **Each product is a program.** The module root of `src/ctx`, `src/ctn` and `src/cto` is
   `package main`. `go build ./src/<product>` builds the executable. No product exports `Run`,
   `RunContext` or `Version`; the code is private (`internal/entry`, `internal/app`).
2. **One binary, two ways in.** The command line is the default. When a host starts it as the
   installed package it serves the capability contracts it declares (`ext.content.verify/v1` for CTN,
   `ext.sandbox.admission/v1` for CTO) over `ext.io.pc/v1`. The package's entrypoint declares
   `"transport": "socket"`, so the host connects over the command socket (`EXT_COMMAND_ADDR` and
   `EXT_COMMAND_TOKEN`) and the program keeps its own standard streams. There is no second server:
   **the ext plugin contracts are the API**, and `ext.command/v1` is not one of them. CTX serves no
   contract; its package carries the program and its launcher only (2026-12-28; until then CTX was no
   package).
3. **Products are not ext commands** (2026-12-24; it was "`ext ctx`, `ext ctn`, `ext cto` and
   `ext sandbox` still dispatch through the package store"). A person runs `ctx`, `ctn` or `cto`
   itself; ext's command line names no product and ext's release archive carries none.
4. **Contracts are schemas owned by the engine, not product Go packages** (direction; see
   [contract normalization](adr-contract-normalization.md)). The contract of a capability is
   its JSON schema and fixtures in `tests/fixtures`, named by capability (`ext.<capability>/v1`)
   rather than by product (`ctx.*`, `ctn.*`, `cto.*`); every language, Go included, generates
   its binding from them (`ext bundle bind`). Product-owned Go packages are not imported from
   outside the product.
5. **Go stays the language** of the three programs.

## What changed in phase 1

- `src/<product>/main.go` is the program. `src/<product>/internal/entry` chooses command line or
  guest. The `plugin/` directories and `ctx.go`, `ctn.go`, `cto.go` are gone.
- Release builds, installers, acceptance scripts and the `base/ext` CI job build `./src/<product>`.
- A standalone `ctn` had no route to CTO in phase 1, so `ctn verify` reported content as
  unverified when run without a host. *(Updated 2026-12-15: standalone `ctn` now hosts the
  call itself via `graphcall` to reach the installed, trusted CTO package; see below.)*

## The installer installs ext alone (decided 2026-12-15)

`install.sh` and `install.ps1` build or download `ext` and its engine and ledger libraries, and
nothing else. They no longer bundle, verify or install `ctx`, `ctn` or `cto`, accept the adapter
selection options (`--all`, `--minimal`, `--interactive`, `--adapters`) or generate ctx's shell
completion. A product is installed on its own with `scripts/install-product.sh` (or `.ps1`) from a
source checkout, as an Ext package that is also a program.

That leaves work that lived behind `ctx` only because the installer called it. It has to move into
the `ext` CLI (`bin/cmd`) or the core libraries, so that ext does not need a product to install,
verify or manage itself:

| Today in ctx | Used by | Belongs in |
|---|---|---|
| `ctx setup`, `ctx adapter ...` | the installer's adapter selection, adapter management | **Done 2026-12-15:** removed from ctx. `ext package` and `ext source` manage adapters; `ctx doctor` still runs adapters with the project's selection |
| `ctx graph status` | the installer's ledger check | `ext` (a status or doctor command over `lib/ledger`) |
| `ctx completion`, `ctx hook` | shell integration | `ext` (completion for its own commands); `ctx hook` stays with ctx's contexts |
| `ctx program ...` | recording which installer owns a program | inventory, now an `ext` workflow: `ext package inventory` ([inventory ADR](adr-inventory.md)) |

Launchers are done too. A package declares them in the metadata key `ext.launcher/v1`
(`{"launchers":[{"name":"claude","artifact":"launcher"}]}`, with an optional `os` per entry), each naming a file
artifact of the sealed package, so its digest is part of what the user trusts. `ext package trust` copies them
beside `ext` (`EXT_BIN_DIR` overrides), `untrust` and `remove` take them away, and a file ext did not install is
never replaced. The legacy `commands` metadata under `ext.adapter/v1` is not read: an adapter that ships a
launcher adds the `ext.launcher/v1` declaration, which is owned by ext and names no product.

What stays in ctx is what is about contexts: `set`, `clear`, `profile`, `env`, `resolve`, `run`,
managers, browser and credential sharing, clipboard and actions. The split is not done: each row is a
migration with its own tests, and until it lands those commands are reached as `ctx ...`.

## Products are not ext commands (decided 2026-12-24)

ext is the engine's command and knows no product, so its command line carries none:

- No product declares `ext.command/v1` or serves `ext.command.run`. `ext ctx`, `ext ctn`, `ext cto`
  and the `ext sandbox` alias are gone; `ctx`, `ctn` and `cto exec|check` are the commands.
- A package entrypoint may declare `"transport": "socket"` (lib/pledge's manifest, `packagekit.Entrypoint`),
  and a host (ext's command graph, `graphcall`) starts such a package on the command socket. Before,
  only a socket command in `ext.command/v1` did that, which is what tied the products to ext's command
  line. CTN and CTO declare it; their manifests no longer have `commands` metadata.
- `src/ctx/package.json` is removed: CTX serves nothing (until 2026-12-28, when CTX became a package
  again for its launcher alone; see below). It reaches adapters, the engine, the ledger and
  Agenda through Ext's libraries, and an adapter's nested call (`EXT_EXECUTABLE`) runs ctx itself, never
  `ext ctx` (`EXT_PRODUCT_PREFIX` is no longer set or read).
- The ext release archive holds `ext` and `ext-lib/` only. `scripts/install-product.sh` (and `.ps1`)
  puts the programs beside `ext` and installs CTN and CTO into the package store (since 2026-12-28 it
  installs all three as packages, and trusting one puts its program beside `ext`); their trust stays a
  person's decision (`ext package trust`), CTO first, since CTN requires its admission.
- CTN run as a program is the host of its admission call (`graphcall`), which starts the installed,
  trusted CTO on its socket entrypoint.

## ext installs the products (decided 2026-12-28)

ext is a manager, and the first software it manages is its own. CTX, CTN and CTO are programs that ext
installs, upgrades, trusts and removes like any other package. A program that hosts the engine may
bring one into its own software too, as a program or a package and never as a library: **the only
libraries are the engine's** (`lib/pledge`, `lib/ledger`, `lib/agenda` and their bindings in `pkg/`).
That is why a feature more than one program needs goes down into the engine instead of into a product.

1. **Each product has a release of its own**, tagged `ctx-vX.Y.Z`, `ctn-vX.Y.Z` and `cto-vX.Y.Z` and
   built by `release.yml` like the engine's libraries. For each target it publishes the sealed package
   (`ext package seal`, lib/pledge's `package_seal`), an archive of the program alone, and a citation
   that pins both by digest. The tag is the version. The product's Go module is never tagged
   ([module versioning](module-versioning.md)); the `src/ctn` and `src/cto` tags made before
   2026-12-28 stay for the consumers that require them.
2. **Every product is a package.** CTN and CTO keep serving their contracts. CTX's package serves
   none: it carries the program and declares it in `ext.launcher/v1`, as CTN and CTO do too, so
   `ext package trust` puts the program beside `ext` and `untrust` and `remove` take it away.
3. **Two ways to install, both supported.** From a release, `ext package install` with the product's
   package, then `ext package trust`; from a checkout, `scripts/install-product.sh` seals and installs
   the same package. Or the program on its own: the release's program archive, or a build from a
   checkout with `scripts/install-product.sh --program`, put on `PATH`. Neither excludes the other,
   and a launcher never replaces a program ext did not install.
4. **ext finds a product either way.** Installed as a package, it has an identity, a version, a digest
   and the person's trust, and only then is it a provider: a host routes a contract
   (`ext.content.verify/v1`, `ext.sandbox.admission/v1`) to an installed, trusted package and never to a
   program it merely found, because trust is given to a sealed digest. Found as a program on `PATH`, it
   still runs as a command line, and ext reports it as found but not managed, with its path, so the
   person can see which `ctx` they run and install the package to manage it.
5. **A host brings a product as a package.** It pins the product's release by its citation, the
   package counterpart of `ext bundle fetch -lib`, installs it into its own store and reaches it over
   its contract through the engine; or it runs the program. It imports no Go package of a product.
6. **Contracts are bound, not imported** (decision 4). The `ext` release carries the contract
   descriptions in `tests/fixtures` beside `ext-lib/`, and `ext bundle bind` generates a binding from one
   as it does from a library's interface (today `scripts/contractgen.py`, Go only). That is phase 3's
   way off the product Go packages.

Steps, each with its own pull request:

- Program-only packages: a manifest with no entrypoint may declare no contract, and a launcher may be
  the package's program (#372).
- `src/ctx/package.json` with `ext.launcher/v1`, and launchers for CTN and CTO; the source installer and
  the acceptance scripts seal and install all three, and `--program` copies a program alone.
- Product releases in `release.yml` and the package table of [module versioning](module-versioning.md)
  (`scripts/release/product.sh`). Until `ext bundle fetch` reads packages, a release's citation is its
  `index.json`, the package source `ext package index` writes, which pins each target's package by
  digest; `checksums.txt` covers the program archives.
- Reporting a product found on `PATH` but not installed as a package.
- `ext bundle fetch` for a package by citation, and `ext bundle bind` for a contract, with the contract
  descriptions in the `ext` release.
- Moving the outside importers onto generated bindings (phase 3), with an issue on each adapter
  repository.

## Not done yet

**Phase 2: capability contracts as the product API.** CTN and CTO serve
`ext.content.verify/v1` and `ext.sandbox.admission/v1` (no product serves
`ext.command/v1`, and CTX serves no capability contract; decided 2026-12-24). Other
operations (inventory, sandbox checks and the rest) are still reached today by running a
command and reading its output. Each needs a declared contract with a schema and fixtures,
served by the same binary, so a program calls them through Ext rather than by scraping a
command line.

*First contract done, 2026-12-15:* `ext.sandbox.admission/v1` is a contract in `tests/fixtures/sandbox/admission/v1`
(`contract.json`, `schema.json`, `cases.json`; [the fixtures README](../tests/fixtures/sandbox/README.md)).
CTO is held to it, and CTN's copy of the wire is now `src/ctn/internal/sandboxadmission`, generated from the
schema by `scripts/contractgen.py` and checked in CTN's CI job, so CTN carries no hand-written wire.
The generator writes Go only so far and understands the subset of JSON Schema the engine's validator
does; ctx and ctn operations follow the same pattern, one contract at a time.

*Second contract done, 2026-12-15:* `ext.content.verify/v1` (`tests/fixtures/content/verify/v1`, [README](../tests/fixtures/content/README.md))
is content verification as an operation: a request names the content, optionally the evaluator and
selection, and a timeout; the result is the verdict, the content's digest and what confined it. `ctn verify`
is a thin command line over the same `app.Verify` that the package serves, and `src/ctn/package.json` declares
the contract. Content that could not be checked is an `UNSUPPORTED` verdict, not an error. The generator now
also understands a free-form object (generated as `json.RawMessage`), which carries CTO's report.

*Packaging, 2026-12-15:* each product that serves a contract declares its package (identity, contracts, and
for CTN the reverse call and requirement on `ext.sandbox.admission/v1`) in `src/<product>/package.json`, a package
template whose `executable` is `<product>` on darwin and linux and `<product>.exe` on windows. (Until
2026-12-24 it also declared the product's commands, and CTX had one.) The source installer and the
acceptance scripts copy it beside the built program as `ext.json` and
run `ext package seal <dir> --os <os> --arch <arch> --version <version>`, which seals it with lib/pledge's
`package_seal` (2026-12-16; `scripts/package-product.py` did this in Python before). The Go `cmd/ext` that
used to write these manifests is removed: the C++ `ext` is the only implementation, with no Go fallback.

*Hosts, 2026-12-15:* a product does not assume ext hosts it. CTN calls `ext.sandbox.admission/v1` through whatever
host runs it, and when run alone it hosts the call itself over the engine's execution graph
(`graphcall`), reaching the installed CTO package by the same plan and approval. No product knows ext.

**Phase 3: remove the Go imports of product contract packages.** About 35 files outside the
products (`tests/crosslang`, `examples/`) and the adapters in the xallet
repositories import `src/ctx/system`, `src/ctx/web`, `src/ctn/contract/*` and `src/cto/sandbox`.
Each needs the contract written down as schema and fixtures first, then a generated binding in
place of the import. The packages inside a product can then become private. `src/ctx/internal/arch`
should enforce it once the last outside importer is gone. The adapters among them are the
`xallet/tab` providers (`anthropic`, `gemini`, `ollama`, `openai`), which import `src/ctn/inference`, and
`xallet/zip` (`wasm`, `evm`), which imports `src/cto/sandbox` from its last tag (the package was deleted
on 2027-01-01, when `cto` moved onto the engine's rules); they bind with `ext bundle bind` once it
binds contracts ([above](#ext-installs-the-products-decided-2026-12-28), item 6).

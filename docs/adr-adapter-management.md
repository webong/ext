# ext adapter management and product consumption

Status: implemented. Adapter management is `ext package` and `ext source`. CTX
and CTN have no adapter commands of their own (changed 2026-12-15).

## Ownership

Adapters are **ext adapters**, regardless of whether they are invoked through
`ext`, its CTX or CTN package, or another consumer. An adapter owns
integration with an external product, provider, browser, or native tool.

Ext libraries own generic adapter contracts, validation, package trust, and
invocation. CTX and CTN own their selection, policy, and command dispatch. They
consume only capabilities they understand and allow, from adapters installed
and available in their configured home. An adapter can serve both products;
calling it from CTN does not turn it into a separate CTN adapter.

## Current commands

`ext` is the main installer and the engine's command (`ctx`, `ctn`, and `cto` are
standalone programs, not `ext` commands; decided 2026-12-24). Adapter management
runs through `ext package` and `ext source`:

| Entry point | Responsibility |
| --- | --- |
| `ext package install <source>` | Install an ext package (including adapters) into the shared package store |
| `ext package build`, `pack`, `inspect`, `trust`, `verify`, `remove` | Build, package, review, and manage ext adapters |
| `ctx …` (the ctx program) | Consume capabilities for project contexts |
| `ctn …` (the ctn program) | Consume capabilities for content workflows |
| `ctn adapter ls` | List installed adapters and their trust state; read-only |

For example, with a ready-to-run evaluator package:

```sh
ext package install ./my-evaluator
ext package inspect my_evaluator
# Review the installed files before trusting the package.
ext package trust my_evaluator
ctn adapter ls
ctn verify --engine my_evaluator example.wasm
```

The evaluator must expose the capabilities and sandbox isolation CTN requires.
Installation and trust do not bypass those product checks.

CTX and CTN are standalone programs using the same library mechanisms
and configured adapter home (CTN is also installed as an Ext package for
`ext.content.verify/v1`, whereas CTX serves no capability contract and is not an
Ext package). CTN does not need CTX running to consume
an installed adapter, and does not provide installation commands.
With the same home configuration, an adapter installed through `ext package`
is visible to both products. Different home overrides may deliberately
isolate installations.

## Storage and compatibility

The shared implementation is `lib/pledge`: the package store, digests, trust records, and the
adapter contract's arguments and environment (`package_run`, `adapter_invocation`). The default adapter
store is the shared `$EXT_HOME/packages` root, with `EXT_ADAPTER_HOME` as an adapter-only
override. The default home is `~/.config/ext`; old CTX directories are not discovered. See the
[API reference](adapter-api.md) for home resolution and scoped trust.

The contract is `ext.adapter/2.0`. Every variable the host passes to an adapter or
reads for itself uses the `EXT_` prefix (`EXT_ADAPTER_API`, `EXT_ADAPTER_NAME`,
`EXT_ADAPTER_REAL_COMMAND`, `EXT_PROGRAMS`, `EXT_EXECUTABLE`, `EXT_HOME`, and so on),
because an adapter is an ext adapter and the product that invokes it is only one of
its hosts. CTX and CTN provide their own hooks and listen; they define no `CTX_`
binding of their own. This is a hard cut: the former `CTX_` names are not read, so an
adapter installed before the change must be reinstalled. CTX and CTN use the
same home through Ext. `EXT_EXECUTABLE` names the invoking `ctx` binary for adapter calls
from CTX. `ext.adapter/v1` metadata and `.ctxadapter`
suffixes are serialized names and are unchanged.

The shared trust ledger is `EXT_HOME/packages/.package-trust.json`; approval
scopes remain distinct. Old command/adapter directories and trust files are no
longer imported. Reinstall reviewed packages into the current store and approve
them explicitly. A custom `EXT_ADAPTER_HOME` selects an isolated adapter store;
`ext package` always manages its shared package root.

## Shared implementation

The `ext` command is the C++ one in `bin/cmd`, which manages adapters with `ext package` and
`ext source` and installs declared launchers (`ext.launcher/v1`) when a package is trusted.
Language bindings carry no adapter manager: Go reaches the engine through `cgoengine/pledge`
(`RunPackage`, `PrepareAdapter`), and each product reads the adapter metadata it gives meaning
to itself (ctx in `src/ctx/internal/adapter`, ctn in `src/ctn/internal/adapter`). Sealing a package
is the engine's too: `lib/pledge`'s `package_seal` (`ext_pledge_package_seal`) digests the artifacts,
records the target and sets the revision, and `ext package pack|build|test` and Go's
`pledge.SealPackage` both call it.

`ext package doctor NAME` checks integrity, trust and target compatibility without
invoking a guest. CTX supplies selection and invocation policy for its own
adapter diagnostics, enforcing trust before execution. CTN continues to
read the shared store and apply its evaluator and isolation policy.

`ext package` is the host's package-management command. There is no `USED BY` column: capability
compatibility is not evidence of actual usage.

The acceptance tests are `bin/cmd/tests/e2e_products.sh` (the products run as programs, none an ext
command, CTN and CTO sealed and trusted as packages, and a changed executable refused), `bin/cmd/tests/e2e.sh` (install, trust and removal) and
`src/ctn/internal/app/control_test.go` (content verified through CTN and CTO).

## Related

- [Adapter API](adapter-api.md)
- [Build an ext adapter](adapter-authoring.md)
- [The ext command](adr-ext-command.md)
- [Ownership rules](../AGENTS.md#adapter-ownership)

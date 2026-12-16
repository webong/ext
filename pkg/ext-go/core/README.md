# core

`github.com/webong/ext/pkg/ext-go/core` holds the protocol-neutral WebAssembly host contract. It never
imports `engine` or `cengine`. Driver selection moved to [`cengine/driver`](../cengine/driver), beside
the drivers it chooses among, and the directory lock to the engine's `package_writer`
(`cengine/pledge.AcquirePackageWriter`). The plugin
contracts live in [`engine`](../engine) (`engine/plugin` and `engine/plugin/interop`), and the
ledger records in [`cengine/ledger`](../cengine/ledger).

| Package | Responsibility |
| --- | --- |
| `wasm` | The protocol-neutral WebAssembly host contract, without wazero or the plugin engine |

Core requires Go 1.25 and uses only the standard library; the `wasm` module implements its contract.

The module has no root package: the umbrella published its engine selection package at the import
path `pkg/ext-go/core` up to v0.12.0 (that package is gone), and a root package here would give
a program that requires both an ambiguous import.

# Native ledger binding

`cengine/ledger` binds `lib/ledger` through `cengine/library`. `Bind` accepts an
explicitly loaded library; `BindInterface` accepts an explicit ABI driver.
`CreatePrivateVolume`, `InspectPrivateVolume` and `RemovePrivateVolume` use the
ledger's native private-directory operations; there is no Go filesystem fallback.
`Library.OpenStore` opens a C store, `NewGraph` opens its recorder, and
`NativeStore.OpenWatch` provides typed change observation.

`cengine/ledger/supervisor.OpenNative` binds the C supervisor. This package also owns the
shared records, errors and `Store` interface; observation wire records are in `observation`,
supervisor records in `supervisor` and the store conformance suite every driver runs in
`ledgertest`. They moved here from `engine/ledger` on 2026-12-16. Consumers own host selection. `ObserveRequirements` collects through C; an explicit shell search path is passed to C without mutating process PATH.

Execution-graph publication uses this binding. It never silently falls
back to a Go store. Users of `engine/ledger` and its subpackages update their
imports to `cengine/ledger`; memory storage is opened through `Library.OpenStore(ctx, "memory", "", options)`.

Driver coverage is explicit:

| Driver | Ledger support |
| --- | --- |
| purego | `Bind` loads the native shared library. |
| cgo | `cgoengine/ledger.Bind`, built with `ext_ledger_cgo` and the fetched C headers and library. |
| c2go | `c2goengine/ledger.Bind`, generated from the C portable profile with `ext_ledger_c2go`; memory/file stores, watches, recorder projections and fingerprints on 64-bit Linux/macOS. |
| go | Removed; use a C driver. |

`BindInterface` accepts a described ABI supplied by a driver; it does not create
a missing driver or substitute another implementation. Platform collector and
supervisor support is determined by the loaded C library.

The translated profile returns `unsupported` for native collection, machine
environments and process supervision. Windows translation is unavailable;
`Bind` returns `driver.ErrUnavailable` on targets without that driver. Use the
native purego or cgo library for those platform operations. Run
`bash scripts/ledger-c2go.sh` from the repository to regenerate and validate the
profile; generated translations are not committed.

See the [consumer-shaped example](../../../../examples/ledger/go/consumer-shaped)
for a standalone Go consumer of the ledger binding.

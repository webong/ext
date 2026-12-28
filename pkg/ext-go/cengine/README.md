# cengine

`github.com/webong/ext/pkg/ext-go/cengine` is the C side of every library of `lib/`: it serves the C
drivers (purego, cgo and ccgo) and chooses among them. `cgoengine` and `c2goengine` stay
their own modules and register with it (`library.Register`, from the driver package's `init`), so a
program has a cgo or c2go driver exactly when it imports one, and downloads the ccgo translation only
then. See [the library opener decision record](../../../docs/adr-library-opener.md).

| Package | What it does |
| --- | --- |
| `driver` | Chooses how a program runs a library of `lib/`, using only the standard library: `cgo` ([`cgoengine`](../cgoengine), linked when the program is built), `c2go` ([`c2goengine`](../c2goengine), the C translated to Go), or `purego` (a built copy opened by `library`). `Choose` takes one by name, by `EXT_ENGINE`, or with `Auto` the best available in that order; a name that cannot be served is an error, never another driver. It moved here from `core/driver`; the `go` driver went with the pure-Go host (2026-12-16). |
| `library` | The opener purego needs. It loads a C shared library (`.so`, `.dylib`, `.dll`) once per canonical path, never unloads it, and binds its exports to Go function variables through [purego](https://github.com/ebitengine/purego), the same with and without cgo, on Linux, macOS and Windows for amd64 and arm64; on Windows it never searches the working directory for dependent DLLs. It knows no library by name. `Register` records a cgo or c2go driver of a library, `Select` binds a library's interface through the driver a program names or the best it holds (registered drivers first, then purego over the copy a `Shared` finds: its environment variable, a provided copy, then `ext-lib` beside the executable), and each binding's `Default` (`cengine/pledge`, `cengine/ledger`) asks it with `EXT_ENGINE`. `Citation` is the pin of a library's release, and `Provide` and `OpenProvided` load a copy a program carries in its binary (what fetch writes for purego). `BindInterface` binds a library's interface (`<prefix>_open`, `_call`, `_close`), whose `CodeError` names each code. `Describe` reads the library's description of its interface (`describe` on handle 0, such as lib/pledge's `interface.json`) and drives any library from it with no Go of its own: `Open` an object by kind with `Handlers` for its events, `Call` (or the generic `Call[Out]`) an operation by name, and `CallWith` for the events a call raises (its progress), which are tagged to it and delivered before it returns; `ServeEvents` is the event loop underneath. `Browse`, `Reserve` and `Borrow`, the run-time path, come next. |
| `fetch` and `bind` | `ext bundle fetch`: a project brings a C library in before it builds. `fetch.Plan` resolves every target/driver pair to a pinned asset without I/O; `Fetch` uses that same plan. It reads the library's citation, downloads each target's archive, checks its SHA-256, and writes a Go package the project blank-imports: headers and a static library with `${SRCDIR}` link flags for cgo, the translated source for c2go, or an embedded shared library for purego. `ext bundle bind` (`bind`) writes a typed Go binding of a library from the description of its interface: a type per object, a method per operation, handler structs for its events and struct types where the schemas name properties, over `library.Describe`. ext-go has no command: `ext bundle fetch` and `ext bundle bind` are builtins of the installed C++ `ext` CLI (`bin/cmd`), so a project runs `ext bundle fetch -lib <name>` / `ext bundle bind -lib <name>` directly (for example from `go generate`); see [the ADR](../../../docs/adr-library-opener.md). |
| `cguest` | Loads C ABI guests (the `ext_pledge_guest_*` exports, with `cguest/abi` for the ABI's constants) once per canonical path, never unloads them, and exchanges frames with them as bytes, one call at a time. It knows nothing of the plugin protocol: [`cguest/backend`](cguest/README.md) makes it a plugin backend. |
| `cguest/backend` | Adapts the loader to `engine/plugin.Backend`, with Ext protocol validation, deadlines and errors. |
| `cguest/guest` | Exports a Go plugin guest through the C ABI for `-buildmode=c-shared`. |
| `pledge` | The one Go API of lib/pledge over any driver: sessions, registries, the package store, trust, digests and sealing (`Default` binds the engine through the driver the program holds). `pledge/host` opens an installed package as a running plugin, `pledge/host/store` is the installed package store, `pledge/host/commandscope` the command scope and `pledge/packages` the manifest helpers; they moved here from `cgoengine/pledge` on 2026-12-17. |
| `ledger`, `ledger/supervisor` | Bind the canonical C ledger and its supervisor using the shared engine contracts. |
| `agenda` | Binds the C workflow evaluator (`lib/agenda`) through its described library interface. |

The module requires purego and `engine` for shared contracts.
The generic loader, library opener and build tooling do not import the plugin
engine. Loading a guest through purego needs no C toolchain; building a Go
c-shared guest requires cgo.

Calls go one way, from Go into C: purego's callbacks are limited in number and platform, so a C API
meant for `library` takes no function pointer it would call on a Go program's behalf.

The module path is new. The old module `pkg/plugin-go/cengine` named the C plugin engine binding, which
became [`cgoengine`](../cgoengine); its direct cgo binding (the `ext_cengine` build tag) was removed on
2026-12-17, and `cengine/pledge` is the one Go API of the engine over every driver.

## Drivers versus plugin backends

This module owns native loading, fetching, binding generation, C guest mechanics,
and the existing native ledger bindings. These responsibilities and their import
paths are unchanged by the backend contract extraction.

A driver determines how Go accesses a canonical C library (`purego`, linked
`cgo`, or translated `c2go`). A plugin backend determines how a guest executes.
The independent `yaegi`, `wasm`, and `hashicorp` modules consume shared
`engine/plugin` contracts and retain their existing paths; none needs to import
this module for its backend contract.

### Live peer hosts

`pledge/peer` publishes a host-owned capability or connects to an exact live
provider. It delegates transport, same-user authentication, directory filtering,
descriptor pinning, leases and cleanup to lib/pledge's described `peer` object.
The application supplies the ledger, reviews providers and authorizes calls.
It can coexist with installed package hosting; detaching a caller does not stop
the provider. macOS and Linux are supported; other platforms return unsupported.

See [the embedded example](../../../examples/plugins/go/plugin-peer) and
[the native interface](../../../docs/live-peer-native-interface.md). Run
`scripts/live-peer-acceptance.sh` from the repository root to validate both the
C++ `ext` CLI (`bin/cmd`) and an independently running embedded Go host.

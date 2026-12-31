# Go library APIs

`github.com/webong/ext/pkg/ext-go/engine` holds the plugin contracts and guest authoring, with no root package. It never
imports `core` or `cengine`. The module requires Go 1.25.

`engine/plugin` defines the shared plugin contracts: identities, descriptors,
requests, responses, validation and backend interfaces. `engine/plugin/interop`
holds transport-route metadata and portable resolution. Guests, package management, transports and authoring stay here. Hosts use
`cengine/pledge` or `cgoengine/pledge`: this module has no host session. The Go session
that was `plugin.Open` and `plugin.Session`, with its JSON-line process launcher, is the
test harness `engine/plugin/plugintest/refhost` (and `refhost/process`); only tests import it.
The module uses only the standard library.

The ledger records (`engine/ledger` and its `observation`, `supervisor` and `ledgertest`
packages) moved to `cengine/ledger` beside the native binding on 2026-12-16; no guest or
runtime backend uses them. No C loader remains in this module.

`cengine/pledge/host.OpenRuntime` starts a source plugin under a separately installed runtime
package. The caller supplies the reviewed runtime digest and explicit runtime
and script artifacts; both packages are reverified immediately before launch.
A runtime tree can include
an interpreter and its dependencies without creating another package store.

Two packages sit at the top level because they belong to no single side: `package` (the package
manifest and dependency model) and `plugintest` (the conformance suite). `package` is a Go
keyword, so the import path is `.../engine/plugin/package` and the declared package name stays
`packagekit` (`packagekit.Manifest`, `packagekit.Resolve`). The rest are
four groups:

- `transport`: how frames travel. `transport/jsonline` (newline-delimited JSON over pipes),
  `transport/inprocess` (no IPC) and `transport/bridge` (relaying one transport to another).
- `validate`: how values are checked. `validate/schema` (the contract's bounded schema vocabulary)
  and `validate/jsonschema` (an offline JSON Schema subset).
- `host`: what a Go program needs to start a plugin itself. The installed-package host and store are
  the engine's (`cengine/pledge/host` and `cengine/pledge/host/store`), which also launches
  process plugins; `plugin/interop` resolves which backend serves a request; `host/nativego` loads a Go plugin built
  as a shared library.
- `guest`: what a plugin implementation uses. `guest/author` (typed operations and guest
  construction), `guest/capability` (the health and configuration contracts), `guest/instance`
  (configured resources), `guest/stream` (the pull-stream service) and `guest/eventstream` (streams that
  keep every item until the host acknowledges it, `ext.stream/v2`). The `Guest` type itself is
  in the root package, beside the `Options` a host session takes.

`transport` and `validate` are leaves; `host` and `guest` build on them and never import each other.

The package store is the engine's: [`cengine/pledge/host/store`](../cengine/pledge/host/store), with
its manifest layout in `cengine/pledge/storelayout` (see the [`cengine/pledge` README](../cengine/pledge/README.md#the-package-store)).
The pure-Go store was removed on 2026-12-16.

This is the lean choice. Add [`cgoengine`](../cgoengine) for the C engine binding,
[`wasm`](../wasm) for WebAssembly or [`hashicorp`](../hashicorp) for go-plugin, or
require the umbrella module `github.com/webong/ext/pkg/ext-go` to take them all.
A backend never depends on `cgoengine`.

## Compatibility and backend dependencies

Shared plugin contracts live in `engine/plugin` itself, and transport-route
types and resolution in `engine/plugin/interop`; they moved here from `core`.
The JSON-line profile forwards to `plugin.JSONLineProfile`. Module roots remain unchanged.

The in-process and JSON-line transports, Go guest SDK and the test-only
reference session (`engine/plugin/plugintest/refhost`) stay here. Yaegi uses the
guest SDK, in-process transport and its own `yaegi.Package` interface (this
module has no store or installed-package API); WASM uses the JSON-line client.
HashiCorp's library needs none of these transports, while its tests use
`refhost` and its runnable example lives in `examples/plugins/go/plugin-hashicorp`.

A plugin backend executes a guest; a driver controls how Go accesses a canonical
C library. The former is not an alternative implementation of the latter.

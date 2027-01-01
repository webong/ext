# Public packages

Reusable libraries, language SDKs and platform bindings live here. Applications
use these packages to embed Ext's capabilities through public APIs.

Each Go library here is its own module rather than a package inside one
repository-wide module. The root `go.work` lists those modules so the repository
still builds and tests as a single Go workspace. Other language packages remain
independently buildable and publishable through their own toolchains.

Keep dependencies pointing inward so a library never depends back on its
consumers.

| Module | Purpose |
| --- | --- |
| [`ext-go/core`](ext-go/core/README.md) | Protocol-neutral WebAssembly host contract (`core/wasm`) |
| [`ext-go/engine`](ext-go/engine/README.md) | Shared plugin contracts, guest authoring, transports and test-only `refhost` using only the standard library |
| [`ext-go/cengine`](ext-go/cengine/README.md) | Primary Go API for `lib/pledge`, `lib/ledger` and `lib/agenda`, driver selection, shared-library opener (`purego`), `fetch`/`bind` and C guest bindings |
| [`ext-go/cgoengine`](ext-go/cgoengine/README.md) | cgo drivers for `lib/pledge` and `lib/ledger`, plus compatibility forwarding (`cgoengine/pledge`) |
| [`ext-go/c2goengine`](ext-go/c2goengine/README.md) | Translated-C drivers for `lib/pledge` and `lib/ledger` (no cgo or C compiler in the consuming build) |
| [`ext-go/hashicorp`](ext-go/hashicorp/README.md) | HashiCorp go-plugin backend using gRPC or net/rpc |
| [`ext-go/wasm`](ext-go/wasm/README.md) | WebAssembly plugin backend using wazero |
| [`ext-go/yaegi`](ext-go/yaegi/README.md) | Go-source plugin backend interpreted in-process with yaegi (not required by the umbrella) |
| [`ext-go`](ext-go/README.md) (umbrella) | Aggregates the core Go modules and cross-module benchmarks |

A consumer that only needs `ext-go/engine` never downloads the C engine, the
HashiCorp stack or the WASI runtime, and each backend is opt-in. A backend never
depends on `cgoengine`.

| Library | Contents |
| --- | --- |
| [`ext-go`](ext-go/README.md) | The Go plugin library: the contract, C engine bindings and plugin-specific backends |
| [`ext-web`](ext-web/README.md) | The JavaScript/TypeScript package for code that runs inside a browser extension: peer messaging, in-browser management, workspace helpers, a userscript registry, a page bridge and themes. Private, built and tested with Node; it is not a plugin SDK |

## Plugin language SDKs and bindings

Language-facing plugin packages live here; `ext-go` is the Go one, a tree of
modules that holds the contract, engine bindings and plugin-specific backends.
The portable C engine and its public
headers live in [`lib/pledge`](../lib/pledge/README.md); these packages bind to it.

| Directory | Contents |
| --- | --- |
| [`ext-go`](ext-go/README.md) | Go host/guest/resource binding for the C engine and Go-to-C guest exports |
| [`ext-rust`](ext-rust/README.md) | Rust SDK and reusable C engine host/guest binding |
| [`ext-zig`](ext-zig/README.md) | Zig SDK and header-generated C engine binding |
| [`ext-ts`](ext-ts/README.md) | JavaScript SDK, TypeScript declarations and async Node C engine binding |
| [`ext-python`](ext-python/README.md) | Standard-library Python guest SDK (`ext_io.guest`) serving JSON lines, and a host SDK (`ext_io.host`) on the C engine |
| [`ext-ruby`](ext-ruby/README.md) | Standard-library Ruby guest SDK (`EXT::IO::Guest`, gem `ext-io`) serving JSON lines, and a host SDK (`EXT::IO::Host`, gem `ext-io-host`) on the C engine |
| [`ext-php`](ext-php/README.md) | PHP guest SDK (`EXT\IO\Guest`, Composer `webong/ext-io`) serving JSON lines; needs only `ext-json`. Its host SDK (`EXT\IO\Host`) runs plugins on the C engine through FFI |
| [`ext-lua`](ext-lua/README.md) | Pure-Lua guest SDK (`ext_io.guest`, rock `ext-io`) serving JSON lines on Lua 5.1 to 5.5 and LuaJIT, and a host SDK (`ext_io.host`, rock `ext-io-host`) on the C engine |
| [`ext-dotnet`](ext-dotnet/README.md) | .NET guest SDK (`EXT.IO.Guest`, serving JSON lines) and host SDK (`EXT.IO.Host`, which runs any plugin through the C engine with P/Invoke), NuGet packages for `net8.0` |
| [`ext-darwin`](ext-darwin/README.md) | Swift SDK for iOS and macOS: plugin guest and hosts, web and clipboard libraries, and local system and network observation; released as two packages, `ext-ios` (iOS and the Simulator) and `ext-macos` (macOS) |
| [`ext-android`](ext-android/README.md) | Java SDK for Android: plugin guest and hosts, web and clipboard libraries, and app-scoped system and local network observation |
| [`ext-windows`](ext-windows/README.md) | .NET platform libraries for Windows: audio, window capture and input, clipboard, the ONNX Runtime model backend, network observation and WebView2; NuGet packages released together as `ext-windows` |
| [`ext-linux`](ext-linux/README.md) | C platform libraries for Linux: local network observation, compiled into the Linux network resource guest |

`ext-ts` is the plugin SDK for JavaScript and TypeScript. [`ext-web`](ext-web/README.md) is a
different package: it is for code that runs inside a browser extension, and it is named for
that platform the way `ext-darwin` and `ext-android` are named for theirs. It does not use the
plugin engine.

The primary Go host binding import is `github.com/webong/ext/pkg/ext-go/cengine/pledge`
(`cgoengine/pledge` is a compatibility forwarder only). Go guest C exports use
`github.com/webong/ext/pkg/ext-go/cengine/cguest/guest`.

Runnable Go, Ruby, PHP and Lua examples live under root [`examples/`](../examples/README.md), while
Rust, Zig, TypeScript and Android keep package-local examples and fixtures. HashiCorp's
native runtime integration remains the separate `ext-go/hashicorp` module.
[`ext-go/wasm`](ext-go/wasm/README.md) runs WebAssembly guests through the plugin
contract.

`lib/pledge` and its shared fixtures are the canonical plugin engine. Rust's
`ext_io::addon` is guest-only and `ext_io::engine` binds `lib/pledge`; Zig and
TypeScript still carry independent SDK code alongside their C engine bindings. See the
[parity requirements](../docs/plugin-engine-parity.md).

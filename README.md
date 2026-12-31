# ext

Ext lets software expose, discover and use capabilities across programs and languages.
Use the `ext` CLI to inventory, resolve and govern the software on a machine across
package managers under one trust model, or embed its C libraries and language bindings
directly in your own applications.

See the [product direction](docs/adr-product-direction.md), [architecture](docs/adr-architecture.md),
and [runnable examples](examples/README.md).

## Manage your machine

`ext` brings software managed by different tools (Homebrew, npm/nvm, pip/python,
Docker/Podman, Xcode, Android SDK and more) into one inventory with explicit provenance,
trust and approval—without replacing those managers.

### Install

On macOS or Linux:

```sh
curl -fsSL https://webong.dev/ext/install.sh | sh
```

On Windows, download and run [install.ps1](https://webong.dev/ext/install.ps1)
from PowerShell.

The `ext` release archive carries the `ext` executable and the three native engine
libraries (`pledge`, `ledger` and `agenda`). Products built on Ext (`ctx`, `ctn`, `cto`)
are standalone programs, each installed as an Ext package with `scripts/install-product.sh` (or
`scripts/install-product.ps1`); `ext package trust ext/<product>` then places the program beside `ext`.

### Shell commands

| Command | Purpose |
| --- | --- |
| `ext package` | Install, trust, verify, pack, seal, serve and manage addon packages |
| `ext package inventory [scan]` | Scan trusted manager adapters and inspect installed software in the ledger |
| `ext package claims [scan]` | Record and inspect capability claims backed by observed installations |
| `ext package resolve` | Resolve capability requirements (`jdk`, `xcode`, `android-ndk`, …) against claims |
| `ext package govern` | Bind consumer capabilities, set pinning rules, detect drift (versions and live paths) and audit trust and privilege grants |
| `ext package grant \| revoke` | Manage per-action elevation grants separately from package trust |
| `ext source` | Manage cached package catalogs without granting execution trust |
| `ext bundle` | Plan and install pinned package groups; fetch native libraries and generate bindings |
| `ext resource` | Discover providers, inspect resources and invoke declared operations |
| `ext bridge --config <path>` | Bridge a reviewed JSON-line addon configuration |
| `ext commands` / `ext which <cmd>` | List or locate commands supplied by installed addon command packages |

Install adapters from an Ext package source (see [package sources](docs/source-management.md)).
Installing a package never grants permission to run it: review and approve packages
explicitly with `ext package trust`, and approve elevated actions separately with
`ext package grant`. See [package management](docs/adr-cli-package-model.md) and
[command dispatch](docs/adr-ext-command.md).

## Write an adapter or package

An **addon** is any program that makes a pledge (a versioned contract) over
`ext.io.pc/v1`—adapters, resource guests, command packages and products alike.
Packages can be both providers and consumers, collaborating through declared contracts
and host-routed execution plans without importing one another's implementation.

| You want to… | Start with |
| --- | --- |
| Author a tool or provider adapter | [Adapter authoring](docs/adapter-authoring.md), [Adapter API](docs/adapter-api.md), [Adapter repositories](docs/adapter-repositories.md) |
| Pack, seal, test and publish a package | [Package authoring](docs/package-authoring.md), [Source management](docs/source-management.md) |
| Implement an addon contract or runtime guest | [Plugin contract](docs/adr-plugin-contract.md), [Runtime authoring](docs/plugin-runtimes.md), [Extension author DX](docs/adr-extension-authoring-dx.md) |
| Expose or consume machine/web/intelligence capabilities | [`src/ctx/system`](src/ctx/system/README.md), [`src/ctx/web`](src/ctx/web/docs/OVERVIEW.md), [`src/ctn/contract`](src/ctn/contract/README.md), [`src/cto/sandbox`](src/cto/sandbox/README.md) |

Provider- and tool-specific adapters live outside this repository in the
[adapter repositories](docs/adapter-repositories.md) (`xallet/tab`, `xallet/zip`,
`xallet/vat`, `xallet/tip`) and release independently as sealed Ext packages.

## Embed ext

Embed only the libraries you need—no CLI required. Your application defines its APIs,
chooses implementations and owns policy; Ext supplies contracts, verification, package
trust, invocation, graph storage and workflow evaluation.

| You want to… | Start with |
| --- | --- |
| Embed the portable C engine | [`lib/pledge`](lib/pledge/README.md) (addons & sessions), [`lib/ledger`](lib/ledger/README.md) (graph, recorder, supervisor, host resources), [`lib/agenda`](lib/agenda/README.md) (workflow graphs & approved actions) |
| Host or author addons in Go | [`pkg/ext-go`](pkg/ext-go/README.md), [library opener & drivers](docs/adr-library-opener.md), [getting started guide](docs/guide.md) |
| Use another language or mobile SDK | [SDKs and bindings](pkg/README.md) (Rust, Zig, TypeScript, Python, Ruby, PHP, Lua, .NET, Apple/Swift, Android/Java) |
| Use native OS mechanisms directly | [`ext-darwin`](pkg/ext-darwin/README.md), [`ext-android`](pkg/ext-android/README.md), [`ext-windows`](pkg/ext-windows/README.md), [`ext-linux`](pkg/ext-linux/README.md) |
| Run WebAssembly addons or sandboxes | [`pkg/ext-go/wasm`](pkg/ext-go/wasm/README.md), [`lib/pledge/wamr`](lib/pledge/wamr/README.md) |
| Build browser extension peer messaging & helpers | [`pkg/ext-web`](pkg/ext-web/README.md) |

The portable C libraries (`libext`) live in `lib/`, and every language binding and
platform package builds on them. Go hosts reach `lib/pledge`, `lib/ledger` and
`lib/agenda` through `pkg/ext-go/cengine` over `purego`, `cgo` or `c2go` drivers; only
the Go guest SDK and shared data model stay pure Go. Go libraries are independently
versioned modules (joined by `go.work` for repository development); see
[module versioning](docs/module-versioning.md).

## Try it

[`examples/starter`](examples/starter/README.md) is a host and an addon in two languages that you can run in a
few minutes, without building this repository. To work on ext itself, see [CONTRIBUTING.md](CONTRIBUTING.md).

## Repository map

| Directory | Responsibility | Main components |
| --- | --- | --- |
| [`lib/`](lib/README.md) | `libext`: the portable C libraries every binding builds on | [`pledge`](lib/pledge/README.md) (addon engine), [`ledger`](lib/ledger/README.md) (graph, recorder, supervisor, host resources), [`agenda`](lib/agenda/README.md) (workflow graphs) |
| [`pkg/`](pkg/README.md) | Public language SDKs, bindings and platform packages | Go, Rust, Zig, TypeScript, Python, Ruby, PHP, Lua, .NET; `ext-web`; Darwin, Android, Windows and Linux native mechanisms (`web`, `int`, `act`, `net`) |
| [`src/`](src) | Standalone products built on Ext (`package main`, not `ext` commands) | `ctx` (context, system & web contracts), `ctn` (content verification & intelligence contracts), `cto` (control & sandbox admission) |
| [`bin/`](bin/README.md) | Public executables shipped by Ext | [`bin/cmd`](bin/cmd/README.md): the C++ `ext` CLI |
| [Adapter repositories](docs/adapter-repositories.md) | Product-, browser-, provider- and tool-specific adapters kept outside ext | [`xallet/tab`](https://github.com/xallet/tab) (browsers & AI), [`xallet/zip`](https://github.com/xallet/zip) (package managers & toolchains), [`xallet/vat`](https://github.com/xallet/vat) (containers & cloud), [`xallet/tip`](https://github.com/xallet/tip) (OS & devices) |
| [`tests/`](tests) | Cross-language tests and contract fixtures | `fixtures` (language-neutral contract fixtures), `crosslang` (cross-language conformance), `embed` (static-link isolation check) |
| [`examples/`](examples/README.md) | Runnable teaching examples across languages and bindings | `plugins/`, `ledger/`, `agenda/`, `inventory/`, `web/` |
| [`docs/`](docs) | Guides, contracts and architecture decisions | [Product direction](docs/adr-product-direction.md), [Architecture](docs/adr-architecture.md), [CI](docs/ci.md), [Guide](docs/guide.md) |

`lib`, `pkg`, `src` and `tests` are containers, not one shared package. Libraries do not
depend on product internals, and products collaborate only through Ext contracts rather
than importing one another. Provider-specific behavior stays in adapters, while hosts
choose policy.

## License

[MIT](LICENSE)

# One Ext contract, interoperable implementations

Ext's plugin library supports independently built hosts and guests. Go, C,
Rust, Zig and TypeScript implementations can coexist. There is no requirement
to migrate every host to one engine or to write a full SDK for every language.
The public contract and conformance suite define interoperability. A language
binding is a convenience; it is not permission to use a plugin.

## Boundaries

| Layer | Responsibility |
| --- | --- |
| `ext.io.pc/v1` | Identity, exact descriptor, requests, responses, errors and deadlines |
| Host implementation | Verify selection, authorize invocations, own sessions and choose installed bindings |
| Guest implementation | Declare contracts, authorize domain work and execute handlers |
| Runtime backend | Implement launch/ABI/transport mechanics behind `plugin.Backend` |
| Bridge | Expose a verified backend as another transport's `plugin.Endpoint` |
| `plugin/interop` | Resolve an explicitly declared direct route or one installed bridge |
| Conformance tooling | Exercise behavior across hosts, guests, runtimes and bridges |

A Ext host API can hide whether a guest is reached through JSON lines, HashiCorp,
WASI or a native ABI. Their execution properties remain observable: a native
call cannot become sandboxed or forcibly cancellable merely by wrapping it.
Applications retain control of allowed runtimes and permissions.

## Compatibility planning

`interop.Resolve(hosts, guests, bridges, requirements)` accepts reviewed
`BackendProfile` metadata and installed bridge declarations. It prefers direct
connections, then one bridge, using caller preference order. It returns the
chosen protocol, bindings and bridge name without launching anything.

Transport names describe wire bindings, not source languages. Both ends must
share an implemented protocol version. Native concurrency, streaming and callback
requirements must be satisfied across every hop. JSON-line transport serializes
calls; wrapping a concurrent HashiCorp backend does not make that path concurrent.
Ext pull-stream operations can use unary calls and are separate from native
transport streaming. No speculative bridge chains, protocol downgrades, retries
or executable discovery are performed.

```go
translator, err := hashicorp.JSONLineBridge("grpc")
if err != nil { return err }
route, err := interop.Resolve(
    []plugin.BackendProfile{jsonline.Profile()},
    []plugin.BackendProfile{hashicorp.GRPCProfile()},
    []interop.Bridge{translator},
    interop.Requirements{},
)
// Application binds route.Bridge to a reviewed installed executable/factory.
```

A missing route fails with `plugin.ErrUnsupported`. Declaring a profile does
not install its implementation, establish trust, or translate domain methods.

Every backend's profile states its sandbox `Boundary`
([the sandboxing ADR](adr-sandboxing.md)), and `Requirements.Boundaries` lists the
ones a consumer accepts:

| Backend | Boundary |
| --- | --- |
| `inprocess`, `nativego`, `cshared`, `yaegi` | `in-process` |
| `jsonline`, `process`, `hashicorp/grpc`, `hashicorp/netrpc` | `process` |
| `wasm/wasi-preview1`, `wasm/reactor` | `runtime` |

A route's boundary is its guest's; a bridge does not change it. A route that meets
the transport requirements but not the boundaries is skipped, and when every such
route was skipped for its boundary the error is `plugin.ErrDenied`. So a consumer
that refuses to run an untrusted package in its own process asks for
`{runtime, confined, kernel}`. Nothing reports `confined` yet: a process launch
confined through `ext sandbox exec` will.

## Generic relay

`bridge.New(session)` takes a verified upstream
Session and returns an Endpoint. It can be exposed through `jsonline.ServeGuest`,
`bridge.ServeJSONLine`, or `hashicorp.Plugin{Guest: relay}`. The latter now accepts
any `plugin.Endpoint`; existing `*plugin.Guest` callers continue to work.

- Verify selection before connecting; match the complete upstream handshake.
- Validate incoming requests and preserve the selected identity/domain contract.
- Apply upstream authorization on each call. The incoming ID is correlation only.
- Keep the external response ID while assigning independent upstream IDs.
- Preserve payloads and deliberate public errors, including retry hints.
- Bound upstream work by the incoming deadline and configured session timeout.
- Close on upstream transport failure rather than mislabeling it a domain error.
- Return a public `permission_denied` on local bridge policy denial, without
  revealing policy diagnostics or destroying a healthy connection.
- Never retry an operation automatically: it may already have had effects.

`Relay.Close` aborts; `Relay.Drain` uses Session's graceful-close behavior.
The frontend owner must close the relay on disconnect. `ServeJSONLine` owns
both relay and connection and monitors EOF during active work with bounded
read-ahead. Policy credentials are local to the bridge; caller identity and
credentials are not automatically delegated. Use separate sessions/policies
where callers have different authority.

## HashiCorp bridge executable

`ext bridge` (implemented in `bin/cmd`) serves JSON-line frontends and backends. The HashiCorp half (go-plugin
gRPC and net/rpc, as frontend or backend) is `ext-hashicorp-bridge`, a Go program in the HashiCorp module
(`pkg/ext-go/hashicorp/cmd/ext-hashicorp-bridge`, its own module so the backend keeps no C engine binding). It
reads the same `ext.bridge/v1` configuration and is installed as a Go tool:
`go get -tool github.com/webong/ext/pkg/ext-go/hashicorp/cmd/ext-hashicorp-bridge`, then
`go tool ext-hashicorp-bridge --config …`. It runs its sessions on the canonical C engine (`EXT_PLUGIN_LIBRARY`,
or `ext-lib/` beside the executable; `ext bundle fetch -lib ext_plugin` brings one in). A host in any language
uses its normal Ext JSON-line binding and does not embed the Go runtime.

```text
Host in any language
  → ext.io.pc/v1 JSON lines
  → ext-hashicorp-bridge
  → HashiCorp gRPC or net/rpc
  → guest implementing the selected Ext domain contract
```

Invoke:

```sh
ext-hashicorp-bridge --config /absolute/path/bridge.json
```

Configuration uses `ext.bridge/v1` and is reviewed local launch policy. The
`descriptor` is the complete selected Ext descriptor, unchanged by the bridge:

```json
{
  "apiVersion": "ext.bridge/v1",
  "descriptor": {
    "apiVersion": "ext.io.pc/v1",
    "identity": {"id": "example/echo", "revision": "build-1"},
    "contracts": [{"name": "example.echo", "version": "v1",
      "operations": [{"name": "echo"}]}]
  },
  "process": {
    "executable": "/absolute/path/to/guest",
    "sha256": "REPLACE_WITH_REVIEWED_64_HEX_DIGEST",
    "protocol": "grpc",
    "arguments": [],
    "environment": []
  },
  "allow": [{"contract": {"name": "example.echo", "version": "v1"},
             "operation": "echo"}]
}
```

Both allowlist and digest pin are required. A digest is content equality, not
publisher authentication. The embedding application authenticates/protects the
bridge binary, its configuration, the guest and any native/interpreter dependencies.
Use immutable artifact paths. The bridge does not expand descriptor permissions
from request data. The child environment is explicit; go-plugin adds its native
handshake/authentication variables. Standard output is protocol-only.

Invoke `ext-hashicorp-bridge --config /absolute/path/bridge.json`; an explicit configuration
is required. Launchers that cannot supply arguments can use a private wrapper
that executes that command. A validated configuration snapshot is sent privately
to the worker, avoiding a second read of mutable launch policy. Workers re-enter
`ext-hashicorp-bridge --watch-parent`; this internal mode uses inherited file descriptors.

The Unix executable uses a parent-liveness pipe and a small worker subprocess.
The worker owns the actual go-plugin client and doubles as the watchdog. On
abrupt launcher death, it cancels serving and kills/reaps the direct HashiCorp
guest. go-plugin never owns or kills its own watchdog.
Normal disconnect also cancels upstream work and closes its owned go-plugin
client. This is not arbitrary process-tree containment. The library connector
alone does not supply the executable's watchdog. The executable is currently
implemented for Linux, macOS and FreeBSD; Windows support remains pending.

## Reverse direction and other implementations

The production executable also supports a HashiCorp host talking to a JSON-line
guest. Set `frontend` to `hashicorp-grpc` or `hashicorp-netrpc`, omit `process`,
and provide a pinned `jsonline` selection:

```json
{
  "frontend": "hashicorp-grpc",
  "jsonline": {
    "executable": "/absolute/path/to/jsonline-guest",
    "sha256": "REPLACE_WITH_REVIEWED_64_HEX_DIGEST",
    "arguments": [],
    "environment": []
  }
}
```

These fields belong in the same `ext.bridge/v1` configuration with the complete
`descriptor` and explicit `allow` list shown above. Select exactly one upstream
process. The frontend uses Ext's HashiCorp handshake and plugin binding. Its
worker owns the JSON-line guest; launcher death closes the private lifetime pipe
so the worker can close and reap that guest even if go-plugin kills the frontend.

The relay uses C-owned sessions by default. Supply the shared C engine, or
build with `-tags ext_cengine` and the C library linker flags for linked C. The bridge's
HashiCorp runtime code stays Go in its separate process.

A Go HashiCorp server can expose a relay backed by a Rust/Zig JSON-line guest:

```go
session, err := host.Open(ctx, selected, optionsForJSONLineGuest)
if err != nil { return err }
relay, err := bridge.New(session)
if err != nil { return err }
// Server owner arranges relay.Close during its lifecycle.
binding := &hashicorp.Plugin{Guest: relay}
```

Any backend implementing the shared Endpoint/Backend contract can participate
in a relay. Existing non-Ext HashiCorp interfaces still require an explicit
domain translation through `hashicorp.ConnectInterface`; the bridge cannot
infer the meaning of arbitrary native methods. HashiCorp's Go package is one
implementation, while its gRPC protocol can also be implemented in other
languages with the proper startup/service bindings.

## Checked combinations

`scripts/plugin-interop.sh` runs the proof using real subprocesses:

| Host/front | Bridge/backend | Guest | Coverage |
| --- | --- | --- | --- |
| Go Session | generic Relay | in-process fixture | reusable backend conformance |
| Go JSON-line | bridge executable / gRPC and net/rpc | Go Ext HashiCorp guest | conformance, allowlist, digest rejection, startup-failure and abrupt-death cleanup |
| Go/Rust/Zig/Node through C engine | bridge executable / gRPC and net/rpc | Go Ext HashiCorp guest | echo and structured errors |
| Independent TypeScript SDK | bridge executable / both transports | Go Ext HashiCorp guest | echo and structured errors |
| Independent Rust/Zig SDKs | bridge executable / both transports | Go Ext HashiCorp guest | optional prebuilt-host checks |
| Go HashiCorp host | production HashiCorp bridge frontend / JSON lines | Go guest | reverse-route conformance with gRPC and net/rpc |
| Go HashiCorp host | production HashiCorp bridge frontend / JSON lines | Rust/Zig guests | optional prebuilt-guest conformance |

The local proof includes the optional Rust/Zig rows when their artifact paths
are supplied. Ordinary Go test runs skip executable-based tests unless
`EXT_BRIDGE_REQUIRED=1` and artifact paths are set. The runner builds the required
Go binaries and C-language examples; set `ZIG_BIN`/`NODE_INCLUDE_DIR` as described
in the C prototype guide. `EXT_INTEROP_REUSE_CENGINE=1` reuses an existing verified
runner output. Set `EXT_INTEROP_ENGINE=c` to repeat the bridge checks with
C-owned sessions and `EXT_CENGINE_LINKAGE=dynamic` for the optional shared library.
Both production directions have passed locally with Go and C session engines.
It never enables unreviewed executable discovery.

This is a tested interoperability path, not a claim that every arbitrary host,
guest, runtime feature or native interface is interchangeable.

## Engine embedding and plugin execution

Consumers choosing the experimental C engine get static embedding by default,
with an optional shared library built from the same implementation. This choice
is independent of the execution backend. A statically embedded engine can still
launch a JSON-line guest or a reviewed HashiCorp bridge. A Node addon can contain
the static engine while remaining dynamically loaded by Node.

The C ABI separates host selection/policy from backend configuration. Its current
built-in backend remains JSON-line subprocess. Runtime extensions may supply
additional mechanics through a versioned vtable; unknown kinds are unsupported.
Native Go consumers can continue using the Go implementation without cgo. A
central engine service is deferred. See the [C embedding guide](../lib/plugin/README.md)
for packaging, ABI migration and ownership rules.

## Same-machine peers

On macOS, Linux and Windows, Ext processes running as the same OS user share the
file ledger at `$EXT_HOME/ledger`. To use separate package homes, give both
processes the same absolute `EXT_LEDGER_PATH`. CTX reads that same path.

On the provider host, install the provider package, approve it, and expose
one named contract:

```sh
EXT_HOME="$provider_home" EXT_LEDGER_PATH="$shared_ledger" \
  ext package trust example/provider
EXT_HOME="$provider_home" EXT_LEDGER_PATH="$shared_ledger" \
  ext package serve example/provider example.value@v1
```

The second command stays running and prints `serving` after registration.
On the consumer host, the guest's package declares the dependency and its
reverse contract. Use a grant for the exact provider identity, contract, and
operation with [`ext resource call`](resource-discovery-design.md#explicit-resource-calls).
A local installation of the same package ID takes precedence. If several live
registrations match a granted package ID, the call fails until the selection
is unambiguous. The provider host rechecks approval of its reviewed packages
on each handshake and call. It withdraws its registration on shutdown.
Following a crash the CLI registration expires within three seconds of the last
renewal.

### Embedded hosts

The Go [`cengine/plugin/peer`](../pkg/ext-go/cengine/plugin/peer) package and
[.NET `ExtIO.Host`](../pkg/ext-dotnet/ExtIO.Host) support macOS, Linux and
Windows. Swift's `ExtPluginPeer` product supports macOS. Participants supply
the same absolute path to a per-user **file** ledger. The transport verifies
the other end's OS user over a private Unix socket on macOS and Linux or
a private named pipe on Windows. Swift apps on iOS can serve a `PeerService`
over a transport the embedding app supplies and authenticates.

In Go, a `peer.Directory` can `Publish`, `Discover`, and `Connect` at the
same time. Provide the complete identity and contract version, pin the
reviewed descriptor in `ConnectOptions.Verify`, and grant only the
operations allowed by `ConnectOptions.Authorize`. The consumer session uses
the C plugin engine. The publisher supplies its own authorization policy
and handler. Open installed local plugins in the same process using the
existing [`cengine/plugin/host`](../pkg/ext-go/cengine/plugin/host) APIs.

In Swift, create a `PeerHost` for the ledger. It forwards the C peer's directory
events to the statically linked C ledger. Publish a `PeerService` with
an explicit descriptor and authorization closure. Pass the complete peer
identity, contract version, allowed operations, and reviewed descriptor
to `connect`. Continue using `ExtPluginStore` and the app's local Ext
runtime for installed plugins. `PackageStore.resolveEntrypoint` verifies
the selected installed artifact, which a supported local runtime such as
`ExtPluginWebView` can load for its declared WebAssembly profile.

Discovery rejects ambiguous matches. Use the published session reference
to select a specific live generation when more than one matches. The
consumer rechecks that the verified registration is live before each call.
Close a consumer session to detach. Withdraw a publication to remove it
while the publishing application keeps running.

A descriptor and binding digest establish consistency with the selected
registration. The transport authenticates a local OS user, so any stronger
application identity or operator approval comes from the embedding host.
Keep the ledger private to the user and grant narrowly scoped operations.
The [macOS reference example](../examples/web/swift/peer-webview) uses a
Swift publisher, a Go publisher, and a Go consumer with both a local
installed plugin and a peer session. The Swift app exposes one explicit
WebView registration using `ExtWebViewPeer`.

#### C-backed language bindings

The C engine exposes `peer` through its described object interface. Go,
Swift on macOS, Rust, Zig, Node.js, Python, Ruby, PHP, Lua, .NET, and desktop
Java use that object for the local transport, same-user authentication, ledger lease,
and verified exchange. Each host supplies review and invocation decisions on
its own runtime thread. See the [native peer interface](live-peer-native-interface.md)
and the [shared conformance cases](../lib/plugin/testdata/v1/peer-cases.md).

#### Registration and wire format

Hosts use [`lib/ledger`'s described store operations](../lib/ledger/interface.json).
`peer_publish` takes a unique session ID, an immutable registration object and
a lease duration in milliseconds. Renew by publishing the same ID and
registration before expiry. `peer_list` returns active `ext.peer/provider`
vertices with `attributes.registration`, `attributes.binding_digest` and
`attributes.expires_at_ms`. The ledger hashes the canonical registration JSON
and owns expiry and concurrent updates. Use `peer_withdraw` during shutdown.

The same-user transport writes registrations with `session` (a vertex reference containing
`namespace` and `id`), `socket` (an absolute Unix socket path or a local Windows
named pipe) and `descriptor` (an `ext.io.pc/v1` descriptor for the exported
contract). The C peer engine authenticates the local OS user and exchanges HTTP
POST messages on that endpoint with the session ID in the `Ext-Peer-Session` header. `/descriptor` returns the descriptor. `/call` takes an
`ext.io.pc/v1` request and returns its response envelope. Publishing the
registration supplies discovery metadata. The consuming host applies its
own policy and verifies the handshake before use.

Pass the selected descriptor as an external package in the
[`lib/plugin` execution graph](../lib/plugin/services.md), with
`binding.host` identifying the publishing host and `binding.digest` matching
the ledger digest. Pass the same digest in the graph's reviewed bindings.
Serve the graph's `backend_connect` and `backend_invoke` events using the
selected transport. Guests keep speaking their original Ext contract and can
be written in any language that implements it.

# HashiCorp plugin backend

`github.com/webong/ext/pkg/ext-go/hashicorp` is the HashiCorp go-plugin backend
of the shared plugin library. It owns the native go-plugin launch handshake and
the net/rpc or gRPC client/server bridge.

The shared `engine/plugin.Endpoint` and `engine/plugin.Backend` contracts are
transport-independent; Go guests and sessions are implementations of those contracts. This backend supplies one
transport implementation. It is a separate Go module so consumers that do not
need go-plugin never download it.

## Guest

Create a `plugin.Guest` with your descriptor and domain handler, then register
it in a native go-plugin server:

```go
guest, err := plugin.NewGuest(descriptor, plugin.GuestOptions{
    Handler: authorizeAndHandle,
})
if err != nil {
    return err
}
goplugin.Serve(&goplugin.ServeConfig{
    HandshakeConfig: hashicorp.HandshakeConfig(),
    Plugins: goplugin.PluginSet{
        hashicorp.PluginName: &hashicorp.Plugin{Guest: guest},
    },
    GRPCServer: hashicorp.GRPCServer,
})
```

Omit `GRPCServer` to serve net/rpc. Over gRPC the service is `ext.io.v1.Runtime`
([`runtime.proto`](runtime.proto)): `Handshake` returns the descriptor and `Invoke` takes a request,
each as `ext.io.pc/v1` JSON in a `BytesValue`. It was `ext.plugin.v1.Runtime` until 2026-12-17; a
host and plugin must agree on the name, so both sides move together. The handler checks domain authorization,
honors its context, and supports concurrent calls. Both transports share the
same Ext descriptor and request/response validation.

## Host

Open a session on the C engine (`cengine/pledge`, over whichever driver the program holds) with the
consumer's trust verifier and per-call authorizer. In its `Connect` callback, start the plugin with
`hashicorp.ConnectProcess` (a reviewed executable, its SHA-256 and the protocol), or create a
dedicated `goplugin.Client` with the same native handshake and `hashicorp.Plugin{}` in its `Plugins`
map and call `hashicorp.Connect(ctx, client)`. A program takes the data model from
`cgoengine/pledge` (imported as `plugin` here) and the session from `cengine/pledge` (`cpledge`):

```go
lib, err := cpledge.Default()
session, err := lib.Open(ctx, descriptor, plugin.Options{
    Verify:    verifyReviewedDescriptor,
    Authorize: authorizeRequest,
    Connect: func(ctx context.Context, _ plugin.Descriptor) (plugin.Backend, error) {
        return hashicorp.ConnectProcess(ctx, hashicorp.Process{Executable: path, SHA256: digest, Protocol: "grpc"})
    },
})
```

The runnable example ([`examples/plugins/go/plugin-hashicorp`](../../../examples/plugins/go/plugin-hashicorp/main.go))
shows the full configuration, including executable checksums and automatic TLS.

Set `AllowedProtocols` explicitly to `ProtocolGRPC` or `ProtocolNetRPC`, and
bound `StartTimeout` to the remaining connection deadline. Configure process
environment and logging deliberately: go-plugin's defaults are not Ext's
domain policy. The native magic cookie is not an authorization credential.

`Connect` owns the client lifecycle. Close it when the endpoint closes so the
child process is reaped.

## Relationship to other modules

Route resolution across backends lives in `engine/plugin/interop`. The relay
between this backend and JSON-line transports remains in
`engine/plugin/transport/bridge`.

See the [plugin contract decision record](../../../docs/adr-plugin-contract.md)
and the [interoperability guide](../../../docs/plugin-interoperability.md).

## Source boundaries

The root library imports shared `engine/plugin` contracts and
`engine/plugin/interop` route metadata; it has no transitive dependency on the
`engine` implementation. `JSONLineBridge` uses the shared JSON-line capability
profile without linking the JSON-line client. Its return type is identical to
`engine/plugin/interop.Bridge`.

The module requires `engine` for its guest helpers, and its tests run the Go test session
(`engine/plugin/plugintest/refhost`); the C engine over both transports is held to the same checks in
`tests/crosslang`. The `ext` dispense name, handshake cookie, deadlines and process
cleanup behavior are unchanged. This module is a plugin backend for guest
execution, not a driver for accessing Ext's canonical C libraries.

# EXT.IO.Windows.Web

`EXT.IO.Windows.Web` binds an application-owned `CoreWebView2` to the portable
`src/ctx/web` workflows. `WebView2Workspace` registers and executes source already
prepared by the reviewed-userscript tooling, and exposes WebView2 profile
extension mechanics.

The binding does not parse userscripts, persist records, choose a profile, or
approve extension changes. Those decisions stay with the consumer. Installed
document scripts are removed when the workspace is disposed; extensions belong
to the selected WebView2 profile and outlive the workspace according to
WebView2's rules.

```powershell
dotnet build .\EXT.IO.Windows.Web.csproj
dotnet run --project .\Tests\EXT.IO.Windows.Web.Tests.csproj
```

## Install

`EXT.IO.Windows.Web` is released as a NuGet package of that name, at the version of the `ext-windows-vX.Y.Z` tag
(see [module versioning](https://github.com/webong/ext/blob/main/docs/module-versioning.md)). The types are in the namespace `EXT.IO.Kit.Web`.

```powershell
dotnet add package EXT.IO.Windows.Web
```

The package is attached to the GitHub release of its tag with a checksum file and a provenance
attestation, and is pushed to a NuGet feed when the repository is configured with one.

## Publish one app-owned view

Use `AppWebViewHost` with the Windows live peer API in `EXT.IO.Host`. Create the
host on the WebView2 UI thread after its dispatcher is running. Register the
initialized `CoreWebView2`, its associated profile, and the reviewed script
IDs and source that the application is willing to offer. Registering the same
target again replaces its binding. Call `Unregister` before disposing a view
or call `Dispose` on the UI thread to revoke every registration.

```csharp
using var views = new AppWebViewHost(ApproveScriptAsync);
var workspace = views.Register("selected", webView, webView.Profile, reviewedScripts);
var descriptor = AppWebViewHost.CreateDescriptor(applicationIdentity);
using var peer = engine.LivePeerServer(descriptor, "my-app");
peer.StartServer();
```

Drain the peer events from a worker, answer `peer_directory` events from your
application's shared ledger store, authorize review, renewal, and each
invocation with application policy, and pass the verified request and its
native `deadline_ms` to `views.HandleAsync`. Answer with the returned Ext
response. The view host dispatches to the owning UI thread. On application
shutdown, stop the peer, drain its events, then dispose the view host.
The ledger, process, WebView2, and profile remain owned by the application.
See the [.NET peer API](../../ext-dotnet/EXT.IO.Host/README.md).

The `web.view/v1` descriptor uses the shared `view.describe`,
`script.request`, and `script.run` operations. A peer receives a
document-bound handle, available script IDs, and execution profiles. Each
approved invocation consumes a single grant. For the current document,
scripts are synchronous reviewed function bodies, run in a main-frame
isolated world. Navigation, replacement, unregistering, or disposal invalidates
the document handle. The returned workspace offers app-local document-start
registration and selected-profile extension operations.

The [native peer fixture](Tests/NativePeer/EXT.IO.Windows.Web.NativePeer.csproj)
exercises a selected WebView2 and a separate control profile over the C peer
transport. Run `scripts/windows-peer-acceptance.ps1` on a Windows desktop with
the WebView2 runtime installed to build and verify candidate packages.

# Windows network library

`EXT.IO.Windows.Network` observes local interfaces, assigned addresses, DNS servers
and the configured DNS suffix through .NET's operating-system network APIs. It
performs no DNS lookup or remote connection. The route-table status is
`unsupported`, matching the current Go Windows API. Record bounds and cancellation
are caller supplied. The library can be used directly by a .NET application.
The private Ext resource guest at
`pkg/ext-windows/net/Guest` exposes it to other languages
through `ext.system.network/v1`.

Run contract tests with `dotnet run --project pkg/ext-windows/net/Tests`.

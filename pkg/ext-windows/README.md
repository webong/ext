# ext-windows

The Windows platform package: .NET libraries for the Windows mechanisms ext uses,
the counterpart of [`ext-darwin`](../ext-darwin/README.md) and
[`ext-android`](../ext-android/README.md). Each library is usable by a Windows
application directly and by the Ext resource guests beside them in `pkg/ext-windows`, which build
on it.

Each package's types are in the namespace `EXT.IO.Kit.<Area>`: `EXT.IO.Windows.Audio` holds
`EXT.IO.Kit.Audio`. The namespace says what the code does and the package says which system it is for.

| Directory | Package | Provides |
| --- | --- | --- |
| [`act/capture/audio`](act/capture/audio/README.md) | `EXT.IO.Windows.Audio` | WASAPI audio device observation and bounded PCM capture and playback |
| [`act/capture/surface`](act/capture/surface/README.md) | `EXT.IO.Windows.Surface` | Selected-window capture and scoped input |
| [`act/clipboard`](act/clipboard/README.md) | `EXT.IO.Windows.Clipboard` | The system clipboard, with bounded reads and change generations |
| [`act/privilege`](act/privilege/EXT.IO.Windows.Privilege.csproj) | `EXT.IO.Windows.Privilege` | UAC elevation via `ShellExecute` (`runas`) with a restricted named-pipe relay and Event Log audit |
| [`act/terminal`](act/terminal/README.md) | `EXT.IO.Windows.Terminal` | A program in a pseudo console, confined when it is given a grant. The guest that serves it is released; the library is used from source |
| [`act/desktop`](act/desktop/README.md) | `EXT.IO.Windows.Desktop` | Desktops of the user's own in Windows VMs, on Hyper-V's Host Compute Service |
| [`int/model`](int/model/README.md) | `EXT.IO.Windows.ML` | The ONNX Runtime model backend |
| [`net`](net/README.md) | `EXT.IO.Windows.Network` | Local interface, address and resolver observation |
| [`web`](web/README.md) | `EXT.IO.Windows.Web` | WebView2 document scripts and profile extensions for an application-owned WebView2 |

The packages release together as `ext-windows-vX.Y.Z` (see
[module versioning](../../docs/module-versioning.md)). Their behaviour is held to
the shared fixtures in `tests/fixtures/system` and `tests/fixtures/web`, which the
Swift and Java implementations in the other platform packages run too.

None of these libraries imports an Ext guest or a product, and none chooses a
policy: the caller decides what to capture, which window to act on and what to
allow. Provider- and product-specific behaviour belongs in adapters, outside ext.

```sh
dotnet run --project pkg/ext-windows/act/clipboard/Tests/EXT.IO.Windows.Clipboard.Tests.csproj
```

Each library's `Tests` project runs the same way, on Windows.

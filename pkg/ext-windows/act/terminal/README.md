# Windows terminal

`EXT.IO.Windows.Terminal` is a .NET library: a program in a pseudo console (ConPTY, Windows 10 1809 or later). Ext's
engine starts it, confines it when it is given a grant, and ends everything that was started in the console:

```csharp
using var terminal = new Terminal(
    new TerminalLaunch(@"C:\Windows\System32\cmd.exe") { Environment = [@"SystemRoot=C:\Windows"] },
    new TerminalSize(120, 40));
```

The console waits for its reader, so read on a thread of its own from the start until `Read` returns 0. `End`
makes it come to that. The engine is `ext_pledge_host.dll`, from `EXT_HOST_LIBRARY` or beside the program.

## The guest

`Guest` is a private Ext package executable, `system.terminal.windows`, that serves `ext.system.terminal/v1`
([what it does](../../../../tests/fixtures/system/terminal/v1/README.md)). Build it with the engine it carries:

```powershell
dotnet publish pkg/ext-windows/act/terminal/Guest/EXT.IO.Windows.Terminal.Guest.csproj -c Release -r win-x64 --self-contained -p:ExtPledgeLibrary=C:\path\ext_pledge_host.dll
```

`scripts/terminal-cases.py` runs the shared cases against it, with `EXT_HOST_LIBRARY` naming the engine.

# Ext.Privilege.Windows

`Ext.Privilege.Windows` runs one approved program with administrator rights, as
[the privilege ADR](https://github.com/webong/ext/blob/main/docs/adr-privilege.md) decides (decisions 3, 9 and 10).
`UacElevator.Elevate` checks the request and the program's SHA-256, writes its intent to the Windows
Event Log where it can, and starts the program through the UAC prompt. The program returns its output
over a named pipe whose name is random. A person who declines the prompt gives `Declined`.

It depends on Microsoft's `System.Diagnostics.EventLog`. The types are in the namespace `Ext.System.Windows`.

The tests use a stand-in for the UAC prompt, so they start nothing with administrator rights:

```powershell
dotnet run --project .\Tests\Ext.Privilege.Windows.Tests.csproj
```

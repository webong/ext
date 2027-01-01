# EXT.IO.Windows.Privilege

`EXT.IO.Windows.Privilege` runs one approved program with administrator rights, as
[the privilege ADR](https://github.com/webong/ext/blob/main/docs/adr-privilege.md) decides (decisions 3, 9 and 10).
`UacElevator.Elevate` checks the request and the program's SHA-256, writes its intent to the Windows
Event Log where it can, and starts the program through the UAC prompt. The program returns its output
over a named pipe whose name is random. A person who declines the prompt gives `Declined`.

It depends on Microsoft's `System.Diagnostics.EventLog`. The types are in the namespace `EXT.IO.Kit.Privilege`.

The pipe admits the user and administrators only. The tests never raise a UAC prompt: they run a program
with administrator rights only where they have them already.

```powershell
dotnet run --project .\Tests\EXT.IO.Windows.Privilege.Tests.csproj
```

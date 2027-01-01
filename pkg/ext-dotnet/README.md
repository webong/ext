# ext for .NET

[`ExtIO`](ExtIO/README.md) is the ext plugin guest SDK for .NET: a plugin written in C# (or any .NET
language) that speaks `ext.io.pc/v1` as JSON lines on standard input and output, with the base class
library only. [`ExtIO.Host`](ExtIO.Host/README.md) is the ext plugin host for .NET: it runs plugins through the
C engine (`lib/pledge`) with P/Invoke, loading `libext_pledge_host` at run time. The Windows-native .NET
libraries of ext live in [`pkg/ext-windows`](../ext-windows/README.md).

`ExtIO.Host` also reaches the engine's other C libraries, `ext_ledger` (the graph store, the recorder and
the process supervisor) and `ext_agenda` (workflow graphs), through the one interface they have: objects
to open, operations with JSON in and out (`EXT.IO.Libraries`). It names no library itself:

```csharp
using EXT.IO.Libraries;

var ledger = new Library("ext_ledger"); // EXT_LEDGER_LIBRARY, a path as the second argument, or the loader's
using var store = ledger.Open("store", new JsonObject { ["backend"] = "file", ["path"] = "/var/lib/app/graph" });
store.Call("register", new JsonObject { ["schema"] = new JsonObject { ["namespace"] = "app.jobs", ["version"] = "1" } });
using var watch = ledger.Open("watch", new JsonObject { ["buffer"] = 8 }, ("store", store));
```

What a library can do is its description (its `interface.json`, `Library.Description`):
[the ledger's](../../lib/ledger/README.md#the-library-interface) and [the agenda's](../../lib/agenda/README.md).
A failure is a `LibraryException` whose `Status` is the library's code by
name (`not_found`, `busy`, ...), and `closed` once the object is closed.
`scripts/library-cases.sh csharp` runs the cases every language's binding runs on both libraries
(`lib/<library>/testdata/binding/v1/cases.json`).

## Release

`ExtIO` and `ExtIO.Host` (namespaces `EXT.IO.Guest` and `EXT.IO.Host`) are released as the NuGet packages of those names, at the version of the
`ext-dotnet-vX.Y.Z` tag: the .NET language package, built and tested on Linux. The Windows libraries in `pkg/ext-windows` are the separate
`ext-windows` package. See [module versioning](../../docs/module-versioning.md).

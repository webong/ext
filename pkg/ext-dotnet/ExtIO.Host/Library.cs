using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;
using System.Text.RegularExpressions;

namespace EXT.IO.Libraries;

/// <summary>A library refused or failed: <see cref="Status"/> is its code by name ("invalid", "not_found" ...).</summary>
public sealed class LibraryException : Exception
{
    internal LibraryException(string status, string action)
        : base($"{action}: {status}") => Status = status;

    /// <summary>The library's code by name.</summary>
    public string Status { get; }
}

/// <summary>
/// One of the engine's C libraries (<c>ext_ledger</c>, <c>ext_agenda</c> and any that follows)
/// through the one interface they all have: a library opens objects, runs operations with JSON in
/// and out, and describes itself.
/// <code>
/// var ledger = new Library("ext_ledger"); // EXT_LEDGER_LIBRARY, or libext_ledger on the loader path
/// using var store = ledger.Open("store", new JsonObject { ["backend"] = "file", ["path"] = "/var/lib/app/graph" });
/// store.Call("register", new JsonObject { ["schema"] = new JsonObject { ["namespace"] = "app.jobs", ["version"] = "1" } });
/// </code>
/// What a library can do, and what each operation takes and returns, is <see cref="Description"/>
/// (its <c>interface.json</c>); nothing here knows one library from another. May be used from several
/// threads. To run addons use <see cref="EXT.IO.Host"/>, which serves their callbacks as well.
/// </summary>
public sealed unsafe partial class Library
{
    private readonly delegate* unmanaged<byte*, nuint, ulong*, int> open;
    private readonly delegate* unmanaged<ulong, byte*, byte*, nuint, byte**, nuint*, int> call;
    private readonly delegate* unmanaged<ulong, int> close;
    private readonly delegate* unmanaged<void*, void> free;
    private readonly delegate* unmanaged<int, byte*> codeName;

    /// <summary>
    /// Loads the library by its prefix from the shared library at <paramref name="path"/>, which is
    /// never unloaded. Throws <see cref="DllNotFoundException"/> when it cannot be loaded, and
    /// <see cref="LibraryException"/> "unsupported" when it is another library or another version of
    /// the interface.
    /// </summary>
    public Library(string name, string? path = null)
    {
        if (!Prefix().IsMatch(name))
        {
            throw new ArgumentException($"\"{name}\" is not a library's prefix", nameof(name));
        }
        Name = name;
        path ??= Environment.GetEnvironmentVariable(name.ToUpperInvariant() + "_LIBRARY");
        if (string.IsNullOrEmpty(path))
        {
            path = OperatingSystem.IsWindows() ? name + ".dll" : OperatingSystem.IsMacOS() ? $"lib{name}.dylib" : $"lib{name}.so";
        }
        var library = NativeLibrary.Load(path);
        nint Export(string function) => NativeLibrary.TryGetExport(library, $"{name}_{function}", out var address)
            ? address
            : throw new DllNotFoundException($"{path} is not {name}: {name}_{function} is missing");
        var abiVersion = (delegate* unmanaged<uint>)Export("abi_version");
        open = (delegate* unmanaged<byte*, nuint, ulong*, int>)Export("open");
        call = (delegate* unmanaged<ulong, byte*, byte*, nuint, byte**, nuint*, int>)Export("call");
        close = (delegate* unmanaged<ulong, int>)Export("close");
        free = (delegate* unmanaged<void*, void>)Export("free");
        codeName = (delegate* unmanaged<int, byte*>)Export("code_name");
        Description = (JsonObject)Run(0, "describe", null)!;
        if ((string?)Description["library"] != name || (uint?)Description["abi_version"] != abiVersion())
        {
            throw new LibraryException("unsupported", name);
        }
    }

    /// <summary>The library's prefix.</summary>
    public string Name { get; }

    /// <summary>The library's own description: its objects, their operations, and what each takes.</summary>
    public JsonObject Description { get; }

    /// <summary>Runs one of the library's own operations and returns its result.</summary>
    public JsonNode? Call(string operation, JsonObject? input = null) => Run(0, operation, input);

    /// <summary>
    /// Opens an object of <paramref name="kind"/>. Each of <paramref name="objects"/> is an open object
    /// the new one is built on, by the member of the config that names it, and stays open while it does.
    /// </summary>
    public LibraryObject Open(string kind, JsonObject? config = null, params (string Member, LibraryObject Object)[] objects)
    {
        var values = config is null ? [] : (JsonObject)config.DeepClone();
        values["object"] = kind;
        foreach (var (member, value) in objects)
        {
            values[member] = value.Handle;
        }
        var data = Encoding.UTF8.GetBytes(values.ToJsonString());
        ulong handle;
        int status;
        fixed (byte* bytes = data)
        {
            status = open(bytes, (nuint)data.Length, &handle);
        }
        Check(status, "open " + kind);
        return new LibraryObject(this, kind, handle, Array.ConvertAll(objects, o => o.Object));
    }

    internal JsonNode? Run(ulong handle, string operation, JsonObject? input)
    {
        var name = Encoding.UTF8.GetBytes(operation + "\0");
        var data = Encoding.UTF8.GetBytes(input?.ToJsonString() ?? "{}");
        byte* answer = null;
        nuint size = 0;
        int status;
        fixed (byte* op = name, bytes = data)
        {
            status = call(handle, op, bytes, (nuint)data.Length, &answer, &size);
        }
        try
        {
            Check(status, operation);
            return answer is null ? null : JsonNode.Parse(new ReadOnlySpan<byte>(answer, checked((int)size)), documentOptions: new() { MaxDepth = 1024 });
        }
        finally
        {
            free(answer);
        }
    }

    internal int Release(ulong handle) => close(handle);

    internal void Check(int status, string action)
    {
        if (status != 0)
        {
            var name = Marshal.PtrToStringUTF8((nint)codeName(status));
            throw new LibraryException(string.IsNullOrEmpty(name) ? "unknown" : name, $"{Name} {action}");
        }
    }

    [GeneratedRegex(@"\A[a-z][a-z0-9_]*\z")]
    private static partial Regex Prefix();
}

/// <summary>
/// An object a library opened (<see cref="Library.Open"/>), closed by <see cref="Close"/>, by
/// <see cref="Dispose"/>, or some time after nothing refers to it. May be used from several threads.
/// </summary>
public sealed class LibraryObject : IDisposable
{
    private readonly Library library;
    private readonly ulong handle;
    private readonly object gate = new();
    private LibraryObject[] keep;
    private volatile bool open = true;

    internal LibraryObject(Library library, string kind, ulong handle, LibraryObject[] keep)
    {
        (this.library, Kind, this.handle, this.keep) = (library, kind, handle, keep);
        foreach (var built in keep)
        {
            built.Hold();
        }
    }

    /// <summary>What the object is, as the library names it.</summary>
    public string Kind { get; }

    internal ulong Handle => open ? handle : throw new LibraryException("closed", $"{library.Name} {Kind}");

    /// <summary>
    /// Runs one operation and returns its result. It blocks until the library answers; where the
    /// operation takes <c>timeout_ms</c>, that bounds the wait. <see cref="LibraryException"/> "closed"
    /// once the object is closed.
    /// </summary>
    public JsonNode? Call(string operation, JsonObject? input = null)
    {
        var result = library.Run(Handle, operation, input);
        GC.KeepAlive(this);
        return result;
    }

    /// <summary>
    /// Closes the object; closing it again does nothing. <see cref="LibraryException"/> "busy" while
    /// another open object is built on it, and then it stays open.
    /// </summary>
    public void Close()
    {
        lock (gate)
        {
            if (!open)
            {
                return;
            }
            library.Check(library.Release(handle), "close " + Kind);
            Ended();
        }
    }

    /// <summary>Closes the object, as <see cref="Close"/> does.</summary>
    public void Dispose() => Close();

    /// <summary>Closes an object left behind.</summary>
    ~LibraryObject()
    {
        // .NET finalizes in any order, so a store may come before the watch on it: it is busy then,
        // and the watch closes it.
        lock (gate)
        {
            if (open && library.Release(handle) == 0)
            {
                Ended();
            }
            else
            {
                abandoned = open;
            }
        }
    }

    private bool abandoned;
    private int holders;

    private void Hold()
    {
        lock (gate)
        {
            holders++;
        }
    }

    // One object built on this one has closed; the last closes it too when it was left behind.
    private void Let()
    {
        lock (gate)
        {
            if (--holders == 0 && abandoned && open && library.Release(handle) == 0)
            {
                Ended();
            }
        }
    }

    private void Ended()
    {
        open = false;
        abandoned = false;
        GC.SuppressFinalize(this);
        foreach (var built in keep)
        {
            built.Let();
        }
        keep = [];
    }
}

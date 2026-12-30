using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;

namespace Webong.Ext.System.Windows;

/// <summary>An error of the desktop contract, by its stable code (<c>tests/fixtures/system/codes.json</c>).</summary>
public sealed class UserDesktopException(string code, string message) : Exception(message)
{
    public string Code { get; } = code;
}

/// <summary>
/// The desktop the person at this computer is already using, as <c>ext.system.surface.desktop/v1</c> attaches
/// to it: its windows, and what happens to them. It starts and ends nothing.
/// </summary>
/// <remarks>
/// The ledger says what the desktop looks like, and the engine keeps the handles and the events
/// (<c>lib/pledge/surface.md</c>). Their libraries, <c>ext_ledger.dll</c> and <c>ext_pledge_host.dll</c>, are
/// loaded from beside the program, or from where <c>EXT_LEDGER_LIBRARY</c> and <c>EXT_HOST_LIBRARY</c> say.
/// A window's record is what <c>ext.system.surface/v1</c> takes as its target, and holds no title or content.
/// </remarks>
public sealed unsafe class UserDesktop : IDisposable
{
    public const string Contract = "ext.system.surface.desktop";

    private readonly Func<JsonObject> features;
    private readonly Func<long, string> look;
    private GCHandle self;
    private nint desktop;

    /// <param name="features">What the caller can do with these windows, asked at each look on the thread of the call.</param>
    public UserDesktop(Func<JsonObject> features) : this(features, Collect) { }

    internal UserDesktop(Func<JsonObject> features, Func<long, string> look)
    {
        this.features = features;
        this.look = look;
        self = GCHandle.Alloc(this);
        try
        {
            var options = new Options { StructSize = (uint)sizeof(Options), User = GCHandle.ToIntPtr(self), Observe = &OnObserve };
            nint made = 0;
            int code = ((delegate* unmanaged[Cdecl]<Options*, nint*, int>)Engine("ext_pledge_surface_user_create"))(&options, &made);
            if (code != 0) throw new UserDesktopException(Word(code), "the desktop could not be set up");
            desktop = made;
        }
        catch
        {
            self.Free();
            throw;
        }
    }

    /// <summary>
    /// Serves one call of the desktop contract. The request and the answer are JSON objects. Calls may run at
    /// once, so a <c>detach</c> ends a <c>wait</c>.
    /// </summary>
    public string Call(string operation, string request, long withinMs)
    {
        ObjectDisposedException.ThrowIf(desktop == 0, this);
        var bytes = Text(request);
        byte* text = null;
        nuint length = 0;
        int code;
        fixed (byte* c = Text(Contract), o = Text(operation), r = bytes)
            code = ((delegate* unmanaged[Cdecl]<nint, byte*, byte*, byte*, nuint, long, byte**, nuint*, int>)Engine("ext_pledge_surface_user_call"))(
                desktop, c, o, r, (nuint)bytes.Length - 1, withinMs, &text, &length);
        var answer = Take(text, length);
        return code == 0 ? answer : throw new UserDesktopException(Word(code), answer);
    }

    /// <summary>The observation ID of the window that <c>windows</c> or <c>wait</c> named with <paramref name="handle"/>, or null when it names none.</summary>
    public string? WindowId(string handle)
    {
        ObjectDisposedException.ThrowIf(desktop == 0, this);
        byte* id = null;
        fixed (byte* h = Text(handle))
            if (((delegate* unmanaged[Cdecl]<nint, byte*, byte**, int>)Engine("ext_pledge_surface_user_window"))(desktop, h, &id) != 0) return null;
        var text = Marshal.PtrToStringUTF8((nint)id);
        Free(id);
        return text;
    }

    /// <summary>Leaves the windows as they are. No call may be running.</summary>
    public void Dispose()
    {
        if (desktop == 0) return;
        ((delegate* unmanaged[Cdecl]<nint, void>)Engine("ext_pledge_surface_user_destroy"))(desktop);
        desktop = 0;
        self.Free();
    }

    private string Observe(long withinMs)
    {
        var seen = JsonNode.Parse(look(withinMs))!.AsObject();
        foreach (var key in new[] { "display_status", "window_status" })
        {
            var status = seen[key] as JsonObject;
            var code = status?["state"]?.GetValue<string>() switch
            {
                "complete" or "partial" => null,
                "unsupported" => "unsupported",
                "permission-denied" => "denied",
                _ => "unavailable",
            };
            if (code is not null)
                throw new UserDesktopException(code, status?["detail"]?.GetValue<string>() ?? "the desktop could not be read");
        }
        seen["features"] = features();
        return seen.ToJsonString();
    }

    // No exception may pass into the library.
    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int OnObserve(nint user, long withinMs, nint reply)
    {
        int code = 0;
        string text;
        try
        {
            text = ((UserDesktop)GCHandle.FromIntPtr(user).Target!).Observe(withinMs);
        }
        catch (Exception error)
        {
            var known = error as UserDesktopException;
            fixed (byte* word = Text(known?.Code ?? "unavailable"))
                code = ((delegate* unmanaged[Cdecl]<byte*, int>)Engine("ext_pledge_surface_code_of"))(word);
            text = known?.Message ?? "the desktop could not be read";
        }
        var bytes = Text(text);
        fixed (byte* at = bytes)
            ((delegate* unmanaged[Cdecl]<nint, byte*, nuint, void>)Engine("ext_pledge_surface_reply_write"))(reply, at, (nuint)bytes.Length - 1);
        return code;
    }

    /// <summary>The ledger's look at every window there is.</summary>
    private static string Collect(long withinMs)
    {
        var context = new LedgerContext { DeadlineUnixMs = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() + withinMs };
        byte* output = null;
        nuint length = 0;
        int code;
        fixed (byte* what = Text("windows"))
            code = ((delegate* unmanaged[Cdecl]<LedgerContext*, byte*, byte**, nuint*, int>)Ledger("ext_ledger_collect"))(&context, what, &output, &length);
        try
        {
            if (code == 0 && output is not null) return Encoding.UTF8.GetString(output, checked((int)length));
            var word = ((delegate* unmanaged[Cdecl]<int, byte*>)Ledger("ext_ledger_code_name"))(code);
            throw new UserDesktopException(Marshal.PtrToStringUTF8((nint)word) ?? "unavailable", "the desktop could not be read");
        }
        finally
        {
            if (output is not null) ((delegate* unmanaged[Cdecl]<byte*, void>)Ledger("ext_ledger_free"))(output);
        }
    }

    private static byte[] Text(string text) => Encoding.UTF8.GetBytes(text + "\0");
    private static string Word(int code) =>
        Marshal.PtrToStringUTF8((nint)((delegate* unmanaged[Cdecl]<int, byte*>)Engine("ext_pledge_surface_code_name"))(code))!;
    private static void Free(byte* text) => ((delegate* unmanaged[Cdecl]<byte*, void>)Engine("ext_pledge_free"))(text);

    private static string Take(byte* text, nuint length)
    {
        var taken = text is null ? "" : Encoding.UTF8.GetString(text, checked((int)length));
        Free(text);
        return taken;
    }

    /// <summary><c>ext_pledge_surface_user_options</c> of <c>lib/pledge/include/ext_pledge_surface.h</c>.</summary>
    [StructLayout(LayoutKind.Sequential)]
    private struct Options
    {
        public uint StructSize, IntervalMs;
        public nint User;
        public delegate* unmanaged[Cdecl]<nint, long, nint, int> Observe;
    }

    /// <summary><c>ext_ledger_context</c> of <c>lib/ledger/include/ext_ledger.h</c>.</summary>
    [StructLayout(LayoutKind.Sequential)]
    private struct LedgerContext
    {
        public int Canceled;
        public long DeadlineUnixMs;
    }

    private static readonly Lazy<nint> engine = new(() => Load("ext_pledge_host.dll", "EXT_HOST_LIBRARY"));
    private static readonly Lazy<nint> ledger = new(() => Load("ext_ledger.dll", "EXT_LEDGER_LIBRARY"));

    private static nint Engine(string name) => NativeLibrary.GetExport(engine.Value, name);
    private static nint Ledger(string name) => NativeLibrary.GetExport(ledger.Value, name);

    private static nint Load(string file, string variable)
    {
        var path = Path.Combine(AppContext.BaseDirectory, file);
        if (!File.Exists(path)) path = Environment.GetEnvironmentVariable(variable);
        if (string.IsNullOrEmpty(path) || !NativeLibrary.TryLoad(path, out var loaded))
            throw new UserDesktopException("unavailable", file + " is not beside the program");
        return loaded;
    }
}

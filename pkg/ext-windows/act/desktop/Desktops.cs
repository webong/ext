using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;

namespace Webong.Ext.Desktop.Windows;

/// <summary>The size of a desktop, in points.</summary>
public readonly record struct DesktopSize(int Width, int Height, double Scale);

/// <summary>Starts the machines that desktops run in, one each.</summary>
public interface IDesktopBackend
{
    /// <summary>What isolates a desktop, as <c>create</c> reports it.</summary>
    string Boundary { get; }
    int MaxDesktops { get; }

    /// <summary>Starts a machine and connects to the guest in it. A failure leaves nothing running.</summary>
    IDesktopMachine Open(DesktopSize size, long withinMs);
}

/// <summary>A machine with a guest in it that serves the desktop contracts.</summary>
public interface IDesktopMachine
{
    /// <summary>Whether the guest can still be called.</summary>
    bool IsRunning { get; }

    /// <summary>Has the guest answer one call. The request and the answer are JSON objects.</summary>
    string Call(string contract, string operation, string request, long withinMs);

    /// <summary>Ends the machine and returns once it has ended. After a failure it can be called again.</summary>
    void Stop();
}

/// <summary>
/// The desktops of one provider: <c>ext.system.surface.desktop/v1</c>, with <c>ext.system.surface.session/v1</c>
/// and <c>ext.system.media/v1</c> for what is on them. The rules are the engine's (<c>lib/pledge/surface.md</c>).
/// </summary>
public sealed unsafe class Desktops : IDisposable
{
    public const string DesktopContract = "ext.system.surface.desktop";
    public const string SessionContract = "ext.system.surface.session";
    public const string MediaContract = "ext.system.media";
    public const long MaxCreateTimeoutMs = 600_000;

    private readonly IDesktopBackend backend;
    private readonly Func<string, string?> variable;
    private GCHandle self;
    private nint pool;

    // The value a launch asked for last. The library copies it before this thread is asked again.
    [ThreadStatic] private static nint held;

    /// <param name="variable">Looks up what a launch names of the host's environment.</param>
    public Desktops(IDesktopBackend backend, Func<string, string?>? variable = null)
    {
        this.backend = backend;
        this.variable = variable ?? Environment.GetEnvironmentVariable;
        self = GCHandle.Alloc(this);
        int code;
        fixed (byte* boundary = Text(backend.Boundary))
        {
            var options = new SurfaceOptions
            {
                StructSize = (uint)sizeof(SurfaceOptions),
                MaxDesktops = (uint)Math.Max(0, backend.MaxDesktops),
                Boundary = boundary,
                User = GCHandle.ToIntPtr(self),
                Open = &OnOpen,
                Call = &OnCall,
                Running = &OnRunning,
                Stop = &OnStop,
                Release = &OnRelease,
                Variable = &OnVariable,
            };
            nint made = 0;
            try
            {
                code = SurfaceApi.Create(&options, &made);
            }
            catch
            {
                self.Free();
                throw;
            }
            pool = made;
        }
        if (code == 0) return;
        self.Free();
        throw new DesktopException((DesktopErrorCode)code, "the desktops could not be set up");
    }

    /// <summary>Serves one call of the three contracts. The request and the answer are JSON objects.</summary>
    public string Call(string contract, string operation, string request, long withinMs)
    {
        ObjectDisposedException.ThrowIf(pool == 0, this);
        var bytes = Text(request);
        byte* text = null;
        nuint length = 0;
        int code;
        fixed (byte* c = Text(contract), o = Text(operation), r = bytes)
            code = SurfaceApi.Call(pool, c, o, r, (nuint)bytes.Length - 1, withinMs, &text, &length);
        var answer = text is null ? "" : Encoding.UTF8.GetString(text, checked((int)length));
        SurfaceApi.Free(text);
        return code == 0 ? answer : throw new DesktopException((DesktopErrorCode)code, answer);
    }

    /// <summary>Stops every desktop. No call may be running.</summary>
    public void Dispose()
    {
        if (pool == 0) return;
        SurfaceApi.Destroy(pool);
        pool = 0;
        self.Free();
    }

    private static byte[] Text(string text) => Encoding.UTF8.GetBytes(text + "\0");
    private static string Text(byte* text) => Marshal.PtrToStringUTF8((nint)text)!;
    private static Desktops Self(nint user) => (Desktops)GCHandle.FromIntPtr(user).Target!;
    private static IDesktopMachine Machine(nint machine) => (IDesktopMachine)GCHandle.FromIntPtr(machine).Target!;

    // No exception may pass into the library.

    /// <summary>Runs a callback and hands the library its answer, or its error's code and message.</summary>
    private static int Answer(nint reply, Func<string> body)
    {
        int code = 0;
        string text;
        try
        {
            text = body();
        }
        catch (Exception error)
        {
            code = (int)(error is DesktopException known ? known.ErrorCode : DesktopErrorCode.Unavailable);
            text = error.Message;
        }
        var bytes = Text(text);
        fixed (byte* at = bytes) SurfaceApi.Write(reply, at, (nuint)bytes.Length - 1);
        return code;
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int OnOpen(nint user, SurfaceSize* size, long withinMs, nint* machine, nint reply)
    {
        var asked = new DesktopSize(size->Width, size->Height, size->Scale);
        return Answer(reply, () =>
        {
            *machine = GCHandle.ToIntPtr(GCHandle.Alloc(Self(user).backend.Open(asked, withinMs)));
            return "";
        });
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int OnCall(nint user, nint machine, byte* contract, byte* operation, byte* request, nuint length, long withinMs, nint reply) =>
        Answer(reply, () => Machine(machine).Call(Text(contract), Text(operation), Encoding.UTF8.GetString(request, checked((int)length)), withinMs));

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int OnRunning(nint user, nint machine)
    {
        try { return Machine(machine).IsRunning ? 1 : 0; }
        catch { return 0; }
    }

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static int OnStop(nint user, nint machine, nint reply) =>
        Answer(reply, () =>
        {
            Machine(machine).Stop();
            return "";
        });

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static void OnRelease(nint user, nint machine) => GCHandle.FromIntPtr(machine).Free();

    [UnmanagedCallersOnly(CallConvs = [typeof(CallConvCdecl)])]
    private static byte* OnVariable(nint user, byte* name)
    {
        try
        {
            Marshal.FreeCoTaskMem(held);
            held = 0;
            held = Marshal.StringToCoTaskMemUTF8(Self(user).variable(Text(name)));
            return (byte*)held;
        }
        catch
        {
            return null;
        }
    }
}

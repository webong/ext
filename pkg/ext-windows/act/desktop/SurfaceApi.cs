using System.Runtime.InteropServices;

namespace Webong.Ext.Desktop.Windows;

[StructLayout(LayoutKind.Sequential)]
internal struct SurfaceSize
{
    public int Width, Height;
    public double Scale;
}

/// <summary><c>ext_pledge_surface_desktops_options</c> of <c>lib/pledge/include/ext_pledge_surface.h</c>.</summary>
[StructLayout(LayoutKind.Sequential)]
internal unsafe struct SurfaceOptions
{
    public uint StructSize, MaxDesktops;
    public byte* Boundary;
    public nint User;
    public delegate* unmanaged[Cdecl]<nint, SurfaceSize*, long, nint*, nint, int> Open;
    public delegate* unmanaged[Cdecl]<nint, nint, byte*, byte*, byte*, nuint, long, nint, int> Call;
    public delegate* unmanaged[Cdecl]<nint, nint, int> Running;
    public delegate* unmanaged[Cdecl]<nint, nint, nint, int> Stop;
    public delegate* unmanaged[Cdecl]<nint, nint, void> Release;
    public delegate* unmanaged[Cdecl]<nint, byte*, byte*> Variable;
}

/// <summary>The engine's exports that manage desktops (<c>lib/pledge/surface.md</c>).</summary>
internal static unsafe class SurfaceApi
{
    private static readonly Lazy<nint> library = new(Load);

    internal static int Create(SurfaceOptions* options, nint* desktops) =>
        ((delegate* unmanaged[Cdecl]<SurfaceOptions*, nint*, int>)Export("ext_pledge_surface_desktops_create"))(options, desktops);

    internal static int Call(nint desktops, byte* contract, byte* operation, byte* request, nuint length, long withinMs, byte** text, nuint* textLength) =>
        ((delegate* unmanaged[Cdecl]<nint, byte*, byte*, byte*, nuint, long, byte**, nuint*, int>)Export("ext_pledge_surface_desktops_call"))(
            desktops, contract, operation, request, length, withinMs, text, textLength);

    internal static void Destroy(nint desktops) =>
        ((delegate* unmanaged[Cdecl]<nint, void>)Export("ext_pledge_surface_desktops_destroy"))(desktops);

    internal static void Write(nint reply, byte* text, nuint length) =>
        ((delegate* unmanaged[Cdecl]<nint, byte*, nuint, void>)Export("ext_pledge_surface_reply_write"))(reply, text, length);

    internal static void Free(byte* text) => ((delegate* unmanaged[Cdecl]<byte*, void>)Export("ext_pledge_free"))(text);

    private static nint Export(string name) => NativeLibrary.GetExport(library.Value, name);

    /// <summary>The engine the package carries, sealed with it, or null to use the one <c>EXT_HOST_LIBRARY</c> names.</summary>
    internal static string? Carried()
    {
        var path = Path.Combine(AppContext.BaseDirectory, "ext_pledge_host.dll");
        return File.Exists(path) ? path : null;
    }

    private static nint Load()
    {
        var path = Carried() ?? Environment.GetEnvironmentVariable("EXT_HOST_LIBRARY");
        if (string.IsNullOrEmpty(path) || !NativeLibrary.TryLoad(path, out var loaded))
            throw new DesktopException(DesktopErrorCode.Unavailable, "ext_pledge_host.dll is not beside the guest");
        return loaded;
    }
}

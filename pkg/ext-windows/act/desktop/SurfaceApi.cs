using System.Runtime.InteropServices;

namespace Webong.Ext.Desktop.Windows;

[StructLayout(LayoutKind.Sequential)]
internal struct SurfaceSize
{
    public int Width, Height;
    public double Scale;
}

/// <summary><c>ext_surface_desktops_options</c> of <c>lib/surface/include/ext_surface.h</c>.</summary>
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

/// <summary>
/// The exports of <c>lib/surface</c>: the library the package carries, sealed with it, before one that
/// <c>EXT_SURFACE_LIBRARY</c> names.
/// </summary>
internal static unsafe class SurfaceApi
{
    private static readonly Lazy<nint> library = new(Load);

    internal static int Create(SurfaceOptions* options, nint* desktops) =>
        ((delegate* unmanaged[Cdecl]<SurfaceOptions*, nint*, int>)Export("ext_surface_desktops_create"))(options, desktops);

    internal static int Call(nint desktops, byte* contract, byte* operation, byte* request, nuint length, long withinMs, byte** text, nuint* textLength) =>
        ((delegate* unmanaged[Cdecl]<nint, byte*, byte*, byte*, nuint, long, byte**, nuint*, int>)Export("ext_surface_desktops_call"))(
            desktops, contract, operation, request, length, withinMs, text, textLength);

    internal static void Destroy(nint desktops) =>
        ((delegate* unmanaged[Cdecl]<nint, void>)Export("ext_surface_desktops_destroy"))(desktops);

    internal static void Write(nint reply, byte* text, nuint length) =>
        ((delegate* unmanaged[Cdecl]<nint, byte*, nuint, void>)Export("ext_surface_reply_write"))(reply, text, length);

    internal static void Free(byte* text) => ((delegate* unmanaged[Cdecl]<byte*, void>)Export("ext_surface_free"))(text);

    private static nint Export(string name) => NativeLibrary.GetExport(library.Value, name);

    private static nint Load()
    {
        var path = Path.Combine(AppContext.BaseDirectory, "ext_surface.dll");
        if (!File.Exists(path)) path = Environment.GetEnvironmentVariable("EXT_SURFACE_LIBRARY");
        if (string.IsNullOrEmpty(path) || !NativeLibrary.TryLoad(path, out var loaded))
            throw new DesktopException(DesktopErrorCode.Unavailable, "ext_surface.dll is not beside the guest");
        if (((delegate* unmanaged[Cdecl]<uint>)NativeLibrary.GetExport(loaded, "ext_surface_abi_version"))() != 1)
            throw new DesktopException(DesktopErrorCode.Unavailable, "ext_surface.dll is of another version");
        return loaded;
    }
}

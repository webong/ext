using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;

namespace EXT.IO.Host;

// The parts of lib/pledge/include/ext_pledge_host.h (host ABI 2) this binding uses, as blittable structs
// and unmanaged function pointers resolved from one loaded engine. The ABI version check and the
// shared host cases hold them to the header.

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct ExtBuffer
{
    public byte* Data;
    public nuint Len;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct ExtHostOptions
{
    public uint AbiVersion;
    public uint StructSize;
    public byte* Descriptor;
    public nuint DescriptorLen;
    public delegate* unmanaged<void*, byte*, nuint, int> Verify;
    public delegate* unmanaged<void*, byte*, nuint, int> Authorize;
    public void* User;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct ExtBackendOptions
{
    public uint StructSize;
    public uint Kind;
    public void* Config;
    public nuint ConfigSize;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct ExtProcessLaunch
{
    public uint StructSize;
    public byte* Executable;
    public byte** Arguments;
    public nuint ArgumentCount;
    public byte** Environment;
    public nuint EnvironmentCount;
    public byte* WorkingDirectory;
    public uint StderrBytes;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct ExtCallOptions
{
    public uint StructSize;
    public uint TimeoutMs;
    public void* Cancel;
    public void* Value;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct ExtExtensionContext
{
    public uint StructSize;
    public uint Flags;
    public void* User;
    public void* Connect;
    public void* Invoke;
    public void* Close;
    public delegate* unmanaged<void*, void> Release;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct ExtSharedLibraryOptions
{
    public uint StructSize;
    public byte* Path;
}

[StructLayout(LayoutKind.Sequential)]
internal struct ExtSocketOptions
{
    public uint StructSize;
    public uint Flags;
    public nint Socket;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct ExtHostServices
{
    public uint StructSize;
    public void* User;
    public delegate* unmanaged<void*, ExtCallOptions*, byte*, nuint, int> Authorize;
    /// <summary>Null only for a registry source, whose calls the registry serves.</summary>
    public delegate* unmanaged<void*, ExtCallOptions*, byte*, nuint, delegate* unmanaged<void*, uint, byte*, nuint, int>, void*, int> Handle;
    public uint TimeoutMs;
    public uint MaxPayloadBytes;
    public uint MaxInFlight;
    public void* SessionValue;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct ExtRegistryEdge
{
    public uint StructSize;
    public byte* FromName;
    public byte* FromVersion;
    public byte* FromOperation;
    public byte* ToName;
    public byte* ToVersion;
    public byte* ToOperation;
}

/// <summary>The engine's functions, resolved once per loaded library.</summary>
internal sealed unsafe class NativeApi
{
    public const uint AbiVersion = 2;
    public const uint BackendExtensionContext = 3;
    public const uint BackendProcessLaunch = 5;
    public const uint BackendSocket = 6;
    public const uint SocketOwnClock = 1;

    public readonly delegate* unmanaged<byte*, nuint, ulong*, int> ObjectOpen;
    public readonly delegate* unmanaged<ulong, byte*, byte*, nuint, byte**, nuint*, int> ObjectCall;
    public readonly delegate* unmanaged<ulong, int> ObjectClose;
    public readonly delegate* unmanaged<void*, void> ObjectFree;
    public readonly delegate* unmanaged<nint, byte*, nuint, ulong*, int> OpenStream;
    public readonly delegate* unmanaged<uint> AbiVersionOf;
    public readonly delegate* unmanaged<ExtHostOptions*, ExtBackendOptions*, nint*, int> Create;
    public readonly delegate* unmanaged<nint, ExtCallOptions*, int> Start;
    public readonly delegate* unmanaged<nint, byte*, nuint, ExtCallOptions*, ExtBuffer*, int> Call;
    public readonly delegate* unmanaged<nint, byte*, nuint, ExtCallOptions*, ExtBuffer*, int> Invoke;
    public readonly delegate* unmanaged<nint, ExtCallOptions*, int> Drain;
    public readonly delegate* unmanaged<nint, void> Close;
    public readonly delegate* unmanaged<nint, void> Destroy;
    public readonly delegate* unmanaged<nint, int> State;
    public readonly delegate* unmanaged<nint, byte*, nuint, nuint*, int> Stderr;
    public readonly delegate* unmanaged<nint, byte*, nuint, int> SetSandbox;
    public readonly delegate* unmanaged<nint, ExtBuffer*, int> Boundary;
    public readonly delegate* unmanaged<ExtBuffer*, void> BufferFree;
    public readonly delegate* unmanaged<ExtSharedLibraryOptions*, ExtExtensionContext*, int> SharedLibrary;
    public readonly delegate* unmanaged<nint*, int> CancelCreate;
    public readonly delegate* unmanaged<nint, void> CancelSignal;
    public readonly delegate* unmanaged<nint, void> CancelDestroy;
    public readonly delegate* unmanaged<nint, int> CancelIsSignaled;
    public readonly delegate* unmanaged<nint, ExtHostServices*, int> SetServices;
    public readonly delegate* unmanaged<nint*, int> RegistryCreate;
    public readonly delegate* unmanaged<nint, byte*, byte*, nint, int> RegistryRegister;
    public readonly delegate* unmanaged<nint, byte*, byte*, int> RegistryUnregister;
    public readonly delegate* unmanaged<nint, ExtRegistryEdge*, int> RegistryRoute;
    public readonly delegate* unmanaged<nint, nint, ExtHostServices*, int> RegistryAttach;
    public readonly delegate* unmanaged<nint, void> RegistryDestroy;

    public NativeApi(nint library, string path)
    {
        nint Export(string name) => NativeLibrary.TryGetExport(library, name, out var address)
            ? address
            : throw new DllNotFoundException($"{path} is not an ext engine library: {name} is missing");

        // Optional for compatibility with engines predating the described object API.
        NativeLibrary.TryGetExport(library, "ext_pledge_open", out var objectOpen);
        NativeLibrary.TryGetExport(library, "ext_pledge_call", out var objectCall);
        NativeLibrary.TryGetExport(library, "ext_pledge_close", out var objectClose);
        NativeLibrary.TryGetExport(library, "ext_pledge_free", out var objectFree);
        NativeLibrary.TryGetExport(library, "ext_pledge_host_open_stream", out var openStream);
        OpenStream = (delegate* unmanaged<nint, byte*, nuint, ulong*, int>)openStream;
        ObjectOpen = (delegate* unmanaged<byte*, nuint, ulong*, int>)objectOpen;
        ObjectCall = (delegate* unmanaged<ulong, byte*, byte*, nuint, byte**, nuint*, int>)objectCall;
        ObjectClose = (delegate* unmanaged<ulong, int>)objectClose;
        ObjectFree = (delegate* unmanaged<void*, void>)objectFree;
        AbiVersionOf = (delegate* unmanaged<uint>)Export("ext_pledge_host_abi_version");
        var abi = AbiVersionOf();
        if (abi != AbiVersion)
        {
            throw new DllNotFoundException($"ext engine ABI {abi}, this binding needs {AbiVersion}");
        }
        Create = (delegate* unmanaged<ExtHostOptions*, ExtBackendOptions*, nint*, int>)Export("ext_pledge_host_create");
        Start = (delegate* unmanaged<nint, ExtCallOptions*, int>)Export("ext_pledge_host_start_with_options");
        Call = (delegate* unmanaged<nint, byte*, nuint, ExtCallOptions*, ExtBuffer*, int>)Export("ext_pledge_host_call");
        Invoke = (delegate* unmanaged<nint, byte*, nuint, ExtCallOptions*, ExtBuffer*, int>)Export("ext_pledge_host_invoke_with_options");
        Drain = (delegate* unmanaged<nint, ExtCallOptions*, int>)Export("ext_pledge_host_drain_with_options");
        Close = (delegate* unmanaged<nint, void>)Export("ext_pledge_host_close");
        Destroy = (delegate* unmanaged<nint, void>)Export("ext_pledge_host_destroy");
        State = (delegate* unmanaged<nint, int>)Export("ext_pledge_host_get_state");
        Stderr = (delegate* unmanaged<nint, byte*, nuint, nuint*, int>)Export("ext_pledge_host_process_stderr");
        SetSandbox = (delegate* unmanaged<nint, byte*, nuint, int>)Export("ext_pledge_host_set_sandbox");
        Boundary = (delegate* unmanaged<nint, ExtBuffer*, int>)Export("ext_pledge_host_boundary");
        BufferFree = (delegate* unmanaged<ExtBuffer*, void>)Export("ext_pledge_buffer_free");
        SharedLibrary = (delegate* unmanaged<ExtSharedLibraryOptions*, ExtExtensionContext*, int>)Export("ext_pledge_shared_library_backend_create");
        CancelCreate = (delegate* unmanaged<nint*, int>)Export("ext_pledge_cancel_create");
        CancelSignal = (delegate* unmanaged<nint, void>)Export("ext_pledge_cancel_signal");
        CancelDestroy = (delegate* unmanaged<nint, void>)Export("ext_pledge_cancel_destroy");
        CancelIsSignaled = (delegate* unmanaged<nint, int>)Export("ext_pledge_cancel_is_signaled");
        SetServices = (delegate* unmanaged<nint, ExtHostServices*, int>)Export("ext_pledge_host_set_services");
        RegistryCreate = (delegate* unmanaged<nint*, int>)Export("ext_pledge_registry_create");
        RegistryRegister = (delegate* unmanaged<nint, byte*, byte*, nint, int>)Export("ext_pledge_registry_register");
        RegistryUnregister = (delegate* unmanaged<nint, byte*, byte*, int>)Export("ext_pledge_registry_unregister");
        RegistryRoute = (delegate* unmanaged<nint, ExtRegistryEdge*, int>)Export("ext_pledge_registry_route");
        RegistryAttach = (delegate* unmanaged<nint, nint, ExtHostServices*, int>)Export("ext_pledge_registry_attach");
        RegistryDestroy = (delegate* unmanaged<nint, void>)Export("ext_pledge_registry_destroy");
    }

    /// <summary>Runs one operation of a described object; <paramref name="kind"/> names it in a failure.</summary>
    public JsonNode? CallObject(ulong handle, string kind, string operation, JsonObject input)
    {
        var name = Encoding.UTF8.GetBytes(operation + "\0");
        var json = Encoding.UTF8.GetBytes(input.ToJsonString());
        byte* output = null;
        nuint size = 0;
        try
        {
            int status;
            fixed (byte* op = name)
            fixed (byte* data = json)
            {
                status = ObjectCall(handle, op, data, (nuint)json.Length, &output, &size);
            }
            if (status != 0)
            {
                throw new HostException(status, $"{kind} {operation}");
            }
            return size == 0 ? null : JsonNode.Parse(new ReadOnlySpan<byte>(output, checked((int)size)));
        }
        finally
        {
            ObjectFree(output);
        }
    }
}

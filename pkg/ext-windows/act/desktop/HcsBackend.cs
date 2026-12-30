using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace Webong.Ext.Desktop.Windows;

/// <summary>Base image and compute settings for a Hyper-V HCS VM desktop.</summary>
public sealed record HcsImageConfig(
    DesktopGuestOs GuestOs,
    string BaseDiskPath,
    string? KernelPath = null,
    string? InitrdPath = null,
    string KernelCommandLine = HcsImageConfig.LinuxCommandLine,
    int ProcessorCount = 2,
    int MemoryMb = 4096,
    uint ControlPort = 5001)
{
    /// <summary>Boots the image that <c>scripts/linux-desktop-vm.sh --hyper-v</c> builds.</summary>
    public const string LinuxCommandLine = "root=/dev/sda rw quiet panic=-1 init=/sbin/ext-init";

    /// <summary>The Hyper-V socket service that a Linux guest sees as vsock port <see cref="ControlPort"/>.</summary>
    public Guid ControlServiceId => new($"{ControlPort:x8}-facb-11e6-bd58-64006a7986d3");
}

/// <summary>
/// Ext's Windows VM desktop provider built directly on the Hyper-V Host Compute Service
/// (<c>computecore.dll</c>, HCS schema v2; <c>docs/adr-agent-desktop.md</c>, decision 10).
/// </summary>
public sealed class HcsVmBackend : IDesktopVmBackend
{
    private readonly HcsImageConfig imageConfig;
    private readonly string cloneDirectory;

    public DesktopGuestOs GuestOs => imageConfig.GuestOs;

    public HcsVmBackend(HcsImageConfig imageConfig, string? cloneDirectory = null)
    {
        this.imageConfig = imageConfig ?? throw new ArgumentNullException(nameof(imageConfig));
        this.cloneDirectory = cloneDirectory ?? Path.GetTempPath();
    }

    /// <summary>
    /// Builds the HCS schema v2 JSON document for a Windows or Linux VM desktop.
    /// Enhanced mode video/RDP redirection is explicitly left off so host clipboard never leaks.
    /// </summary>
    public static string BuildComputeSystemConfig(HcsImageConfig image, DesktopVmSpec spec, string diskPath)
    {
        if (string.IsNullOrWhiteSpace(diskPath))
            throw DesktopWire.Invalid("disk path is required");

        int memoryMb = Math.Max(512, image.MemoryMb);
        int cpuCount = Math.Max(1, image.ProcessorCount);

        var chipset = new JsonObject();
        if (image.GuestOs == DesktopGuestOs.Windows)
        {
            chipset["Uefi"] = new JsonObject
            {
                ["BootThis"] = new JsonObject
                {
                    ["DevicePath"] = "Primary",
                    ["DiskNumber"] = 0,
                    ["DeviceType"] = "ScsiDrive",
                },
            };
        }
        else
        {
            if (string.IsNullOrWhiteSpace(image.KernelPath))
                throw new DesktopException(DesktopErrorCode.Unavailable, "Linux VM requires a kernel image path");
            var linux = new JsonObject
            {
                ["KernelFilePath"] = image.KernelPath,
                ["KernelCmdLine"] = $"{image.KernelCommandLine} ext.port={image.ControlPort}",
            };
            if (!string.IsNullOrWhiteSpace(image.InitrdPath))
                linux["InitRdPath"] = image.InitrdPath;
            chipset["LinuxKernelDirect"] = linux;
        }

        var scsi = new JsonObject
        {
            ["Primary"] = new JsonObject
            {
                ["Attachments"] = new JsonObject
                {
                    ["0"] = new JsonObject
                    {
                        ["Type"] = "VirtualDisk",
                        ["Path"] = diskPath,
                    },
                },
            },
        };

        var hvSocket = new JsonObject
        {
            ["HvSocketConfig"] = new JsonObject
            {
                ["DefaultBindSecurityDescriptor"] = "D:P(A;;FA;;;SY)(A;;FA;;;BA)",
                ["DefaultConnectSecurityDescriptor"] = "D:P(A;;FA;;;SY)(A;;FA;;;BA)",
            },
        };

        var vm = new JsonObject
        {
            ["StopOnReset"] = true,
            ["Chipset"] = chipset,
            ["ComputeTopology"] = new JsonObject
            {
                ["Memory"] = new JsonObject
                {
                    ["SizeInMB"] = memoryMb,
                    ["AllowOvercommit"] = true,
                },
                ["Processor"] = new JsonObject
                {
                    ["Count"] = cpuCount,
                },
            },
            ["Devices"] = new JsonObject
            {
                ["Scsi"] = scsi,
                ["HvSocket"] = hvSocket,
            },
        };

        var doc = new JsonObject
        {
            ["SchemaVersion"] = new JsonObject { ["Major"] = 2, ["Minor"] = 2 },
            ["Owner"] = "Ext.Desktop.Windows",
            ["ShouldTerminateOnLastHandleClosed"] = true,
            ["VirtualMachine"] = vm,
        };
        return doc.ToJsonString();
    }

    /// <summary>Maps an HCS or Win32 HRESULT to the stable <c>ext.system.surface.desktop/v1</c> error vocabulary.</summary>
    public static DesktopException MapHResult(int hr, string context, string? detail = null)
    {
        uint code = unchecked((uint)hr);
        string message = string.IsNullOrWhiteSpace(detail)
            ? $"{context} failed (0x{code:X8})"
            : $"{context}: {detail}";
        var error = code switch
        {
            0x80070005 => new DesktopException(DesktopErrorCode.Denied, message),         // E_ACCESSDENIED
            0x80070057 => new DesktopException(DesktopErrorCode.Invalid, message),        // E_INVALIDARG
            0x800705B4 => new DesktopException(DesktopErrorCode.Timeout, message),        // ERROR_TIMEOUT
            0x80370118 => new DesktopException(DesktopErrorCode.Timeout, message),        // HCS_E_OPERATION_TIMEOUT
            0x8037011B => new DesktopException(DesktopErrorCode.Denied, message),         // HCS_E_ACCESS_DENIED
            0x800704C7 => new DesktopException(DesktopErrorCode.Canceled, message),       // ERROR_CANCELLED
            0x8037010E => new DesktopException(DesktopErrorCode.Stale, message),          // HCS_E_SYSTEM_NOT_FOUND
            0x8007000E => new DesktopException(DesktopErrorCode.Limit, message),          // E_OUTOFMEMORY
            _ => new DesktopException(DesktopErrorCode.Unavailable, message),
        };
        error.HResult = hr;
        return error;
    }

    public IDesktopVmInstance CreateVm(DesktopVmSpec spec)
    {
        if (!OperatingSystem.IsWindows())
            throw new DesktopException(DesktopErrorCode.Unsupported, "Hyper-V HCS requires Windows");
        if (!File.Exists(imageConfig.BaseDiskPath))
            throw new DesktopException(DesktopErrorCode.Unavailable, "base VM disk image not found");

        string instanceDir = Path.Combine(cloneDirectory, $"ext-hcs-{spec.Handle}");
        Directory.CreateDirectory(instanceDir);
        string clonedDisk = Path.Combine(instanceDir, "disk.vhdx");
        try
        {
            File.Copy(imageConfig.BaseDiskPath, clonedDisk, overwrite: true);
        }
        catch (Exception ex)
        {
            TryDeleteDirectory(instanceDir);
            throw new DesktopException(DesktopErrorCode.Unavailable, $"failed to clone VM disk: {ex.Message}");
        }

        nint system = 0;
        HcsVmInstance? instance = null;
        try
        {
            // The VM's account gets access to its files, so it is given copies and the image's own stay as they are.
            var image = imageConfig with { KernelPath = CopyFor(imageConfig.KernelPath, instanceDir), InitrdPath = CopyFor(imageConfig.InitrdPath, instanceDir) };
            string configJson = BuildComputeSystemConfig(image, spec, clonedDisk);
            foreach (var file in new[] { clonedDisk, image.KernelPath, image.InitrdPath })
                if (file is not null) Check(HcsNative.HcsGrantVmAccess(spec.Handle, file), "HcsGrantVmAccess");
            long deadline = Environment.TickCount64 + spec.TimeoutMs;
            Run(op => HcsNative.HcsCreateComputeSystem(spec.Handle, configJson, op, 0, out system), Left(deadline), "HcsCreateComputeSystem");
            Run(op => HcsNative.HcsStartComputeSystem(system, op, null), Left(deadline), "HcsStartComputeSystem");
            instance = new HcsVmInstance(system, spec, instanceDir);
            instance.Open(imageConfig.ControlServiceId, deadline);
            return instance;
        }
        catch (Exception error)
        {
            if (instance is not null)
            {
                try { instance.Stop(); } catch (DesktopException) { }
            }
            else
            {
                // The system ends with its last handle.
                if (system != 0) HcsNative.HcsCloseComputeSystem(system);
                TryDeleteDirectory(instanceDir);
            }
            throw error switch
            {
                DesktopException => error,
                DllNotFoundException or EntryPointNotFoundException =>
                    new DesktopException(DesktopErrorCode.Unavailable, "this Windows has no Host Compute Service"),
                _ => new DesktopException(DesktopErrorCode.Unavailable, $"failed to start the desktop's VM: {error.Message}"),
            };
        }
    }

    internal static long Left(long deadline) => Math.Max(1, deadline - Environment.TickCount64);

    private static string? CopyFor(string? file, string directory)
    {
        if (string.IsNullOrWhiteSpace(file)) return null;
        string copy = Path.Combine(directory, Path.GetFileName(file));
        File.Copy(file, copy);
        return copy;
    }

    private static void Check(int hr, string context)
    {
        if (hr < 0) throw MapHResult(hr, context);
    }

    /// <summary>Starts an operation, waits for it and returns its result document.</summary>
    internal static string? Run(Func<nint, int> start, long timeoutMs, string context)
    {
        nint operation = HcsNative.HcsCreateOperation(0, 0);
        if (operation == 0)
            throw new DesktopException(DesktopErrorCode.Unavailable, "HcsCreateOperation failed");
        try
        {
            Check(start(operation), context);
            return WaitOperation(operation, timeoutMs, context);
        }
        finally
        {
            HcsNative.HcsCloseOperation(operation);
        }
    }

    private static string? WaitOperation(nint operation, long timeoutMs, string context)
    {
        uint waitMs = timeoutMs > int.MaxValue ? uint.MaxValue - 1 : (uint)Math.Max(1, timeoutMs);
        int hr = HcsNative.HcsWaitForOperationResult(operation, waitMs, out nint resultDoc);
        string? detail = null;
        if (resultDoc != 0)
        {
            detail = Marshal.PtrToStringUni(resultDoc);
            Marshal.FreeHGlobal(resultDoc) /* LocalFree */;
        }
        if (hr < 0)
            throw MapHResult(hr, context, detail);
        return detail;
    }

    internal static void TryDeleteDirectory(string path)
    {
        try
        {
            if (Directory.Exists(path)) Directory.Delete(path, recursive: true);
        }
        catch { }
    }
}

internal sealed class HcsVmInstance : IDesktopVmInstance
{
    private readonly object gate = new();
    private readonly string instanceDir;
    private readonly DesktopVmSpec spec;
    private nint system;
    private DesktopGuest? guest;

    public string Desktop { get; private set; } = "";
    public DesktopGuestOs GuestOs => spec.GuestOs;
    public string Boundary => "kernel";
    public IReadOnlyList<DesktopDisplayInfo> Displays { get; private set; } = [];
    public DesktopFeatures Features { get; private set; } = new();
    public DesktopState State => guest is { IsOpen: true } ? DesktopState.Running : DesktopState.Ended;

    public HcsVmInstance(nint system, DesktopVmSpec spec, string instanceDir)
    {
        this.system = system;
        this.spec = spec;
        this.instanceDir = instanceDir;
    }

    /// <summary>Connects to the guest in the VM once it has booted, and has it make the desktop.</summary>
    public void Open(Guid service, long deadline)
    {
        // The socket's address is the VM's runtime ID, which Hyper-V chooses.
        var properties = JsonNode.Parse(HcsVmBackend.Run(op => HcsNative.HcsGetComputeSystemProperties(system, op, null),
            HcsVmBackend.Left(deadline), "HcsGetComputeSystemProperties") ?? "{}");
        if (!Guid.TryParse(properties?["RuntimeId"]?.GetValue<string>(), out var vm))
            throw new DesktopException(DesktopErrorCode.Unavailable, "the desktop's VM has no runtime ID");
        while (guest is null)
        {
            var socket = new Socket((AddressFamily)34 /* AF_HYPERV */, SocketType.Stream, (ProtocolType)1 /* HV_PROTOCOL_RAW */);
            try
            {
                socket.Connect(new HvSocketEndPoint(vm, service));
            }
            catch (SocketException)
            {
                // Nothing listens until the guest has started.
                socket.Dispose();
                if (Environment.TickCount64 >= deadline)
                    throw new DesktopException(DesktopErrorCode.Timeout, "the desktop's VM did not boot in time");
                Thread.Sleep(50);
                continue;
            }
            guest = new DesktopGuest(socket, HcsVmBackend.Left(deadline));
        }
        var made = Call<DesktopCreateResponse>("create", new JsonObject
        {
            ["width"] = spec.Width,
            ["height"] = spec.Height,
            ["scale"] = spec.Scale,
            ["timeout_ms"] = Math.Max(1, HcsVmBackend.Left(deadline) - 500),
        }, HcsVmBackend.Left(deadline));
        Desktop = made.Desktop ?? "";
        Displays = made.Displays ?? [];
        Features = made.Features ?? new();
    }

    public DesktopState CurrentState(long withinMs)
    {
        try
        {
            return State == DesktopState.Running &&
                Call<DesktopDescribeResponse>("describe", new JsonObject { ["desktop"] = Desktop }, withinMs).State == "running"
                ? DesktopState.Running : DesktopState.Ended;
        }
        catch (DesktopException)
        {
            return DesktopState.Ended;
        }
    }

    public DesktopLaunchResponse Launch(IReadOnlyList<string> argv, IReadOnlyDictionary<string, string> environment, long timeoutMs, long withinMs) =>
        Call<DesktopLaunchResponse>("launch", new JsonObject
        {
            ["desktop"] = Desktop,
            ["argv"] = Strings(argv),
            ["environment"] = Strings(environment.Keys),
            // The variables' values are the host's, which the guest can't look up.
            ["values"] = new JsonObject(environment.Select(pair => new KeyValuePair<string, JsonNode?>(pair.Key, JsonValue.Create(pair.Value)))),
            ["timeout_ms"] = timeoutMs,
        }, withinMs);

    public IReadOnlyList<DesktopWindow> Windows(int limit, long withinMs) =>
        Call<DesktopWindowsResponse>("windows", new JsonObject { ["desktop"] = Desktop, ["limit"] = limit }, withinMs).Windows ?? [];

    public DesktopWaitResponse Wait(string after, IReadOnlyList<string> events, int limit, long timeoutMs, long withinMs) =>
        Call<DesktopWaitResponse>("wait", new JsonObject
        {
            ["desktop"] = Desktop,
            ["after"] = after,
            ["events"] = Strings(events),
            ["limit"] = limit,
            ["timeout_ms"] = timeoutMs,
        }, withinMs);

    public JsonObject Forward(string contract, string operation, JsonObject payload, long withinMs) =>
        (guest ?? throw new DesktopException(DesktopErrorCode.Unavailable, "the desktop's VM is gone")).Call(contract, operation, payload, withinMs);

    public void Stop()
    {
        lock (gate)
        {
            guest?.Dispose();
            if (system == 0) return;
            try
            {
                HcsVmBackend.Run(op => HcsNative.HcsTerminateComputeSystem(system, op, null), 15_000, "HcsTerminateComputeSystem");
            }
            catch (DesktopException error) when (error.HResult == unchecked((int)0x80370110))
            {
                // HCS_E_SYSTEM_ALREADY_STOPPED
            }
            HcsNative.HcsCloseComputeSystem(system);
            system = 0;
        }
        HcsVmBackend.TryDeleteDirectory(instanceDir);
    }

    public void Dispose() => Stop();

    private static JsonArray Strings(IEnumerable<string> values) => new(values.Select(value => (JsonNode?)JsonValue.Create(value)).ToArray());

    private T Call<T>(string operation, JsonObject payload, long withinMs)
    {
        try
        {
            return Forward(DesktopWire.ContractName, operation, payload, withinMs).Deserialize<T>(DesktopWire.JsonOptions)!;
        }
        catch (JsonException)
        {
            throw new DesktopException(DesktopErrorCode.Unavailable, "the desktop's VM broke the protocol");
        }
    }

    private sealed class HvSocketEndPoint(Guid vmId, Guid serviceId) : System.Net.EndPoint
    {
        public override AddressFamily AddressFamily => (AddressFamily)34;

        public override System.Net.SocketAddress Serialize()
        {
            // SOCKADDR_HV: USHORT Family (2), USHORT Reserved (2), GUID VmId (16), GUID ServiceId (16) = 36 bytes.
            var addr = new System.Net.SocketAddress(AddressFamily, 36);
            addr[0] = 34;
            addr[1] = 0;
            addr[2] = 0;
            addr[3] = 0;
            byte[] vmBytes = vmId.ToByteArray();
            byte[] svcBytes = serviceId.ToByteArray();
            for (int i = 0; i < 16; i++) addr[4 + i] = vmBytes[i];
            for (int i = 0; i < 16; i++) addr[20 + i] = svcBytes[i];
            return addr;
        }
    }
}

internal static class HcsNative
{
    [DllImport("computecore.dll", ExactSpelling = true)]
    internal static extern nint HcsCreateOperation(nint context, nint callback);

    [DllImport("computecore.dll", ExactSpelling = true)]
    internal static extern void HcsCloseOperation(nint operation);

    [DllImport("computecore.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
    internal static extern int HcsCreateComputeSystem(
        string id,
        string configuration,
        nint operation,
        nint securityDescriptor,
        out nint computeSystem);

    [DllImport("computecore.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
    internal static extern int HcsStartComputeSystem(nint computeSystem, nint operation, string? options);

    [DllImport("computecore.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
    internal static extern int HcsTerminateComputeSystem(nint computeSystem, nint operation, string? options);

    [DllImport("computecore.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
    internal static extern int HcsGetComputeSystemProperties(nint computeSystem, nint operation, string? propertyQuery);

    [DllImport("computecore.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
    internal static extern int HcsGrantVmAccess(string vmId, string filePath);

    [DllImport("computecore.dll", ExactSpelling = true)]
    internal static extern void HcsCloseComputeSystem(nint computeSystem);

    [DllImport("computecore.dll", ExactSpelling = true)]
    internal static extern int HcsWaitForOperationResult(nint operation, uint timeoutMs, out nint resultDocument);
}

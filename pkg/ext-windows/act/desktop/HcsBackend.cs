using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace Webong.Ext.Desktop.Windows;

/// <summary>Base image and compute settings for a Hyper-V HCS VM desktop.</summary>
public sealed record HcsImageConfig(
    DesktopGuestOs GuestOs,
    string BaseDiskPath,
    string? KernelPath = null,
    string? InitrdPath = null,
    string KernelCommandLine = "console=ttyS0 root=/dev/sda rw",
    int ProcessorCount = 2,
    int MemoryMb = 4096,
    Guid? ControlServiceId = null)
{
    /// <summary>Default Hyper-V socket service GUID for the in-VM desktop control agent.</summary>
    public static readonly Guid DefaultControlServiceId = new("d7c0e2a4-5b88-4f4f-9b0c-1e7e9d3b5001");

    public Guid EffectiveControlServiceId => ControlServiceId ?? DefaultControlServiceId;
}

/// <summary>
/// Ext's Windows VM desktop provider built directly on the Hyper-V Host Compute Service
/// (<c>vmcompute.dll</c>, HCS schema v2; <c>docs/adr-agent-desktop.md</c>, decision 10).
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
                ["KernelParams"] = image.KernelCommandLine,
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
            ["SchemaVersion"] = new JsonObject { ["Major"] = 2, ["Minor"] = 1 },
            ["Owner"] = "Ext.Desktop.Windows",
            ["ShouldTerminateOnLastHandleClose"] = true,
            ["VirtualMachine"] = vm,
        };
        return doc.ToJsonString();
    }

    /// <summary>Maps an HCS or Win32 HRESULT to the stable <c>ext.system.desktop/v1</c> error vocabulary.</summary>
    public static DesktopException MapHResult(int hr, string context, string? detail = null)
    {
        uint code = unchecked((uint)hr);
        string message = string.IsNullOrWhiteSpace(detail)
            ? $"{context} failed (0x{code:X8})"
            : $"{context}: {detail}";
        return code switch
        {
            0x80070005 => new DesktopException(DesktopErrorCode.Denied, message),         // E_ACCESSDENIED
            0x80070057 => new DesktopException(DesktopErrorCode.Invalid, message),        // E_INVALIDARG
            0x800705B4 => new DesktopException(DesktopErrorCode.Timeout, message),        // ERROR_TIMEOUT
            0x800704C7 => new DesktopException(DesktopErrorCode.Canceled, message),       // ERROR_CANCELLED
            0x8037010E => new DesktopException(DesktopErrorCode.Stale, message),          // HCS_E_SYSTEM_NOT_FOUND
            0x8007000E => new DesktopException(DesktopErrorCode.Limit, message),          // E_OUTOFMEMORY
            _ => new DesktopException(DesktopErrorCode.Unavailable, message),
        };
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

        string configJson;
        try
        {
            configJson = BuildComputeSystemConfig(imageConfig, spec, clonedDisk);
        }
        catch
        {
            TryDeleteDirectory(instanceDir);
            throw;
        }

        nint systemHandle = 0;
        try
        {
            systemHandle = CreateAndStartSystem(spec.Handle, configJson, spec.TimeoutMs);
        }
        catch
        {
            if (systemHandle != 0) HcsNative.HcsCloseComputeSystem(systemHandle);
            TryDeleteDirectory(instanceDir);
            throw;
        }

        return new HcsVmInstance(
            systemHandle,
            Guid.Parse(spec.Handle),
            imageConfig.EffectiveControlServiceId,
            spec,
            instanceDir);
    }

    private static nint CreateAndStartSystem(string id, string configJson, long timeoutMs)
    {
        nint op = HcsNative.HcsCreateOperation(0, 0);
        if (op == 0)
            throw new DesktopException(DesktopErrorCode.Unavailable, "HcsCreateOperation failed");
        nint system = 0;
        try
        {
            int hr = HcsNative.HcsCreateComputeSystem(id, configJson, op, 0, out system);
            if (hr < 0 && hr != HcsNative.HcsPending)
                throw MapHResult(hr, "HcsCreateComputeSystem");
            WaitOperation(op, timeoutMs, "HcsCreateComputeSystem");
        }
        finally
        {
            HcsNative.HcsCloseOperation(op);
        }

        nint startOp = HcsNative.HcsCreateOperation(0, 0);
        if (startOp == 0)
        {
            HcsNative.HcsCloseComputeSystem(system);
            throw new DesktopException(DesktopErrorCode.Unavailable, "HcsCreateOperation failed");
        }
        try
        {
            int hr = HcsNative.HcsStartComputeSystem(system, startOp, null);
            if (hr < 0 && hr != HcsNative.HcsPending)
                throw MapHResult(hr, "HcsStartComputeSystem");
            WaitOperation(startOp, timeoutMs, "HcsStartComputeSystem");
            return system;
        }
        catch
        {
            HcsNative.HcsCloseComputeSystem(system);
            throw;
        }
        finally
        {
            HcsNative.HcsCloseOperation(startOp);
        }
    }

    internal static void WaitOperation(nint operation, long timeoutMs, string context)
    {
        uint waitMs = timeoutMs > int.MaxValue ? uint.MaxValue - 1 : (uint)Math.Max(1, timeoutMs);
        int hr = HcsNative.HcsWaitForOperationResult(operation, waitMs, out nint resultDoc);
        string? detail = null;
        if (resultDoc != 0)
        {
            detail = Marshal.PtrToStringUni(resultDoc);
            Marshal.FreeCoTaskMem(resultDoc);
        }
        if (hr < 0)
            throw MapHResult(hr, context, detail);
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
    private nint systemHandle;
    private readonly Guid vmId;
    private readonly Guid serviceId;
    private readonly string instanceDir;
    private DesktopState state = DesktopState.Running;

    public DesktopGuestOs GuestOs { get; }
    public string Boundary => "kernel";
    public IReadOnlyList<DesktopDisplayInfo> Displays { get; }
    public DesktopFeatures Features { get; }

    public DesktopState State
    {
        get { lock (gate) return state; }
    }

    public HcsVmInstance(nint systemHandle, Guid vmId, Guid serviceId, DesktopVmSpec spec, string instanceDir)
    {
        this.systemHandle = systemHandle;
        this.vmId = vmId;
        this.serviceId = serviceId;
        this.instanceDir = instanceDir;
        GuestOs = spec.GuestOs;
        Displays =
        [
            new DesktopDisplayInfo
            {
                Id = "display:0",
                Bounds = new DesktopBounds(0, 0, spec.Width, spec.Height),
                Scale = spec.Scale,
                Primary = true,
            },
        ];
        // Inside an isolated VM the in-VM surface guest owns the whole session, so every
        // input kind (including pointer-move and keyboard) is supported.
        Features = new DesktopFeatures
        {
            Capture = "available",
            Pointer = "available",
            Keyboard = "available",
            Accessibility = "unsupported",
            InputKinds = ["pointer-move", "pointer-click", "pointer-drag", "pointer-scroll", "keyboard-text", "keyboard-key"],
        };
    }

    public DesktopLaunchResponse Launch(IReadOnlyList<string> argv, IReadOnlyDictionary<string, string> environment, long timeoutMs)
    {
        var req = new JsonObject
        {
            ["operation"] = "launch",
            ["argv"] = new JsonArray(argv.Select(a => JsonValue.Create(a)).ToArray()),
            ["environment"] = new JsonObject(environment.Select(kv => new KeyValuePair<string, JsonNode?>(kv.Key, JsonValue.Create(kv.Value)))),
            ["timeout_ms"] = timeoutMs,
        };
        return CallAgent<DesktopLaunchResponse>(req, timeoutMs);
    }

    public IReadOnlyList<DesktopWindow> Windows(int limit)
    {
        var req = new JsonObject { ["operation"] = "windows", ["limit"] = limit };
        var resp = CallAgent<DesktopWindowsResponse>(req, DesktopWire.MaxTimeoutMs);
        return resp.Windows ?? [];
    }

    public DesktopWaitResponse Wait(string after, IReadOnlyList<string> events, int limit, long timeoutMs)
    {
        var req = new JsonObject
        {
            ["operation"] = "wait",
            ["after"] = after,
            ["events"] = new JsonArray(events.Select(e => JsonValue.Create(e)).ToArray()),
            ["limit"] = limit,
            ["timeout_ms"] = timeoutMs,
        };
        return CallAgent<DesktopWaitResponse>(req, timeoutMs);
    }

    public void Stop()
    {
        nint handle;
        lock (gate)
        {
            handle = systemHandle;
            systemHandle = 0;
            state = DesktopState.Ended;
        }
        try
        {
            if (handle != 0)
            {
                TerminateSystem(handle);
                HcsNative.HcsCloseComputeSystem(handle);
            }
        }
        finally
        {
            HcsVmBackend.TryDeleteDirectory(instanceDir);
        }
    }

    public void Dispose() => Stop();

    private static void TerminateSystem(nint handle)
    {
        nint op = HcsNative.HcsCreateOperation(0, 0);
        if (op == 0) return;
        try
        {
            int hr = HcsNative.HcsTerminateComputeSystem(handle, op, null);
            if (hr >= 0 || hr == HcsNative.HcsPending)
                HcsVmBackend.WaitOperation(op, 15_000, "HcsTerminateComputeSystem");
        }
        catch { }
        finally
        {
            HcsNative.HcsCloseOperation(op);
        }
    }

    private T CallAgent<T>(JsonObject request, long timeoutMs)
    {
        if (State != DesktopState.Running)
            throw new DesktopException(DesktopErrorCode.Unavailable, "desktop VM is not running");

        int timeout = (int)Math.Clamp(timeoutMs, 1, int.MaxValue);
        using var socket = new Socket((AddressFamily)34 /* AF_HYPERV */, SocketType.Stream, (ProtocolType)1 /* HV_PROTOCOL_RAW */);
        socket.SendTimeout = timeout;
        socket.ReceiveTimeout = timeout;
        try
        {
            socket.Connect(new HvSocketEndPoint(vmId, serviceId));
        }
        catch (SocketException ex)
        {
            throw new DesktopException(DesktopErrorCode.Unavailable, $"failed connecting to VM control socket: {ex.Message}");
        }

        byte[] frame = Encoding.UTF8.GetBytes(request.ToJsonString() + "\n");
        socket.Send(frame);

        using var stream = new NetworkStream(socket, ownsSocket: false);
        using var reader = new StreamReader(stream, Encoding.UTF8, detectEncodingFromByteOrderMarks: false, bufferSize: 4096, leaveOpen: true);
        string? line = reader.ReadLine();
        if (string.IsNullOrEmpty(line))
            throw new DesktopException(DesktopErrorCode.Unavailable, "VM control agent closed connection without response");

        var envelope = JsonNode.Parse(line)?.AsObject()
            ?? throw new DesktopException(DesktopErrorCode.Unavailable, "invalid VM control response");
        if (envelope["ok"]?.GetValue<bool>() == true && envelope["payload"] is { } payload)
        {
            return payload.Deserialize<T>(DesktopWire.JsonOptions)
                ?? throw new DesktopException(DesktopErrorCode.Unavailable, "empty VM control payload");
        }
        string code = envelope["code"]?.GetValue<string>() ?? "unavailable";
        string message = envelope["message"]?.GetValue<string>() ?? "VM control call failed";
        throw code switch
        {
            "invalid" => new DesktopException(DesktopErrorCode.Invalid, message),
            "stale" => new DesktopException(DesktopErrorCode.Stale, message),
            "limit" => new DesktopException(DesktopErrorCode.Limit, message),
            "denied" => new DesktopException(DesktopErrorCode.Denied, message),
            "unsupported" => new DesktopException(DesktopErrorCode.Unsupported, message),
            "timeout" => new DesktopException(DesktopErrorCode.Timeout, message),
            "canceled" => new DesktopException(DesktopErrorCode.Canceled, message),
            _ => new DesktopException(DesktopErrorCode.Unavailable, message),
        };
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
    // E_PENDING (0x8000000A) / HCS_S_PENDING indicates async operation in progress.
    internal const int HcsPending = unchecked((int)0x8000000A);

    [DllImport("vmcompute.dll", ExactSpelling = true)]
    internal static extern nint HcsCreateOperation(nint context, nint callback);

    [DllImport("vmcompute.dll", ExactSpelling = true)]
    internal static extern void HcsCloseOperation(nint operation);

    [DllImport("vmcompute.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
    internal static extern int HcsCreateComputeSystem(
        string id,
        string configuration,
        nint operation,
        nint securityDescriptor,
        out nint computeSystem);

    [DllImport("vmcompute.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
    internal static extern int HcsStartComputeSystem(nint computeSystem, nint operation, string? options);

    [DllImport("vmcompute.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
    internal static extern int HcsTerminateComputeSystem(nint computeSystem, nint operation, string? options);

    [DllImport("vmcompute.dll", ExactSpelling = true)]
    internal static extern void HcsCloseComputeSystem(nint computeSystem);

    [DllImport("vmcompute.dll", ExactSpelling = true)]
    internal static extern int HcsWaitForOperationResult(nint operation, uint timeoutMs, out nint resultDocument);
}

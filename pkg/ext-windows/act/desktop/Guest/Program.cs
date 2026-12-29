using System.Reflection;
using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Nodes;
using EXT.IO.Guest;
using Webong.Ext.Desktop.Windows;

if (args is not ([] or ["run"]) || !OperatingSystem.IsWindows() ||
    Environment.ProcessPath is not { } binary)
    return 2;

string revision;
using (var executable = File.OpenRead(binary))
    revision = Convert.ToHexString(SHA256.HashData(executable)).ToLowerInvariant();

using var template = Assembly.GetExecutingAssembly().GetManifestResourceStream("ext.json")
    ?? throw new InvalidOperationException("The package descriptor is missing.");
var manifest = JsonNode.Parse(template)!.AsObject();
var identity = manifest["identity"]!.AsObject();
identity["revision"] = revision;
var descriptor = new JsonObject
{
    ["apiVersion"] = "ext.io.pc/v1",
    ["identity"] = identity.DeepClone(),
    ["contracts"] = manifest["contracts"]!.DeepClone(),
};

HcsImageConfig imageConfig;
try
{
    imageConfig = LoadImageConfig();
}
catch (DesktopException ex)
{
    Console.Error.WriteLine($"desktop guest: {ex.Message}");
    return 1;
}

using var manager = new DesktopManager(new HcsVmBackend(imageConfig));
new Guest(descriptor, (contract, operation, payload) => Handle(manager, contract, operation, payload),
    maxCall: TimeSpan.FromMilliseconds(DesktopWire.MaxCreateTimeoutMs), redactErrors: true).ServeStdio();
return 0;

static HcsImageConfig LoadImageConfig()
{
    if (Environment.GetEnvironmentVariable("EXT_DESKTOP_WINDOWS_DISK") is { Length: > 0 } winDisk)
        return new HcsImageConfig(DesktopGuestOs.Windows, winDisk);
    if (Environment.GetEnvironmentVariable("EXT_DESKTOP_LINUX_KERNEL") is { Length: > 0 } kernel &&
        Environment.GetEnvironmentVariable("EXT_DESKTOP_LINUX_DISK") is { Length: > 0 } linuxDisk)
    {
        var initrd = Environment.GetEnvironmentVariable("EXT_DESKTOP_LINUX_INITRD");
        var cmdline = Environment.GetEnvironmentVariable("EXT_DESKTOP_LINUX_CMDLINE");
        return new HcsImageConfig(
            DesktopGuestOs.Linux,
            linuxDisk,
            KernelPath: kernel,
            InitrdPath: string.IsNullOrEmpty(initrd) ? null : initrd,
            KernelCommandLine: string.IsNullOrEmpty(cmdline) ? "console=ttyS0 root=/dev/sda rw" : cmdline);
    }
    throw new DesktopException(DesktopErrorCode.Unavailable,
        "set EXT_DESKTOP_WINDOWS_DISK or EXT_DESKTOP_LINUX_KERNEL and EXT_DESKTOP_LINUX_DISK");
}

static JsonNode? Handle(DesktopManager manager, string contract, string operation, JsonNode? payload)
{
    if (contract != DesktopWire.ContractName)
        throw new RemoteError("unsupported", "unknown desktop contract");
    try
    {
        var json = payload?.ToJsonString() ?? "{}";
        object result = operation switch
        {
            "create" => manager.Create(Decode<DesktopCreateRequest>(json)),
            "describe" => manager.Describe(Decode<DesktopHandleRequest>(json)),
            "launch" => manager.Launch(Decode<DesktopLaunchRequest>(json)),
            "windows" => manager.Windows(Decode<DesktopWindowsRequest>(json)),
            "wait" => manager.Wait(Decode<DesktopWaitRequest>(json)),
            "destroy" => manager.Destroy(Decode<DesktopHandleRequest>(json)),
            _ => throw new RemoteError("unsupported", "unknown desktop operation"),
        };
        return JsonSerializer.SerializeToNode(result, result.GetType(), DesktopWire.JsonOptions);
    }
    catch (RemoteError) { throw; }
    catch (DesktopException ex) { throw new RemoteError(ex.Code, ex.Message); }
    catch (JsonException) { throw new RemoteError("invalid", "invalid desktop request"); }
}

static T Decode<T>(string json) =>
    JsonSerializer.Deserialize<T>(json, DesktopWire.JsonOptions)
    ?? throw new DesktopException(DesktopErrorCode.Invalid, "request payload is required");

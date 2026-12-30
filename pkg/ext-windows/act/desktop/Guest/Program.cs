using System.Reflection;
using System.Security.Cryptography;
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

using var desktops = new Desktops(new HcsVmBackend(imageConfig));
new Guest(descriptor, (contract, operation, payload) => Handle(desktops, contract, operation, payload),
    maxCall: TimeSpan.FromMilliseconds(Desktops.MaxCreateTimeoutMs), redactErrors: true).ServeStdio();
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
            KernelCommandLine: string.IsNullOrEmpty(cmdline) ? HcsImageConfig.LinuxCommandLine : cmdline);
    }
    throw new DesktopException(DesktopErrorCode.Unavailable,
        "set EXT_DESKTOP_WINDOWS_DISK or EXT_DESKTOP_LINUX_KERNEL and EXT_DESKTOP_LINUX_DISK");
}

static JsonNode? Handle(Desktops desktops, string contract, string operation, JsonNode? payload)
{
    // The answer needs some of the time too: a call that is late ends this guest and every desktop.
    long time = Math.Max(1, (long)(Guest.CurrentCall?.Remaining.TotalMilliseconds ?? 30_000) - 500);
    try
    {
        return JsonNode.Parse(desktops.Call(contract, operation, payload?.ToJsonString() ?? "{}", time));
    }
    catch (DesktopException ex) { throw new RemoteError(ex.Code, ex.Message); }
}

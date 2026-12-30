using System.Security.Cryptography;
using System.Text.Json.Nodes;
using EXT.IO.Guest;
using Ext.System.Windows;

if (args.Length != 1 || args[0] != "run" || !OperatingSystem.IsWindows() ||
    Environment.ProcessPath is not { } executablePath)
    return 2;

using var executable = File.OpenRead(executablePath);
var revision = Convert.ToHexString(SHA256.HashData(executable)).ToLowerInvariant();
using var sessions = new AudioSessions(new WasapiAudioBackend());
new Guest(AudioSessions.Descriptor(revision),
    (contract, operation, payload) => sessions.Handle(new ContractRef(contract, "v1"), operation, payload, Authorize),
    redactErrors: true).ServeStdio();
return 0;

static bool Authorize(string endpointId, AudioEndpointDirection direction)
{
    if (Guest.CurrentCall?.Reverse is not { } host) return false;
    try
    {
        var response = host.Call("ext.system.audio.grant", "v1", "authorize",
            new JsonObject { ["endpoint_id"] = endpointId, ["direction"] = AudioSessions.DirectionName(direction) },
            timeout: TimeSpan.FromMilliseconds(500));
        return response is JsonObject { Count: 1 } obj &&
            obj["allowed"] is JsonValue value && value.TryGetValue<bool>(out var allowed) && allowed;
    }
    catch (Exception ex) when (ex is RemoteError or FrameError)
    {
        return false;
    }
}

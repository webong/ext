using System.Text.Json.Nodes;
using EXT.IO.Guest;
using Webong.Ext.System.Windows;

internal sealed record AudioRoute(string Id, string Name, AudioEndpointDirection Direction,
                                  string NativeId = "", bool Loopback = false);

internal interface IAudioSessionStream : IDisposable
{
    byte[]? Read();
    void Write(byte[] packet);
}

internal interface IAudioSessionBackend
{
    IReadOnlyList<AudioRoute> List();
    IAudioSessionStream Open(AudioRoute route, int maxPacketBytes, int durationMs, Action ended);
}

internal sealed class AudioSessions(IAudioSessionBackend backend) : IDisposable
{
    private const int IdleMs = 2_000;
    private const int MaxDurationMs = 300_000;
    private const int MaxEndpoints = 64;
    private readonly object gate = new();
    private readonly Dictionary<string, Session> streams = [];
    private readonly HashSet<AudioEndpointDirection> directions = [];
    private bool disposed;

    private sealed class Session(AudioRoute route, IAudioSessionStream stream, int packetBytes, long deadline)
    {
        internal AudioRoute Route { get; } = route;
        internal IAudioSessionStream Stream { get; } = stream;
        internal int PacketBytes { get; } = packetBytes;
        internal long Deadline { get; } = deadline;
        internal long IdleDeadline { get; set; } = Environment.TickCount64 + IdleMs;
        internal Timer? Timer { get; set; }
        internal long Remaining => Math.Min(Deadline, IdleDeadline) - Environment.TickCount64;
    }

    internal static JsonObject Descriptor(string revision)
    {
        using var resource = typeof(AudioSessions).Assembly.GetManifestResourceStream("system.audio.windows.ext.json")
            ?? throw new InvalidOperationException("audio guest manifest is unavailable");
        var manifest = JsonNode.Parse(resource)!.AsObject();
        manifest["identity"]!["revision"] = revision;
        return new JsonObject {
            ["apiVersion"] = Wire.ApiVersion,
            ["identity"] = manifest["identity"]!.DeepClone(),
            ["contracts"] = manifest["contracts"]!.DeepClone(),
            ["reverse"] = manifest["reverse"]!.DeepClone(),
        };
    }

    internal static string DirectionName(AudioEndpointDirection direction) =>
        direction == AudioEndpointDirection.Capture ? "capture" : "playback";

    internal JsonNode Handle(ContractRef contract, string operation, JsonNode? payload,
                              Func<string, AudioEndpointDirection, bool> grant)
    {
        if (contract.Name != "ext.system.audio" || contract.Version != "v1")
            throw Error("unsupported", "unknown audio capability");
        if (payload?.ToJsonString().Length > 6_144)
            throw Error("too_large", "audio request exceeds bounds");
        var args = payload as JsonObject ?? throw Error("invalid", "audio request must be an object");
        try
        {
            return operation switch
            {
                "list" => List(),
                "open_capture" => Open(args, AudioEndpointDirection.Capture, grant),
                "open_playback" => Open(args, AudioEndpointDirection.Playback, grant),
                "read" => Transfer(args, AudioEndpointDirection.Capture, grant),
                "write" => Transfer(args, AudioEndpointDirection.Playback, grant),
                "stop" => StopRequest(args),
                _ => throw Error("unsupported", "unknown audio operation"),
            };
        }
        catch (AudioException error)
        {
            throw Error(error.Code, "native audio operation failed");
        }
        catch (AudioArgumentException error)
        {
            throw Error(error.Code, "invalid native audio argument");
        }
    }

    private IEnumerable<AudioRoute> Routes() => backend.List().Take(MaxEndpoints);

    private JsonObject List()
    {
        var endpoints = new JsonArray();
        foreach (var route in Routes())
        {
            endpoints.Add(new JsonObject {
                ["id"] = route.Id, ["name"] = route.Name, ["direction"] = DirectionName(route.Direction),
            });
        }
        return new JsonObject { ["endpoints"] = endpoints };
    }

    private JsonObject Open(JsonObject args, AudioEndpointDirection direction,
                            Func<string, AudioEndpointDirection, bool> grant)
    {
        var endpoint = String(args, "endpoint_id", 256);
        var packet = Integer(args, "max_packet_bytes");
        var duration = Integer(args, "max_duration_ms");
        if (packet < 4 || packet > SystemAudioPlayback.MaxPacketBytes || packet % 4 != 0 ||
            duration < 1 || duration > MaxDurationMs)
            throw Error("invalid", "invalid audio session limits");
        var route = Routes().FirstOrDefault(row => row.Id == endpoint && row.Direction == direction);
        if (route is null || !grant(endpoint, direction))
            throw Error("denied", "audio endpoint not approved");
        CheckDeadline();
        var sessionID = Guid.NewGuid().ToString();
        var ended = 0;
        lock (gate)
        {
            ObjectDisposedException.ThrowIf(disposed, this);
            if (!directions.Add(direction))
                throw Error("busy", "audio direction is already open");
            IAudioSessionStream? stream = null;
            try
            {
                stream = backend.Open(route, packet, duration, () =>
                {
                    Interlocked.Exchange(ref ended, 1);
                    // WASAPI can raise Stopped on its capture thread; dispose off that thread.
                    ThreadPool.QueueUserWorkItem(_ => Stop(sessionID, required: false));
                });
                CheckDeadline();
                if (Volatile.Read(ref ended) != 0)
                    throw Error("unavailable", "audio endpoint ended while opening");
                var state = new Session(route, stream, packet, Environment.TickCount64 + duration);
                streams.Add(sessionID, state);
                state.Timer = new Timer(_ => Expire(sessionID), null, Math.Min(duration, IdleMs), Timeout.Infinite);
            }
            catch
            {
                streams.Remove(sessionID);
                directions.Remove(direction);
                stream?.Dispose();
                throw;
            }
        }
        return new JsonObject {
            ["session_id"] = sessionID, ["max_packet_bytes"] = packet, ["max_duration_ms"] = duration,
            ["idle_timeout_ms"] = IdleMs,
            ["format"] = new JsonObject {
                ["encoding"] = "pcm_s16le", ["sample_rate"] = 48_000, ["channels"] = 2,
            },
        };
    }

    private JsonObject Transfer(JsonObject args, AudioEndpointDirection direction,
                                Func<string, AudioEndpointDirection, bool> grant)
    {
        var id = String(args, "session_id", 64);
        AudioRoute route;
        lock (gate) route = Require(id, direction).Route;
        if (!grant(route.Id, direction))
        {
            Stop(id, required: false);
            throw Error("denied", "host revoked audio endpoint");
        }
        CheckDeadline();
        lock (gate)
        {
            var state = Require(id, direction);
            JsonObject result = new();
            if (direction == AudioEndpointDirection.Capture)
            {
                var packet = state.Stream.Read();
                if (packet is not null) SystemAudioPlayback.CheckPacket(packet.Length, state.PacketBytes, "packet");
                result["pcm_base64"] = packet is null ? null : Convert.ToBase64String(packet);
            }
            else
            {
                if (args["pcm_base64"] is not JsonValue value || !value.TryGetValue<string>(out var encoded))
                    throw Error("invalid", "invalid PCM base64");
                if (encoded.Length > (state.PacketBytes + 2) / 3 * 4)
                    throw Error("too_large", "PCM exceeds packet limit");
                var packet = new byte[state.PacketBytes + 2];
                if (!Convert.TryFromBase64String(encoded, packet, out var length) ||
                    encoded != Convert.ToBase64String(packet, 0, length))
                    throw Error("invalid", "invalid PCM base64");
                SystemAudioPlayback.CheckPacket(length, state.PacketBytes, "packet");
                state.Stream.Write(packet.AsSpan(0, length).ToArray());
            }
            state.IdleDeadline = Environment.TickCount64 + IdleMs;
            return result;
        }
    }

    private Session Require(string id, AudioEndpointDirection direction)
    {
        if (!streams.TryGetValue(id, out var state) || state.Remaining <= 0)
            throw Error("not_found", "audio session is unavailable");
        if (state.Route.Direction != direction)
            throw Error("denied", "audio direction not approved");
        return state;
    }

    private JsonObject StopRequest(JsonObject args)
    {
        Stop(String(args, "session_id", 64), required: true);
        return new JsonObject();
    }

    private void Expire(string id)
    {
        Session? state;
        lock (gate)
        {
            if (!streams.TryGetValue(id, out state)) return;
            if (state.Remaining is > 0 and var remaining)
            {
                state.Timer!.Change(remaining, Timeout.Infinite);
                return;
            }
            streams.Remove(id);
        }
        Release(state);
    }

    private void Stop(string id, bool required)
    {
        Session? state;
        lock (gate)
        {
            if (!streams.Remove(id, out state))
            {
                if (required) throw Error("not_found", "audio session is unavailable");
                return;
            }
        }
        var expired = state.Remaining <= 0;
        Release(state);
        if (required && expired) throw Error("not_found", "audio session expired");
    }

    private void Release(Session state)
    {
        state.Timer?.Dispose();
        try { state.Stream.Dispose(); }
        catch (Exception error) when (error is AudioException or InvalidOperationException or System.Runtime.InteropServices.COMException)
        {
            // The handle is already revoked. Native Dispose releases device ownership.
        }
        finally
        {
            lock (gate) directions.Remove(state.Route.Direction);
        }
    }

    public void Dispose()
    {
        Session[] active;
        lock (gate)
        {
            if (disposed) return;
            disposed = true;
            active = streams.Values.ToArray();
            streams.Clear();
        }
        foreach (var state in active) Release(state);
    }

    private static string String(JsonObject args, string key, int limit)
    {
        if (args[key] is JsonValue value && value.TryGetValue<string>(out var text) &&
            Wire.Utf8Length(text) is > 0 and var size && size <= limit &&
            text.Trim() == text && !text.Any(char.IsControl))
            return text;
        throw Error("invalid", $"invalid {key}");
    }

    private static int Integer(JsonObject args, string key) =>
        args[key] is JsonValue value && value.TryGetValue<int>(out var number)
            ? number : throw Error("invalid", $"invalid {key}");

    private static void CheckDeadline()
    {
        if (Guest.CurrentCall?.Remaining <= TimeSpan.Zero)
            throw Error("timeout", "audio call timed out");
    }

    private static RemoteError Error(string code, string message) => new(code, message);
}

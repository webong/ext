using System.Security.Cryptography;
using System.Text.Json;
using System.Text.Json.Nodes;
using EXT.IO.Guest;
using Webong.Ext.System.Windows;

if (args.Length != 1 || args[0] != "run" || !OperatingSystem.IsWindows() || Environment.ProcessPath is not { } binary) return 2;
string revision;
using (var file = File.OpenRead(binary)) revision = Convert.ToHexString(SHA256.HashData(file)).ToLowerInvariant();
var names = new[] { "displays", "session.open", "session.describe", "session.close", "session.move", "session.down", "session.up", "session.drag", "session.scroll" };
var descriptor = new JsonObject {
    ["apiVersion"] = "ext.io.pc/v1", ["identity"] = new JsonObject { ["id"] = "system.pointer.windows", ["revision"] = revision, ["version"] = "1.0.0" },
    ["contracts"] = new JsonArray { new JsonObject { ["name"] = "system.pointer", ["version"] = "v1",
        ["operations"] = new JsonArray(names.Select(name => (JsonNode)new JsonObject { ["name"] = name }).ToArray()) } }
};
var provider = new Provider(Environment.GetEnvironmentVariable("EXT_POINTER_DISPLAY_ID") ?? "");
int exitCode = 0;
try { new Guest(descriptor, provider.Handle, maxCall: TimeSpan.FromSeconds(5), redactErrors: true).ServeStdio(); }
catch { Console.Error.WriteLine("pointer guest failed"); exitCode = 1; }
finally { try { provider.Dispose(); } catch { Console.Error.WriteLine("pointer cleanup failed"); exitCode = 1; } }
return exitCode;

sealed class Provider(string allowedDisplay) : IDisposable
{
    static readonly JsonSerializerOptions Wire = new() { PropertyNamingPolicy = JsonNamingPolicy.CamelCase };
    static readonly HashSet<string> Supported = ["move", "down", "up", "drag", "scroll"];
    readonly DisplayPointer pointer = new();
    DisplayPointerSession? session;
    string? handle;
    HashSet<string> operations = [];
    long expiry;

    public JsonNode? Handle(string contract, string operation, JsonNode? payload)
    {
        if (contract != "system.pointer") throw Error("unsupported");
        try
        {
            var input = payload as JsonObject ?? throw Error("invalid");
            if (System.Text.Encoding.UTF8.GetByteCount(input.ToJsonString()) > 16384) throw Error("invalid");
            if (operation == "displays")
            {
                Fields(input);
                return new JsonObject { ["displays"] = JsonSerializer.SerializeToNode(pointer.Displays(), Wire),
                    ["operations"] = JsonSerializer.SerializeToNode(Supported.Order().ToArray()),
                    ["buttons"] = new JsonArray("left", "right", "middle"), ["scrollUnit"] = "wheel-ticks",
                    ["maxLeaseMilliseconds"] = 60000, ["maxScrollDelta"] = 1000000 };
            }
            if (operation == "session.open")
            {
                Fields(input, "display", "operations", "leaseMilliseconds");
                var raw = input["display"] as JsonObject ?? throw Error("invalid");
                Fields(raw, "id", "x", "y", "width", "height", "coordinateSpace");
                var display = raw.Deserialize<PointerDisplay>(Wire) ?? throw Error("invalid");
                var requested = (input["operations"] as JsonArray)?.Select(value => value!.GetValue<string>()).ToArray() ?? throw Error("invalid");
                var lease = input["leaseMilliseconds"]!.GetValue<int>();
                if (lease is < 1 or > 60000 || requested.Length == 0 || requested.Distinct().Count() != requested.Length || requested.Any(value => !Supported.Contains(value))) throw Error("invalid");
                // This is immutable owner launch configuration, never an invocation grant.
                if (string.IsNullOrEmpty(allowedDisplay) || display.Id != allowedDisplay) throw Error("denied");
                if (session is { IsClosed: false }) throw Error("busy");
                session?.Dispose();
                session = pointer.OpenSession(display, TimeSpan.FromMilliseconds(lease));
                handle = Guid.NewGuid().ToString(); operations = requested.ToHashSet();
                expiry = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() + lease;
                return Describe();
            }
            if (input["handle"]?.GetValue<string>() != handle || handle is null || session is null) throw Error("stale");
            if (operation == "session.describe") { Fields(input, "handle"); return Describe(); }
            if (operation == "session.close") { Fields(input, "handle"); session.Dispose(); return Describe(); }
            if (session.IsClosed) throw Error("closed");
            var kind = operation.StartsWith("session.", StringComparison.Ordinal) ? operation[8..] : "";
            if (!operations.Contains(kind)) throw Error("denied");
            switch (kind)
            {
                case "move": Fields(input, "handle", "point"); session.Move(Point(input["point"])); break;
                case "down": Fields(input, "handle", "point", "button"); session.Down(Point(input["point"]), Button(input)); break;
                case "up": Fields(input, "handle", "point", "button"); session.Up(Point(input["point"]), Button(input)); break;
                case "drag": Fields(input, "handle", "point", "end", "button"); session.Drag(Point(input["point"]), Point(input["end"]), Button(input)); break;
                case "scroll": Fields(input, "handle", "point", "deltaX", "deltaY"); session.Scroll(Point(input["point"]), input["deltaX"]!.GetValue<int>(), input["deltaY"]!.GetValue<int>()); break;
                default: throw Error("unsupported");
            }
            return new JsonObject();
        }
        catch (SurfaceException error) { throw Error(error.Code switch { SurfaceError.Permission => "denied", SurfaceError.Stale => "stale", SurfaceError.InputBusy => "busy", _ => "io" }); }
        catch (ObjectDisposedException) { throw Error("closed"); }
        catch (Exception error) when (error is ArgumentException or JsonException or InvalidOperationException or OverflowException or NullReferenceException) { throw Error("invalid"); }
    }
    JsonObject Describe()
    {
        var value = new JsonObject { ["handle"] = handle, ["display"] = JsonSerializer.SerializeToNode(session!.Display, Wire),
            ["operations"] = JsonSerializer.SerializeToNode(operations.Order().ToArray()), ["expiresAtMilliseconds"] = expiry, ["closed"] = session.IsClosed };
        if (session.CleanupError is { } error) value["cleanupError"] = error is SurfaceException { Code: SurfaceError.Permission } ? "denied" : "io";
        return value;
    }
    static void Fields(JsonObject input, params string[] names) { if (!input.Select(pair => pair.Key).ToHashSet().SetEquals(names)) throw Error("invalid"); }
    static SurfacePoint Point(JsonNode? node)
    {
        var point = node as JsonObject ?? throw Error("invalid"); Fields(point, "x", "y");
        return new(point["x"]!.GetValue<int>(), point["y"]!.GetValue<int>());
    }
    static PointerButton Button(JsonObject input) => input["button"]?.GetValue<string>() switch { "left" => PointerButton.Left, "right" => PointerButton.Right, "middle" => PointerButton.Middle, _ => throw Error("invalid") };
    static RemoteError Error(string code) => new(code, "display pointer operation " + code);
    public void Dispose() { session?.Dispose(); session = null; handle = null; }
}

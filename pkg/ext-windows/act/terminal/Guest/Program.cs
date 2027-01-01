// Serves ext.system.terminal/v1 (tests/fixtures/system/terminal/v1): every stream of ext.stream/v2 is a
// program in a pseudo console.
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using EXT.IO.Guest;
using EXT.IO.Libraries;
using Ext.Terminal.Windows;

if (args is not ([] or ["run"]) || !OperatingSystem.IsWindowsVersionAtLeast(10, 0, 17763) || Environment.ProcessPath is not { } binary)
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
    ["reverse"] = manifest["reverse"]!.DeepClone(),
};

// Every program ends with the guest.
using var streams = new EventStreams(Sessions.Open, new EventStreamOptions { Capacity = 64 });
new Guest(descriptor, (contract, operation, payload) =>
{
    if (contract == "ext.stream") return streams.Handle(operation, payload);
    if (payload is not JsonObject { Count: 0 }) throw new RemoteError("invalid", "describe takes nothing");
    return new JsonObject { ["driver"] = "conpty", ["confines"] = Terminal.CanConfine() };
}, redactErrors: true).ServeStdio();
return 0;

internal static class Sessions
{
    private const int Chunk = 65536;
    private static readonly TimeSpan Grace = TimeSpan.FromSeconds(2); // between a hangup and the end of what ignores it

    private static RemoteError Invalid(string message = "the parameters are not valid") => new("invalid", message);

    /// <summary>The object, which has no field but those named.</summary>
    private static JsonObject Only(JsonNode? value, params string[] names) =>
        value is JsonObject found && found.All(field => names.Contains(field.Key)) ? found : throw Invalid();

    private static string Text(JsonNode? value, int least, int most) =>
        value is JsonValue v && v.TryGetValue(out string? text) && !text.Contains('\0') &&
        Encoding.UTF8.GetByteCount(text) is var size && size >= least && size <= most ? text : throw Invalid();

    private static TerminalSize Size(JsonNode? value)
    {
        var size = Only(value, "columns", "rows");
        return new TerminalSize(Side(size["columns"]), Side(size["rows"]));

        static short Side(JsonNode? value) =>
            value is JsonValue v && v.TryGetValue(out short side) && side is >= 1 and <= 1000 ? side : throw Invalid();
    }

    /// <summary>Starts the program a stream's parameters name, and returns what the stream does.</summary>
    public static Action<EventStream> Open(JsonNode? parameters)
    {
        var p = Only(parameters, "argv", "environment", "directory", "size", "sandbox");
        if (p["argv"] is not JsonArray { Count: >= 1 and <= 257 } argv) throw Invalid();
        var words = argv.Select(word => Text(word, 0, 4096)).ToArray();
        if (!Path.IsPathFullyQualified(words[0])) throw Invalid("the program is named by its absolute path");
        var environment = new List<string>();
        if (p.TryGetPropertyValue("environment", out var given))
        {
            if (given is not JsonArray { Count: <= 255 } entries) throw Invalid();
            environment.AddRange(entries.Select(entry => Text(entry, 2, 8192)));
            if (environment.Any(entry => entry.IndexOf('=') < 1)) throw Invalid();
        }
        // Without it a program cannot load what it is made of.
        if (!environment.Any(entry => entry.StartsWith("SystemRoot=", StringComparison.OrdinalIgnoreCase)))
            environment.Add("SystemRoot=" + Environment.GetFolderPath(Environment.SpecialFolder.Windows));
        JsonObject? sandbox = null;
        if (p.TryGetPropertyValue("sandbox", out var box))
        {
            sandbox = Only(box, "grant", "accept", "driver", "secrets");
            if (sandbox["grant"] is not JsonObject) throw Invalid();
        }
        var launch = new TerminalLaunch(words[0])
        {
            Arguments = words[1..],
            Environment = environment,
            Directory = p.TryGetPropertyValue("directory", out var directory) ? Text(directory, 1, 4096) : null,
            Sandbox = sandbox,
        };
        var size = Size(p["size"]);
        if (!File.Exists(words[0])) throw new RemoteError("not_found", "there is no such program");
        Terminal terminal;
        try
        {
            terminal = new Terminal(launch, size);
        }
        catch (LibraryException refused)
        {
            throw refused.Status switch
            {
                "invalid" => Invalid("the program cannot be started so"),
                "denied" => new RemoteError("denied", "the grant does not let the program run"),
                "unsupported" => new RemoteError("unsupported", "this machine does not enforce what the grant asks"),
                _ => new RemoteError("io", "the program did not start"),
            };
        }
        catch (Exception error) when (error is not RemoteError)
        {
            throw new RemoteError("io", "the program did not start");
        }
        return stream =>
        {
            using (terminal) Serve(terminal, stream);
        };
    }

    /// <summary>One session: a thread reads the console, another what the host sends, and this one waits for the end.</summary>
    private static void Serve(Terminal terminal, EventStream stream)
    {
        using var badInput = new ManualResetEvent(false);
        using var unread = new ManualResetEvent(false); // the host closed the stream
        var over = false;
        stream.Write(new JsonObject { ["started"] = new JsonObject { ["pid"] = terminal.ProcessId, ["boundary"] = terminal.Boundary.DeepClone() } });
        var reader = new Thread(() =>
        {
            var data = new byte[Chunk];
            var wanted = true;
            for (int n; (n = terminal.Read(data)) > 0;) // to the end whatever happens: the console waits for it
            {
                if (!wanted) continue;
                try
                {
                    stream.Write(new JsonObject { ["output"] = Convert.ToBase64String(data, 0, n) });
                }
                catch (StreamError)
                {
                    wanted = false;
                    unread.Set();
                }
            }
        }) { IsBackground = true, Name = "ext-terminal-read" };
        var typist = new Thread(() =>
        {
            while (!Volatile.Read(ref over))
            {
                try
                {
                    Take(terminal, stream.Input(TimeSpan.FromMilliseconds(250)));
                }
                catch (StreamError error) when (error.Code == "empty")
                {
                }
                catch (StreamError)
                {
                    return;
                }
                catch (RemoteError)
                {
                    badInput.Set();
                    return;
                }
            }
        }) { IsBackground = true, Name = "ext-terminal-type" };
        reader.Start();
        typist.Start();

        WaitHandle[] ends = [terminal.Exited, badInput, unread];
        if (WaitHandle.WaitAny([.. ends, stream.Stopping.WaitHandle]) == ends.Length)
        {
            terminal.HangUp();
            WaitHandle.WaitAny(ends, Grace);
        }
        var code = terminal.ExitCode;
        Volatile.Write(ref over, true);
        terminal.End();
        reader.Join();
        typist.Join();
        stream.Write(new JsonObject { ["exit"] = code is { } known ? new JsonObject { ["code"] = known } : new JsonObject() });
        if (badInput.WaitOne(0)) throw Invalid("the input is not one");
    }

    private static void Take(Terminal terminal, JsonNode? value)
    {
        var input = Only(value, "write", "resize");
        if (input.Count != 1) throw Invalid();
        if (input.TryGetPropertyValue("resize", out var size))
        {
            terminal.Resize(Size(size));
            return;
        }
        byte[] typed;
        try
        {
            typed = Convert.FromBase64String(Text(input["write"], 0, Chunk / 3 * 4 + 4));
        }
        catch (FormatException)
        {
            throw Invalid();
        }
        if (typed.Length > Chunk) throw Invalid();
        terminal.Write(typed);
    }
}

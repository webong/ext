using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;

namespace EXT.IO.Host;

/// <summary>Current native peer state, including the advertisement when ready and terminal result when present.</summary>
public sealed record PeerStatus(string State, JsonNode? Advertisement, string? Code, JsonNode? Result);

/// <summary>One native peer event. A nonzero ticket awaits an answer from the embedding application.</summary>
public sealed record PeerEvent(ulong Sequence, ulong Ticket, string Kind, JsonNode? Data);

/// <summary>
/// A same-user native peer object. Calls initiate work and collect its results through
/// <see cref="Status"/>. Drain <see cref="Events"/> on an application thread and answer
/// review and invocation events using the app's policy.
/// </summary>
public sealed unsafe class LivePeer : IDisposable
{
    private const int Unsupported = 4;
    private const int Closed = 5;
    private const int NotFound = 10;
    private readonly NativeApi api;
    private readonly PeerHandle handle;

    internal LivePeer(NativeApi api, JsonObject config, string? ledgerPath, string? ledgerLibrary)
    {
        this.api = api;
        if ((!OperatingSystem.IsMacOS() && !OperatingSystem.IsLinux() && !OperatingSystem.IsWindows())
            || api.ObjectOpen == null
            || api.ObjectCall == null || api.ObjectClose == null || api.ObjectFree == null
            || Call(api, 0, "describe", new JsonObject())?["objects"]?["peer"] is null)
        {
            throw new HostException(Unsupported, "open peer");
        }

        // Omitted optional settings leave ledger handling with the native object and its event protocol.
        if (ledgerPath is not null)
        {
            config["ledger_path"] = ledgerPath;
        }
        if (ledgerLibrary is not null)
        {
            config["ledger_library"] = ledgerLibrary;
        }

        var bytes = Encoding.UTF8.GetBytes(config.ToJsonString());
        ulong created = 0;
        fixed (byte* input = bytes)
        {
            Check(api.ObjectOpen(input, (nuint)bytes.Length, &created), "open");
        }
        handle = new PeerHandle(api, created);
    }

    /// <summary>Starts publication. The "ready" state confirms the listener and initial lease.</summary>
    public PeerStatus StartServer() => ReadStatus(Run("start"));

    /// <summary>Starts the descriptor exchange for a selected advertisement.</summary>
    public PeerStatus StartDescriptor(uint timeoutMilliseconds = 7_000) =>
        StartExchange("descriptor", timeoutMilliseconds);

    /// <summary>Starts an exchange carrying a complete ext.io.pc/v1 request envelope.</summary>
    public PeerStatus StartCall(JsonNode request, uint timeoutMilliseconds = 7_000) =>
        StartExchange("call", timeoutMilliseconds, "request", request);

    /// <summary>Starts a directory lookup of all live registrations.</summary>
    public PeerStatus StartList(uint timeoutMilliseconds = 7_000) =>
        StartExchange("list", timeoutMilliseconds);

    /// <summary>Starts a lookup by exact identity and contract, with optional session and operation.</summary>
    public PeerStatus StartSelect(JsonObject selection, uint timeoutMilliseconds = 7_000) =>
        StartExchange("select", timeoutMilliseconds, "selection", selection);

    public PeerStatus Status() => ReadStatus(Run("status"));

    private PeerStatus StartExchange(string operation, uint timeoutMilliseconds, string? field = null, JsonNode? value = null)
    {
        var input = new JsonObject { ["operation"] = operation, ["timeout_ms"] = timeoutMilliseconds };
        if (field is not null)
        {
            input[field] = value?.DeepClone();
        }
        return ReadStatus(Run("start", input));
    }

    private static PeerStatus ReadStatus(JsonNode? snapshot)
    {
        var status = snapshot!.AsObject();
        return new PeerStatus(status["state"]!.GetValue<string>(), status["advertisement"]?.DeepClone(),
            status["code"]?.GetValue<string>(), status["result"]?.DeepClone());
    }

    /// <summary>Returns native events, waiting at most the requested duration in the engine.</summary>
    public IReadOnlyList<PeerEvent> Events(uint timeoutMilliseconds, uint max = 16)
    {
        var events = Run("events", new JsonObject { ["timeout_ms"] = timeoutMilliseconds, ["max"] = max })!.AsArray();
        var result = new List<PeerEvent>(events.Count);
        foreach (var value in events)
        {
            var item = value!.AsObject();
            result.Add(new PeerEvent(item["seq"]!.GetValue<ulong>(), item["ticket"]!.GetValue<ulong>(),
                item["kind"]!.GetValue<string>(), item["data"]?.DeepClone()));
        }
        return result;
    }

    /// <summary>Approves a peer review or renewal with a null result, or denies it with a public error.</summary>
    public void AnswerPolicy(ulong ticket, bool allow)
    {
        if (allow)
        {
            AnswerResult(ticket, null);
        }
        else
        {
            AnswerError(ticket, "denied", "peer policy denied");
        }
    }

    public void AnswerResult(ulong ticket, JsonNode? result) =>
        Run("answer", new JsonObject { ["ticket"] = ticket, ["payload"] = result?.DeepClone() });

    public void AnswerError(ulong ticket, string code, string message) =>
        Run("answer", new JsonObject
        {
            ["ticket"] = ticket,
            ["error"] = new JsonObject { ["code"] = code, ["message"] = message },
        });

    /// <summary>Begins graceful shutdown. Continue draining events until the peer is closed.</summary>
    public PeerStatus Stop() => ReadStatus(Run("stop"));

    /// <summary>Releases the native peer. Stop and drain first for graceful withdrawal.</summary>
    public void Dispose() => handle.Dispose();

    private JsonNode? Run(string operation, JsonObject? input = null)
    {
        if (handle.IsClosed)
        {
            throw new HostException(Closed, "peer " + operation);
        }
        try
        {
            return Call(api, handle.NativeHandle, operation, input ?? new JsonObject());
        }
        catch (HostException error) when (error.Code == NotFound && handle.IsClosed)
        {
            throw new HostException(Closed, "peer " + operation);
        }
        finally
        {
            // The native object table retains in-flight calls. Dispose can close the ID
            // and wake native polls while keeping finalization out of this call.
            GC.KeepAlive(handle);
        }
    }

    private static JsonNode? Call(NativeApi api, ulong handle, string operation, JsonObject input)
    {
        var name = Encoding.UTF8.GetBytes(operation + "\0");
        var json = Encoding.UTF8.GetBytes(input.ToJsonString());
        byte* output = null;
        nuint size = 0;
        try
        {
            fixed (byte* op = name)
            fixed (byte* data = json)
            {
                Check(api.ObjectCall(handle, op, data, (nuint)json.Length, &output, &size), operation);
            }
            return size == 0 ? null : JsonNode.Parse(new ReadOnlySpan<byte>(output, checked((int)size)));
        }
        finally
        {
            api.ObjectFree(output);
        }
    }

    private static void Check(int status, string operation)
    {
        if (status != 0)
        {
            throw new HostException(status, "peer " + operation);
        }
    }

    // SafeHandle retains the 64-bit engine ID alongside the native-sized sentinel.
    private sealed class PeerHandle : SafeHandle
    {
        private readonly NativeApi api;

        public PeerHandle(NativeApi api, ulong nativeHandle) : base(0, ownsHandle: true)
        {
            this.api = api;
            NativeHandle = nativeHandle;
            SetHandle(1);
        }

        public ulong NativeHandle { get; }
        public override bool IsInvalid => handle == 0;

        protected override bool ReleaseHandle() => api.ObjectClose(NativeHandle) is 0 or NotFound;
    }
}

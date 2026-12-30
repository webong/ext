using System.Text.Json.Nodes;

namespace Webong.Ext.Desktop.Windows;

public enum DesktopGuestOs
{
    Windows,
    Linux,
}

public sealed record DesktopVmSpec(
    string Handle,
    int Width,
    int Height,
    double Scale,
    long TimeoutMs,
    DesktopGuestOs GuestOs);

public interface IDesktopVmInstance : IDisposable
{
    /// <summary>
    /// The desktop's handle, which the guest inside the VM issued. Everything it hands out later names the
    /// same desktop, so the provider passes handles on as they are.
    /// </summary>
    string Desktop { get; }
    DesktopGuestOs GuestOs { get; }
    string Boundary { get; }
    DesktopState State { get; }
    IReadOnlyList<DesktopDisplayInfo> Displays { get; }
    DesktopFeatures Features { get; }

    /// <summary>Asks the VM for the desktop's state, which is ended too when the VM runs on without it.</summary>
    DesktopState CurrentState(long withinMs);

    // timeoutMs is the request's own; the caller gives up after withinMs.
    DesktopLaunchResponse Launch(IReadOnlyList<string> argv, IReadOnlyDictionary<string, string> environment, long timeoutMs, long withinMs);
    IReadOnlyList<DesktopWindow> Windows(int limit, long withinMs);
    DesktopWaitResponse Wait(string after, IReadOnlyList<string> events, int limit, long timeoutMs, long withinMs);

    /// <summary>Passes a call of the session or media contract to the guest in the VM.</summary>
    JsonObject Forward(string contract, string operation, JsonObject payload, long withinMs);

    /// <summary>Stops the VM and returns once it has stopped.</summary>
    void Stop();
}

public interface IDesktopVmBackend
{
    DesktopGuestOs GuestOs { get; }
    IDesktopVmInstance CreateVm(DesktopVmSpec spec);
}

/// <summary>Bounded in-memory event ring producing opaque <c>c:&lt;seq&gt;</c> cursors.</summary>
public sealed class DesktopEventLog
{
    private readonly object gate = new();
    private readonly int capacity;
    private readonly Queue<(ulong Sequence, DesktopEvent Event)> entries = new();
    private ulong nextSequence = 1;
    private ulong droppedBefore;

    public DesktopEventLog(int capacity = 1024) => this.capacity = Math.Max(1, capacity);

    public void Append(DesktopEvent ev)
    {
        lock (gate)
        {
            ulong seq = nextSequence++;
            entries.Enqueue((seq, ev));
            while (entries.Count > capacity)
            {
                var evicted = entries.Dequeue();
                droppedBefore = evicted.Sequence;
            }
        }
    }

    public DesktopWaitResponse Read(string after, IReadOnlyList<string> eventKinds, int limit)
    {
        lock (gate)
        {
            ulong afterSeq;
            if (string.IsNullOrEmpty(after))
            {
                afterSeq = 0;
            }
            else if (after.StartsWith("c:", StringComparison.Ordinal) &&
                     ulong.TryParse(after.AsSpan(2), out var parsed))
            {
                afterSeq = parsed;
            }
            else
            {
                throw new DesktopException(DesktopErrorCode.Invalid, "invalid event cursor");
            }

            bool dropped = !string.IsNullOrEmpty(after) && afterSeq < droppedBefore;
            var wanted = new HashSet<string>(eventKinds, StringComparer.Ordinal);
            var matched = new List<DesktopEvent>();
            ulong lastSeq = entries.Count == 0 ? Math.Max(afterSeq, nextSequence - 1) : afterSeq;
            foreach (var (seq, ev) in entries)
            {
                if (seq <= afterSeq) continue;
                lastSeq = seq;
                if (wanted.Contains(ev.Kind!))
                {
                    matched.Add(ev);
                    if (matched.Count == limit) break;
                }
            }
            return new DesktopWaitResponse
            {
                Events = matched,
                Cursor = $"c:{lastSeq}",
                Dropped = dropped ? true : null,
            };
        }
    }
}

/// <summary>Manages <c>ext.system.surface.desktop/v1</c> handles, quotas, and validation over a VM backend.</summary>
public sealed class DesktopManager : IDisposable
{
    private readonly object gate = new();
    private readonly IDesktopVmBackend backend;
    private readonly int maxDesktops;
    private readonly Func<string, string?> hostEnvLookup;
    private readonly Dictionary<string, IDesktopVmInstance> desktops = new(StringComparer.Ordinal);
    /// <summary>The desktop of each window and media session a VM has named.</summary>
    private readonly Dictionary<string, string> owners = new(StringComparer.Ordinal);

    public DesktopManager(
        IDesktopVmBackend backend,
        int maxDesktops = 8,
        Func<string, string?>? hostEnvLookup = null)
    {
        this.backend = backend ?? throw new ArgumentNullException(nameof(backend));
        this.maxDesktops = Math.Max(1, maxDesktops);
        this.hostEnvLookup = hostEnvLookup ?? Environment.GetEnvironmentVariable;
    }

    public DesktopCreateResponse Create(DesktopCreateRequest request, long withinMs = DesktopWire.MaxCreateTimeoutMs)
    {
        if (request is null) throw DesktopWire.Invalid("create request is required");
        request.Validate();

        lock (gate)
        {
            if (desktops.Count >= maxDesktops)
                throw new DesktopException(DesktopErrorCode.Limit, "desktop limit reached");
        }

        string handle = Guid.NewGuid().ToString("D").ToLowerInvariant();
        var spec = new DesktopVmSpec(handle, request.Width, request.Height, request.Scale, Math.Min(request.TimeoutMs, withinMs), backend.GuestOs);
        var instance = backend.CreateVm(spec);
        var response = new DesktopCreateResponse
        {
            Desktop = instance.Desktop,
            Displays = new List<DesktopDisplayInfo>(instance.Displays),
            Boundary = instance.Boundary,
            Features = instance.Features,
        };
        try
        {
            request.ValidateResponse(response);
        }
        catch
        {
            SafeStop(instance);
            throw;
        }

        lock (gate)
        {
            if (desktops.Count >= maxDesktops || desktops.ContainsKey(instance.Desktop))
            {
                SafeStop(instance);
                throw new DesktopException(DesktopErrorCode.Limit, "desktop limit reached");
            }
            desktops[instance.Desktop] = instance;
        }
        return response;
    }

    public DesktopDescribeResponse Describe(DesktopHandleRequest request, long withinMs = DesktopWire.MaxTimeoutMs)
    {
        if (request is null) throw DesktopWire.Invalid("describe request is required");
        request.Validate();
        var instance = Lookup(request.Desktop!);
        var response = new DesktopDescribeResponse
        {
            Displays = new List<DesktopDisplayInfo>(instance.Displays),
            Features = instance.Features,
            State = instance.CurrentState(withinMs) == DesktopState.Running ? "running" : "ended",
        };
        response.Validate();
        return response;
    }

    public DesktopLaunchResponse Launch(DesktopLaunchRequest request, long withinMs = DesktopWire.MaxTimeoutMs)
    {
        if (request is null) throw DesktopWire.Invalid("launch request is required");
        request.Validate();
        var instance = RequireRunning(request.Desktop!);
        var forwarded = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var name in request.Environment!)
        {
            if (hostEnvLookup(name) is { } value)
                forwarded[name] = value;
        }
        var response = instance.Launch(request.Argv!, forwarded, request.TimeoutMs, withinMs);
        response.Validate();
        return response;
    }

    public DesktopWindowsResponse Windows(DesktopWindowsRequest request, long withinMs = DesktopWire.MaxTimeoutMs)
    {
        if (request is null) throw DesktopWire.Invalid("windows request is required");
        request.Validate();
        var instance = RequireRunning(request.Desktop!);
        var response = new DesktopWindowsResponse { Windows = new List<DesktopWindow>(instance.Windows(request.Limit, withinMs)) };
        request.ValidateResponse(response);
        Own(response.Windows!.Select(window => window.Window), request.Desktop!);
        return response;
    }

    public DesktopWaitResponse Wait(DesktopWaitRequest request, long withinMs = DesktopWire.MaxTimeoutMs)
    {
        if (request is null) throw DesktopWire.Invalid("wait request is required");
        request.Validate();
        var instance = RequireRunning(request.Desktop!);
        var response = instance.Wait(request.After ?? "", request.Events!, request.Limit, request.TimeoutMs, withinMs);
        request.ValidateResponse(response);
        Own(response.Events!.Select(item => item.Window), request.Desktop!);
        return response;
    }

    public DesktopDestroyResponse Destroy(DesktopHandleRequest request)
    {
        if (request is null) throw DesktopWire.Invalid("destroy request is required");
        request.Validate();
        // A VM that did not stop keeps its handle and its slot, so destroy can be tried again.
        var instance = Lookup(request.Desktop!);
        instance.Stop();
        lock (gate)
        {
            desktops.Remove(request.Desktop!);
            foreach (var handle in owners.Where(pair => pair.Value == request.Desktop).Select(pair => pair.Key).ToList())
                owners.Remove(handle);
        }
        instance.Dispose();
        return new DesktopDestroyResponse();
    }

    public void DestroyAll()
    {
        List<IDesktopVmInstance> active;
        lock (gate)
        {
            active = new List<IDesktopVmInstance>(desktops.Values);
            desktops.Clear();
            owners.Clear();
        }
        foreach (var instance in active) SafeStop(instance);
    }

    public void Dispose() => DestroyAll();

    /// <summary>
    /// Serves a call of <c>ext.system.surface.session/v1</c> or <c>ext.system.media/v1</c> with the VM that
    /// the handle in it belongs to. The guest there checks the request.
    /// </summary>
    public JsonObject Forward(string contract, string operation, JsonNode? payload, long withinMs)
    {
        var fields = payload is null ? [] : payload as JsonObject ?? throw DesktopWire.Invalid("the request must be an object");
        bool media = contract == DesktopWire.MediaContract;
        if (media && operation == "endpoints") return Gather(contract, operation, fields, "endpoints", int.MaxValue, withinMs);
        // Every VM numbers its processes itself, so more than one may have the PID.
        if (!media && operation == "discover")
            return Gather(contract, operation, fields, "windows", fields["limit"] is JsonValue limit && limit.TryGetValue(out int most) ? most : 0, withinMs);

        string? handle = Text(fields[operation == "open" ? "endpoint" : media ? "session" : "window"]);
        DesktopWire.ValidateHandle(handle);
        string? desktop = handle;
        if (operation != "open")
            lock (gate) desktop = owners.GetValueOrDefault(handle!);
        if (desktop is null) throw new DesktopException(DesktopErrorCode.Stale, "the handle names nothing that is open");
        var answer = RequireRunning(desktop).Forward(contract, operation, fields, withinMs);
        if (operation == "open") Own([Text(answer["session"])], desktop);
        return answer;
    }

    /// <summary>Asks every running desktop and joins their lists.</summary>
    private JsonObject Gather(string contract, string operation, JsonObject payload, string list, int limit, long withinMs)
    {
        List<KeyValuePair<string, IDesktopVmInstance>> running;
        lock (gate)
            running = desktops.Where(pair => pair.Value.State == DesktopState.Running).OrderBy(pair => pair.Key, StringComparer.Ordinal).ToList();
        if (running.Count == 0)
            return list == "windows"
                ? new JsonObject { [list] = new JsonArray() }
                : throw new DesktopException(DesktopErrorCode.Unavailable, "there is no desktop");
        long deadline = Environment.TickCount64 + withinMs;
        JsonObject joined = [];
        var items = new JsonArray();
        foreach (var (desktop, instance) in running)
        {
            long left = deadline - Environment.TickCount64;
            if (left <= 0) throw new DesktopException(DesktopErrorCode.Timeout, "the desktops did not all answer in time");
            JsonObject answer;
            try { answer = instance.Forward(contract, operation, payload, left); }
            catch (DesktopException) when (instance.State != DesktopState.Running) { continue; }
            if (answer[list] is not JsonArray some)
                throw new DesktopException(DesktopErrorCode.Unavailable, "the desktop's VM broke the protocol");
            Own(some.Select(item => Text((item as JsonObject)?["window"])), desktop);
            foreach (var item in some)
                if (items.Count < limit) items.Add(item?.DeepClone());
            joined = answer;
        }
        joined[list] = items;
        return joined;
    }

    private static string? Text(JsonNode? node) => node is JsonValue value && value.TryGetValue(out string? text) ? text : null;

    /// <summary>A VM can't take over a handle that another one issued.</summary>
    private void Own(IEnumerable<string?> handles, string desktop)
    {
        lock (gate)
        {
            if (!desktops.ContainsKey(desktop)) return;
            foreach (var handle in handles)
                if (handle is not null) owners.TryAdd(handle, desktop);
        }
    }

    private IDesktopVmInstance Lookup(string handle)
    {
        lock (gate)
        {
            if (!desktops.TryGetValue(handle, out var instance))
                throw new DesktopException(DesktopErrorCode.Stale, "unknown or destroyed desktop handle");
            return instance;
        }
    }

    private IDesktopVmInstance RequireRunning(string handle)
    {
        var instance = Lookup(handle);
        if (instance.State != DesktopState.Running)
            throw new DesktopException(DesktopErrorCode.Unavailable, "desktop has ended; call destroy to release it");
        return instance;
    }

    private static void SafeStop(IDesktopVmInstance instance)
    {
        try { instance.Stop(); }
        catch { }
        try { instance.Dispose(); }
        catch { }
    }
}
